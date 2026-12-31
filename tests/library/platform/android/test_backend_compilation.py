"""Compile the actual Android graphics adapters on a host during regular discovery."""
import unittest

import run_backend_contracts as backend


class AndroidBackendCompilationTests(unittest.TestCase):
    def test_backend_contracts_with_real_sources(self):
        try:
            report = backend.run_all_backend_contracts()
        except RuntimeError as exc:
            if str(exc).startswith("No supported C++20 host compiler found"):
                self.skipTest(str(exc))
            raise
        self.assertEqual(report["status"], "PASSED")
        for target, required in (("standalone", "pure"), ("vulkan_requirements", "vulkan_requirements"),
                                 ("gles3_live", "gles3_backend"), ("vulkan_live", "vulkan_backend"),
                                 ("vulkan_validation", "vulkan_validation")):
            with self.subTest(target=target):
                cases = report["targets"][target]
                self.assertIn(required, {item["suite"] for item in cases})
                for item in cases:
                    self.assertGreater(item["assertions"], 0)
                    self.assertEqual(item["failures"], 0)


if __name__ == "__main__":
    unittest.main()
