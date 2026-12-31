"""LBCOOK: editable projects with one real pack and no alternate version."""
import json
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path[:0] = [str(HERE), str(ROOT / "tools/asset_baker"), str(ROOT / "tools/project_builder")]

from startup_project import FIRST_GUID, cook_project, create_project, generators, texture
from nova_baker.registry import CookError
from nova_builder.library_project import inspect_delivery, inspect_project


def read(path):
    return json.loads(path.read_bytes())


class StartupProject(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="nova 烘焙 ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.project = self.root / "source"
        self.out = self.root / "output"
        self.tools = self.root / "tools"
        generators(self.tools)

    def test_standalone_target_matrix(self):
        for names in (("seed",), ("oak", "fern", "reed")):
            count = len(names)
            project = self.root / f"project-{count}"
            create_project(project, names)
            ids = [f"{FIRST_GUID + i:016x}" for i in range(len(names))]
            for target in ("windows", "web", "android", "ios"):
                for profile in ("shipping", "development"):
                    with self.subTest(names=names, target=target, profile=profile):
                        out = self.out / str(count) / target / profile
                        folder, pin = cook_project(project, self.tools, out, target, profile)
                        files = {"catalog.json", "delivery.json", "startup.pack"}
                        if profile == "development":
                            files.add("sources.json")
                        self.assertEqual({p.name for p in folder.iterdir()}, files)
                        delivery = inspect_delivery(folder, delivery_sha256=pin, target=target)
                        catalog = inspect_project(out)
                        self.assertEqual(delivery["profile"], profile)
                        self.assertEqual(delivery["packs"], catalog["packs"])
                        self.assertEqual(set(catalog["packs"]), {"startup"})
                        self.assertEqual(catalog["graph"]["onDemand"], [])
                        self.assertEqual(catalog["graph"]["groups"]["onDemand"], [])
                        self.assertCountEqual(catalog["graph"]["startup"], ids)
                        data = (folder / "startup.pack").read_bytes()
                        for i, guid in enumerate(ids):
                            row = catalog["assets"][guid]
                            self.assertEqual(row["key"], f"garden:art/{names[i]}")
                            self.assertEqual(row["slices"], [])
                            # NBL1 header followed by size, slice count, RGBA byte count and pixels.
                            start = row["offset"] + 24
                            self.assertEqual(struct.unpack_from("<4I", data, start), (2, 2, 0, 16))
                            self.assertEqual(data[start + 16:start + 32], bytes([40 + i, 91, 175, 255]) * 4)

    def test_move_then_edit_only_one_texture(self):
        create_project(self.project, ("seed", "sprout"))
        cook_project(self.project, self.tools, self.out)
        initial = inspect_project(self.out)
        art = self.project / "art"
        for suffix in (".png", ".png.meta"):
            (art / ("sprout" + suffix)).rename(art / ("芽" + suffix))
        moved, _ = cook_project(self.project, self.tools, self.out)
        self.assertEqual(inspect_project(self.out), initial)
        self.assertEqual(read(self.out / "current.json")["imports"]["misses"], [])
        first, second = f"{FIRST_GUID:016x}", f"{FIRST_GUID + 1:016x}"
        sources = read(moved / "sources.json")["assets"][second]
        self.assertEqual((sources["path"], sources["declaredAt"]), ("art/芽.png", "art/芽.png.meta"))
        (art / "芽.png").write_bytes(texture(109))
        cook_project(self.project, self.tools, self.out)
        imports = read(self.out / "current.json")["imports"]
        self.assertEqual((imports["hits"], imports["misses"]), ([first], [second]))
        rebuilt = inspect_project(self.out)
        self.assertEqual(initial["assets"][first], rebuilt["assets"][first])
        self.assertNotEqual(initial["assets"][second]["sha256"], rebuilt["assets"][second]["sha256"])

    def test_misplaced_slices_do_not_silently_publish_a_whole_texture(self):
        create_project(self.project)
        cook_project(self.project, self.tools, self.out)
        previous = (self.out / "current.json").read_bytes()
        sidecar = self.project / "art/seed.png.meta"
        rows = [{"localId": "4", "name": "top", "rect": [0, 0, 2, 1]}]
        meta = dict(read(sidecar), label="青苗", slices=rows)
        sidecar.write_text(json.dumps(meta), encoding="utf-8")
        with self.assertRaises(CookError) as caught:
            cook_project(self.project, self.tools, self.out)
        issue = caught.exception.diagnostic
        self.assertEqual((issue["code"], issue["field"]), ("unsupported_import", "slices"))
        self.assertEqual((issue["source"], issue["expected"]), (meta["guid"], "import.slices"))
        self.assertEqual((self.out / "current.json").read_bytes(), previous)
        meta["import"] = {"slices": meta.pop("slices")}
        sidecar.write_text(json.dumps(meta), encoding="utf-8")
        history = self.project / "assets.ids.json"
        ledger = read(history)
        ledger["events"].append({"addLocal": meta["guid"], "localId": "4"})
        history.write_text(json.dumps(ledger), encoding="utf-8")
        cook_project(self.project, self.tools, self.out)
        self.assertEqual(inspect_project(self.out)["assets"][meta["guid"]]["slices"], rows)

    def test_full_inspection_rejects_leftover_pack_after_relocation(self):
        create_project(self.project)
        folder, pin = cook_project(self.project, self.tools, self.out)
        copy = shutil.copytree(folder, self.root / "relocated")
        for name in ("onDemand.pack", "ONDEMAND.PACK"):
            with self.subTest(name=name):
                stray = shutil.copyfile(folder / "startup.pack", copy / name)
                try:
                    with self.assertRaises(CookError) as caught:
                        inspect_delivery(copy, delivery_sha256=pin)
                    self.assertEqual(caught.exception.diagnostic["code"], "unexpected_pack")
                finally:
                    stray.unlink()
        inspect_delivery(copy, delivery_sha256=pin)


if __name__ == "__main__":
    unittest.main()
