"""Unit controls and replay of a pinned RFLOAD-03 dual deployment."""
import importlib.util
import json
import os
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
try:
    import inspect_pack as inspect
finally:
    sys.path.pop(0)


class LayoutTests(unittest.TestCase):
    def test_flags_do_not_stand_in_for_values(self):
        expected = dict(health={"maxHp": 150, "speed": 1.0})
        self.assertTrue(inspect.equivalent(dict(health={"maxHp": 150, "speed": 1}), expected))
        self.assertFalse(inspect.equivalent(dict(health={"maxHp": 150, "speed": True}), expected))

    def test_source_project_beside_the_package_consumer_is_detected(self):
        with TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            for mode in ("source", "package", "cold"):
                app = root / mode / "app"
                app.mkdir(parents=True)
                (app / "Game.dll").write_bytes(b"source" if mode == "source" else b"package")
            inspect.validate_apps(root)
            (root / "package/app/nova.project.json").write_bytes(b"{}")
            with self.assertRaisesRegex(ValueError, "unexpected source"):
                inspect.validate_apps(root)

    def test_compaction_preserves_tokens(self):
        raw = b' {\n  "x y": "a \\" \\\\ \\u4e00", "f": 0.5000e+0,\n "p": [2, 1] } '
        self.assertEqual(inspect.compact(raw), b'{"x y":"a \\" \\\\ \\u4e00","f":0.5000e+0,"p":[2,1]}')
        with self.assertRaises(ValueError):
            inspect.compact(b'{"x":1,"\\u0078":2}')

    def test_commands_at_segment_boundaries(self):
        self.assertEqual(inspect.command(1, 0), ["OPEN"])
        self.assertEqual(inspect.command(66, 0), ["RELOAD"])
        self.assertEqual(inspect.command(2, 1), ["DOWN", 760, 270])
        self.assertEqual(inspect.command(5, 4), ["UP", 780, 270])
        self.assertEqual(inspect.command(91, 12), ["TICK"])


@unittest.skipUnless(os.environ.get("NOVA_REF_TYPES"), "requires full RFTYPE-03")
class DeliveryTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # Stage the real packager in a different module. The production
        # verifier receives only bytes, file inventories and hashes.
        spec = importlib.util.spec_from_file_location("pack_driver", HERE / "drive.py")
        drive = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(drive)
        folder = TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        root = cls.root = Path(folder.name).resolve()
        build_id = "a" * 64
        cls.files, indexes, catalogs = drive.prepare(root, Path(os.environ["NOVA_REF_TYPES"]), build_id)
        drive.restore(root / "source/data", cls.files)
        drive.stage_packs(root / "package/data", root / "build", catalogs)
        cls.top = dict(buildId=build_id, indexes=indexes, catalogs=catalogs)

    def test_real_blocks_source_locations_and_shared_identity(self):
        files, bad = inspect.check_deployments(self.root, self.top)
        self.assertEqual(files, self.files)
        self.assertEqual(bad["file"], "assets/scene.json")
        self.assertEqual(bad["path"], "/children/0/overrides/0/value")
        self.assertEqual(files["B"][bad["file"]][slice(*bad["span"])], b"0.5")
        pack = (self.root / "package/data/corrupt/onDemand.pack").read_bytes()
        self.assertEqual(pack[bad["valueOffset"]:][:3], b"0.4")
        self.assertLess(bad["blockOffset"], bad["valueOffset"])
        a, b = [inspect.source_snapshot(files[version]) for version in ("A", "B")]
        self.assertEqual(a["state"]["order"], b["state"]["order"])
        self.assertEqual(a["state"]["dependencies"], b["state"]["dependencies"])
        self.assertEqual(a["state"]["scene"], ["16", "17"])
        self.assertEqual(b["state"]["scene"], ["17", "16"])
        self.assertEqual([row["layer"] for row in a["draws"]], ["default"] * 4)
        self.assertEqual([row["layer"] for row in b["draws"]], ["field"] * 3 + ["placement"])
        self.assertEqual(inspect.instance(b["state"], 0),
                         dict(clicks=0, panel=[.75, .75], sword=[.75, .5], count=[8, 8]))

    def test_wrong_document_and_partial_transition_are_rejected(self):
        names = tuple(dict.fromkeys(inspect.SEGMENTS))
        variants = {name: inspect.snapshot(self.root / "package/data" / name) for name in names}
        for name in ("missing", "corrupt", "mixed", "incompatible"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                inspect.check_variants(variants["A"], variants["B"], variants | {name: variants["B"]})
        after = self.files["B"]
        for path in ("assets/scene.json", "assets/stars.json", "assets/panel.json", "assets/sword.json"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                inspect.check_transition(self.files["A"], after | {path: self.files["A"][path]})

    def test_extra_source_file_or_changed_index(self):
        folder = self.root / "package/data/A"
        original = inspect.snapshot

        def plus_source(path):
            return original(path) | ({"source.json": b"{}"} if path == folder else {})

        with patch.object(inspect, "snapshot", plus_source):
            with self.assertRaisesRegex(ValueError, "unexpected delivery"):
                inspect.check_deployments(self.root, self.top)
        top = json.loads(json.dumps(self.top))
        top["indexes"]["B"]["sources.json"] = self.top["indexes"]["A"]["sources.json"]
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            inspect.check_deployments(self.root, top)


@unittest.skipUnless(os.environ.get("NOVA_REF_PACK_ROOT"), "requires RFLOAD-03 recording")
class RecordingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(os.environ["NOVA_REF_PACK_ROOT"])
        cls.pin = os.environ["NOVA_REF_PACK_PIN"]
        cls.report = inspect.inspect_pack(cls.root, pin=cls.pin)

    def test_rejected_slots_stay_playable_and_reset_only_on_commit(self):
        self.assertEqual(self.report["cold"]["code"], "missing_pack")
        source, package = (self.report["runs"][mode] for mode in ("source", "package"))
        self.assertEqual(list(package["errors"]), ["missing", "mixed", "corrupt", "incompatible"])
        self.assertEqual(source["errors"], {})
        self.assertEqual(source["checkpoints"], package["checkpoints"])
        self.assertEqual([c["clicks"] for c in source["checkpoints"].values()], [0, 2, 4, 6, 8, 0, 0])
        self.assertEqual(source["clicks"], 15)
        self.assertEqual(package["transitions"]["66"]["before"]["clicks"], 10)
        self.assertEqual(package["transitions"]["79"]["retained"]["sword"], [.75, .5])
        self.assertEqual(package["transitions"]["79"]["created"]["sword"], [1, 1])
        self.assertEqual(self.report["pixels"]["frames"], 91)
        self.assertEqual(self.report["pixels"]["differingPixels"], 0)
        with self.assertRaisesRegex(ValueError, "digest mismatch"):
            inspect.inspect_pack(self.root, pin="0" * 64)

    def test_semantic_mismatches_after_digest_verification(self):
        top = inspect.pinned(self.root / "summary.json", self.pin)
        files, fault = inspect.check_deployments(self.root, top)
        models = {name: inspect.source_snapshot(raw) for name, raw in files.items()}
        summary = inspect.archive(self.root, top, "package")
        folder = self.root / "package"
        events = inspect.view.events(folder, summary["session"])
        mutations = (
            (1, 0, ("reads", 0), "assets/scene.json"),
            (14, 0, ("startup", "opacity"), 1),
            (27, 0, ("version",), "B"),
            (40, 0, ("error", "offset"), fault["blockOffset"] + 1),
            (53, 0, ("error", "path"), "/declarations/version"),
            (66, 0, ("snapshot", "scene", 0), "16"),
            (66, 0, ("snapshot", "cards", 1, "sword", "layer"), "field"),
            (66, 0, ("snapshot", "cards", 1, "panel", "authored"), .5),
            (66, 0, ("definitions", "retained", "clicks"), 0),
            (67, 1, ("inputLayout",), 1),
            (68, 1, ("draws", 3, "tag"), 1016),
            (79, 0, ("definitions", "created", "panel", 0), .75),
        )
        for frame, packet, path, value in mutations:
            item = events[frame][packet][1]
            for key in path[:-1]:
                item = item[key]
            original = item[path[-1]]
            item[path[-1]] = value
            try:
                with self.subTest(frame=frame, path=path), patch.object(inspect.view, "events", return_value=events):
                    with self.assertRaises(ValueError):
                        inspect.check_events(folder, "package", summary, models, fault)
            finally:
                item[path[-1]] = original

if __name__ == "__main__":
    unittest.main()
