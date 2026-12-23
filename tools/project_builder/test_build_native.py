import json
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import build_native as native
from build_native import UNITS, digest, unique, verify_binary, verify_generated
from nova_builder import toolchain_lock as locks
import test_toolchain_lock as fixtures


class NativeLockTests(unittest.TestCase):
    """Use real lock generation and source measurements with miniature SDK trees."""

    def setUp(self):
        f = fixtures.ToolchainLockTests()
        self.addCleanup(f.doCleanups)
        f.setUp()
        self.f = f
        self.args = SimpleNamespace(toolchain_lock=f.path, toolchain_inventory=f.root / "install.json",
                                    dascript=f.root / "dascript", rmlui=f.root / "rmlui",
                                    ndk=f.root / "ndk", vma=f.root / "vma")
        for d in (self.args.dascript, self.args.rmlui):
            d.mkdir()
            (d / "CMakeLists.txt").write_bytes(b"dep")
        for p in (patch.object(native, "ROOT", f.source),
                  patch.dict(os.environ, {"PROCESSOR_ARCHITECTURE": "AMD64"}, clear=True)):
            p.start()
            self.addCleanup(p.stop)

    def configure(self, target="windows", backend="D3D12", *, spine=False):
        inv = self.f.inventory(target, backend)
        args = self.args

        def entry(path):
            if not path.exists():
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(path.name.encode())
            return dict(path=str(path), origin="fixture", version="1")

        inv["dependencies"].update(dascript=entry(args.dascript), rmlui=entry(args.rmlui))
        if spine:
            dep = entry(args.spine_vendor_dir / "spine-cpp/spine-cpp")
            inv["dependencies"]["spine-cpp"] = dict(dep, version=locks.SPINE_COMMIT)
        inv["tools"]["ninja"] = entry(self.f.root / "ninja")
        if target == "android":
            inv["sdk"]["components"]["ndk"] = entry(args.ndk / "source.properties")
            inv["sdk"]["components"]["android.toolchain.cmake"] = entry(args.ndk / "build/cmake/android.toolchain.cmake")
            for name in ("clang", "ld.lld"):
                inv["tools"][name]["path"] = entry(args.ndk / "bin" / name)["path"]
            inv["tools"]["clangxx"] = entry(args.ndk / "bin" / "clang++")
            inv["dependencies"]["vma"] = entry(args.vma / "vk_mem_alloc.h")
        else:
            sdk = self.f.root / "sdk"
            for name in inv["sdk"]["components"]:
                inv["sdk"]["components"][name] = entry(sdk / name)
            os.environ.update(INCLUDE=str(sdk), LIB=str(sdk), WindowsSDKVersion=inv["sdk"]["build"])
        args.toolchain_inventory.write_text(json.dumps(inv), encoding="utf-8")
        args.toolchain_sha256 = locks.write_toolchain_lock(self.f.path, inv)
        return dict(target=target, backend=backend,
                    **locks.verify_toolchain_lock(self.f.path, args.toolchain_sha256,
                                                  inv, **self.f.request(inv)))

    def test_locked_export_cannot_be_downgraded_or_relabelled(self):
        ident = self.configure()
        args = self.args
        with self.assertRaisesRegex(ValueError, "unlocked export"):
            native.native_lock(args, {})
        for name in ("toolchain_lock", "toolchain_inventory", "toolchain_sha256"):
            with patch.object(args, name, None), self.assertRaisesRegex(ValueError, "original toolchain"):
                native.native_lock(args, ident)
        with patch.object(args, "toolchain_sha256", "0" * 64), self.assertRaises(ValueError):
            native.native_lock(args, ident)
        self.assertEqual(native.native_lock(args, ident)["sourceSha256"], locks.source_tree_sha256(self.f.source))

    def test_official_spine_lock_must_cover_selected_vendor_on_both_platforms(self):
        args = self.args
        args.spine_vendor_dir = self.f.root / "vendor"
        cpp = args.spine_vendor_dir / "spine-cpp/spine-cpp"
        cpp.mkdir(parents=True)
        source = cpp / "vendor.cpp"
        source.write_bytes(b"fixture")
        license_file = args.spine_vendor_dir / "LICENSE"
        license_file.write_bytes(b"fixture license")
        with patch.object(locks, "SPINE_CPP_SHA256", locks.source_tree_sha256(cpp)), \
                patch.object(locks, "SPINE_LICENSE_SHA256", digest(license_file)):
            ident = dict(self.configure(), requireOfficialSpineVendor=True)
            with self.assertRaisesRegex(ValueError, "Missing spine-cpp"):
                native.native_lock(args, ident)
            for target, backend in (("windows", "D3D12"), ("android", "Vulkan"), ("android", "GLES3")):
                with self.subTest(target=target, backend=backend):
                    args.toolchain_lock = self.f.path = self.f.root / f"{backend}.json"
                    ident = dict(self.configure(target, backend, spine=True), requireOfficialSpineVendor=True)
                    self.assertEqual(native.verify_spine_vendor(args, ident), args.spine_vendor_dir)
                    native.native_lock(args, ident)
                    with patch.object(args, "spine_vendor_dir", self.f.root), self.assertRaisesRegex(
                            ValueError, "spine-cpp path"):
                        native.native_lock(args, ident)
                    source.write_bytes(b"changed")
                    with self.assertRaisesRegex(ValueError, "dependencies.spine-cpp.sha256"):
                        native.native_lock(args, ident)
                    source.write_bytes(b"fixture")
                    license_file.write_bytes(b"changed")
                    with self.assertRaisesRegex(ValueError, "LICENSE"):
                        native.verify_spine_vendor(args, ident)
                    license_file.write_bytes(b"fixture license")

    def test_source_tool_and_dependency_drift_then_retry(self):
        ident = self.configure()
        args = self.args
        baseline = native.native_lock(args, ident)
        for path in (self.f.source_file, self.f.probe, args.rmlui / "CMakeLists.txt",
                     args.dascript / "CMakeLists.txt", self.f.root / "ninja"):
            with self.subTest(path=path):
                before = path.read_bytes()
                path.write_bytes(b"drift")
                with self.assertRaises(ValueError):
                    native.native_lock(args, ident)
                path.write_bytes(before)
                self.assertEqual(native.native_lock(args, ident), baseline)
        with patch.object(args, "rmlui", args.dascript), self.assertRaisesRegex(ValueError, "rmlui"):
            native.native_lock(args, ident)
        with patch.dict(os.environ, {"CXXFLAGS": "-O0"}), self.assertRaisesRegex(ValueError, "CXXFLAGS"):
            native.native_lock(args, ident)
        other = self.f.root / "old-sdk"
        other.mkdir()
        (other / "dxgi.lib").write_bytes(b"alternate")
        with patch.dict(os.environ, {"LIB": str(other) + os.pathsep + os.environ["LIB"]}), \
                self.assertRaisesRegex(ValueError, "dxgi.lib"):
            native.native_lock(args, ident)

    def test_android_compiler_selection_vma_ndk_and_cache(self):
        ident = self.configure("android", "Vulkan")
        args = self.args
        lock = native.native_lock(args, ident)
        for name in ("vma", "ndk"):
            with patch.object(args, name, self.f.root), self.assertRaises(ValueError):
                native.native_lock(args, ident)
        cache = self.f.root / "CMakeCache.txt"
        entries = {**lock["paths"], **lock["flags"]}
        content = "".join(f"{k}:STRING={v}\n" for k, v in entries.items())
        cache.write_text(content, encoding="utf-8")
        native.verify_configured_tools(self.f.root, lock)
        cache.write_text(content.replace("clang++", "clang"), encoding="utf-8")
        with self.assertRaisesRegex(ValueError, "CMAKE_CXX_COMPILER"):
            native.verify_configured_tools(self.f.root, lock)
        cache.write_text(content, encoding="utf-8")
        native.verify_configured_tools(self.f.root, lock)

    def test_build_rechecks_after_configure_and_compile_before_receipt(self):
        ident = self.configure()
        args = self.args
        args.package, args.native_package_dir = self.f.root / "package", self.f.root / "gen"
        args.package.mkdir()
        args.native_package_dir.mkdir()
        args.jobs, args.check_only, args.trusted_public_key = 1, False, "fixture"
        lock = native.native_lock(args, ident)
        entries = {**lock["paths"], **lock["flags"]}
        cache = "".join(f"{k}:STRING={v}\n" for k, v in entries.items())

        def run(command, *, cwd, **_):
            self.assertEqual(command[0], str(lock["cmake"]))
            if "--build" in command:
                (cwd / "nova_windows_dx12.exe").write_bytes(b"fixture only")
                (cwd / "compile_commands.json").write_text("[]", encoding="utf-8")
                stage = "compile"
            else:
                self.assertIn("-DCMAKE_MAKE_PROGRAM:FILEPATH=" + lock["paths"]["CMAKE_MAKE_PROGRAM"].as_posix(),
                              command)
                (cwd / "CMakeCache.txt").write_text(cache, encoding="utf-8")
                stage = "configure"
            if stage == drift:
                self.f.source_file.write_bytes(b"changed")

        with patch.object(native, "verify_inputs", return_value=ident), patch.object(native, "verify_binary"), \
                patch.object(native.subprocess, "run", side_effect=run):
            for drift in ("configure", "compile", "none"):
                self.f.source_file.write_bytes(b"source")
                args.output = self.f.root / drift
                receipt = args.output / "native_build.json"
                if drift != "none":
                    with self.assertRaisesRegex(ValueError, "sourceSha256"):
                        native.build(args)
                    self.assertFalse(receipt.exists())
                    continue
                native.build(args)
                report = json.loads(receipt.read_bytes())
                self.assertTrue(report["nativeInputsVerified"])
                self.assertFalse(report["releaseApproved"])
                self.assertEqual(report["toolchainLockSha256"], ident["toolchainLockSha256"])
                self.assertEqual(report["sourceSha256"], lock["sourceSha256"])


class NativeBuildTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.gen = Path(work.name)
        self.index = self.gen / "native_package.json"
        self.meta = dict(target="windows", backend="D3D12", buildId="nova-test",
                         program="1" * 64, prewarm="2" * 64, nvsh="3" * 64, files={})
        for name in UNITS:
            unit = self.gen / name
            unit.write_text(name, "utf-8")
            self.meta["files"][name] = digest(unit)
        self.index.write_text(json.dumps(self.meta), "utf-8")
        self.outer = dict(target="windows", buildId="nova-test", capabilityTable={"gpuBackend": "D3D12"},
                          staticProgramManifest={"programHash": "1" * 64},
                          prewarmManifest=dict(sha256="2" * 64, totalVariants=4, programCount=2, pipelineCount=10),
                          artifacts=[{"path": "builtin.nvsh", "sha256": "3" * 64}],
                          nativePackageSha256=digest(self.index))

    def test_signed_spine_requirement_and_admission_must_agree(self):
        features = dict(officialSpineVendorAdmitted=True, spineEnabled=True, spineRuntimeMode="OfficialSpineCpp42")
        spine = dict(required=True, enabled=True, officialVendorAdmitted=True, runtimeVersion="4.2.43",
                     runtimeMode="OfficialSpineCpp42")
        manifest = dict(presentationFeatures=features, presentationProfile=dict(spine=spine),
                        thirdPartyLicenses=[dict(name="spine-cpp", license="fixture")])
        self.assertTrue(native.official_spine_required(manifest))
        spine["required"] = False
        self.assertTrue(native.official_spine_required(manifest))
        spine["required"] = True
        for row, field, bad in ((features, "officialSpineVendorAdmitted", False),
                                (spine, "enabled", False), (spine, "officialVendorAdmitted", False),
                                (spine, "runtimeVersion", "4.3.1"), (spine, "runtimeMode", "MockPrivateBridge"),
                                (manifest, "thirdPartyLicenses", [])):
            with self.subTest(field=field), patch.dict(row, {field: bad}), self.assertRaises(ValueError):
                native.official_spine_required(manifest)
        self.assertFalse(native.official_spine_required(self.outer))
        args = SimpleNamespace(spine_vendor_dir=None)
        self.assertIsNone(native.verify_spine_vendor(args, {}))
        with self.assertRaisesRegex(ValueError, "--spine-vendor-dir"):
            native.verify_spine_vendor(args, dict(requireOfficialSpineVendor=True))
        args.spine_vendor_dir = self.gen
        with self.assertRaisesRegex(ValueError, "signed official Spine admission"):
            native.verify_spine_vendor(args, {})

    def test_index_cannot_replace_outer_pin(self):
        self.assertEqual(verify_generated(self.gen, self.outer)["backend"], "D3D12")
        unit = self.gen / "native_package.cpp"
        unit.write_text("modified", "utf-8")
        with self.assertRaisesRegex(ValueError, "unit mismatch"):
            verify_generated(self.gen, self.outer)
        self.meta["files"][unit.name] = digest(unit)
        self.index.write_text(json.dumps(self.meta), "utf-8")
        with self.assertRaisesRegex(ValueError, "nativePackageSha256"):
            verify_generated(self.gen, self.outer)

    def test_cross_package_mismatch(self):
        for key in ("buildId", "program", "prewarm", "nvsh", "backend", "target"):
            self.index.write_text(json.dumps({**self.meta, key: "wrong"}), "utf-8")
            with self.assertRaisesRegex(ValueError, key):
                verify_generated(self.gen, dict(self.outer, nativePackageSha256=digest(self.index)))

    def test_incomplete_runtime2d_program_set(self):
        for field in ("totalVariants", "programCount", "pipelineCount"):
            with self.assertRaisesRegex(ValueError, "Runtime2D"):
                verify_generated(self.gen, dict(self.outer, prewarmManifest={
                    **self.outer["prewarmManifest"], field: 1}))

    def test_project_programs_must_extend_the_builtin_set(self):
        extended = dict(self.outer, projectShaderMaterials=[{"materialId": "custom"}])
        with self.assertRaisesRegex(ValueError, "builtin and project"):
            verify_generated(self.gen, extended)
        extra = dict(self.outer["prewarmManifest"], totalVariants=6, programCount=3, pipelineCount=11)
        result = verify_generated(self.gen, dict(extended, prewarmManifest=extra))
        self.assertEqual(result["backend"], "D3D12")
        with self.assertRaisesRegex(ValueError, "Runtime2D"):
            verify_generated(self.gen, dict(self.outer, prewarmManifest=extra))
        uses = [["builtin", row["materialId"], row["passId"], row["usage"][0][1],
                 row["usage"][0][0], row["slotCounts"][0], "example"] for row in native.read_builtin_passes()]
        native.verify_builtin_coverage(dict(uses=uses))
        with self.assertRaisesRegex(ValueError, "Missing Runtime2D"):
            native.verify_builtin_coverage(dict(uses=uses[:-1]))
        with self.assertRaisesRegex(ValueError, "Unexpected Runtime2D"):
            native.verify_builtin_coverage(dict(uses=uses + [uses[-1]]))

    def test_unknown_include_and_duplicate_key(self):
        (self.gen / "runtime_app.hpp").write_text("shadow", "utf-8")
        with self.assertRaisesRegex(ValueError, "Unexpected entry"):
            verify_generated(self.gen, self.outer)
        with self.assertRaisesRegex(ValueError, "Duplicate"):
            json.loads('{"a":1,"a":2}', object_pairs_hook=unique)

    def test_binary_machine_and_kind(self):
        path = self.gen / "image"
        elf = bytearray(64)
        elf[:6] = b"\x7fELF\x02\x01"
        elf[16:20] = b"\x03\0\xb7\0"
        path.write_bytes(elf)
        verify_binary(path, "android")
        with self.assertRaises(ValueError):
            verify_binary(path, "windows")
        pe = bytearray(90)
        pe[:2] = b"MZ"
        pe[60] = 64
        pe[64:70] = b"PE\0\0\x64\x86"
        pe[88:] = b"\x0b\x02"
        path.write_bytes(pe)
        verify_binary(path, "windows")
        pe[87] = 32
        path.write_bytes(pe)
        with self.assertRaises(ValueError):
            verify_binary(path, "windows")


if __name__ == "__main__":
    unittest.main()
