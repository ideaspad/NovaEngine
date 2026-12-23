"""BUD-02 hardware evidence matching, independent of browser execution."""

from pathlib import Path
import runpy
import unittest


VERIFY = runpy.run_path(str(Path(__file__).with_name("verify.py")))
HOST = VERIFY["attribution_host"]
MATCH = VERIFY["browser_matches_host"]
OLD = {"chrome": "158.0.8127.108", "gpu": "NVIDIA GeForce RTX 2070, 621.24"}
CURRENT = {"chrome": "159.0.8154.59", "gpu": "NVIDIA GeForce RTX 3060 Ti, 560.94"}


def browser(major, model, device):
    return {
        "agent": f"Mozilla/5.0 HeadlessChrome/{major}.0.0.0 Safari/537.36",
        "renderer": f"ANGLE (NVIDIA, NVIDIA GeForce RTX {model} ({device}) Direct3D11 vs_5_0 ps_5_0, D3D11)",
    }


class BrowserHostTests(unittest.TestCase):
    def test_two_distinct_series(self):
        self.assertTrue(MATCH(OLD, browser(158, "2070", "0x00001F02")))
        self.assertTrue(MATCH(CURRENT, browser(159, "3060 Ti", "0x000024C9")))
        self.assertNotEqual(HOST(**OLD), HOST(**CURRENT))

    def test_registered_chrome_159_patch_retains_exact_process_identity(self):
        new = CURRENT | {"chrome": "159.0.8154.110"}
        result = browser(159, "3060 Ti", "0x000024C9")
        self.assertEqual(HOST(**new), HOST(**CURRENT))
        self.assertTrue(MATCH(new, result))
        ua = result["agent"]
        old_full = result | {"agent": ua.replace("159.0.0.0", CURRENT["chrome"])}
        new_full = result | {"agent": ua.replace("159.0.0.0", new["chrome"])}
        self.assertTrue(MATCH(CURRENT, old_full))
        self.assertTrue(MATCH(new, new_full))
        self.assertFalse(MATCH(new, old_full))
        self.assertFalse(MATCH(CURRENT, new_full))
        for version in ("159.0.0.0", "159.0.8154.111", "159.0.8154.110a"):
            with self.subTest(chrome=version), self.assertRaises(RuntimeError):
                HOST(version, new["gpu"])
        with self.assertRaises(RuntimeError):
            HOST(new["chrome"], OLD["gpu"])

    def test_unregistered_binaries_and_swapped_devices(self):
        for version in ("", "158.", "157.0.0.0", "159.0.8154.58", "159.0.8154.59a", "160.0.0.0"):
            with self.subTest(chrome=version), self.assertRaises(RuntimeError):
                HOST(version, CURRENT["gpu"] if version != "158." else OLD["gpu"])
        for first, second in ((CURRENT, OLD), (OLD, CURRENT)):
            with self.assertRaises(RuntimeError):
                HOST(first["chrome"], second["gpu"])

    def test_mismatched_browser_process_or_renderer(self):
        result = browser(159, "3060 Ti", "0x000024C9")
        for agent in ("", None, "Chrome/158.0.0.0", "Chrome/159.0.8154.60", "FakeChrome/159.0.0.0"):
            self.assertFalse(MATCH(CURRENT, result | {"agent": agent}))
        for change in ("SwiftShader", "RTX 2070", "RTX 3060 Ti Laptop GPU", "WARP", ""):
            self.assertFalse(MATCH(CURRENT, result | {"renderer": result["renderer"].replace("RTX 3060 Ti", change)}))
        self.assertFalse(MATCH(CURRENT, result | {"renderer": result["renderer"].replace("Direct3D11", "Vulkan")}))

    def test_move_primitive_is_not_a_container(self):
        forbidden = VERIFY["FORBIDDEN_STL_SRC"]
        self.assertIsNone(forbidden.search("m_active = std::move(m_candidate);"))
        for token in ("std::move_iterator", "std::array", "std::vector", "#include <map>", "std::string"):
            self.assertIsNotNone(forbidden.search(token))


if __name__ == "__main__":
    unittest.main()
