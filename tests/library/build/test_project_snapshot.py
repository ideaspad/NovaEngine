"""LBCOOK-01/02. Keep source references, build identity and publication in sync."""
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_import_graph as fixtures
from nova_baker.registry import CookError
from nova_baker.source_edits import commit_copy, plan_copy
from nova_builder import library_project as builder
from project_fixture import BLADE, MAIN, write_project


class ProjectSnapshot(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        fixtures.ImportGraph.setUpClass()
        cls.addClassCleanup(fixtures.ImportGraph.doClassCleanups)

    def setUp(self):
        self.case = fixtures.ImportGraph()
        self.case.setUp()
        self.addCleanup(self.case.doCleanups)
        self.root = write_project(self.case.root)

    def build(self):
        return builder.build_project(self.root, self.case.out, target="windows", tools=self.case.tools)

    def test_copied_component_and_image_share_only_the_new_texture(self):
        self.case.add_halo()
        unit, blade = "c300000000000034", "c300000000000035"
        copies = {MAIN: dict(guid=unit, key="clone/main", path="prefabs/copies/unit.json"),
                  BLADE: dict(guid=blade, key="clone/sword", path="art/copies/sword.png")}
        commit_copy(self.root, plan_copy(self.root, copies))
        project = self.case.read(fixtures.PROJECT)
        project["groups"]["startup"].append("game:clone/main")
        self.case.write(fixtures.PROJECT, project)
        for target in ("windows", "web"):
            plan = self.case.plan(target)
            graph = plan["graph"]
            fields = plan["descriptions"]["types"][fixtures.HALO]["fields"]
            self.assertEqual(next(f["sourceRange"] for f in fields if f["id"] == 2), ["0", "1"])
            self.assertEqual(graph["dependencies"][unit], [blade])
            self.assertEqual([(e["field"], e["target"], e["localId"]) for e in graph["edges"]
                              if e["source"] == unit],
                             [("nodes[0].components[0].fields.1", blade, "7"), ("nodes[0].image", blade, "7")])
        self.build()
        self.assertEqual(builder.inspect_project(self.case.out)["graph"]["dependencies"][unit], [blade])

    def test_equivalent_decimal_spellings_share_compatibility(self):
        self.case.add_halo()
        path = self.root / "types/halo.json"
        schema = self.case.read("types/halo.json")
        opacity = next(f for f in schema["types"][0]["fields"] if f["id"] == 2)
        opacity["range"] = [0.1, 1]
        self.case.write("types/halo.json", schema)
        original = path.read_bytes()
        baseline = self.case.plan()
        path.write_bytes(original.replace(b"0.1", b"0.100"))
        self.assertEqual(self.case.plan()["compatibility"], baseline["compatibility"])
        path.write_bytes(original.replace(b"0.1", b"0.10000000000000000000000000000001"))
        self.assertNotEqual(self.case.plan()["compatibility"], baseline["compatibility"])

    def test_application_sources_and_headers_change_build_identity(self):
        project = self.case.read(fixtures.PROJECT)
        app = project["application"]
        original = self.case.plan()["buildId"]
        app["sources"] = ["src/support.hpp", "src/player.cc"]
        for path in app["sources"]:
            (self.root / path).write_bytes(b"// source\n")
        self.case.write(fixtures.PROJECT, project)
        plan = self.case.plan()
        self.assertEqual(plan["sources"], ["src/game.cpp", "src/player.cc", "src/support.hpp"])
        self.assertTrue(set(plan["sources"]) <= set(plan["extra"]))
        self.assertNotEqual(plan["buildId"], original)
        app["sources"].reverse()
        self.case.write(fixtures.PROJECT, project)
        self.assertEqual(self.case.plan()["buildId"], plan["buildId"])
        for path in app["sources"]:
            (self.root / path).write_bytes(b"// changed\n")
            changed = self.case.plan()
            self.assertNotEqual(changed["buildId"], plan["buildId"])
            self.assertEqual(changed["graph"], plan["graph"])
            plan = changed
        for value, code in (("src/game.cpp", "duplicate_path"), ("src/PLAYER.cc", "duplicate_path"),
                            ("../escape.cpp", "invalid_path"), ("src/missing.hpp", "missing_input"),
                            ("src/data.txt", "invalid_project")):
            with self.subTest(value=value):
                app["sources"].append(value)
                self.case.write(fixtures.PROJECT, project)
                with self.assertRaises(CookError) as caught:
                    self.case.plan()
                self.assertEqual(caught.exception.diagnostic["code"], code)
                self.assertEqual(caught.exception.diagnostic["field"], "application.sources[2]")
                app["sources"].pop()

    def test_late_write_to_empty_subtree_preserves_previous_publication(self):
        empty = self.root / "art/empty/deep"
        empty.mkdir(parents=True)
        original = self.build()
        pointer = self.case.out / "current.json"
        before = pointer.read_bytes()
        scan = builder.scan_project
        calls = []

        def late_write(root):
            result = scan(root)
            calls.append(result)
            if len(calls) == 2:
                (empty / "late.png").write_bytes(b"new unpaired source")
            return result

        with patch.object(builder, "scan_project", late_write), self.assertRaises(CookError) as caught:
            self.build()
        self.assertEqual(caught.exception.diagnostic["code"], "source_changed")
        self.assertEqual(pointer.read_bytes(), before)
        (empty / "late.png").unlink()
        self.assertEqual(self.build()["contentRevision"], original["contentRevision"])


if __name__ == "__main__":
    unittest.main()
