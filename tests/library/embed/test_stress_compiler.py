"""Exercise MSVC discovery for both standalone host stress runners."""
import importlib.util
import os
from pathlib import Path
import unittest
from unittest.mock import patch


def load_runner(path):
    full = Path(__file__).resolve().parents[1] / path
    spec = importlib.util.spec_from_file_location(full.stem, full)
    runner = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(runner)
    return runner


class StressCompilerTests(unittest.TestCase):
    runners = (load_runner("embed/run_runtime_stress_contracts.py"),
               load_runner("world/run_world_stress_contracts.py"))

    def test_configured_prompt_has_precedence_and_is_not_mutated(self):
        work = Path("临时 目录")
        for runner in self.runners:
            with self.subTest(runner=runner.__name__), patch.dict(os.environ, {
                "INCLUDE": "include", "LIB": "lib", "PATH": "工具", "VSLANG": "2052",
            }, clear=True), patch.object(os, "name", "nt"), patch.object(
                runner.shutil, "which", side_effect=lambda name: "工具/" + name
            ):
                kind, compiler, child = runner._discover_compiler(work)
                self.assertEqual((kind, compiler, child["VSLANG"]), ("msvc", "工具/cl.exe", "1033"))
                self.assertEqual(os.environ["VSLANG"], "2052")

    def test_partial_environment_does_not_claim_msvc(self):
        work = Path("work")
        for runner in self.runners:
            for missing in ("cl.exe", "link.exe", "LIB", "INCLUDE"):
                with self.subTest(runner=runner.__name__, missing=missing), patch.dict(os.environ, {
                    "PATH": "tools", "INCLUDE": "headers", "LIB": "libs",
                }, clear=True), patch.object(os, "name", "nt"), patch.object(
                    runner.shutil, "which", side_effect=lambda name: None if name == missing else name
                ):
                    os.environ.pop(missing, None)
                    self.assertIsNone(runner._discover_msvc_env(work))


if __name__ == "__main__":
    unittest.main()
