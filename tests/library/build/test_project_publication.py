"""Exercise the public content builder with real temporary V05 projects and installed tools."""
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
from nova_baker.registry import CookError, canonical
from nova_builder import library_project as builder
from project_fixture import write_project


class Publication(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="Nova 交付 ")
        self.addCleanup(folder.cleanup)
        scratch = Path(folder.name)
        self.root = write_project(scratch / "源 工程")
        self.out = scratch / "独立 输出"
        self.pointer = self.out / "current.json"
        self.tools = scratch / "SDK tools"
        prefix = os.environ.get("NOVA_LIBRARY_TOOLS")
        for rel, source in (("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
                            ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py")):
            target = self.tools / rel
            target.parent.mkdir(parents=True)
            shutil.copyfile(Path(prefix) / rel if prefix else ROOT / source, target)

    def build(self, target="windows"):
        return builder.build_project(self.root, self.out, target=target, tools=self.tools)

    def failure(self, expected, operation):
        with self.assertRaises(CookError) as caught:
            operation()
        self.assertEqual(caught.exception.diagnostic["code"], expected)
        return caught.exception.diagnostic

    def test_changes_during_build_do_not_publish(self):
        original = self.build()
        before = self.pointer.read_bytes()
        directory = self.out / original["directory"]
        published = {f.name: f.read_bytes() for f in directory.iterdir()}
        write = builder.write_catalog
        for file in (self.root / "src/game.cpp", self.root / "prefabs/main.json",
                     self.tools / "share/NovaMetadata/library_metadata.py"):
            with self.subTest(file=file):
                data = file.read_bytes()

                def change(*args, **kwargs):
                    result = write(*args, **kwargs)
                    file.write_bytes(data + b"\n")
                    return result

                with patch.object(builder, "write_catalog", change):
                    self.failure("source_changed", self.build)
                self.assertEqual(self.pointer.read_bytes(), before)
                self.assertEqual({f.name: f.read_bytes() for f in directory.iterdir()}, published)
                file.write_bytes(data)
                self.assertEqual(self.build()["contentRevision"], original["contentRevision"])
                before = self.pointer.read_bytes()

    def test_generator_update_at_import_is_rejected(self):
        baseline = self.build()
        before = self.pointer.read_bytes()
        original_load = builder._load_tools
        tool = self.tools / "share/NovaMetadata/library_metadata.py"
        source = tool.read_bytes()

        def change_installed_tool(snapshot):
            loaded = original_load(snapshot)
            changed = source.replace(b"GENERATOR_VERSION = 1", b"GENERATOR_VERSION = 3")
            self.assertNotEqual(source, changed)
            tool.write_bytes(changed)
            return loaded

        with patch.object(builder, "_load_tools", change_installed_tool):
            self.failure("source_changed", self.build)
        self.assertEqual(before, self.pointer.read_bytes())
        self.assertNotEqual(self.build()["buildId"], baseline["buildId"])
        tool.write_bytes(source)
        self.assertEqual(self.build()["buildId"], baseline["buildId"])

    def test_write_at_end_of_final_scan_preserves_old_publication(self):
        self.build()
        before = self.pointer.read_bytes()
        scan = builder.scan_project
        source = self.root / "art/blade.png.meta"
        data = source.read_bytes()
        scans = []

        def late_edit(root):
            result = scan(root)
            scans.append(result)
            if len(scans) == 2:
                source.write_bytes(data + b"\n")
            return result

        with patch.object(builder, "scan_project", late_edit):
            self.failure("source_changed", lambda: self.build("web"))
        self.assertEqual(self.pointer.read_bytes(), before)
        self.assertEqual(self.build("web")["target"], "web")

    def test_cleanup_after_atomic_switch_reports_published_result(self):
        release = tempfile.TemporaryDirectory.cleanup

        def damaged_cleanup(folder):
            release(folder)
            if Path(folder.name).parent == self.out:
                raise OSError(5, "cleanup failed")

        with patch.object(tempfile.TemporaryDirectory, "cleanup", damaged_cleanup):
            receipt = self.build()
        self.assertEqual(receipt.pop("cleanupWarning")["errno"], 5)
        self.assertEqual(self.pointer.read_bytes(), canonical(receipt))
        self.assertEqual(builder.inspect_project(self.out)["target"], "windows")

    def test_competing_publication_keeps_newer_selection(self):
        first = self.build()
        previous = builder.inspect_project(self.out)
        write = builder.write_catalog
        selected = []

        def interleave(*args, **kwargs):
            result = write(*args, **kwargs)
            with patch.object(builder, "write_catalog", write):
                selected.append(self.build("web"))
            return result

        with patch.object(builder, "write_catalog", interleave):
            self.failure("superseded", self.build)
        self.assertEqual(self.pointer.read_bytes(), canonical(selected[0]))
        self.assertEqual(builder.inspect_project(self.out)["target"], "web")
        self.assertEqual(builder.read_catalog(self.out / first["directory"]), previous)
        self.assertEqual(self.build()["contentRevision"], first["contentRevision"])

    def test_damage_after_staging_is_detected_at_the_publication_path(self):
        self.build()
        before = self.pointer.read_bytes()
        current = set(self.out.iterdir())
        write = Path.write_bytes
        for part in ("pending.json", "startup.pack"):
            with self.subTest(part=part):
                def damage(path, data):
                    result = write(path, data)
                    if path.name == "pending.json":
                        affected = path if part == path.name else path.parent / "candidate" / part
                        write(affected, affected.read_bytes()[:-1])
                    return result

                with patch.object(Path, "write_bytes", damage):
                    with self.assertRaises(CookError) as error:
                        self.build("web")
                self.assertIn(error.exception.diagnostic["code"],
                              {"pack_invalid", "pack_mismatch", "invalid_receipt"})
                self.assertEqual(self.pointer.read_bytes(), before)
                self.assertEqual(set(self.out.iterdir()), current)
                self.assertEqual(builder.inspect_project(self.out)["target"], "windows")
        self.assertEqual(self.build("web")["target"], "web")

    def test_failed_pointer_switch_removes_only_the_private_candidate(self):
        self.build()
        before = {p.relative_to(self.out): p.read_bytes() for p in self.out.rglob("*") if p.is_file()}
        replace = Path.replace

        def fail_pending(path, target):
            if target == self.pointer:
                raise PermissionError("pointer held open by another reader")
            return replace(path, target)

        with patch.object(Path, "replace", fail_pending):
            self.failure("build_io", lambda: self.build("web"))
        self.assertEqual(before, {p.relative_to(self.out): p.read_bytes()
                                  for p in self.out.rglob("*") if p.is_file()})
        self.assertEqual(builder.inspect_project(self.out)["target"], "windows")
        self.assertEqual(self.build("web")["target"], "web")

    def test_receipt_pins_revision_target_and_directory(self):
        original = self.build()
        for key, value, code in (("directory", "../other", "invalid_receipt"),
                                 ("contentRevision", "0" * 64, "revision_mismatch"),
                                 ("compatibility", "0" * 64, "catalog_mismatch"),
                                 ("target", "web", "catalog_mismatch"),
                                 ("linked", True, "invalid_receipt")):
            with self.subTest(key=key):
                self.pointer.write_bytes(canonical({**original, key: value}))
                self.failure(code, lambda: builder.inspect_project(self.out))
                self.pointer.write_bytes(canonical(original))
                self.assertEqual(builder.inspect_project(self.out)["target"], "windows")

    def test_explicit_project_and_tool_boundaries(self):
        entry = self.root / "nova.project.json"
        valid = json.loads(entry.read_bytes())
        for update, code in (({"modules": []}, "missing_module"),
                             ({"modules": ["RuntimeCore", "RuntimeCore"]}, "duplicate_module"),
                             ({"host": "guess"}, "invalid_project"),
                             ({"application": {"language": "C++", "entry": "../absent.cpp"}}, "invalid_path"),
                             ({"application": {"language": "C#", "entry": "game.csproj"}}, "unsupported_language"),
                             ({"metadata": None}, "invalid_project")):
            with self.subTest(update=update):
                entry.write_bytes(canonical({**valid, **update}))
                self.failure(code, self.build)
                self.assertFalse(self.pointer.exists())
        entry.write_bytes(canonical(valid))
        self.failure("unsupported_target", lambda: self.build("unspecified"))
        self.failure("output_overlap", lambda: builder.build_project(
            self.root, self.root / "build", target="web", tools=self.tools))
        self.assertFalse((self.root / "build").exists())
        self.assertFalse(self.out.exists())
        for name in ("share/NovaModules/generate.py", "share/NovaMetadata/library_metadata.py"):
            tool = self.tools / name
            parked = tool.rename(tool.with_suffix(".missing"))
            self.assertEqual(self.failure("missing_tool", self.build)["path"], name)
            parked.rename(tool)
            self.assertFalse(self.pointer.exists())
        self.assertFalse(self.build()["linked"])
        self.assertEqual(builder.inspect_project(self.out)["target"], "windows")


if __name__ == "__main__":
    unittest.main()
