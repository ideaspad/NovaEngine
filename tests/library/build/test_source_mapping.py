"""TEST-010-09. Resolve source locations against the selected historical publication."""
from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(Path(__file__).resolve().parent), str(ROOT / "tools/asset_baker"),
                str(ROOT / "tools/project_builder")]
from nova_baker.library_catalog import read_catalog
from nova_baker.library_provenance import source_map
from nova_baker.registry import CookError
from nova_builder.library_project import build_project, inspect_project, plan_project
from project_fixture import BLADE, MAIN, PREVIEW, write_project


def read(path):
    return json.loads(path.read_bytes())


def save(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def snapshot(directory):
    return {p.relative_to(directory).as_posix(): p.read_bytes()
            for p in directory.rglob("*") if p.is_file()}


class SourceMapping(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="Nova 来源 ")
        self.addCleanup(folder.cleanup)
        scratch = Path(folder.name)
        self.root = write_project(scratch / "source project", variant="dynamic")
        self.out = scratch / "versions"
        self.pointer = self.out / "current.json"
        self.tools = scratch / "tools"
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        for name, source in (("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
                             ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py")):
            dest = self.tools / name
            dest.parent.mkdir(parents=True)
            shutil.copyfile(Path(prefix) / name if prefix else ROOT / source, dest)

    def build(self, profile="development", target="windows"):
        before = snapshot(self.root)
        receipt = build_project(self.root, self.out, target=target, tools=self.tools, profile=profile)
        self.assertEqual(snapshot(self.root), before)
        self.assertEqual(receipt, read(self.pointer))
        self.assertEqual(receipt["profile"], profile)
        return receipt

    def mapping(self, receipt):
        path = self.out / receipt["directory"] / "sources.json"
        self.assertEqual(receipt["sourceMap"], {"file": path.name, "sha256": digest(path)})
        self.assertEqual(read(path.with_name("delivery.json"))["sourceMap"], receipt["sourceMap"])
        mapping = read(path)
        for name in ("contentRevision", "buildId"):
            self.assertEqual(mapping[name], receipt[name])
        text = json.dumps(mapping, ensure_ascii=False).replace("\\\\", "/")
        for base in (self.root, self.out, self.tools):
            self.assertNotIn(base.as_posix(), text)
        return mapping

    def test_mapping_uses_only_frozen_inputs_and_matches_exact_edges(self):
        plan = plan_project(self.root, target="windows", tools=self.tools)
        receipt = build_project(self.root, self.out, target="windows", tools=self.tools)
        graph = plan["graph"]
        saved = deepcopy(graph)

        def project(edges):
            return source_map(plan["index"], edges, content_revision=receipt["contentRevision"],
                              build_id=receipt["buildId"])

        with patch.object(Path, "open", side_effect=AssertionError("reread mutable inputs")):
            original = project(graph)
            for key, value in (("localId", "8"), ("target", PREVIEW), ("nodeLocalId", "2")):
                changed = deepcopy(graph)
                changed["edges"][0][key] = value
                with self.subTest(key=key):
                    with self.assertRaises(CookError) as caught:
                        project(changed)
                    self.assertEqual(caught.exception.diagnostic["code"], "source_map_mismatch")
            self.assertEqual(project(graph), original)
        self.assertEqual(graph, saved)
        self.assertEqual(original["assets"][BLADE]["slices"],
                         [{"field": "import.slices[0]", "localId": "7", "rect": [0, 0, 1, 1]}])
        self.assertEqual(self.mapping(receipt), original)

    def test_redirect_cross_package_and_on_demand_origins(self):
        project = self.root / "nova.project.json"
        history = self.root / "assets.ids.json"
        shard = self.root / "a.renames.json"
        blade = self.root / "art/blade.png.meta"
        preview = self.root / "prefabs/preview.json"
        original = "game:gear/blade"
        current = "pack:gear/sword"
        save(blade, dict(read(blade), key=current))
        save(shard, {"events": [{"rename": BLADE, "old": original, "new": current, "redirect": True},
                                 {"rename": PREVIEW, "old": "game:unit/preview",
                                  "new": "pack:unit/show", "redirect": False}]})
        save(project, dict(read(project), identityFiles=[history.name, shard.name],
                           collections={"gear": ["pack:unit/show"]}))
        save(preview, dict(read(preview), key="pack:unit/show",
                           nodes=[{"localId": "1", "image": {"key": "gear/sword", "localId": "7"},
                                   "prefab": {"key": "game:unit/main"}}]))
        unused = "b000000000000003"
        save(self.root / "prefabs/unused.json", dict(read(preview), guid=unused, key="pack:unit/unused"))
        events = read(history)
        events["events"].append({"allocate": unused, "key": "pack:unit/unused", "locals": ["1"]})
        save(history, events)
        receipt = self.build(target="web")
        mapping = self.mapping(receipt)
        graph = inspect_project(self.out)["graph"]
        self.assertEqual(mapping["historyFiles"], [{"path": p.name, "sha256": digest(p)} for p in (history, shard)])
        self.assertEqual(mapping["keys"], {original: BLADE, current: BLADE, "game:unit/main": MAIN,
                                           "pack:unit/show": PREVIEW})
        self.assertEqual(mapping["groups"], graph["groups"])
        self.assertEqual(mapping["groups"]["onDemand"][0]["field"], "collections.gear[0]")
        self.assertEqual(graph["onDemand"], [PREVIEW])
        self.assertEqual(set(mapping["assets"]), {MAIN, PREVIEW, BLADE})
        self.assertNotIn("unused.json", json.dumps(mapping))
        for guid, path in ((BLADE, "art/blade.png"), (MAIN, "prefabs/main.json"), (PREVIEW, "prefabs/preview.json")):
            asset = mapping["assets"][guid]
            declaration = path + ".meta" if guid == BLADE else path
            self.assertEqual((asset["path"], asset["declaredAt"]), (path, declaration))
            self.assertEqual(asset["sha256"], digest(self.root / path))
            self.assertEqual(asset["declarationSha256"], digest(self.root / declaration))
            self.assertEqual(asset["localIds"], ["7" if guid == BLADE else "1"])
        self.assertEqual(mapping["assets"][BLADE]["key"], current)
        for guid, key in ((MAIN, "gear/blade"), (PREVIEW, "gear/sword")):
            edge = next(e for e in mapping["assets"][guid]["references"] if e["field"] == "nodes[0].image")
            self.assertEqual(edge["original"], {"key": key, "localId": "7"})
            self.assertEqual((edge["source"], edge["target"], edge["localId"]), (guid, BLADE, "7"))
        nested = next(e for e in mapping["assets"][PREVIEW]["references"] if e["field"] == "nodes[0].prefab")
        self.assertEqual((nested["target"], nested["original"]), (MAIN, {"key": "game:unit/main"}))

    def test_move_keeps_both_versions_and_rejects_stale_mapping(self):
        first = self.build()
        old = self.out / first["directory"]
        baseline = snapshot(old)
        image = self.root / "art/blade.png"
        moved = self.root / "art/武器/剑 2.png"
        moved.parent.mkdir()
        image.rename(moved)
        with self.assertRaises(CookError) as caught:
            self.build()
        self.assertEqual(caught.exception.diagnostic["code"], "unpaired_source")
        self.assertEqual(read(self.pointer), first)
        self.assertEqual(snapshot(old), baseline)
        Path(str(image) + ".meta").rename(str(moved) + ".meta")
        second = self.build()
        for key in ("buildId", "contentRevision", "compatibility"):
            self.assertEqual(second[key], first[key])
        self.assertNotEqual(second["sourceMap"], first["sourceMap"])
        self.assertTrue(second["changes"]["mappingChanged"])
        self.assertEqual(self.mapping(first)["assets"][BLADE]["path"], "art/blade.png")
        latest = self.mapping(second)["assets"][BLADE]
        self.assertEqual((latest["path"], latest["declaredAt"]), ("art/武器/剑 2.png", "art/武器/剑 2.png.meta"))
        self.assertEqual(snapshot(old), baseline)
        # The build and content identities are identical. Only the map digest
        # distinguishes the real source locations of the two versions.
        active = self.out / second["directory"] / "sources.json"
        restored = active.read_bytes()
        for bad in (baseline["sources.json"], restored[:-1], None):
            if bad is None:
                active.unlink()
            else:
                active.write_bytes(bad)
            for startup in (True, False):
                with self.subTest(missing=bad is None, startup=startup), self.assertRaises(CookError):
                    inspect_project(self.out, startup_only=startup)
            active.write_bytes(restored)
            self.assertEqual(inspect_project(self.out)["graph"]["startup"], [BLADE, MAIN])
        again = self.build()
        self.assertEqual(again["sourceMap"], second["sourceMap"])
        self.assertEqual(snapshot(old), baseline)
        self.assertEqual(active.read_bytes(), restored)

    def test_component_mapping_uses_node_and_field_identity_after_reorder(self):
        project = self.root / "nova.project.json"
        module = "a001002003004005"
        for name in ("halo.json", "history.json"):
            shutil.copyfile(ROOT / "tests/library/metadata" / name, self.root / name)
        config = read(project)
        config["modules"].append("Glow")
        config["metadata"] = {"project": "halo.json", "history": "history.json"}
        save(project, config)
        path = self.root / "prefabs/main.json"
        prefab = read(path)
        added = "9007199254740993"
        original = {"guid": BLADE, "localId": "7"}
        prefab["nodes"].append({"localId": added,
                                "components": [{"typeGuid": module, "fields": {"1": original, "2": 0.25}}]})
        history = self.root / "assets.ids.json"
        events = read(history)
        events["events"].append({"addLocal": MAIN, "localId": added})
        save(history, events)
        versions = []
        for pos in (1, 0):
            save(path, prefab)
            receipt = self.build()
            asset = self.mapping(receipt)["assets"][MAIN]
            refs = asset["references"]
            self.assertEqual(len(refs), 2)
            edge = next(e for e in refs if e["nodeLocalId"] == added)
            self.assertEqual(edge["field"], f"nodes[{pos}].components[0].fields.1")
            self.assertEqual((edge["typeGuid"], edge["stableFieldId"], edge["target"], edge["original"]),
                             (module, "1", BLADE, original))
            self.assertEqual(asset["nodes"][pos], {
                "localId": added, "field": f"nodes[{pos}]",
                "componentFields": [{"field": f"nodes[{pos}].components[0].fields.{fid}",
                                     "stableFieldId": fid, "typeGuid": module} for fid in ("1", "2")]})
            versions.append(receipt)
            prefab["nodes"].reverse()
        self.assertNotEqual(versions[0]["sourceMap"], versions[1]["sourceMap"])
        for receipt in versions:
            self.mapping(receipt)

    def test_code_only_and_shipping_do_not_rewrite_old_sources(self):
        initial = self.build()
        entry = self.root / "src/game.cpp"
        entry.write_bytes(entry.read_bytes() + b"\n// new input\n")
        updated = self.build()
        self.assertNotEqual(initial["buildId"], updated["buildId"])
        self.assertEqual(initial["contentRevision"], updated["contentRevision"])
        self.assertEqual(initial["compatibility"], updated["compatibility"])
        self.assertEqual(self.mapping(initial)["assets"], self.mapping(updated)["assets"])
        self.assertNotEqual(initial["sourceMap"], updated["sourceMap"])
        retained = snapshot(self.out / updated["directory"])
        shipping = self.build("shipping")
        self.assertNotIn("sourceMap", shipping)
        self.assertTrue(shipping["changes"]["mappingChanged"])
        directory = self.out / shipping["directory"]
        delivery = snapshot(directory)
        self.assertEqual(set(delivery), {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"})
        for payload in delivery.values():
            for marker in (b"sources.json", b"sourceMap", b"declaredAt", b"art/blade.png", b"prefabs/main.json",
                           b"prefabs/preview.json", b"assets.ids.json", self.root.as_posix().encode()):
                self.assertNotIn(marker, payload)
        # Read only the four files a consumer receives, without the project's
        # current pointer, cache, development directory, or a fixed install path.
        standalone = shutil.copytree(directory, self.out.parent / "独立 交付")
        self.assertEqual(shipping["delivery"], {"file": "delivery.json",
                                                "sha256": digest(standalone / "delivery.json")})
        manifest = read(standalone / "delivery.json")
        expected = {k: shipping[k] for k in ("target", "profile", "abi", "buildId", "contentRevision", "compatibility")}
        packs = {}
        for group in ("startup", "onDemand"):
            pack = standalone / (group + ".pack")
            packs[group] = {"file": pack.name, "sha256": digest(pack), "size": pack.stat().st_size}
        self.assertEqual(manifest, dict(expected, schema="nova.library.delivery.v1", linked=False, packs=packs,
                                        catalog={"file": "catalog.json", "sha256": digest(standalone / "catalog.json")}))
        catalog = read_catalog(standalone, target=manifest["target"], compatibility=manifest["compatibility"])
        self.assertEqual(catalog, inspect_project(self.out))
        self.assertEqual(catalog["graph"]["onDemand"], [PREVIEW])
        leaked = directory / "sources.json"
        leaked.write_bytes(retained["sources.json"])
        for startup in (False, True):
            with self.assertRaises(CookError) as caught:
                inspect_project(self.out, startup_only=startup)
            self.assertEqual(caught.exception.diagnostic["code"], "unexpected_source_map")
        leaked.unlink()
        self.assertEqual(inspect_project(self.out), catalog)
        recovered = self.build()
        self.assertEqual(recovered["sourceMap"], updated["sourceMap"])
        self.assertEqual(snapshot(self.out / updated["directory"]), retained)
        self.assertEqual(snapshot(self.out / shipping["directory"]), delivery)

    def test_damaged_candidate_never_becomes_current(self):
        previous = self.build()
        old = snapshot(self.out / previous["directory"])
        write = Path.write_bytes
        corrupted = []

        def truncate(path, data):
            result = write(path, data)
            if path.name == "pending.json":
                mapping = path.parent / "candidate" / "sources.json"
                corrupted.append(mapping)
                write(mapping, mapping.read_bytes()[:-1])
            return result

        with patch.object(Path, "write_bytes", truncate), self.assertRaises(CookError) as caught:
            self.build(target="web")
        self.assertEqual(len(corrupted), 1)
        self.assertEqual(caught.exception.diagnostic["code"], "source_map_mismatch")
        self.assertEqual(read(self.pointer), previous)
        self.assertEqual(snapshot(self.out / previous["directory"]), old)
        self.assertEqual(inspect_project(self.out)["target"], "windows")
        self.mapping(self.build(target="web"))
        self.assertEqual(inspect_project(self.out)["target"], "web")


if __name__ == "__main__":
    unittest.main()
