"""Unit tests for CORE-19 public header isolation and negative STL leak checks."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import check_public_headers as cph  # noqa: E402


class CheckPublicHeadersTests(unittest.TestCase):
    def test_transitive_dep_detector_rejects_stl_and_vendor_headers(self):
        fake_deps = [
            r"D:\MSVC\include\vector",
            r"D:\MSVC\include\xstring",
            r"C:\deps\rmlui\Include\RmlUi\Core.h",
            r"C:\deps\dascript\include\daScript\daScript.h",
            r"C:\deps\spine-runtimes\spine-cpp\spine-cpp\include\spine\spine.h",
            r"C:\Windows Kits\10\Include\10.0.22621.0\um\windows.h",
            r"C:\VulkanSDK\Include\vulkan\vulkan.h",
            r"C:\deps\vma\vk_mem_alloc.h",
        ]
        leaks = cph.inspect_transitive_deps(fake_deps, REPO_ROOT)
        self.assertEqual(len(leaks), len(fake_deps), f"missed leaks: {leaks}")

    def test_transitive_dep_detector_accepts_permitted_primitives_and_own_headers(self):
        clean_deps = [
            r"D:\MSVC\include\cstdint",
            r"D:\MSVC\include\type_traits",
            r"D:\MSVC\include\utility",
            r"D:\MSVC\include\atomic",
            r"D:\MSVC\include\initializer_list",
            str(REPO_ROOT / "engine/foundation/foundation.hpp"),
            str(REPO_ROOT / "engine/rendering/rhi/backends/null/null_device.hpp"),
            str(REPO_ROOT / "engine/runtime_2d/presentation/spine/runtime_spine.hpp"),
            str(REPO_ROOT / "engine/extension/spine/spine_config.hpp"),
            str(REPO_ROOT / "engine/modules/dascript/dascript_language.hpp"),
        ]
        leaks = cph.inspect_transitive_deps(clean_deps, REPO_ROOT)
        self.assertEqual(leaks, [])

    def test_transitive_dep_detector_rejects_hardware_backends_and_private_trees(self):
        bad_own = [
            str(REPO_ROOT / "engine/rendering/rhi/backends/d3d12/d3d12_device.hpp"),
            str(REPO_ROOT / "engine/rendering/rhi/backends/vulkan/vulkan_device.hpp"),
            str(REPO_ROOT / "engine/extension/spine/private/spine_vendor_42_bridge.cpp"),
        ]
        leaks = cph.inspect_transitive_deps(bad_own, REPO_ROOT)
        self.assertEqual(len(leaks), 3)

    def test_negative_stl_source_checker_catches_synthetic_violations(self):
        check_docs = cph.load_module("nova_check_docs_ut", REPO_ROOT / "scripts/check_docs.py")
        v_hpp = list(check_docs.cpp_violations(
            "engine/synthetic/bad.hpp",
            "#pragma once\n#include <vector>\nstruct Bad { std::vector<int> a; };\n",
        ))
        self.assertTrue(any("#include <vector>" in v for v in v_hpp))
        v_cpp = list(check_docs.cpp_violations(
            "engine/synthetic/bad.cpp",
            "using S = std::string;\n",
        ))
        self.assertTrue(any("std::string" in v for v in v_cpp))
        v_ok = list(check_docs.cpp_violations(
            "engine/synthetic/ok.hpp",
            "#pragma once\n#include <atomic>\n#include <type_traits>\nstd::atomic<int> x{0};\n",
        ))
        self.assertEqual(v_ok, [])

    def test_bridge_and_provenance_audit_passes_on_repo(self):
        res = cph.run_pillar4_bridge_and_provenance_audit(REPO_ROOT)
        self.assertEqual(res["status"], "PASS", res)

    def test_output_inside_repo_is_rejected(self):
        with tempfile.TemporaryDirectory(dir=HERE) as bad_dir:
            with self.assertRaises(SystemExit) as ctx:
                cph.main(["--output", bad_dir, "--skip-build"])
            self.assertNotEqual(ctx.exception.code, 0)


if __name__ == "__main__":
    unittest.main()
