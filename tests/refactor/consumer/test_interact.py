"""Offline tests. Set NOVA_FLOW_INTERACTION and NOVA_FLOW_INTERACTION_PIN for the sealed replay."""
from copy import deepcopy
from hashlib import sha256
import importlib.util
import os
from pathlib import Path, PureWindowsPath
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("consumer_interact", Path(__file__).with_name("interact.py"))
driver = importlib.util.module_from_spec(spec)
spec.loader.exec_module(driver)
base = driver.base
SESSION = "9835b5e3-a615-402c-9020-b83322d213cf"


class DriverTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def test_isolation(self):
        protected = self.root / "build"
        protected.mkdir()
        for out in (protected, protected / "record", driver.HERE / "never"):
            with self.subTest(out=out), self.assertRaises(ValueError):
                driver.main(["capture", "--build", str(protected), "--pin", "x", "--out", str(out)])
        self.assertEqual(list(protected.iterdir()), [])

    def test_pins_and_snapshot_scope(self):
        pin = base.write(self.root / "summary.json", dict(task="RFFLOW-02", schema=1, files={}))
        out = self.root / "unused"
        with self.assertRaisesRegex(ValueError, "wrong pin"):
            driver.verify(out, self.root, "0" * 64)
        (self.root / "extra").write_bytes(b"unexpected evidence")
        with self.assertRaisesRegex(ValueError, "manifest"):
            driver.verify(out, self.root, pin)

    def test_only_immediate_parent_pin_passes_between_stages(self):
        build_inputs = self.root / "sdk"
        build_inputs.mkdir()
        host, types = build_inputs / "dotnet.exe", build_inputs / "types.json"
        host.touch()
        types.touch()
        out = self.root / "outside"
        calls = []

        def observe(name, operation, folder, *args):
            calls.append((name, operation, folder, *args))
            return name + "-pin"

        with patch.object(driver, "stage", observe):
            driver.main(["all", "--dotnet", str(host), "--types", str(types), "--vs-root",
                         str(build_inputs), "--out", str(out)])
        self.assertEqual(calls, [
            ("prepare", base.prepare, out / "build", host, types, build_inputs, None, None),
            ("capture", driver.capture, out / "record", out / "build", "prepare-pin"),
            ("verify", driver.verify, out / "results", out / "record", "capture-pin")])

    def test_first_error_is_retained(self):
        def fail(out):
            (out / "stderr.log").write_bytes(b"first error\n")
            raise ValueError("aborted handshake")

        with self.assertRaisesRegex(ValueError, "aborted handshake"):
            driver.stage("capture", fail, self.root)
        log = base.decode((self.root / "failure.json").read_bytes())
        self.assertEqual((log["task"], log["stage"]), ("RFFLOW-02", "capture"))
        self.assertIn("aborted handshake", log["error"])
        self.assertEqual((self.root / "stderr.log").read_bytes(), b"first error\n")
        self.assertFalse((self.root / "summary.json").exists())

    def test_rejects_bad_messages(self):
        original = dict(phase="save", session=SESSION, pid=1, qpc=11, revision="a" * 64)
        line = base.encode(original)
        self.assertEqual(driver.message(line, "save", 1, None), original)
        for raw in (line[:-1], line[:-1] + b" " * driver.LIMIT + b"\n", line.replace(b"{", b'{"pid":1,'),
                    base.encode(original | {"pid": True}), base.encode(original | {"session": "bad"}),
                    base.encode(original | {"phase": "repair"}), b"\xff\n", b"{}\n"):
            with self.subTest(prefix=raw[:80]), self.assertRaises(ValueError):
                driver.message(raw, "save", 1, SESSION)
        with self.assertRaisesRegex(ValueError, "recording name"):
            driver.message(base.encode(original | {"phase": "done", "file": "../interaction.json"}),
                           "done", 1, SESSION)

    def conversation(self):
        argv, cwd = driver.command(PureWindowsPath("C:/archive/trial"))
        proc = dict(pid=1, session=SESSION, argv=argv, cwd=cwd, exit=0, startedNs=100, finishedNs=140)
        messages, answers, commands, saves = [], [], [], []
        for i, phase in enumerate(("save", "broken", "repair", "done")):
            request = dict(phase=phase, session=SESSION, pid=1)
            reply, sent = None, None
            if phase == "done":
                request.update(file="interaction.json", sha256="d" * 64)
            else:
                request.update(revision="a" * 64, qpc=i + 1)
                sent = 105 + i * 10
                reply = dict(phase=phase, session=SESSION, sha256="b" * 64)
                answers.append(reply)
                saves.append(dict(request=request, reply=reply, after={"assets/scene.json": reply["sha256"]}))
            messages.append(request)
            commands.append(dict(request=request, reply=reply, sentNs=sent, receivedNs=101 + i * 10))
        for filename, rows in (("stdout.log", messages), ("stdin.log", answers), ("saves.jsonl", saves),
                               ("commands.jsonl", commands), ("stderr.log", [])):
            (self.root / filename).write_bytes(b"".join(map(base.encode, rows)))
        return proc

    def test_wrong_game_or_session(self):
        proc = self.conversation()
        self.assertEqual(driver.transcript(self.root, proc)["phase"], "done")
        for field, altered in (("pid", 2), ("session", "a" * 32), ("exit", 1),
                               ("argv", [*proc["argv"], "--play"]), ("finishedNs", 120)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                driver.transcript(self.root, proc | {field: altered})

    def test_cross_checks_streams(self):
        proc = self.conversation()
        for filename, old, new in (("stdin.log", b"b" * 64, b"a" * 64),
                                   ("stdout.log", b'"save"', b'"broken"'),
                                   ("commands.jsonl", b'"sentNs":105', b'"sentNs":99'),
                                   ("commands.jsonl", b'"sentNs":null', b'"sentNs":133'),
                                   ("saves.jsonl", b"b" * 64, b"c" * 64),
                                   ("stderr.log", b"", b"fault\n")):
            path = self.root / filename
            original = path.read_bytes()
            path.write_bytes(original.replace(old, new, 1))
            with self.subTest(filename=filename), self.assertRaises(ValueError):
                driver.transcript(self.root, proc)
            path.write_bytes(original)
        for filename in ("stdin.log", "stdout.log", "commands.jsonl", "saves.jsonl"):
            path = self.root / filename
            original = path.read_bytes()
            for data in (original[:-1], original + b"{}\n"):
                path.write_bytes(data)
                with self.subTest(filename=filename), self.assertRaises(ValueError):
                    driver.transcript(self.root, proc)
            path.write_bytes(original)

    @patch.object(driver, "PIXELS", 4)
    def test_short_buffer_and_retry(self):
        (self.root / "interaction.json").write_bytes(b"{}")
        frames = []
        for name in driver.FRAMES:
            short = name == "short"
            receipt = dict(status=3 if short else 0, readback=int(not short), submitted=1, presented=1)
            render = dict(receipt=receipt, capacity=3 if short else 4, file=None, sha256=None)
            if not short:
                render.update(file=name + ".rgba", sha256=sha256(b"rgba").hexdigest())
                (self.root / render["file"]).write_bytes(b"rgba")
            frames.append(dict(name=name, render=render))
        driver.readbacks(self.root, frames)
        short, retry = driver.FRAMES.index("short"), driver.FRAMES.index("retry")
        for bad in (dict(file="short.rgba"), dict(sha256="0" * 64), dict(capacity=4),
                    dict(receipt=dict(status=3, readback=0, submitted=1, presented=False))):
            copy = deepcopy(frames)
            copy[short]["render"].update(bad)
            with self.subTest(change=bad), self.assertRaises(ValueError):
                driver.readbacks(self.root, copy)
        with self.assertRaises(ValueError):
            driver.readbacks(self.root, frames[:-1])
        (self.root / "retry.rgba").write_bytes(b"fake")
        frames[retry]["render"]["sha256"] = sha256(b"fake").hexdigest()
        with self.assertRaisesRegex(ValueError, "retry changed"):
            driver.readbacks(self.root, frames)

    @unittest.skipUnless(os.getenv("NOVA_FLOW_INTERACTION") and os.getenv("NOVA_FLOW_INTERACTION_PIN"),
                         "supply the recording and its independent pin")
    def test_sealed_capture(self):
        record = Path(os.environ["NOVA_FLOW_INTERACTION"]).resolve(strict=True)
        pin = os.environ["NOVA_FLOW_INTERACTION_PIN"]
        result = driver.verify(self.root, record, pin)
        confirmed = base.pinned(self.root / "results.json", result)
        self.assertEqual((confirmed["frames"], confirmed["images"], confirmed["inputs"]), (25, 24, 14))
        self.assertEqual(set(confirmed["reports"]), {"interactions", "stars", "viewports"})
        self.assertEqual(confirmed["recordPin"], pin)


if __name__ == "__main__":
    unittest.main()
