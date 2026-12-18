"""N00 contract fixtures. No SDK discovery or build tool execution."""
from __future__ import annotations

from copy import deepcopy
from hashlib import sha256
import json
import os
from pathlib import Path
import stat
import sys
import tempfile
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
                        targetTriple="arm64-apple-ios15.0", platform=dict(msl="2.4", xcodeBuild="15A"),
                        sdk=dict(name="iPhoneOS", build="15A", components=files("Metal.framework")))
            data["tools"].update(files("apple-clang", "ld", "xcodebuild", "metal", "metallib"))
        return data

    def request(self, item):
        return dict(target=item["target"], backend_type=item["backendType"], profile=item["profile"],
                    abi=item["abi"], configuration=item["configuration"], source_root=self.source)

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


if __name__ == "__main__":
    unittest.main()
