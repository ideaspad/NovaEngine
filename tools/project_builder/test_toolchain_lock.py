"""N00 contract fixtures. No SDK discovery or build tool execution."""
from __future__ import annotations

from copy import deepcopy
from functools import partial
from hashlib import sha256
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

from nova_builder import toolchain_lock as locks
from nova_builder.manifest import canonical_json_bytes


class ToolchainLockTests(unittest.TestCase):
    def setUp(self):
        out = tempfile.TemporaryDirectory()
        self.addCleanup(out.cleanup)
        self.root = Path(out.name)
        self.source = self.root / "src"
        self.source.mkdir()
        self.source_file = self.source / "engine.cpp"
        self.source_file.write_bytes(b"source")
        self.path = self.root / "candidate.json"
        self.probe = self.root / "fixture.bin"
        self.probe.write_bytes(b"N00 fixture, never execute")
        self.host = patch.object(locks.platform, "system", return_value="Windows")
        self.host.start()
        self.addCleanup(self.host.stop)

    def inventory(self, target="web", backend="WebGL2"):
        def files(*names):
            return {k: dict(origin="test-fixture", version="1.2.3", path=str(self.probe))
                    for k in names}

        data = dict(schemaVersion=1, target=target, backendType=backend, profile="release-2d-web-static",
                    configuration="Release", abi="wasm32", targetTriple="wasm32-unknown-emscripten",
                    minimumOS="WebGL2", languageStandard="C++20", runtime="libc++",
                    options=dict(compile=["-Wall"], link=["-flto", "-Wl,--strip-all"],
                                 slang=["-O2"], optimization=["-O3"], debug=[]),
                    sourceSha256=locks.source_tree_sha256(self.source),
                    dependencies=files("thirdparty"), patches=files("fix"),
                    sdk=dict(name="Emscripten", build="3.1.41", components=files("sysroot")),
                    tools=files("cmake", "slangc"), platform={})
        if target != "windows":
            data["tools"].update(files("spirv-val", "spirv-cross"))
        if target == "web":
            data["tools"].update(files("emcc", "wasm-ld", "node"))
        elif target == "windows":
            data.update(abi="x64", profile="release-2d-windows-static", minimumOS="10.0",
                        targetTriple="x86_64-pc-windows-msvc", runtime="MSVC",
                        platform=dict(allocator="ID3D12Heap", agility=False, debugLayer=False),
                        sdk=dict(name="WindowsSDK", build="10.0.22621.0",
                                 components=files("d3d12.h", "dxgi1_6.h", "d3d12.lib", "dxgi.lib")))
            data["options"]["compile"] = ["/W4", "/std:c++20"]
            data["tools"].update(files("cl", "link", "dxc", "dxil.dll"))
            data["dependencies"].update(files("ID3D12Heap"))
        elif target == "android":
            data.update(abi="arm64-v8a", profile="release-2d-mobile", minimumOS="29",
                        targetTriple="aarch64-linux-android29", platform=dict(minApi=29, targetApi=34),
                        sdk=dict(name="AndroidSDK", build="34", components=files("ndk", "buildTools")))
            data["dependencies"].update(files("agp"))
            data["tools"].update(files("clang", "ld.lld", "javac", "gradle"))
            data["tools"]["clang"]["version"] = "clang 19.0.1 (https://android.googlesource.com/toolchain/llvm-project rev)"
            if backend == "Vulkan":
                data["sdk"]["components"].update(files("vulkanHeaders", "vulkanLoader", "validationLayers"))
                data["dependencies"].update(files("vma"))
        elif target == "ios":
            data.update(abi="arm64", profile="release-2d-mobile", minimumOS="15.0",
                        targetTriple="arm64-apple-ios15.0", platform=dict(msl="2.4", xcodeBuild="27A100"),
                        sdk=dict(name="iPhoneOS", build="24A100", components=files("Metal.framework")))
            data["tools"].update(files("apple-clang", "ld", "xcodebuild", "metal", "metallib"))
            data["tools"]["xcodebuild"]["version"] = "27.0"
        return data

    def request(self, item):
        return dict(target=item["target"], backend_type=item["backendType"], profile=item["profile"],
                    abi=item["abi"], configuration=item["configuration"], source_root=self.source)

    def _fixture_verifier(self):
        # Change the measured tree only. The scanner itself must always come from the engine.
        verify = partial(locks.verify_toolchain_lock, source_root=self.source)
        return patch.object(locks, "verify_toolchain_lock", verify)

    def test_official_spine_lock_needs_admitted_version_and_unmodified_source(self):
        from nova_builder.pipeline import PipelineError, resolve_release_lock
        item = self.inventory("windows", "D3D12")
        cpp = self.root / "spine-cpp/spine-cpp"
        cpp.mkdir(parents=True)
        source = cpp / "vendor.cpp"
        source.write_bytes(b"fixture")
        license_file = self.root / "LICENSE"
        license_file.write_bytes(b"license")
        entry = dict(path=str(cpp), version=locks.SPINE_COMMIT, origin="fixture")
        item["dependencies"]["spine-cpp"] = entry
        with patch.object(locks, "SPINE_CPP_SHA256", locks.source_tree_sha256(cpp)), \
                patch.object(locks, "SPINE_LICENSE_SHA256", sha256(b"license").hexdigest()):
            self.assertEqual(locks.locked_spine_checkout(item), self.root)
            with patch.dict(entry, version="4.2"), self.assertRaisesRegex(ValueError, "admitted commit"):
                locks.locked_spine_checkout(item)
            source.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "Official Spine source"):
                locks.locked_spine_checkout(item)
            # Even a freshly regenerated inventory cannot supersede P03 admission.
            pin = locks.write_toolchain_lock(self.path, item)
            inventory = self.root / "installed.json"
            inventory.write_text(json.dumps(item), encoding="utf-8")
            with self._fixture_verifier(), self.assertRaisesRegex(PipelineError, "Official Spine"):
                resolve_release_lock(self.path, pin, inventory, target="windows", backend="D3D12",
                                     profile=item["profile"], abi="x64", official_spine=True)

    def test_native_spine_vendor_lock_includes_ios_and_excludes_templates(self):
        from nova_builder.pipeline import _native_spine_lock_required, PipelineError, resolve_release_lock
        official = dict(spine=dict(officialVendorAdmitted=True))
        plain = dict(spine=dict(officialVendorAdmitted=False))
        for target in ("android", "windows", "ios"):
            with self.subTest(target=target):
                self.assertTrue(_native_spine_lock_required(target, self.root, official))
                self.assertFalse(_native_spine_lock_required(target, self.root, plain))
                self.assertFalse(_native_spine_lock_required(target, self.root, None))
                self.assertFalse(_native_spine_lock_required(target, None, official))
        self.assertFalse(_native_spine_lock_required("web", self.root, official))

        with patch.object(locks.platform, "system", return_value="Darwin"), self._fixture_verifier():
            item = self.inventory("ios", "Metal")
            pin = locks.write_toolchain_lock(self.path, item)
            inventory = self.root / "installed.json"
            inventory.write_text(json.dumps(item), encoding="utf-8")

            def resolve(profile):
                return resolve_release_lock(
                    self.path, pin, inventory, target="ios", backend="Metal", profile=item["profile"], abi="arm64",
                    official_spine=_native_spine_lock_required("ios", self.root, profile),
                )

            resolve(plain)
            with self.assertRaisesRegex(PipelineError, "Missing spine-cpp"):
                resolve(official)

    def test_unchanged_inventory_cannot_hide_source_or_dependency_drift(self):
        item = self.inventory()
        dep = self.root / "vendor"
        dep.mkdir()
        src = dep / "CMakeLists.txt"
        src.write_bytes(b"vendor")
        item["dependencies"]["dascript"] = dict(path=str(dep), origin="fixture", version="1")
        pin = locks.write_toolchain_lock(self.path, item)
        (self.source / "ignored.log").write_bytes(b"build")
        locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))
        self.source_file.write_bytes(b"changed")
        with self.assertRaisesRegex(locks.ToolchainLockError, "sourceSha256"):
            locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))
        self.source_file.write_bytes(b"source")
        cache = dep / ".cache/daslang/module_cache"
        cache.mkdir(parents=True)
        (cache / "main-00000000.dascache").write_bytes(b"generated")
        locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))
        src.write_bytes(b"changed")
        with self.assertRaisesRegex(locks.ToolchainLockError, "dependencies.dascript.sha256"):
            locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))

    def execution_fixture(self, target="android", backend="GLES3"):
        item = self.inventory(target, backend)
        tools = item["tools"]
        tools["python"] = dict(origin="test", version=sys.version.split()[0], path=sys.executable)
        bin_dir = self.root / "tools"
        bin_dir.mkdir()
        suffix = ".exe" if sys.platform == "win32" else ""
        files = {name: name + suffix for name in ("slangc", "spirv-val", "spirv-cross", "glslangValidator")}
        if sys.platform == "win32":
            for name in ("slang-compiler.dll", "spirv-cross-c-shared.dll", "SPIRV-Tools-shared.dll"):
                files[name] = name
        else:
            name = "libspirv-cross-c-shared." + ("dylib" if sys.platform == "darwin" else "so")
            files[name] = name
        for name, filename in files.items():
            path = bin_dir / filename
            path.write_bytes(b"not executable")
            tools[name] = dict(origin="test", version="1", path=str(path))
        return item

    def test_execution_environment_pins_g06_and_rejects_drift_before_staging(self):
        from nova_builder import pipeline
        item = self.execution_fixture()
        base = {"PATH": "", "VULKAN_SDK": str(self.root / "tools")}
        kwargs = dict(runtime=False, web_script_profile="interpreter")
        env = locks.verified_build_environment(item, base, **kwargs)
        self.assertNotIn("NOVA_SLANGC", base)
        self.assertEqual(env["NOVA_SLANGC"], item["tools"]["slangc"]["path"])
        self.assertEqual(env["NOVA_SHADER_SDK"], base["VULKAN_SDK"])
        for key in ("VULKAN_SDK", "NOVA_SLANGC", "NOVA_SHADER_SDK", "ANDROID_HOME", "JAVA_HOME"):
            with self.subTest(key=key), self.assertRaisesRegex(locks.ToolchainLockError, key):
                locks.verified_build_environment(item, {**base, key: str(self.probe)}, **kwargs)
        inv = self.root / "inventory.json"
        inv.write_bytes(canonical_json_bytes(item))
        pin = locks.write_toolchain_lock(self.path, item)
        with (patch.object(locks, "source_tree_sha256", return_value=item["sourceSha256"]),
              patch.dict(os.environ, {"NOVA_SLANGC": str(self.probe)}, clear=True),
              patch.object(pipeline, "_run_tool_argv") as run,
              self.assertRaisesRegex(pipeline.PipelineError, "NOVA_SLANGC")):
            pipeline.run_export_pipeline(
                project_dir=self.source, out_dir=self.root / "out", templates_root=self.root,
                target="android", backend="GLES3", profile=item["profile"], toolchain_lock=self.path,
                toolchain_inventory=inv, toolchain_sha256=pin,
            )
        run.assert_not_called()
        self.assertFalse((self.root / ".nova_staging_out").exists())
        item["tools"]["spirv-val"]["path"] = str(self.probe)
        with self.assertRaisesRegex(locks.ToolchainLockError, "spirv-val"):
            locks.verified_build_environment(item, base, **kwargs)

    def test_web_probe_path_shadowing_rejected(self):
        item = self.execution_fixture("web", "WebGL2")
        tools = item["tools"]
        paths = {}
        for name in ("emcc", "emxx", "wasm-ld", "node", "cmake", "ninja"):
            paths["em++" if name == "emxx" else name] = str(self.root / name)
            tools[name] = dict(origin="test", version="1", path=str(self.root / name))
        with patch.object(locks.shutil, "which", side_effect=lambda command, path: paths[command]):
            kwargs = dict(runtime=False, web_script_profile="interpreter")
            locks.verified_build_environment(item, {"PATH": "test"}, **kwargs)
            paths["em++"] = str(self.probe)
            with self.assertRaisesRegex(locks.ToolchainLockError, "PATH em"):
                locks.verified_build_environment(item, {"PATH": "shadow"}, **kwargs)

    def test_roundtrip_all_graphics_keys_and_both_web_profiles(self):
        for target, backend in (("web", "WebGL2"), ("windows", "D3D12"), ("android", "GLES3"),
                                ("android", "Vulkan"), ("ios", "Metal")):
            with self.subTest(target=target, backend=backend):
                item = self.inventory(target, backend)
                with patch.object(locks.platform, "system", return_value="Darwin" if target == "ios" else "Windows"):
                    path = self.root / (backend + ".json")
                    pin = locks.write_toolchain_lock(path, item)
                    fields = locks.verify_toolchain_lock(path, pin, item, **self.request(item))
                    self.assertEqual(fields["toolchainLockSha256"], pin)
                    self.assertEqual(fields["toolchainTarget"]["backendType"], backend)
        item = self.inventory()
        item["profile"] = "release-2d-web-source"
        locks.write_toolchain_lock(self.path, item)

    def test_canonical_immutable_and_no_machine_paths(self):
        item = self.inventory()
        pin = locks.write_toolchain_lock(self.path, item)
        raw = self.path.read_bytes()
        self.assertEqual(pin, sha256(raw).hexdigest())
        self.assertEqual(raw, canonical_json_bytes(json.loads(raw)))
        self.assertFalse(self.path.stat().st_mode & stat.S_IWUSR)
        self.assertNotIn(b"fixture.bin", raw)
        self.assertIn(sha256(self.probe.read_bytes()).hexdigest().encode(), raw)
        with self.assertRaisesRegex(locks.ToolchainLockError, "new lock"):
            locks.write_toolchain_lock(self.path, item)
        copy = self.root / "other.bin"
        copy.write_bytes(self.probe.read_bytes())
        item["tools"]["slangc"]["path"] = str(copy)
        self.assertEqual(pin, locks.write_toolchain_lock(self.root / "other.json", item))
        copy.write_bytes(b"different")
        with self.assertRaisesRegex(locks.ToolchainLockError, r"tools.slangc.sha256: expected .*got"):
            locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))

    def test_raw_pin_precedes_parse_and_duplicate_or_noncanonical_bytes_fail(self):
        self.path.write_bytes(b"not json")
        with self.assertRaisesRegex(locks.ToolchainLockError, "approved_sha256"):
            locks.read_toolchain_lock(self.path, "0" * 64)
        canonical = self.root / "original.json"
        locks.write_toolchain_lock(canonical, self.inventory())
        raw = canonical.read_bytes()
        duplicate = b'{"tools":{"cl":1,"cl":2}}'
        for candidate in (duplicate, raw + b"\n", b"\xef\xbb\xbf" + raw, raw.replace(b":", b": ", 1)):
            self.path.write_bytes(candidate)
            with self.assertRaises(locks.ToolchainLockError):
                locks.read_toolchain_lock(self.path, sha256(candidate).hexdigest())
        self.path.write_bytes(duplicate)
        with self.assertRaisesRegex(locks.ToolchainLockError, "duplicate key"):
            locks.load_inventory(self.path)

    def test_component_manifest_recomputed_even_with_approved_file_digest(self):
        item = self.inventory()
        pin = locks.write_toolchain_lock(self.path, item)
        locked = locks.read_toolchain_lock(self.path, pin)
        locked["sdk"]["components"]["sysroot"]["version"] = "2.0"
        other = self.root / "changed.json"
        raw = canonical_json_bytes(locked)
        other.write_bytes(raw)
        with self.assertRaisesRegex(locks.ToolchainLockError, "componentsSha256"):
            locks.read_toolchain_lock(other, sha256(raw).hexdigest())

    def test_index_zero_duplicate_and_wrong_request_rejected(self):
        item = self.inventory()
        entry = self.path, locks.write_toolchain_lock(self.path, item)
        request = self.request(item)
        for choices in ([], [entry, entry]):
            with self.assertRaisesRegex(locks.ToolchainLockError, "expected one"):
                locks.resolve_toolchain_lock(choices, item, **request)
        for key, mismatch in (("target", "android"), ("backend_type", "GLES3"),
                              ("profile", "release-2d-web-source"), ("abi", "arm64"),
                              ("configuration", "Debug")):
            with self.assertRaisesRegex(locks.ToolchainLockError, "expected one"):
                locks.verify_toolchain_lock(*entry, item, **{**request, key: mismatch})
        other = self.root / "android.json"
        android = locks.write_toolchain_lock(other, self.inventory("android", "Vulkan"))
        fields = locks.resolve_toolchain_lock([(other, android), entry], item, **request)
        self.assertEqual(fields["toolchainLockSha256"], entry[1])

    def test_changes_to_inputs_or_host_are_not_equivalent(self):
        item = self.inventory()
        pin = locks.write_toolchain_lock(self.path, item)
        for field, value in (("sourceSha256", "2"*64), ("runtime", "other"),
                             ("patches", {}), ("minimumOS", "other"),
                             ("options", {**item["options"], "link": list(reversed(item["options"]["link"]))})):
            with self.subTest(field=field), self.assertRaisesRegex(locks.ToolchainLockError, field):
                locks.verify_toolchain_lock(self.path, pin, {**item, field: value}, **self.request(item))
        with patch.object(locks.platform, "machine", return_value="other-arch"):
            with self.assertRaisesRegex(locks.ToolchainLockError, "architecture"):
                locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))
        self.probe.unlink()
        with self.assertRaisesRegex(locks.ToolchainLockError, "missing"):
            locks.verify_toolchain_lock(self.path, pin, item, **self.request(item))

    def test_unrelated_targets_do_not_require_foreign_sdks(self):
        cases = [(self.inventory("android", "Vulkan"), "dependencies", "vma"),
                 (self.inventory("windows", "D3D12"), "tools", "dxil.dll"),
                 (self.inventory("android", "GLES3"), "tools", "spirv-val"),
                 (self.inventory(), "tools", "node")]
        for item, group, removed in cases:
            del item[group][removed]
            with self.assertRaisesRegex(locks.ToolchainLockError, removed):
                locks.write_toolchain_lock(self.path, item)
        win = self.inventory("windows", "D3D12")
        win["platform"]["debugLayer"] = True
        win["sdk"]["components"]["d3d12sdklayers.dll"] = win["tools"]["link"]
        with self.assertRaisesRegex(locks.ToolchainLockError, "debugLayer"):
            locks.write_toolchain_lock(self.path, win)
        win["configuration"] = "Debug"
        locks.write_toolchain_lock(self.path, win)

    def test_sdk_and_android_api_policy_checked_before_writing(self):
        for key, value in (("minApi", 28), ("targetApi", 35)):
            item = self.inventory("android", "GLES3")
            item["platform"][key] = value
            with self.assertRaisesRegex(locks.ToolchainLockError, key):
                locks.write_toolchain_lock(self.path, item)
        for version in ("10.0", "10.0.19041.0", "10.0.22621-preview"):
            item = self.inventory("windows", "D3D12")
            item["sdk"]["build"] = version
            with self.assertRaisesRegex(locks.ToolchainLockError, "sdk.build"):
                locks.write_toolchain_lock(self.path, item)

    def test_bad_inputs_rejected_before_lock_creation(self):
        for field, value in [
            ("schemaVersion", True), ("target", "WEB"), ("backendType", "GLES3"),
            ("abi", "x64"), ("targetTriple", "aarch64-linux-android29"),
            ("profile", "release-2d-mobile"), ("languageStandard", "C++17"),
            ("privateKey", "not-allowed"), ("timestamp", "irrelevant"),
            ("compiler", "latest"), ("runtime", "default"), ("sdk.name", "AndroidSDK"),
            ("tools.emcc.version", "latest"), ("tools.node.path", "relative.exe"),
            ("options.link", "-L"), ("options.link", ["-L/home/build"]),
            ("options.compile", ["-IC:/toolchain"]), ("options.debug", ["--password=xxx"]),
            ("dependencies.thirdparty.origin", "https://user:password@example.org"),
        ]:
            with self.subTest(field=field, value=value):
                item = deepcopy(self.inventory())
                path = field.split(".")
                group = item
                for key in path[:-1]:
                    group = group[key]
                group[path[-1]] = value
                with self.assertRaises(locks.ToolchainLockError):
                    locks.write_toolchain_lock(self.path, item)
                self.assertFalse(self.path.exists())

    def test_host_only_ios_adr0031_normal_boundary_failure_recovery_and_perf(self):
        """HOST-ONLY (Windows): N03-M01 / ADR-0031 iOS/iPadOS 15.0 + Xcode 27 baseline checks.

        Real Xcode 27 compilation, codesign, and physical iPhone/iPad execution are MAC-HANDOFF-REQUIRED.
        """
        with patch.object(locks.platform, "system", return_value="Darwin"):
            # 1. Normal & Boundary: exact 15.0 + Xcode 27.0, 15.0.1, 16.4, Xcode 27.1 prefix normalization.
            for idx, (min_os, xcode_ver) in enumerate((
                ("15.0", "27.0"),
                ("15.0", "Xcode 27.0"),
                ("15.0.1", "27.0.1"),
                ("16.4", "27.1"),
            )):
                with self.subTest(case="normal_boundary", min_os=min_os, xcode_ver=xcode_ver):
                    item = self.inventory("ios", "Metal")
                    item["minimumOS"] = min_os
                    item["targetTriple"] = f"arm64-apple-ios{min_os}"
                    item["tools"]["xcodebuild"]["version"] = xcode_ver
                    item["options"]["compile"] = [f"-mios-version-min={min_os}", f"--target=arm64-apple-ios{min_os}"]
                    lock_path = self.root / f"ios-ok-{idx}.json"
                    pin = locks.write_toolchain_lock(lock_path, item)
                    res = locks.verify_toolchain_lock(lock_path, pin, item, **self.request(item))
                    self.assertEqual(res["toolchainLockSha256"], pin)

            # 2. Failure: iOS 13/14, Xcode 26, empty triple, simulator triple, mismatched triple/options/SDK/MSL.
            failures = [
                ("ios_13_rejected", lambda d: d.update(minimumOS="13.0", targetTriple="arm64-apple-ios13.0"), "15.0"),
                ("ios_14_rejected", lambda d: d.update(minimumOS="14.0", targetTriple="arm64-apple-ios14.0"), "15.0"),
                ("ios_14_9_9_boundary_rejected", lambda d: d.update(minimumOS="14.9.9", targetTriple="arm64-apple-ios14.9.9"), "15.0"),
                ("xcode_26_rejected", lambda d: d["tools"]["xcodebuild"].update(version="26.0"), "27.0"),
                ("xcode_26_9_9_rejected", lambda d: d["tools"]["xcodebuild"].update(version="Xcode 26.9.9"), "27.0"),
                ("xcode_16_rejected", lambda d: d["tools"]["xcodebuild"].update(version="16.4"), "27.0"),
                ("empty_version_triple_rejected", lambda d: d.update(targetTriple="arm64-apple-ios"), "empty version triple"),
                ("arm64_simulator_triple_rejected", lambda d: d.update(targetTriple="arm64-apple-ios15.0-simulator"), "simulator"),
                ("x86_64_simulator_triple_rejected", lambda d: d.update(targetTriple="x86_64-apple-ios15.0-simulator"), "simulator"),
                ("triple_deployment_mismatch_rejected", lambda d: d.update(minimumOS="15.0", targetTriple="arm64-apple-ios16.0"), "deployment target"),
                ("simulator_sdk_name_rejected", lambda d: d["sdk"].update(name="iPhoneSimulator"), "sdk.name"),
                ("msl_2_3_rejected", lambda d: d["platform"].update(msl="2.3"), "2.4"),
                ("msl_patch_rejected", lambda d: d["platform"].update(msl="2.4.1"), "platform.msl"),
                ("option_ios_14_mismatch", lambda d: d["options"]["compile"].append("-mios-version-min=14.0"), "deployment target"),
                ("option_simulator_flag", lambda d: d["options"]["link"].append("-mios-simulator-version-min=15.0"), "simulator"),
                ("option_target_mismatch", lambda d: d["options"]["compile"].append("--target=arm64-apple-ios16.0"), "target triple"),
                ("xcode_build_whitespace", lambda d: d["platform"].update(xcodeBuild="27A 100"), "xcodeBuild"),
                ("sdk_build_whitespace", lambda d: d["sdk"].update(build="24A 100"), "sdk.build"),
            ]
            for label, mutate, pattern in failures:
                with self.subTest(failure=label):
                    bad = self.inventory("ios", "Metal")
                    mutate(bad)
                    bad_lock = self.root / f"bad-{label}.json"
                    with self.assertRaisesRegex(locks.ToolchainLockError, pattern):
                        locks.write_toolchain_lock(bad_lock, bad)
                    self.assertFalse(bad_lock.exists(), f"stale lock created for {label}")

            # 3. Recovery: fix rejected iOS 14 + Xcode 26 config -> re-validates cleanly with zero stale artifacts.
            rec_lock = self.root / "ios-recovery.json"
            rec_item = self.inventory("ios", "Metal")
            rec_item["minimumOS"] = "14.5"
            rec_item["targetTriple"] = "arm64-apple-ios14.5"
            rec_item["tools"]["xcodebuild"]["version"] = "26.4"
            with self.assertRaises(locks.ToolchainLockError):
                locks.write_toolchain_lock(rec_lock, rec_item)
            self.assertFalse(rec_lock.exists())
            rec_item["minimumOS"] = "15.0"
            rec_item["targetTriple"] = "arm64-apple-ios15.0"
            rec_item["tools"]["xcodebuild"]["version"] = "27.0"
            rec_pin = locks.write_toolchain_lock(rec_lock, rec_item)
            self.assertTrue(rec_lock.is_file())
            verified = locks.verify_toolchain_lock(rec_lock, rec_pin, rec_item, **self.request(rec_item))
            self.assertEqual(verified["toolchainLockSha256"], rec_pin)

            # 4. Real perf (HOST-ONLY): verify lock verification latency stays fast.
            start = time.perf_counter()
            for _ in range(25):
                locks.verify_toolchain_lock(rec_lock, rec_pin, rec_item, **self.request(rec_item))
            elapsed_ms = (time.perf_counter() - start) * 1000.0
            self.assertLess(elapsed_ms, 5000.0, f"HOST-ONLY lock verification unexpectedly slow: {elapsed_ms:.2f}ms")

    def test_host_only_check_xcode_independently_verifies_version_build_sdk_and_tools(self):
        """HOST-ONLY: Exercise _check_xcode against simulated xcrun responses (MAC-HANDOFF-REQUIRED for live Xcode)."""
        item = self.inventory("ios", "Metal")
        tool_dir = self.root / "xcode27"
        tool_dir.mkdir()
        for name in ("apple-clang", "ld", "metal", "metallib", "xcodebuild", "xcrun"):
            p = tool_dir / name
            p.write_bytes(b"host-only stub")
            item["tools"][name] = dict(origin="xcode27", version="27.0" if name == "xcodebuild" else "1.0", path=str(p))

        env = {"NOVA_XCRUN": str(tool_dir / "xcrun")}

        def make_responder(*, xcode_ver="Xcode 27.0", xcode_build="Build version 27A100",
                           sdk_ver="27.0", sdk_build="24A100",
                           sdk_path="/Applications/Xcode.app/Contents/Developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS27.0.sdk",
                           find_override=None):
            mapping = {
                "clang": str(tool_dir / "apple-clang"),
                "ld": str(tool_dir / "ld"),
                "metal": str(tool_dir / "metal"),
                "metallib": str(tool_dir / "metallib"),
                "xcodebuild": str(tool_dir / "xcodebuild"),
            }
            if find_override:
                mapping.update(find_override)

            def fake_check_output(cmd, **_kwargs):
                args = cmd[3:]  # skip [xcrun, --sdk, iphoneos]
                if args[0] == "--find":
                    return mapping[args[1]] + "\n"
                if args == ["--show-sdk-path"]:
                    return sdk_path + "\n"
                if args == ["--show-sdk-version"]:
                    return sdk_ver + "\n"
                if args == ["--show-sdk-build-version"]:
                    return sdk_build + "\n"
                if args == ["xcodebuild", "-version"]:
                    return f"{xcode_ver}\n{xcode_build}\n"
                raise AssertionError(f"unexpected xcrun args: {args}")

            return fake_check_output

        with patch.object(locks.subprocess, "check_output", side_effect=make_responder()):
            locks._check_xcode(item, env)

        # Reject Xcode 26, wrong product version, wrong build, wrong SDK build, low SDK version, simulator path, wrong tool path.
        bad_cases = [
            ("live_xcode_26", dict(xcode_ver="Xcode 26.4"), "27.0"),
            ("live_xcode_ver_mismatch", dict(xcode_ver="Xcode 27.1"), "tools.xcodebuild.version"),
            ("live_xcode_build_mismatch", dict(xcode_build="Build version 27A999"), "platform.xcodeBuild"),
            ("live_sdk_build_mismatch", dict(sdk_build="24A999"), "sdk.build"),
            ("live_sdk_ver_too_low", dict(sdk_ver="14.5"), "sdk.version"),
            ("live_simulator_sdk_path", dict(sdk_path="/Developer/Platforms/iPhoneSimulator.platform/SDKs/iPhoneSimulator27.0.sdk"), "sdk.path"),
            ("live_wrong_clang_path", dict(find_override={"clang": str(self.probe)}), "apple-clang"),
            ("live_wrong_ld_path", dict(find_override={"ld": str(self.probe)}), "ld"),
        ]
        for label, kwargs, pattern in bad_cases:
            with self.subTest(case=label):
                with patch.object(locks.subprocess, "check_output", side_effect=make_responder(**kwargs)):
                    with self.assertRaisesRegex(locks.ToolchainLockError, pattern):
                        locks._check_xcode(item, env)

        # Recovery: restoring valid Xcode 27 response passes cleanly.
        with patch.object(locks.subprocess, "check_output", side_effect=make_responder()):
            locks._check_xcode(item, env)


if __name__ == "__main__":
    unittest.main()
