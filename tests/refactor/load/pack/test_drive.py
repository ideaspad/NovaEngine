"""CPU controls for the pack fixture and mutations of real archived responses."""
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("pack_drive", Path(__file__).with_name("drive.py"))
drive = importlib.util.module_from_spec(spec)
spec.loader.exec_module(drive)


class DriverTests(unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name).resolve()

    def build(self):
        out = self.root / "build"
        files = {}
        for mode in ("package", "source"):
            app = out / mode
            app.mkdir(parents=True)
            for name in ("NovaFixture.exe", "Game.dll", "Game.runtimeconfig.json", "Game.deps.json"):
                (app / name).write_bytes((mode + name).encode())
            files[mode] = drive.inventory(app)
        report = dict(task="RFLOAD-03-BUILD", entry="NovaFixture.exe", types=drive.f.TYPES_SHA256,
                      buildId="f" * 64, files=files)
        return out, drive.write(out / "report.json", report)

    def test_build_pin_and_both_deployments(self):
        build, pin = self.build()
        report = drive.check_build(build, pin)
        with self.assertRaisesRegex(ValueError, "build report"):
            drive.check_build(build, "0" * 64)
        for mode in drive.MODES:
            path = build / mode / "Game.dll"
            original = path.read_bytes()
            path.write_bytes(b"stale")
            with self.assertRaisesRegex(ValueError, f"changed {mode}"):
                drive.check_build(build, pin)
            path.write_bytes(original)
        manifest = build / "report.json"
        (build / "package/Game.dll").write_bytes((build / "source/Game.dll").read_bytes())
        report["files"]["package"] = drive.inventory(build / "package")
        manifest.write_bytes(json.dumps(report).encode())
        with self.assertRaisesRegex(ValueError, "distinct"):
            drive.check_build(build, drive.digest(manifest))

    def test_incompatible_preserves_nested_version(self):
        raw = b'{"declarations":{"version":1},"version":1}'
        self.assertEqual(drive.invalid_catalog(raw), b'{"declarations":{"version":1},"version":2}')
        for bad in (b'{"version":2}', b'{"declarations":{"version":1}}'):
            with self.assertRaises(ValueError):
                drive.invalid_catalog(bad)

    def test_only_the_scene_value_can_be_corrupted(self):
        prefix, scene, suffix = b"0.5 " * 10, b'{"value":0.5}', b"0.5"
        block = dict(offset=40, size=len(scene), sha256=sha256(scene).hexdigest())
        catalog = dict(assets={drive.f.SCENE_GUID: dict(pack="onDemand", document=block)})
        raw = prefix + scene + suffix
        self.assertEqual(drive.corrupt_scene(raw, catalog), prefix + b'{"value":0.4}' + suffix)
        for change in (dict(offset=39), dict(size=len(scene) + 1), dict(sha256="0" * 64)):
            with self.subTest(change=change), patch.dict(block, change):
                with self.assertRaisesRegex(ValueError, "Scene block"):
                    drive.corrupt_scene(raw, catalog)

    def test_input_must_match_segment_position_and_runtime(self):
        edge = dict(message=514, kind=3, x=760, y=270, serial=42, code=1,
                    generation=3, result="game", hasPosition=True, injected=True)
        frame = dict(input=edge, command="UP", runtimeGeneration=3)
        drive.check_step(frame, 68)
        for change in (dict(x=780), dict(y=269), dict(generation=2), dict(result="editor"),
                       dict(serial=2), dict(message=513), dict(injected=False), dict(hasPosition=False)):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "misrouted"):
                drive.check_step(frame | dict(input=edge | change), 68)
        with self.assertRaisesRegex(ValueError, "unscheduled"):
            drive.check_step(frame, 66)
        drive.check_step(dict(input=None, command="RELOAD"), 66)

    def test_cold_start_fails_before_first_frame(self):
        record = dict(session="test", seq=1, frame=1, candidate="A", reads=["catalog.json", "startup.pack"],
                      startup=dict(opacity=1), error=dict(code="missing_pack", file="onDemand.pack"))

        def check(**changes):
            line = "RF_ERROR " + json.dumps(record | changes)
            return drive.verify([line], "cold", "test", 0, {}, 1)

        self.assertEqual(check(), [])
        for change in (dict(session="stale"), dict(candidate="B"), dict(error=None),
                       dict(error=dict(code="missing_pack", file="startup.pack")),
                       dict(reads=["catalog.json"]), dict(startup=None)):
            with self.subTest(change=change), self.assertRaises(ValueError):
                check(**change)

    @unittest.skipUnless(os.name == "nt" and os.environ.get("NOVA_REF_TYPES"), "requires Windows and RFTYPE-03")
    def test_deployment_order_and_pack_members_before_launch(self):
        build, pin = self.build()
        out = self.root / "archive"
        modes = []

        def check(_build, folder, mode, _report, catalogs):
            modes.append(mode)
            self.assertEqual(list(out.glob("input-*")), [])
            data = folder / "data"
            if mode != "source":
                self.assertFalse((out / "source").exists())
            if mode == "cold":
                self.assertEqual(set(drive.inventory(data)), {"A/catalog.json", "A/startup.pack"})
            elif mode == "package":
                self.assertEqual({p.name for p in data.iterdir()}, set(drive.STAGES))
                for slot in set(drive.STAGES):
                    expected = {"catalog.json", "startup.pack", "onDemand.pack"}
                    if slot == "missing":
                        expected.remove("onDemand.pack")
                    self.assertEqual(set(drive.inventory(data / slot)), expected)
                    original = slot if slot in catalogs else "B"
                    self.assertEqual(drive.digest(data / slot / "catalog.json"), catalogs[original])
                self.assertEqual(drive.digest(data / "mixed/onDemand.pack"), drive.digest(data / "A/onDemand.pack"))
                old, bad = [(data / slot / "onDemand.pack").read_bytes() for slot in ("B", "corrupt")]
                self.assertEqual([(a, b) for a, b in zip(old, bad, strict=True) if a != b], [(ord("5"), ord("4"))])
            else:
                for version in ("A", "B"):
                    self.assertEqual(drive.digest(data / version / "types.json"), drive.f.TYPES_SHA256)
            return "test", [], {}

        with patch.object(drive, "play", side_effect=check):
            drive.run(build, pin, Path(os.environ["NOVA_REF_TYPES"]), out)
        self.assertEqual(modes, ["cold", "package", "source"])


@unittest.skipUnless(os.environ.get("NOVA_REF_PACK_ROOT"), "requires RFLOAD-03 recording")
class ReplayTests(unittest.TestCase):
    def setUp(self):
        root = Path(os.environ["NOVA_REF_PACK_ROOT"])
        summary = root / "summary.json"
        self.assertEqual(drive.digest(summary), os.environ["NOVA_REF_PACK_PIN"])
        top = json.loads(summary.read_bytes())
        branch = root / "package"
        summary = branch / "summary.json"
        self.assertEqual(drive.digest(summary), top["pins"]["package"])
        self.run_info = json.loads(summary.read_bytes())
        events = branch / "events.jsonl"
        self.assertEqual(drive.digest(events), self.run_info["records"]["events.jsonl"])
        self.lines = [json.loads(row)["raw"] for row in events.read_bytes().splitlines()]
        language = json.loads(self.lines[1].partition(" ")[2])["languageBuild"]
        self.report = dict(buildId=top["buildId"], targets=dict(package=dict(languageBuildId=language)))

    def verify(self, lines):
        run = self.run_info
        return drive.verify(lines, "package", run["session"], run["pid"], self.report, run["qpcFrequency"])

    def test_complete_replay_requires_final_reply(self):
        self.assertEqual(len(self.verify(self.lines)), 91)
        for lines in (self.lines[:-1], self.lines + self.lines[-1:], self.lines[:-1] + self.lines[:1]):
            with self.assertRaises(ValueError):
                self.verify(lines)

    def test_bad_clock_stale_input_fault_recovery_and_clicks(self):
        for frame, tag, change, reason in (
                (1, "RF_FRAME", dict(elapsedNs=1), "time"),
                (14, "RF_GAME", dict(error=None), "missing"),
                (27, "RF_GAME", dict(published=True), "publication"),
                (40, "RF_FRAME", dict(stageAttempted=True), "publication"),
                (53, "RF_FRAME", dict(presentQpc=0), "presentation"),
                (66, "RF_GAME", dict(clicks=10), "click"),
                (67, "RF_FRAME", dict(inputLayout=1), "time"),
                (68, "RF_FRAME", dict(timeNs=0), "time"),
                (68, "RF_GAME", dict(clicked=0), "click"),
                (79, "RF_FRAME", dict(inputLayout=3), "time"),
                (81, "RF_GAME", dict(clicked=17), "click"),
                (91, "RF_FRAME", dict(readback=False), "presentation")):
            lines = self.lines.copy()
            index = 2 * (frame - 1) + (tag == "RF_FRAME")
            record = json.loads(lines[index].partition(" ")[2])
            lines[index] = tag + " " + json.dumps(record | change)
            with self.subTest(frame=frame, change=change), self.assertRaisesRegex(ValueError, reason):
                self.verify(lines)


if __name__ == "__main__":
    unittest.main()
