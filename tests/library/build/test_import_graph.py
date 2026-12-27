"""TEST-010-09. Exercise the project reader, registered importers and strong-edge graph."""
from copy import deepcopy
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(Path(__file__).resolve().parent), str(ROOT / "tools/asset_baker"),
                str(ROOT / "tools/project_builder")]

from nova_baker.library_graph import build_import_graph
from nova_baker.library_groups import resolve_groups
from nova_baker.library_types import check_resources
from nova_baker.registry import CookError
from nova_baker.source_index import scan_project
from nova_builder.library_project import build_project, inspect_project, plan_project
from project_fixture import BLADE, MAIN, PREVIEW, write_project

PROJECT = "nova.project.json"
HISTORY = "assets.ids.json"
MAIN_PATH = "prefabs/main.json"
PREVIEW_PATH = "prefabs/preview.json"
SIDECAR = "art/blade.png.meta"
HALO = "a001002003004005"
PREFAB = "b500000000000002"
COMPONENT = "nodes[0].components[0]"
NEIGHBORS = ("9007199254740993", "9007199254740992")


def files(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


class ImportGraph(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        if prefix:
            cls.tools = Path(prefix)
            return
        # Local unit tests can use the same two Python tools without a native SDK build.
        folder = tempfile.TemporaryDirectory(prefix="nova graph tools ")
        cls.addClassCleanup(folder.cleanup)
        cls.tools = Path(folder.name)
        for package, relative in (("NovaModules", "engine/bridges/registration/generate.py"),
                                  ("NovaMetadata", "tools/binding_generator/library_metadata.py")):
            install = cls.tools / "share" / package
            install.mkdir(parents=True)
            shutil.copyfile(ROOT / relative, install / Path(relative).name)

    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="nova graph ")
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name) / "project"
        self.out = Path(folder.name) / "output"

    def read(self, name):
        return json.loads((self.root / name).read_bytes())

    def write(self, name, value):
        (self.root / name).write_bytes(json.dumps(value, ensure_ascii=False).encode("utf-8"))

    def plan(self, target="windows"):
        before = files(self.root)
        try:
            return plan_project(self.root, target=target, tools=self.tools)
        finally:
            self.assertEqual(files(self.root), before)

    def reject(self, operation, code, path, field):
        with self.assertRaises(CookError) as caught:
            operation()
        problem = caught.exception.diagnostic
        self.assertEqual((problem["code"], problem["path"], problem["field"]), (code, path, field), problem)
        return problem

    def test_v05_both_targets_and_declaration_order(self):
        write_project(self.root)
        graphs = []
        for target in ("windows", "web"):
            with self.subTest(target=target):
                plan = self.plan(target)
                self.assertEqual(plan["toolPlan"]["target"], "tool")
                self.assertEqual(plan["toolPlan"]["platform"], target)
                self.assertTrue({"Resources", "Scene"} <= set(plan["toolPlan"]["modules"]))
                graph = plan["graph"]
                self.assertEqual(json.loads(json.dumps(graph, allow_nan=False)), graph)
                self.assertEqual(graph["order"], [BLADE, MAIN, PREVIEW])
                self.assertEqual(graph["startup"], [BLADE, MAIN])
                self.assertEqual(graph["onDemand"], [PREVIEW])
                self.assertEqual(graph["dependencies"], {BLADE: [], MAIN: [BLADE], PREVIEW: [BLADE]})
                self.assertEqual(graph["groups"], resolve_groups(plan["index"]))
                self.assertEqual([(e["source"], e["nodeLocalId"], e["field"], e["typeGuid"],
                                   e["stableFieldId"], e["expectedType"], e["target"], e["localId"])
                                  for e in graph["edges"]],
                                 [(src, "1", "nodes[0].image", PREFAB, "1", "Texture", BLADE, "7")
                                  for src in (MAIN, PREVIEW)])
                graphs.append(graph)
        self.assertEqual(graphs[0], graphs[1])
        project = self.read(PROJECT)
        project["modules"].reverse()
        project["assetRoots"].reverse()
        self.write(PROJECT, dict(reversed(project.items())))
        history = self.read(HISTORY)
        history["events"].reverse()  # The three independent allocations have no ordering dependencies.
        self.write(HISTORY, history)
        self.assertEqual(self.plan()["graph"], graphs[0])

    def test_explicit_collections_only_and_overlapping_groups(self):
        write_project(self.root, variant="dynamic")
        extra = "c300000000000031"
        other = self.read(PREVIEW_PATH)
        other.update(guid=extra, key="unit/preview-extra")
        self.write("prefabs/extra.json", other)
        history = self.read(HISTORY)
        history["events"].append({"allocate": extra, "key": "game:unit/preview-extra", "locals": ["1"]})
        self.write(HISTORY, history)
        project = self.read(PROJECT)
        project["groups"]["onDemand"].append("game:unit/main")
        project["collections"]["unused"] = ["game:unit/preview-extra"]
        self.write(PROJECT, project)
        index = scan_project(self.root)
        self.assertIn(extra, index.assets)
        roots = resolve_groups(index)
        self.assertEqual(roots["onDemand"], [
            {"guid": PREVIEW, "source": PROJECT, "field": "collections.gear[0]", "collection": "gear"},
            {"guid": MAIN, "source": PROJECT, "field": "groups.onDemand[1]"}])
        graph = self.plan()["graph"]
        self.assertEqual(graph["groups"], roots)
        self.assertEqual(graph["order"], [BLADE, MAIN, PREVIEW])
        self.assertEqual(graph["startup"], [BLADE, MAIN])
        self.assertEqual(graph["onDemand"], [PREVIEW])
        self.assertNotIn(extra, graph["dependencies"])
        self.assertNotIn(extra, [e["source"] for e in graph["edges"]])

    def test_collection_error_chain_and_repair(self):
        write_project(self.root, variant="undeclared")
        self.reject(lambda: resolve_groups(scan_project(self.root)), "undeclared_collection", PROJECT,
                    "groups.onDemand[0]")
        project = self.read(PROJECT)
        project["collections"] = {"gear": ["game:unit/preview", "game:unit/absent"]}
        self.write(PROJECT, project)
        problem = self.reject(self.plan, "missing_target", PROJECT, "collections.gear[1]")
        self.assertEqual([item["field"] for item in problem["chain"]],
                         ["groups.onDemand[0]", "collections.gear[1]"])
        project["collections"]["gear"].pop()
        self.write(PROJECT, project)
        self.assertEqual(self.plan()["graph"]["onDemand"], [PREVIEW])

    def test_reject_unknown_unused_collection_and_nested_target(self):
        write_project(self.root)
        project = self.read(PROJECT)
        project["collections"] = {"unused": ["game:gear/missing"]}
        self.write(PROJECT, project)
        self.reject(lambda: resolve_groups(scan_project(self.root)), "missing_target",
                    PROJECT, "collections.unused[0]")
        project["collections"]["unused"] = ["game:gear/blade"]
        self.write(PROJECT, project)
        self.assertEqual(resolve_groups(scan_project(self.root))["startup"],
                         [{"guid": MAIN, "source": PROJECT, "field": "groups.startup[0]"}])
        main = self.read(MAIN_PATH)
        for ref, code in (({"guid": BLADE}, "wrong_type"), ({"key": "unit/absent"}, "missing_target")):
            with self.subTest(ref=ref):
                main["nodes"][0]["prefab"] = ref
                self.write(MAIN_PATH, main)
                self.reject(self.plan, code, MAIN_PATH, "nodes[0].prefab")
                main["nodes"][0]["prefab"] = {"guid": PREVIEW}
                self.write(MAIN_PATH, main)
                self.assertEqual(self.plan()["graph"]["startup"], [BLADE, PREVIEW, MAIN])

    def test_field_multiplicity_local_id_precision_and_reordering(self):
        write_project(self.root)
        meta = self.read(SIDECAR)
        main = self.read(MAIN_PATH)
        history = self.read(HISTORY)
        for i, local in enumerate(NEIGHBORS, 1):
            node = str(i + 1)
            meta["import"]["slices"].append({"localId": local, "name": f"part{i}", "rect": [i % 2, i // 2, 1, 1]})
            main["nodes"].append({"localId": node, "image": {"guid": BLADE, "localId": local}})
            history["events"].extend([{"addLocal": BLADE, "localId": local}, {"addLocal": MAIN, "localId": node}])
        self.write(HISTORY, history)
        self.write(SIDECAR, meta)
        self.write(MAIN_PATH, main)
        plan = self.plan()
        graph = plan["graph"]
        self.assertEqual(graph["dependencies"][MAIN], [BLADE])
        self.assertEqual([e["localId"] for e in graph["edges"]], ["7", *NEIGHBORS, "7"])
        shuffled = list(reversed(graph["edges"]))
        self.assertEqual(build_import_graph(plan["index"], graph["groups"], shuffled), graph)
        meta["import"]["slices"].reverse()
        self.write(SIDECAR, meta)
        self.assertEqual(self.plan()["graph"], graph)
        main["nodes"][1]["image"]["localId"], main["nodes"][2]["image"]["localId"] = reversed(NEIGHBORS)
        self.write(MAIN_PATH, main)
        swapped = self.plan()["graph"]
        self.assertEqual(swapped["dependencies"], graph["dependencies"])
        self.assertEqual([e["localId"] for e in swapped["edges"]], ["7", *reversed(NEIGHBORS), "7"])
        self.reject(lambda: build_import_graph(plan["index"], graph["groups"], swapped["edges"]),
                    "reference_mismatch", MAIN_PATH, "nodes[1].image")
        self.reject(lambda: build_import_graph(plan["index"], graph["groups"], graph["edges"][1:]),
                    "missing_reference", MAIN_PATH, "nodes[0].image")
        self.reject(lambda: build_import_graph(plan["index"], graph["groups"], graph["edges"] + graph["edges"][:1]),
                    "duplicate_reference", MAIN_PATH, "nodes[0].image")
        self.assertEqual(build_import_graph(plan["index"], graph["groups"], graph["edges"]), graph)

    def test_revalidate_already_visited_target_per_field(self):
        write_project(self.root, variant="dynamic")
        plan = self.plan()
        index, graph = plan["index"], plan["graph"]
        roots = graph["groups"]
        for change, code in (({"target": "c300000000000099"}, "missing_dependency"),
                             ({"localId": "99"}, "missing_slice"), ({"expectedType": "Prefab"}, "wrong_type")):
            with self.subTest(change=change):
                edges = deepcopy(graph["edges"])
                edge = next(e for e in edges if e["source"] == PREVIEW)
                edge.update(change)
                problem = self.reject(lambda: build_import_graph(index, roots, edges), code,
                                      PREVIEW_PATH, "nodes[0].image")
                self.assertEqual(problem["guids"], [PREVIEW, edge["target"]])
                self.assertEqual([r["field"] for r in problem["chain"]],
                                 ["collections.gear[0]", "nodes[0].image"])
                self.assertEqual(build_import_graph(index, roots, graph["edges"]), graph)

    def test_nested_missing_slice_traces_to_only_root_and_recovers(self):
        write_project(self.root)
        project = self.read(PROJECT)
        del project["groups"]["onDemand"]
        self.write(PROJECT, project)
        main = self.read(MAIN_PATH)
        main["nodes"][0]["prefab"] = {"guid": PREVIEW}
        self.write(MAIN_PATH, main)
        preview = self.read(PREVIEW_PATH)
        preview["nodes"][0]["image"]["localId"] = "8"
        self.write(PREVIEW_PATH, preview)
        with self.assertRaises(CookError) as caught:
            self.plan()
        problem = caught.exception.diagnostic
        self.assertEqual(problem["code"], "invalid_references")
        self.assertEqual(len(problem["errors"]), 1)
        row = problem["errors"][0]
        self.assertEqual((row["reason"], row["path"], row["field"]), ("missing_slice", PREVIEW_PATH, "nodes[0].image"))
        self.assertEqual([(r["path"], r["field"], r["target"]) for r in row["chain"]],
                         [(PROJECT, "groups.startup[0]", MAIN), (MAIN_PATH, "nodes[0].prefab", PREVIEW),
                          (PREVIEW_PATH, "nodes[0].image", BLADE)])
        preview["nodes"][0]["image"]["localId"] = "7"
        self.write(PREVIEW_PATH, preview)
        self.assertEqual(self.plan()["graph"]["startup"], [BLADE, PREVIEW, MAIN])


    def test_startup_promotion_cycle_diagnostics_and_publication_recovery(self):
        write_project(self.root)
        main = self.read(MAIN_PATH)
        main["nodes"][0]["prefab"] = {"key": "unit/preview"}
        self.write(MAIN_PATH, main)
        graph = self.plan()["graph"]
        self.assertEqual(graph["startup"], [BLADE, PREVIEW, MAIN])
        self.assertEqual(graph["onDemand"], [])
        self.assertEqual(graph["dependencies"][MAIN], [BLADE, PREVIEW])
        nested = next(e for e in graph["edges"] if e["field"] == "nodes[0].prefab")
        self.assertEqual((nested["stableFieldId"], nested["expectedType"], nested["target"], nested["localId"]),
                         ("2", "Prefab", PREVIEW, None))

        def build():
            return build_project(self.root, self.out, target="windows", tools=self.tools)

        receipt = build()
        self.assertFalse(receipt["linked"])
        previous = inspect_project(self.out)
        self.assertEqual(previous["graph"], graph)
        published = files(self.out)
        preview = self.read(PREVIEW_PATH)
        preview["nodes"][0]["prefab"] = {"guid": MAIN}
        self.write(PREVIEW_PATH, preview)
        problem = self.reject(build, "dependency_cycle", PREVIEW_PATH, "nodes[0].prefab")
        self.assertEqual(problem["cycle"], [MAIN, PREVIEW, MAIN])
        self.assertEqual(problem["guids"], problem["cycle"])
        self.assertEqual([(s["path"], s["field"], s["target"]) for s in problem["chain"]],
                         [(PROJECT, "groups.startup[0]", MAIN), (MAIN_PATH, "nodes[0].prefab", PREVIEW),
                          (PREVIEW_PATH, "nodes[0].prefab", MAIN)])
        self.assertEqual(files(self.out), published)
        self.assertEqual(inspect_project(self.out), previous)
        del preview["nodes"][0]["prefab"]
        del main["nodes"][0]["prefab"]
        self.write(PREVIEW_PATH, preview)
        self.write(MAIN_PATH, main)
        self.assertNotEqual(build()["contentRevision"], receipt["contentRevision"])
        self.assertEqual(inspect_project(self.out)["graph"]["onDemand"], [PREVIEW])

    def test_deep_declared_chain(self):
        # Longer than Python's usual recursion limit. Exercise real source files, not an injected graph.
        write_project(self.root)
        history = self.read(HISTORY)
        chain = [f"d3{i:014x}" for i in range(1050)]
        for pos, (guid, child) in enumerate(zip(chain, [*chain[1:], PREVIEW], strict=True)):
            self.write(f"prefabs/n{pos}.json", {
                "guid": guid, "type": "Prefab", "nodes": [{"localId": "1", "prefab": {"guid": child}}]})
            history["events"].append({"allocate": guid, "locals": ["1"]})
        self.write(HISTORY, history)
        main = self.read(MAIN_PATH)
        main["nodes"][0]["prefab"] = {"guid": chain[0]}
        self.write(MAIN_PATH, main)
        graph = self.plan()["graph"]
        self.assertEqual(graph["order"], [BLADE, PREVIEW, *reversed(chain), MAIN])
        self.assertEqual(graph["startup"], graph["order"])
        self.assertEqual(graph["onDemand"], [])

    def add_halo(self):
        project = self.read(PROJECT)
        project["modules"].append("Glow")
        project["metadata"] = {}
        (self.root / "types").mkdir()
        for field, name in (("project", "halo.json"), ("history", "history.json"), ("references", "references.json")):
            relative = f"types/{name}"
            shutil.copyfile(ROOT / "tests/library/metadata" / name, self.root / relative)
            project["metadata"][field] = relative
        self.write(PROJECT, project)
        main = self.read(MAIN_PATH)
        main["nodes"][0]["components"] = [
            {"typeGuid": HALO, "fields": {"1": {"key": "gear/blade", "localId": "7"}, "2": 0.25}}]
        self.write(MAIN_PATH, main)
        return main

    def test_selected_declaration_and_wrong_component_fields(self):
        write_project(self.root)
        good = self.add_halo()
        plan = self.plan()
        graph = plan["graph"]
        self.assertIn("Glow", plan["toolPlan"]["modules"])
        self.assertEqual(plan["descriptions"]["types"][HALO]["provider"], "Glow")
        self.assertEqual(graph["dependencies"][MAIN], [BLADE])
        self.assertEqual(len(graph["edges"]), 3)
        halo = next(e for e in graph["edges"] if e["typeGuid"] == HALO)
        self.assertEqual((halo["field"], halo["stableFieldId"], halo["target"], halo["localId"]),
                         (COMPONENT + ".fields.1", "1", BLADE, "7"))
        for slot, value, code in (
                ("2", 1.5, "field_out_of_range"), ("2", True, "invalid_field_value"),
                ("3", 0, "invalid_field"), ("1", None, "missing_field"),
                ("1", {"guid": PREVIEW}, "wrong_type"),
                ("1", {"guid": BLADE, "localId": "8"}, "missing_slice"),
                ("1", {"guid": BLADE, "localId": "18446744073709551616"}, "local_id_overflow")):
            with self.subTest(slot=slot, value=value):
                bad = deepcopy(good)
                fields = bad["nodes"][0]["components"][0]["fields"]
                if value is None:
                    del fields[slot]
                else:
                    fields[slot] = value
                self.write(MAIN_PATH, bad)
                problem = self.reject(self.plan, code, MAIN_PATH, COMPONENT + ".fields." + slot)
                self.assertEqual((problem["source"], problem["typeGuid"], problem["stableFieldId"]),
                                 (MAIN, HALO, slot))
                self.write(MAIN_PATH, good)
                self.assertEqual(self.plan()["graph"], graph)

    def test_field_order_and_retired_declaration_id(self):
        write_project(self.root)
        main = self.add_halo()
        original = self.plan()
        declaration = self.read("types/halo.json")
        halo = declaration["types"][0]
        halo["fields"].reverse()
        halo["methods"].reverse()
        self.write("types/halo.json", declaration)
        fields = main["nodes"][0]["components"][0]["fields"]
        main["nodes"][0]["components"][0]["fields"] = dict(reversed(fields.items()))
        self.write(MAIN_PATH, main)
        reordered = self.plan()
        for name in ("descriptions", "toolPlan", "graph", "compatibility"):
            self.assertEqual(reordered[name], original[name])
        opacity = next(f for f in halo["fields"] if f["name"] == "opacity")
        opacity["id"] = 4
        self.write("types/halo.json", declaration)
        problem = self.reject(self.plan, "metadata_error", PROJECT, "metadata")
        self.assertIn("reused retired field 4", problem["reason"])
        opacity["id"] = 2
        self.write("types/halo.json", declaration)
        self.assertEqual(self.plan()["graph"], original["graph"])

    def test_unresolved_component_and_provider(self):
        write_project(self.root)
        plain = self.plan()
        good = self.add_halo()
        selected = self.plan()
        # A stale description from a selected extension must not grant a missing provider.
        problem = self.reject(lambda: check_resources(selected["index"], plain["toolPlan"], selected["descriptions"]),
                              "missing_provider", MAIN_PATH, COMPONENT + ".typeGuid")
        self.assertEqual(problem["provider"], "Glow")
        self.assertEqual(len(check_resources(selected["index"], selected["toolPlan"],
                                             selected["descriptions"])), 3)
        bad = deepcopy(good)
        missing_type = "a001002003004006"
        bad["nodes"][0]["components"][0]["typeGuid"] = missing_type
        self.write(MAIN_PATH, bad)
        problem = self.reject(self.plan, "missing_type", MAIN_PATH, COMPONENT + ".typeGuid")
        self.assertEqual(problem["typeGuid"], missing_type)
        self.write(MAIN_PATH, good)
        project = self.read(PROJECT)
        project["modules"].remove("Glow")
        self.write(PROJECT, project)
        # A live component takes diagnostic precedence over independent SDK examples.
        problem = self.reject(self.plan, "missing_provider", MAIN_PATH, COMPONENT + ".typeGuid")
        self.assertEqual((problem["typeGuid"], problem["provider"]), (HALO, "Glow"))
        self.assertEqual([r["field"] for r in problem["chain"]], ["groups.startup[0]", COMPONENT + ".typeGuid"])
        plain_main = deepcopy(good)
        del plain_main["nodes"][0]["components"]
        self.write(MAIN_PATH, plain_main)
        problem = self.reject(self.plan, "metadata_error", PROJECT, "metadata")
        self.assertIn("missing provider", problem["reason"])
        self.assertIn("fx.json/nodes[0].component", problem["reason"])
        del project["metadata"]["references"]
        self.write(PROJECT, project)
        removed = self.plan()
        self.assertNotIn("Glow", removed["toolPlan"]["modules"])
        self.assertEqual(removed["graph"], plain["graph"])
        self.write(MAIN_PATH, good)
        problem = self.reject(self.plan, "missing_provider", MAIN_PATH, COMPONENT + ".typeGuid")
        self.assertEqual((problem["typeGuid"], problem["provider"]), (HALO, "Glow"))
        project["modules"].append("Glow")
        self.write(PROJECT, project)
        self.assertEqual(self.plan()["graph"], selected["graph"])

    def test_whole_texture_distinct_from_explicit_zero_and_uint64_max(self):
        write_project(self.root)
        main = self.add_halo()
        history = self.read(HISTORY)
        meta = self.read(SIDECAR)
        maximum = "18446744073709551615"
        for i, local in enumerate(("0", maximum), 1):
            history["events"].append({"addLocal": BLADE, "localId": local})
            meta["import"]["slices"].append({"localId": local, "name": f"slice{i}", "rect": [i % 2, i // 2, 1, 1]})
        self.write(HISTORY, history)
        self.write(SIDECAR, meta)
        ref = main["nodes"][0]["components"][0]["fields"]["1"]
        del ref["localId"]
        for local in (None, "0", maximum):
            with self.subTest(local=local):
                if local is not None:
                    ref["localId"] = local
                self.write(MAIN_PATH, main)
                edges = self.plan("web")["graph"]["edges"]
                self.assertEqual([e["localId"] for e in edges if e["typeGuid"] == HALO], [local])


if __name__ == "__main__":
    unittest.main()
