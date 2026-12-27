"""Windows backend checks that need neither a compiler nor a graphics device."""
from __future__ import annotations

from hashlib import sha256
import json
from pathlib import Path
import tempfile
import unittest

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
            cfg.mkdir(parents=True)
            (cfg / f"Nova{name}Config.cmake").touch()

    def install_native(self):
        self.install("Runtime", "World", "Resources", "Graphics", "Halo", "Language")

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
            lib.touch()
        path = self.sdk / "language/share/NovaLanguage/manifest.json"
        path.parent.mkdir(parents=True)
        build_id = self.args["build_id"]
        data = dict(buildId=build_id, platform="windows", callConvention="cdecl")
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


if __name__ == "__main__":
    unittest.main()
