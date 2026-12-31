"""Driver controls only. No process, window, SDK, GPU or changes to an installed kit."""

from hashlib import sha256
import importlib.util
from io import BytesIO
import os
from pathlib import Path, PureWindowsPath
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch
from uuid import uuid4


spec = importlib.util.spec_from_file_location("asset_reopen_driver", Path(__file__).with_name("run.py"))
run = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run)
base, project = run.base, run.project


class Driver(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.work = self.root / run.kit.FOLDER / "project"
        (self.work / "assets").mkdir(parents=True)
        self.session = str(uuid4())

    def test_command_and_isolation(self):
        args, cwd = run.command(self.root)
        self.assertEqual(Path(cwd), self.work.parent / "app")
        self.assertEqual(Path(args[0]), self.work.parent / "runtime/dotnet.exe")
        self.assertEqual(args[1:], ["Counter.dll", "--exercise-assets", "--input", str(self.work),
                                    "--out", str(self.root / "evidence")])
        for invalid in (self.root, self.root / "new", self.work / "new"):
            with self.assertRaises(ValueError):
                base.output(invalid, self.root)

    def test_only_expected_handshake(self):
        expected = dict(phase="scene", pid=1, qpc=2, session=self.session, revision="a" * 64)
        read = lambda raw: run.message(raw, "scene", 1, self.session)
        self.assertEqual(read(base.encode(expected)), expected)
        for bad in ({"pid": True}, {"qpc": 1.25}, {"session": str(uuid4())}, {"phase": "label"},
                    {"revision": "short"}, {"extra": 1}):
            with self.assertRaises(ValueError):
                read(base.encode(expected | bad))
        for raw in (b"", b"{}" * 4097 + b"\n", base.encode(expected).strip(),
                    b'{"qpc":1,"qpc":2}\n', b'{"qpc":NaN}\n'):
            with self.assertRaises(ValueError):
                read(raw)

    def test_no_write_after_project_drift_or_alias(self):
        file = self.work / project.SAVES["scene"]
        file.write_bytes(b"original")
        before = base.inventory(self.work)
        for changes in ({"../outside": b""}, {"assets/sword.json": b""}, {}):
            with self.assertRaises(ValueError):
                run.save(self.root, "scene", before, changes, lambda: 1)
        extra = self.work / "extra"
        extra.write_bytes(b"unexpected")
        with self.assertRaises(ValueError):
            run.save(self.root, "scene", before, {base.SCENE: b"new"}, lambda: 1)
        extra.unlink()
        (self.root / "alias").hardlink_to(file)
        with self.assertRaises(ValueError):
            run.save(self.root, "scene", before, {base.SCENE: b"new"}, lambda: 1)
        self.assertEqual(file.read_bytes(), b"original")

    def test_offline_refuses_wrong_pin_without_launch(self):
        pin = base.write(self.root / "summary.json", dict(task=run.TASK, schema=1, tools={"run.py": "wrong"}))
        files = base.inventory(self.root)
        with patch.object(run.subprocess, "Popen", side_effect=AssertionError):
            with self.assertRaisesRegex(ValueError, "pin"):
                run.verify(self.root, "f" * 64)
            with self.assertRaisesRegex(ValueError, "tools"):
                run.verify(self.root, pin)
        self.assertEqual(files, base.inventory(self.root))

    def test_installation_checks_both_profiles_and_extra_content(self):
        digest = "b" * 64
        slim = {"app/" + name: digest for name in base.MANAGED | base.NATIVE | {base.PREVIEW}}
        slim.update({"Play.cmd": digest, "messages.txt": digest, "试玩说明.txt": digest, "project/example": digest})
        offline = slim | {"Play.cmd": "c" * 64, "runtime/dotnet.exe": digest}
        manifest = dict(task="RFFLOW-02-KIT", schema=1, buildPin=digest, slim=dict(files=slim),
                        offline=dict(files=offline))
        with patch.object(run.kit, "PROJECT", sha256(base.encode({"example": digest})).hexdigest()), \
                patch.object(run.kit, "RUNTIME", sha256(base.encode({"dotnet.exe": digest})).hexdigest()):
            run.installation(manifest, offline)
            for name in ("runtime/sdk.exe", "project/extra.json", "app/Counter.dll", "app/extra.dll", "other"):
                changed = offline | {name: "f" * 64}
                with self.subTest(name=name), self.assertRaises(ValueError):
                    run.installation(manifest | dict(offline=dict(files=changed)), changed)

    @unittest.skipUnless(os.environ.get("NOVA_REOPEN_PROJECT"), "requires the public 11-file A project")
    def test_all_saves_transcript_timing_and_tamper(self):
        # Simulate the pipe and QPC only. Exercise the real save code against original A bytes.
        source = Path(os.environ["NOVA_REOPEN_PROJECT"])
        original = {name: (source / name).read_bytes() for name in base.PROJECT}
        for name, data in original.items():
            (self.work / name).parent.mkdir(parents=True, exist_ok=True)
            (self.work / name).write_bytes(data)
        evidence = self.root / "evidence"
        evidence.mkdir()
        changes = project.variants(original)
        frames, requests, ticks = [], [], [1]
        identity = dict(session=self.session, pid=1234)
        for i, name in enumerate(project.STEPS):
            offset = 1000 * i
            ack = None
            if name in changes:
                requests.append(dict(**identity, phase=name, qpc=offset + 100, revision=frames[-1]["revision"]))
                ticks.extend([offset + 160, offset + 250, offset + 300])
                ack = sha256(changes[name][project.SAVES[name]]).hexdigest()
            frames.append(dict(name=name, revision=sha256(name.encode()).hexdigest(), ack=ack,
                               error={} if name.endswith("Bad") else None,
                               receipt=dict(beginQpc=offset + 500, endQpc=offset + 600)))
        pin = base.write(evidence / "assets.json", dict(**identity, schema=1, frequency=1000000, width=960,
                                                      height=540, frames=frames))
        requests.append(dict(**identity, qpc=28050, phase="done", file="assets.json", sha256=pin))
        ticks.extend([28080, 28100])
        child = SimpleNamespace(pid=1234, stdin=BytesIO(), stdout=BytesIO(b"".join(map(base.encode, requests))),
                                poll=lambda: 0, wait=lambda timeout: 0, returncode=0)
        with patch.object(run, "qpc", return_value=(1000000, iter(ticks).__next__)), \
                patch.object(run.subprocess, "Popen", return_value=child) as launch:
            run.exercise(self.root, original)
        launch.assert_called_once()
        self.assertEqual(base.inventory(self.work), run.hashes(original))
        self.assertEqual(len(base.inventory(self.root / "saves")), 17)
        # An archive can move. Check the original Windows command, never the replay path.
        proc = self.root / "process.json"
        row = base.decode(proc.read_bytes())
        row["argv"], row["cwd"] = run.command(PureWindowsPath("C:/旧位置/副本"))
        proc.write_bytes(base.encode(row))

        def replay():
            return run.transcript(self.root, original, base.inventory(self.root))[1]

        timings = replay()
        self.assertEqual(len(timings), 14)
        self.assertEqual(timings["sceneBad"], dict(accepted=False, handshakeUs=200, saveToReceiptUs=350, drawUs=100))
        for name, old, new in (("saves/scene/assets/scene.json", b"{", b"["),
                               ("events.jsonl", b'"writtenQpc":2250', b'"writtenQpc":2850'),
                               ("stdout.log", b'"pid":1234', b'"pid":4321'),
                               ("stdin.log", b'"phase":"scene"', b'"phase":"label"'),
                               ("process.json", b"--exercise-assets", b"--exercise")):
            path = self.root / name
            raw = path.read_bytes()
            self.assertIn(old, raw)
            path.write_bytes(raw.replace(old, new, 1))
            with self.subTest(name=name), self.assertRaises(ValueError):
                replay()
            path.write_bytes(raw)
        self.assertEqual(replay(), timings)


if __name__ == "__main__":
    unittest.main()
