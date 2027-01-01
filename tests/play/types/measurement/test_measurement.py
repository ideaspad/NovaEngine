"""Fast guard tests. The paired DLL, ILLink and scene checks run in run.py."""
from pathlib import Path
from shutil import copyfile
import tempfile
import unittest

import adapter
import run


class MeasurementTests(unittest.TestCase):
    def test_output_excludes_inputs_and_existing_directories(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            inputs = base / "inputs"
            inputs.mkdir()
            for path in (inputs / "results", run.ROOT / "would-be-results"):
                with self.assertRaises(ValueError):
                    run.new_output(path, inputs)
                self.assertFalse(path.exists())
            fresh = run.new_output(base / "results", inputs)
            with self.assertRaises(FileExistsError):
                run.new_output(fresh, inputs)

    def test_registry_excludes_constants_and_project_entries(self):
        schema = "[global::System.Flags]\npublic enum Access { Read }\npublic readonly record struct Field();\n"
        one = schema + 'public static class Catalog { public const string Digest = "first"; }'
        two = schema + 'public static class Catalog { public const string Digest = "second"; }'
        self.assertEqual(adapter.registry_source(one), adapter.registry_source(two))
        self.assertNotIn("Catalog", adapter.registry_source(one))
        with self.assertRaises(ValueError):
            adapter.registry_source("namespace Nova.Declarations;")

    def test_drift_never_partially_edits_a_file(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "copy.cs"
            source.write_text("namespace X; X.Value; X.Other;", encoding="utf-8")
            original = source.read_bytes()
            with self.assertRaisesRegex(ValueError, "Reader source changed"):
                adapter.replace_exactly(source, [("namespace X;", "namespace Y;", 1), ("X.", "Y.", 1)])
            self.assertEqual(source.read_bytes(), original)

    def test_current_pack_api_injects_all_catalog_uses(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            for file in ("asset/preview/FieldCatalog.cs", "asset/preview/PackReader.cs",
                         "bridges/resources/PreviewLoader.cs"):
                copyfile(run.ROOT / "engine" / file, source / Path(file).name)
            adapter.inject(source, "[global::System.Flags]\npublic enum Access { Read }\npublic static class Catalog")
            loader = (source / "PreviewLoader.cs").read_text(encoding="utf-8")
            self.assertIn("new FieldCatalog(types, decl, registry)", loader)
            self.assertNotIn("Catalog(files, registry)", loader)
            self.assertIn("Nova.Measurement.Registry registry)", loader)
            for file in ("FieldCatalog.cs", "PackReader.cs"):
                text = (source / file).read_text(encoding="utf-8")
                self.assertNotIn("using Nova.Declarations;", text)
                self.assertIn("this.registry = registry;", text)

    def test_reader_metadata_rejects_a_hidden_helper_even_when_the_scene_runs(self):
        info = dict(loader=["Decode"], store=["Parse", "CheckName", "ValidRect", "ValidateImage"],
                    nested=[], references=["Game.Types"])
        run.check_reader(info, "specialized")
        run.check_reader(dict(info, references=[]), "generic")
        for bad in (dict(loader=["Decode", "Catalog"]), dict(store=["Read"]),
                    dict(nested=["Snapshot"]), dict(references=[])):
            with self.assertRaises(ValueError):
                run.check_reader(dict(info, **bad), "specialized")

    def test_paired_order_and_medians(self):
        first, second = list(run.order(0)), list(run.order(1))
        self.assertCountEqual(first, [(game, mode) for game in run.GAMES for mode in run.READERS])
        self.assertEqual(second, [first[1], first[0], first[3], first[2]])
        self.assertEqual(run.medians([{"ms": value} for value in (1, 51, 3)], ["ms"]), {"ms": 3})


if __name__ == "__main__":
    unittest.main()
