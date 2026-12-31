"""Offline RFFLOW-01 orchestration and boundary checks. Does not start the game."""
import contextlib
import copy
from hashlib import sha256
import importlib.util
import io
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("consumer_run", Path(__file__).with_name("run.py"))
runner = importlib.util.module_from_spec(spec)
spec.loader.exec_module(runner)


def manifest():
    native = {"NovaCounter.dll", "NovaEffects.dll", "NovaGlyphs.dll", "NovaUiBinding.dll"}
    managed = {"Counter.dll", "Counter.deps.json", "Counter.runtimeconfig.json", "Game.Types.dll",
               "Nova.Language.dll", "Nova.Scene.dll", "Nova.SceneAssets.dll", "Nova.Composition.dll",
               "Nova.Assets.dll", "Nova.Ui.dll", "Nova.Effects.dll"}
    source = dict.fromkeys(native | managed | {"NovaDirectPreview.dll"}, "source")
    package = dict.fromkeys(native | managed, "source")
    package.update(dict.fromkeys(("Counter.dll", "NovaCounter.dll", "Nova.Assets.dll", "Nova.SceneAssets.dll"),
                                 "package"))
    variants = {}
    for name in ("normal", "reordered", "broken", "stale"):
        variants[name] = dict.fromkeys(runner.PROJECT, "identical")
        variants[name].update({"types.json": runner.TYPES, "assets/scene.json": name})
    return dict(task="RFFLOW-01", schema=1, buildId="package", apps=dict(source=source, pack=package),
                runtime={"dotnet.exe": "private"}, dotnet="private", variants=variants)


def receipt(seq=1):
    return dict(frame=seq, device=5, epoch=4, completion=seq + 3, mount=0, vendor=0x10de, adapter=0x24c9,
                records=6, drawCalls=4, submitted=1, readback=1, presented=1, status=0,
                beginQpc=seq * 100, endQpc=seq * 100 + 2)


def record(folder):
    evidence = folder / "evidence"
    evidence.mkdir()
    image = bytes(960 * 540 * 4)
    (evidence / "initial.rgba").write_bytes(image)
    row = dict(schema=1, name="initial", action="frame", pid=114, mode="source", session="fresh",
               sequence=1, width=960, height=540, file="initial.rgba", sha256=sha256(image).hexdigest(),
               receipt=receipt(), fault=None)
    pin = runner.write(evidence / "initial.json", row)
    reply = dict(name="initial", file="initial.json", sha256=pin)
    command = dict(name="initial", action="frame", sentNs=7, receivedNs=10, reply=reply)
    runner.write(folder / "commands.jsonl", command)
    runner.write(folder / "stdout.log", reply)
    runner.write(folder / "process.json", dict(startedNs=3, finishedNs=11, session="fresh", frames=1,
                                              pid=114, exit=0))
    return command


class Cases(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def test_profiles(self):
        original = manifest()
        runner.check_manifest(original)
        for mode, key in (("pack", "NovaDirectPreview.dll"), ("source", "startup.pack"),
                          ("source", "NovaCounter.dll"), ("pack", "Nova.SceneAssets.dll"),
                          ("pack", "Nova.Assets.dll"), ("pack", "Counter.dll")):
            broken = copy.deepcopy(original)
            broken["apps"][mode][key] = "package" if mode == "source" else "source"
            with self.subTest(key=key), self.assertRaises(ValueError):
                runner.check_manifest(broken)

    def test_mixed_source(self):
        for patch in ({"types.json": "foreign"}, {"assets/scene.json": "normal"},
                      {"assets/panel.json": "reordered"}, {"extra.png": "unused"}):
            doc = manifest()
            doc["variants"]["reordered"].update(patch)
            with self.subTest(patch=patch), self.assertRaises(ValueError):
                runner.check_manifest(doc)

    def test_strict_read(self):
        for raw in (b'["wrong"]', b'{"name":"first","name":"second"}', b'{"ticket":NaN}'):
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                runner.decode(raw)
        target = self.root / "summary.json"
        pin = runner.write(target, {"files": {}})
        with self.assertRaises(FileExistsError):
            runner.write(target, {})
        target.write_bytes(target.read_bytes() + b" ")
        with self.assertRaisesRegex(ValueError, "wrong pin"):
            runner.verify(self.root / "output", self.root, pin)

    def test_output(self):
        for folder in (self.root, self.root / "child", runner.HERE / "never"):
            with self.assertRaises(ValueError):
                runner.output(folder, self.root)
        self.assertFalse((self.root / "child").exists())

    def test_invalid_options(self):
        for args in (["capture", "--build", "a", "--out", "b"], ["prepare", "--out", "a"],
                     ["verify", "--record", "a", "--pin", "b", "--out", "c", "--build", "d"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                runner.main(args)

    def test_combined_command_passes_only_the_preceding_pin(self):
        host = self.root / "dotnet.exe"
        host.touch()
        catalog = self.root / "types.json"
        catalog.touch()
        folder = self.root / "combined"
        # Exercise only the dispatcher. Hardware and compile checks are separate.
        actual = []

        def collect(stage, operation, destination, *args):
            actual.append((stage, destination, *args))
            return stage + "-pin"

        with patch.object(runner, "stage", collect), patch.object(runner, "output", lambda out, *args: out):
            runner.main(["all", "--out", str(folder), "--dotnet", str(host), "--types", str(catalog),
                         "--vs-root", str(self.root)])
        self.assertEqual(actual, [
            ("prepare", folder / "build", host, catalog, self.root, None, None),
            ("capture", folder / "record", folder / "build", "prepare-pin"),
            ("verify", folder / "results", folder / "record", "capture-pin")])


    def test_wrong_ack(self):
        command = record(self.root)
        args = self.root, "source", (runner.FIRST,)
        runner.audit_process(*args, set())
        for change in (dict(sentNs=2), dict(receivedNs=12), dict(action="reload"),
                       dict(reply=dict(command["reply"], sha256="0" * 64))):
            (self.root / "commands.jsonl").write_bytes(runner.encode(command | change))
            with self.subTest(change=change), self.assertRaises(ValueError):
                runner.audit_process(*args, set())

    def test_wrong_session_and_pixels(self):
        record(self.root)
        args = self.root, "source", (runner.FIRST,)
        with self.assertRaises(ValueError):
            runner.audit_process(*args, {"fresh"})
        image = self.root / "evidence/initial.rgba"
        image.write_bytes(image.read_bytes()[:-1] + b"\x01")
        with self.assertRaisesRegex(ValueError, "wrong image"):
            runner.audit_process(*args, set())

    def test_incomplete_and_reused_receipts(self):
        good = receipt(2)
        self.assertEqual(runner.receipt(dict(name="clear", receipt=good), "source", receipt()), good)
        for invalid in (dict(frame=1), dict(completion=4), dict(readback=0), dict(presented=False),
                        dict(adapter=0), dict(epoch=0), dict(mount=2), dict(device=2), dict(beginQpc=1)):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                runner.receipt(dict(name="clear", receipt=good | invalid), "source", receipt())
        with self.assertRaises(ValueError):
            runner.receipt(dict(name="initial", receipt=receipt()), "pack", None)

    def test_only_scene_changes(self):
        work, source = self.root / "work", self.root / "candidate"
        for folder in work, source:
            for name in runner.PROJECT:
                path = folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"A")
        (source / runner.SCENE).write_bytes(b"B")
        old, new = map(runner.inventory, (work, source))
        with self.assertRaises(ValueError):
            runner.swap(work, source, old, new | {"types.json": "changed"})
        self.assertEqual(old, runner.inventory(work))
        runner.swap(work, source, old, new)
        with self.assertRaises(ValueError):
            runner.swap(work, source, old, new)
        self.assertEqual(new, runner.inventory(work))

    def test_play_pair(self):
        def put(image, x, y):
            image[4 * (960*y + x)] ^= 1

        image = bytearray(960 * 540 * 4)
        for folder, opacity in (("play", 1), ("play-b", .5)):
            target = self.root / folder / "evidence"
            target.mkdir(parents=True)
            game = dict(left=dict(opacity=1), right=dict(opacity=opacity), requests=0, grants=0, bursts=0)
            row = dict(name="initial", mode=3, hover=0, pressed=0, feedback="", revision=folder,
                       requests=0, grants=0, bursts=0, game=game)
            runner.write(target / "play.json", dict(inputs=[], frames=[row]))
            if folder == "play-b":
                put(image, 680, 258)
                put(image, 699, 190)
            path = target / "initial.rgba"
            path.write_bytes(image)
        self.assertEqual(runner.play_pair(self.root)["initial"], dict(sword=1, button=1))
        for x, y in ((680, 258), (699, 190), (300, 120), (659, 238), (740, 299), (700, 230)):
            altered = bytearray(image)
            put(altered, x, y)
            path.write_bytes(altered)
            with self.subTest(point=(x, y)), self.assertRaises(ValueError):
                runner.play_pair(self.root)

    def test_pack_arguments(self):
        folder = self.root / "pack"
        app = self.root / "delivery"
        data = app / "data"
        metadata = dict(buildId="test-id", contentRevision="revision",
                        gpu=dict(compatibility="ABI", delivery="digest"))
        command = runner.command(app, data, folder, metadata)
        self.assertEqual(command[:3], [str(app / "runtime/dotnet.exe"), "Counter.dll", "--capture"])
        self.assertEqual(command[3:], ["--input", str(data), "--out", str(folder / "evidence"),
                                      "--revision", "revision", "--build-id", "test-id", "--content",
                                      str(app / "content"), "--compatibility", "ABI", "--delivery", "digest"])
        source = runner.command(app, self.root / "work", folder)
        self.assertNotIn("--build-id", source)
        self.assertNotIn("--content", source)

    @unittest.skipUnless(hasattr(os, "link"), "requires hard link support")
    def test_reject_shared_file(self):
        storage = self.root / "project"
        storage.mkdir()
        target = self.root / "outside.txt"
        target.write_bytes(b"protected")
        os.link(target, storage / "test.json")
        with self.assertRaises(ValueError):
            runner.inventory(storage)
        self.assertEqual(target.read_bytes(), b"protected")


if __name__ == "__main__":
    unittest.main()
