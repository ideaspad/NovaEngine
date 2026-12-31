"""Windows CoreCLR probe generator selection without a required local toolchain."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import run_probe


class WindowsProbeTests(unittest.TestCase):
    def test_registered_generator_remains_default(self):
        with patch.object(run_probe.shutil, "which") as which:
            self.assertEqual(run_probe.generator_args(False), ["-G", "Visual Studio 17 2022", "-A", "x64"])
            which.assert_not_called()

    def test_ninja_uses_configured_compiler_and_release_layout(self):
        with tempfile.TemporaryDirectory() as work:
            tools = Path(work).resolve() / "构建 工具"
            tools.mkdir()
            paths = {name: str(tools / name) for name in ("cl.exe", "ninja.exe")}
            for binary in paths.values():
                Path(binary).touch()
            with patch.object(run_probe.shutil, "which", side_effect=paths.get):
                args = run_probe.generator_args(True)
                self.assertEqual(args[:2], ["-G", "Ninja Multi-Config"])
                self.assertIn(f"-DCMAKE_CXX_COMPILER:FILEPATH={tools.as_posix()}/cl.exe", args)
                self.assertIn(f"-DCMAKE_MAKE_PROGRAM:FILEPATH={tools.as_posix()}/ninja.exe", args)
                self.assertNotIn("-A", args)
                for missing in paths:
                    with self.subTest(missing=missing), patch.dict(paths, {missing: None}):
                        with self.assertRaisesRegex(RuntimeError, missing):
                            run_probe.generator_args(True)


if __name__ == "__main__":
    unittest.main()
