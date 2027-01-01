"""Windows backend checks that need neither a compiler nor a graphics device."""
from __future__ import annotations

from hashlib import sha256
import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from nova_builder import platform_windows as win


class WindowsBuildTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory(prefix="Nova Windows test ")
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.sdk = self.root / "sdk"
        self.src = self.root / "source"
        self.work = self.root / "work"
        self.out = self.root / "app"
        for folder in (self.sdk, self.src, self.work, self.out):
            folder.mkdir()
        self.args = dict(source=self.src, sdk=self.sdk, work=self.work, output=self.out, managed=False,
                         development=False, build_id="a" * 64, options={})

    def install(self, *names):
        for name in names:
            folder = {"Graphics": "graphics/ship", "Halo": "ship"}.get(name, name.lower())
            cfg = self.sdk / folder / "lib/cmake" / ("Nova" + name)
            cfg.mkdir(parents=True, exist_ok=True)
            (cfg / f"Nova{name}Config.cmake").touch()
            if name == "Resources":
                (self.sdk / "resources/lib/nova_resources.lib").write_bytes(b"dev-resources")
                ship_cfg = self.sdk / "resources/ship/lib/cmake/NovaResources"
                ship_cfg.mkdir(parents=True, exist_ok=True)
                (ship_cfg / "NovaResourcesConfig.cmake").touch()
                (self.sdk / "resources/ship/lib/nova_resources.lib").write_bytes(b"ship-resources")
                (self.sdk / "resources/ship/lib/nova_world_resources.lib").write_bytes(b"ship-bridge")

    def install_native(self, *, halo=True):
        self.install("Runtime", "World", "Resources", "Graphics", "Language")
        api = {"postCompletion": ["u32", "const Request*", "u64"]}
        manifest = dict(buildId=self.args["build_id"], platform="windows", callConvention="cdecl",
                        functions={"Api": api})
        if halo:
            self.install("Halo")
            manifest["haloVersion"] = 1
            api["haloCreate"] = ["u32", "const Scope*", "const HaloDefinition*", "HaloToken*", "HaloResult*"]
        self.manifest = self.sdk / "language/share/NovaLanguage/manifest.json"
        self.manifest.parent.mkdir(parents=True)
        self.manifest.write_text(json.dumps(manifest), "utf-8")

    def test_generic_native_does_not_require_the_sample(self):
        self.install_native(halo=False)
        flags, libs = win._package_paths(self.sdk, False, False)
        self.assertEqual(len(flags), 5)
        self.assertEqual(len(libs), 6)
        self.assertFalse(any("NovaHalo" in option for option in flags))
        self.assertNotIn("nova_halo.lib", [lib.name for lib in libs])
        manifest = json.loads(self.manifest.read_bytes())
        manifest["haloVersion"] = 1
        self.manifest.write_text(json.dumps(manifest), "utf-8")
        with self.assertRaisesRegex(ValueError, "inconsistent Halo"):
            win._package_paths(self.sdk, False, False)

    def test_native_does_not_require_a_managed_adapter(self):
        self.install_native()
        flags, libs = win._package_paths(self.sdk, False, False)
        self.assertEqual(len(flags), 6)
        self.assertEqual(len(libs), 7)
        self.assertFalse(any("coreclr" in f.lower() for f in flags))
        with self.assertRaisesRegex(ValueError, "NovaCoreClr"):
            win._package_paths(self.sdk, True, False)
        self.install("CoreClr")
        self.assertEqual(win._package_paths(self.sdk, True, False)[1][:-1], libs)

    def test_profiles_do_not_fall_back(self):
        self.install_native()
        with self.assertRaisesRegex(ValueError, "NovaGraphics"):
            win._package_paths(self.sdk, False, True)
        (self.sdk / "graphics/ship").rename(self.sdk / "graphics/dev")
        with self.assertRaisesRegex(ValueError, "NovaGraphics"):
            win._package_paths(self.sdk, False, False)
        flags, libs = win._package_paths(self.sdk, False, True)
        self.assertIn("graphics/dev", flags[0])
        self.assertEqual(libs[0].parent.parent.name, "dev")

    def test_wrong_linked_archive_or_language_identity(self):
        self.install_native()
        _, libs = win._package_paths(self.sdk, False, False)
        for lib in libs:
            if not lib.exists():
                lib.touch()
        path = self.manifest
        build_id = self.args["build_id"]
        data = json.loads(path.read_bytes())
        resolution = self.work / "packages.txt"
        selected = [build_id] + [str(p) for p in libs]
        resolution.write_text("\n".join(selected), "utf-8")
        for wrong in ({"buildId": "b" * 64}, {"platform": "web"}, {"callConvention": "stdcall"}):
            path.write_text(json.dumps(data | wrong), "utf-8")
            with self.assertRaisesRegex(ValueError, "incompatible"):
                win._verify_packages(self.sdk, self.work, libs)
        path.write_text(json.dumps(data), "utf-8")
        resolution.write_text("\n".join(selected[:-1] + [selected[1]]), "utf-8")
        with self.assertRaisesRegex(ValueError, "link inputs"):
            win._verify_packages(self.sdk, self.work, libs)
        resolution.write_text("\n".join(selected), "utf-8")
        self.assertEqual(win._verify_packages(self.sdk, self.work, libs), build_id)

    def test_invalid_flags_fail_before_configuration(self):
        for wrong in ({"managed": 1}, {"development": "false"}, {"build_id": "A" * 64},
                      {"build_id": "a" * 63}, {"options": {"jobs": True}}, {"options": {"jobs": 0}}):
            with self.assertRaises(ValueError):
                win.build(**(self.args | wrong))
        self.assertFalse(list(self.work.iterdir()))

    def test_generated_digests_are_wrapped_and_exact(self):
        names = ("Game.dll", "Game.runtimeconfig.json", "Game.deps.json")
        for name in names:
            (self.out / name).write_bytes(name.encode("ascii"))
        header = win._game_identity(self.out, Path("host/fxr/10.0.14/hostfxr.dll"))
        self.assertIn('L"dotnet/host/fxr/10.0.14/hostfxr.dll"', header)
        self.assertTrue(all(len(line) <= 120 for line in header.splitlines()))
        for name, field in zip(names, ("Assembly", "Settings", "Dependencies"), strict=True):
            block = header.split(f"k{field}Digest[] = {{\n")[1].split("};")[0]
            self.assertEqual(len(block.splitlines()), 2)
            self.assertTrue(all(line.endswith(",") for line in block.splitlines()))
            data = bytes(int(part.strip(), 16) for part in block.split(",") if part.strip())
            self.assertEqual(data, sha256(name.encode("ascii")).digest())

    def test_stale_managed_output_is_rejected_for_native(self):
        (self.out / "Game.dll").write_bytes(b"old")
        with self.assertRaisesRegex(ValueError, "fresh"):
            win.build(**self.args)
        self.assertEqual((self.out / "Game.dll").read_bytes(), b"old")
        self.assertFalse(list(self.work.iterdir()))

    def test_startup_only_and_independent_optional_packs(self):
        # Stop at SDK resolution. These files test staging layout only.
        with patch.object(win, "_package_paths", side_effect=RuntimeError("SDK lookup")):
            def accept():
                with self.assertRaisesRegex(RuntimeError, "SDK lookup"):
                    win.build(**self.args)

            def reject():
                with self.assertRaisesRegex(ValueError, "Windows content"):
                    win.build(**self.args)

            reject()
            for name in ("p", "q"):
                folder = self.out / name
                folder.mkdir()
                (folder / "delivery.json").touch()
                (folder / "catalog.json").touch()
                reject()
                (folder / "startup.pack").touch()
                accept()
                (folder / "onDemand.pack").touch()
                accept()
                (folder / "sources.json").touch()
                reject()
                (folder / "sources.json").unlink()
                (folder / "onDemand.pack").unlink()
            (self.out / "q/onDemand.pack").touch()
            accept()
            self.args["development"] = True
            reject()
            for name in ("p", "q"):
                (self.out / name / "sources.json").touch()
            accept()
            (self.out / "q/extra").mkdir()
            reject()
            self.assertFalse(list(self.work.iterdir()))

    def test_coreclr_link_and_import_isolation(self):
        path = self.work / "NovaGame.map"
        for managed in (False, True):
            symbols = b"nova_coreclr:coreclr.cpp.obj\ncoreclr_launcher.cpp.obj" if managed else b"native.cpp.obj"
            path.write_bytes(symbols)
            win._check_host(path, "    KERNEL32.dll", managed)
            with self.assertRaisesRegex(ValueError, "linker"):
                win._check_host(path, "", not managed)
            for name in ("CoreCLR", "hostfxr", "hostpolicy", "clr", "MSCOREE"):
                with self.assertRaisesRegex(ValueError, "import"):
                    win._check_host(path, f"    {name}.dll\n", managed)
        path.write_bytes(b"nova_coreclr:coreclr.cpp.obj")
        with self.assertRaisesRegex(ValueError, "linker"):
            win._check_host(path, "", True)

    def test_runtime_patch_selection_and_incomplete_install(self):
        root = self.root / "dotnet"
        for version in ("10.0.9", "10.0.12", "10.0.13-preview", "11.0.0"):
            (root / "shared/Microsoft.NETCore.App" / version).mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, "10.0.12"):
            win._runtime(root)
        fxr = root / "host/fxr/10.0.12/hostfxr.dll"
        fxr.parent.mkdir(parents=True)
        fxr.touch()
        framework = root / "shared/Microsoft.NETCore.App/10.0.12"
        for name in ("coreclr.dll", "hostpolicy.dll", "clrjit.dll", "System.Private.CoreLib.dll"):
            (framework / name).touch()
        (root / "LICENSE.txt").touch()
        with self.assertRaisesRegex(ValueError, "ThirdPartyNotices.txt"):
            win._runtime(root)
        (root / "ThirdPartyNotices.txt").touch()
        self.assertEqual(win._runtime(root), ("10.0.12", fxr.relative_to(root), framework.relative_to(root)))

    def test_shipping_exclusion_policy_and_framework_filter(self):
        excluded = (
            "createdump.exe",
            "CREATEDUMP.EXE",
            "mscordbi.dll",
            "mscordaccore.dll",
            "mscordaccore_amd64_amd64_10.0.1426.52326.dll",
            "Microsoft.DiaSymReader.Native.amd64.dll",
            "microsoft.diasymreader.native.arm64.dll",
            "clretwrc.dll",
            "clrgcexp.dll",
            "msquic.dll",
            "System.IO.Compression.Native.dll",
        )
        kept = (
            "hostpolicy.dll",
            "coreclr.dll",
            "clrjit.dll",
            "clrgc.dll",
            "mscorrc.dll",
            "System.Private.CoreLib.dll",
            "System.Runtime.dll",
            "Microsoft.NETCore.App.deps.json",
        )
        for name in excluded:
            with self.subTest(excluded=name):
                self.assertTrue(win.is_shipping_excluded_runtime_file(name))
        for name in kept:
            with self.subTest(kept=name):
                self.assertFalse(win.is_shipping_excluded_runtime_file(name))
        sample = {name: "a" * 64 for name in (*excluded[:6], *kept[:4])}
        self.assertEqual(win.expected_framework_files(sample, development=True), sample)
        self.assertEqual(
            win.expected_framework_files(sample, development=False),
            {name: "a" * 64 for name in kept[:4]},
        )

    def _make_fake_dotnet(self, version: str = "10.0.14") -> Path:
        root = self.root / "fake-dotnet"
        dotnet = root / "dotnet.exe"
        root.mkdir(parents=True, exist_ok=True)
        dotnet.write_bytes(b"dotnet")
        fxr = root / "host/fxr" / version / "hostfxr.dll"
        fxr.parent.mkdir(parents=True, exist_ok=True)
        fxr.write_bytes(b"hostfxr")
        fw = root / "shared/Microsoft.NETCore.App" / version
        fw.mkdir(parents=True, exist_ok=True)
        for name in (
            "hostpolicy.dll",
            "coreclr.dll",
            "clrjit.dll",
            "clrgc.dll",
            "mscorrc.dll",
            "System.Private.CoreLib.dll",
            "createdump.exe",
            "mscordbi.dll",
            "mscordaccore.dll",
            "mscordaccore_amd64_amd64_10.0.1426.52326.dll",
            "Microsoft.DiaSymReader.Native.amd64.dll",
            "clretwrc.dll",
            "clrgcexp.dll",
            "msquic.dll",
            "System.IO.Compression.Native.dll",
        ):
            (fw / name).write_bytes(name.encode("ascii"))
        (root / "LICENSE.txt").write_bytes(b"license")
        (root / "ThirdPartyNotices.txt").write_bytes(b"notices")
        return dotnet

    def _run_managed(self, dotnet: Path, development: bool, tag: str) -> Path:
        work = self.root / f"work-{tag}"
        native = work / "native"
        output = self.root / f"out-{tag}"
        native.mkdir(parents=True)
        output.mkdir(parents=True)
        env = {}

        def fake_invoke(label, *args):
            self.assertEqual(env["DOTNET_ADD_GLOBAL_TOOLS_TO_PATH"], "0")
            self.assertEqual(env["DOTNET_GENERATE_ASPNET_CERTIFICATE"], "false")
            if label == "dotnet":
                return "10.0.403\n"
            self.assertEqual(label, "managed")
            self.assertEqual(args[args.index("--configuration") + 1], "Debug" if development else "Release")
            for flag in ("-p:DebugType=portable", "-p:DebugSymbols=true", "-p:Optimize=false"):
                self.assertEqual(flag in args, development)
            assemblies = work / "assemblies"
            assemblies.mkdir(parents=True, exist_ok=True)
            (assemblies / "Game.dll").write_bytes(b"game-dll")
            # Even if a compiler left a PDB in its output, shipping must omit it.
            (assemblies / "Game.pdb").write_bytes(b"BSJB-symbols")
            (assemblies / "Game.deps.json").write_bytes(b"{}")
            (assemblies / "Game.runtimeconfig.json").write_text(
                json.dumps({
                    "runtimeOptions": {
                        "rollForward": "Disable",
                        "framework": {"name": "Microsoft.NETCore.App", "version": "10.0.14"},
                    }
                }),
                encoding="utf-8",
            )
            return ""

        win._managed(
            self.src, self.sdk, work, native, output, {"dotnet": dotnet}, env, fake_invoke, development
        )
        return output

    def test_managed_shipping_excludes_debug_binaries_and_dev_preserves_them(self):
        dotnet = self._make_fake_dotnet()
        ship_out = self._run_managed(dotnet, development=False, tag="ship")
        dev_out = self._run_managed(dotnet, development=True, tag="dev")

        self.assertFalse((ship_out / "Game.pdb").exists())
        self.assertEqual((dev_out / "Game.pdb").read_bytes(), b"BSJB-symbols")
        ship_fw = ship_out / "dotnet/shared/Microsoft.NETCore.App/10.0.14"
        dev_fw = dev_out / "dotnet/shared/Microsoft.NETCore.App/10.0.14"
        excluded = (
            "createdump.exe",
            "mscordbi.dll",
            "mscordaccore.dll",
            "mscordaccore_amd64_amd64_10.0.1426.52326.dll",
            "Microsoft.DiaSymReader.Native.amd64.dll",
            "clretwrc.dll",
            "clrgcexp.dll",
            "msquic.dll",
            "System.IO.Compression.Native.dll",
        )
        required = (
            "hostpolicy.dll",
            "coreclr.dll",
            "clrjit.dll",
            "clrgc.dll",
            "mscorrc.dll",
            "System.Private.CoreLib.dll",
        )
        for name in required:
            self.assertTrue((ship_fw / name).is_file(), f"shipping missing required {name}")
            self.assertTrue((dev_fw / name).is_file(), f"dev missing required {name}")
        for name in excluded:
            self.assertFalse((ship_fw / name).exists(), f"shipping leaked excluded {name}")
            self.assertTrue((dev_fw / name).is_file(), f"dev should preserve {name}")

        # Fail-closed post-copy audit rejects any leaked excluded binary anywhere under dotnet/.
        leaked = ship_out / "dotnet/createdump.exe"
        leaked.write_bytes(b"leak")
        with self.assertRaisesRegex(ValueError, "excluded debug/diagnostic binaries"):
            win._verify_shipping_runtime_clean(ship_out / "dotnet")


if __name__ == "__main__":
    unittest.main()
