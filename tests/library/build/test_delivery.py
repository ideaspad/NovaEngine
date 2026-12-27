"""Read a detached installation without the build directory, project, tool SDK or cache."""
from copy import deepcopy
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
from nova_baker.library_cache import ImportCache
from nova_baker.registry import CookError, canonical, digest
from nova_builder import library_project as builder
from project_fixture import write_project


class Delivery(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="Nova 脱离工程 ")
        self.addCleanup(temp.cleanup)
        self.base = Path(temp.name)
        self.root = write_project(self.base / "source")
        self.out = self.base / "output"
        self.tools = self.base / "SDK"
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        for rel, source in (("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
                            ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py")):
            path = self.tools / rel
            path.parent.mkdir(parents=True)
            shutil.copyfile(Path(prefix) / rel if prefix else ROOT / source, path)

    def build(self, **kwargs):
        return builder.build_project(self.root, self.out, tools=self.tools, **{"target": "windows", **kwargs})

    def rejects(self, code, fn, *args, **kwargs):
        with self.assertRaises(CookError) as failure:
            fn(*args, **kwargs)
        self.assertEqual(failure.exception.diagnostic["code"], code)

    def test_relocate_without_project_or_cache(self):
        cases = []
        for target in ("windows", "web"):
            for profile in ("development", "shipping"):
                receipt = self.build(target=target, profile=profile)
                path = self.base / (target + "-" + profile)
                shutil.copytree(self.out / receipt["directory"], path)
                cases.append((path, receipt))
        for directory in (self.tools, self.out, self.root):
            directory.rename(self.base / ("unavailable-" + directory.name))
        for path, receipt in cases:
            expected = dict(target=receipt["target"], compatibility=receipt["compatibility"],
                            delivery_sha256=receipt["delivery"]["sha256"])
            checked = builder.inspect_delivery(path, **expected)
            self.assertEqual(checked, json.loads((path / "delivery.json").read_bytes()))
            self.assertNotIn("imports", checked)
            self.assertFalse(checked["linked"])
            self.assertEqual(checked["profile"], receipt["profile"])
            for key, value in (("target", "web" if expected["target"] == "windows" else "windows"),
                               ("compatibility", "0" * 64), ("delivery_sha256", "0" * 64)):
                self.rejects("delivery_mismatch", builder.inspect_delivery, path, **{**expected, key: value})
            delayed = path / "onDemand.pack"
            delayed.rename(path / "offline")
            self.assertEqual(checked, builder.inspect_delivery(path, startup_only=True, **expected))
            self.rejects("pack_missing", builder.inspect_delivery, path, **expected)
            (path / "offline").rename(delayed)
            self.assertEqual(checked, builder.inspect_delivery(path, **expected))

    def test_delivery_fields_cannot_redirect_the_reader(self):
        receipt = self.build()
        directory = self.out / receipt["directory"]
        path = directory / "delivery.json"
        saved = path.read_bytes()
        value = json.loads(saved)
        for key, invalid in (("catalog", {"file": "../catalog.json", "sha256": receipt["contentRevision"]}),
                             ("abi", True), ("linked", 0), ("profile", []), ("buildId", 1),
                             ("schema", "other"), ("imports", {}), ("packs", {}),
                             ("sourceMap", {"file": "../../game.cpp", "sha256": "5" * 64})):
            with self.subTest(key=key):
                path.write_bytes(canonical({**value, key: invalid}))
                with self.assertRaises(CookError):
                    builder.inspect_delivery(directory)
                self.rejects("delivery_mismatch", builder.inspect_project, self.out)
        path.write_bytes(saved)
        self.assertEqual(builder.inspect_delivery(directory), value)

    def test_bad_import_report_cannot_supply_a_baseline(self):
        original = self.build()
        path = self.out / "current.json"
        order = original["imports"]["misses"]
        self.assertEqual(len(order), 3)
        for delta in ({"misses": []}, {"misses": order[::-1]}, {"hits": [order[0]]},
                      {"keys": {}}, {"repaired": order * 2}, {"hits": [{}]}, {"extra": 1}):
            altered = deepcopy(original)
            altered["imports"].update(delta)
            altered["importDigest"] = digest(canonical(altered["imports"]))
            path.write_bytes(canonical(altered))
            self.rejects("invalid_receipt", builder.inspect_project, self.out)
            new = self.build()
            self.assertEqual(new["changes"]["added"], sorted(order))
            self.assertEqual(new["imports"]["hits"], order)
            builder.inspect_project(self.out)

    def test_cache_never_writes_publication_files_or_another_delivery(self):
        receipt = self.build()
        selected = self.out / receipt["directory"]
        detached = self.base / "relocated"
        shutil.copytree(selected, detached)
        old = (self.out / "current.json").read_bytes()
        for cache in (self.root / "cache", self.tools, self.out, self.base, selected,
                      self.out / "current.json" / "cache", self.out / ".publish.lock",
                      detached / "new", self.out / ".nova-partial" / "cache"):
            with self.subTest(cache=cache):
                self.rejects("cache_overlap", self.build, cache=cache)
                self.assertEqual((self.out / "current.json").read_bytes(), old)
        self.assertFalse((detached / "new").exists())
        self.assertEqual(builder.inspect_project(self.out)["target"], "windows")
        for file in ("delivery.json", "catalog.json", "startup.pack", "sources.json"):
            (detached / file).rename(self.base / ("parked-only-" + file))
        self.rejects("cache_overlap", self.build, cache=detached / "cache")
        self.assertEqual(list(detached.iterdir()), [detached / "onDemand.pack"])
        self.rejects("output_overlap", builder.build_project, self.root, detached / "generated",
                     target="windows", tools=self.tools)
        self.assertFalse((detached / "generated").exists())
        for file in ("delivery.json", "catalog.json"):
            (selected / file).rename(self.base / ("parked-" + file))
            self.rejects("cache_overlap", builder.build_project, self.root, self.base / "other",
                         target="windows", tools=self.tools, cache=selected / "cache")
            self.rejects("output_overlap", builder.build_project, self.root, selected,
                         target="windows", tools=self.tools)
        for file in ("delivery.json", "catalog.json"):
            (self.base / ("parked-" + file)).rename(selected / file)
        self.assertEqual(builder.inspect_project(self.out)["target"], "windows")

    def test_new_publication_cannot_adopt_a_foreign_file(self):
        self.out.mkdir()
        path = self.out / "current.json"
        path.write_bytes(b'{"user":1}')
        self.rejects("output_occupied", self.build)
        self.assertEqual(path.read_bytes(), b'{"user":1}')
        self.assertEqual(list(self.out.iterdir()), [path])
        # A lock left behind by a failed first build conveys no ownership.
        for value in (b"", b"from another process"):
            (self.out / ".publish.lock").write_bytes(value)
            self.rejects("output_occupied", self.build)
            self.assertEqual(path.read_bytes(), b'{"user":1}')
            self.assertEqual((self.out / ".publish.lock").read_bytes(), value)
        path.rename(self.out / "notes.json")
        self.assertTrue(self.build()["directory"])

    def test_parent_directory_alias_does_not_redirect_a_publication(self):
        held = self.base / "held"
        held.mkdir()
        alias = self.base / "alias"
        if os.name == "nt":
            # Directory junctions do not require symlink creation privileges.
            import _winapi
            _winapi.CreateJunction(str(held), str(alias))
        else:
            alias.symlink_to(held, target_is_directory=True)
        self.rejects("output_overlap", builder.build_project, self.root, alias / "new",
                     target="windows", tools=self.tools)
        self.rejects("cache_overlap", self.build, cache=alias / "cache")
        self.assertEqual(list(held.iterdir()), [])
        self.assertTrue(builder.build_project(self.root, held / "new", target="windows", tools=self.tools))

    def test_uncacheable_commit_still_publishes_once(self):
        with patch.object(ImportCache, "commit", side_effect=OSError("unavailable volume")):
            first = self.build()
        self.assertIn("unavailable volume", first["cacheWarning"])
        self.assertEqual(len(list(self.out.glob("content-*"))), 1)
        self.assertFalse((self.out / ".imports").exists())
        self.assertEqual(builder.inspect_project(self.out)["target"], "windows")
        second = self.build()
        third = self.build()
        self.assertEqual(first["delivery"], second["delivery"])
        self.assertEqual(second["imports"]["misses"], third["imports"]["hits"])
        self.assertEqual(first["imports"]["misses"], second["imports"]["misses"])
        self.assertEqual(first["delivery"], third["delivery"])

    def test_final_scan_cannot_hide_damage_to_the_new_directory(self):
        self.build()
        old_selection = (self.out / "current.json").read_bytes()
        old_dirs = set(self.out.glob("content-*"))
        cache = self.out / ".imports"
        before = {p: p.read_bytes() for p in cache.rglob("*.cache")}
        scan = builder.scan_project
        for name in ("delivery.json", "startup.pack", "catalog.json", "sources.json",
                     "onDemand.pack", "extra.txt"):
            def damage(root):
                index = scan(root)
                for directory in set(self.out.glob("content-*")) - old_dirs:
                    (directory / name).write_bytes(b"bad")
                return index

            with self.subTest(name=name), patch.object(builder, "scan_project", damage):
                self.rejects("candidate_changed", self.build, target="web")
                self.assertEqual(old_dirs, set(self.out.glob("content-*")))
                self.assertEqual(old_selection, (self.out / "current.json").read_bytes())
                self.assertEqual(before, {p: p.read_bytes() for p in cache.rglob("*.cache")})
                self.assertEqual(builder.inspect_project(self.out)["target"], "windows")
        self.build(target="web")
        self.assertEqual(builder.inspect_project(self.out)["target"], "web")

    def test_module_code_is_not_an_untracked_build_input(self):
        config = self.root / "nova.project.json"
        project = json.loads(config.read_bytes())
        project["metadata"] = {"project": "types.json", "history": "history.json"}
        project["modules"].append("Glow")
        config.write_bytes(canonical(project))
        schema = json.loads((ROOT / "tests/library/metadata/halo.json").read_bytes())
        glow = next(item for item in schema["definitions"] if item["name"] == "Glow")
        glow["sources"] = {"game": ["src/glow.cpp"], "tool": ["src/import.cpp"]}
        schema["definitions"].append({"name": "Off", "sources": {"game": ["src/absent.cpp"]}})
        (self.root / "types.json").write_bytes(canonical(schema))
        shutil.copyfile(ROOT / "tests/library/metadata/history.json", self.root / "history.json")
        game, tool = self.root / "src/glow.cpp", self.root / "src/import.cpp"
        game.write_bytes(b"int GlowVersion() { return 1; }")
        tool.write_bytes(b"int ImportVersion() { return 1; }")
        initial = self.build()
        game.write_bytes(b"int GlowVersion() { return 2; }")
        changed = self.build()
        self.assertNotEqual(changed["buildId"], initial["buildId"])
        self.assertEqual(changed["imports"]["hits"], initial["imports"]["misses"])
        self.assertEqual(changed["contentRevision"], initial["contentRevision"])
        tool.write_bytes(b"int ImportVersion() { return 2; }")
        updated = self.build()
        self.assertEqual(updated["buildId"], changed["buildId"])
        self.assertEqual(updated["changes"]["invalidated"], sorted(changed["imports"]["keys"]))
        self.assertFalse(updated["imports"]["hits"])
        for path in (game, tool):
            hidden = path.rename(path.with_suffix(".parked"))
            self.rejects("missing_input", self.build)
            self.assertEqual((self.out / "current.json").read_bytes(), canonical(updated))
            hidden.rename(path)
        self.assertEqual(self.build()["delivery"], updated["delivery"])
        history_path = self.root / "history.json"
        history = json.loads(history_path.read_bytes())
        history["types"][0]["fields"][1]["default"] = 0.75
        history_path.write_bytes(canonical(history))
        report_only = self.build()
        self.assertEqual(updated["delivery"], report_only["delivery"])
        self.assertEqual(updated["imports"]["keys"], report_only["imports"]["keys"])
        (self.root / "src/import.cpp").rename(self.root / "src/alternate.cpp")
        glow["sources"]["tool"] = ["src/alternate.cpp"]
        (self.root / "types.json").write_bytes(canonical(schema))
        renamed = self.build()
        self.assertEqual(report_only["buildId"], renamed["buildId"])
        self.assertNotEqual(report_only["imports"]["keys"], renamed["imports"]["keys"])

    def test_unselected_provider_is_not_a_missing_dependency(self):
        config = self.root / "nova.project.json"
        project = json.loads(config.read_bytes())
        project["metadata"] = {"project": "types.json", "history": "history.json"}
        project["modules"].append("Glow")
        config.write_bytes(canonical(project))
        schema = json.loads((ROOT / "tests/library/metadata/halo.json").read_bytes())
        schema["definitions"].append({"name": "Other"})
        schema["types"].append({**schema["types"][0], "provider": "Other"})
        (self.root / "types.json").write_bytes(canonical(schema))
        shutil.copyfile(ROOT / "tests/library/metadata/history.json", self.root / "history.json")
        asset = self.root / "prefabs/main.json"
        prefab = json.loads(asset.read_bytes())
        node = prefab["nodes"][0]
        node["components"] = [{"typeGuid": schema["types"][0]["guid"], "fields": {"1": node["image"]}}]
        asset.write_bytes(canonical(prefab))
        initial = self.build()
        schema["types"].reverse()
        (self.root / "types.json").write_bytes(canonical(schema))
        self.assertEqual(initial["delivery"], self.build()["delivery"])
        project["modules"].append("Other")
        config.write_bytes(canonical(project))
        self.rejects("metadata_error", self.build)
        project["modules"].remove("Glow")
        config.write_bytes(canonical(project))
        self.assertNotEqual(initial["compatibility"], self.build()["compatibility"])


if __name__ == "__main__":
    unittest.main()
