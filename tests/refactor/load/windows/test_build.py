"""RFLOAD-02 build guards. Exercise file and link checks without starting a game."""
from pathlib import Path
import tempfile
import unittest

import build


class PreviewBuildTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)

    def test_private_source_snapshot(self):
        source = self.root / "graphics_internal.hpp"
        source.write_bytes(b"expected declarations")
        pin = build.digest(source)
        source.write_bytes(b"changed declarations")
        with self.assertRaisesRegex(ValueError, "input changed"):
            build._copy(source, self.root / "rejected" / source.name, pin)
        source.write_bytes(b"expected declarations")
        target = self.root / "retry" / source.name
        build._copy(source, target, pin)
        self.assertEqual(build.digest(target), pin)
        with self.assertRaises(FileExistsError):
            build._copy(source, target, pin)

    def test_wrong_profile_or_link_inputs(self):
        archives = [self.root / "nova_graphics.lib", self.root / "nova_coreclr.lib"]
        link = " ".join(p.name for p in archives)
        symbols = (b"nova_coreclr:coreclr.cpp.obj coreclr_launcher.cpp.obj ?Play@project@nova "
                   b"?LoadGame@coreclr@nova ?Render@detail@graphics@nova "
                   b"?Upload@detail@graphics@nova ?ReadPixels@detail@graphics@nova")
        mapping = self.root / "test.map"
        imports = "d3d12.dll\ndxgi.dll"

        def check(command=link, contents=symbols, dlls=imports):
            mapping.write_bytes(contents)
            build._check_link(command, mapping, dlls, archives)

        for invalid in ("nova_coreclr.lib", link + " nova_graphics.lib", link + " nova_direct.lib"):
            with self.assertRaisesRegex(ValueError, "wrong link inputs"):
                check(command=invalid)
        with self.assertRaisesRegex(ValueError, "missing linked symbol"):
            check(contents=symbols.replace(b"ReadPixels", b"NoReadback"))
        with self.assertRaisesRegex(ValueError, "unexpected graphics profile"):
            check(contents=symbols + b" ?DrawObserved@graphics")
        with self.assertRaisesRegex(ValueError, "unexpected direct CLR import"):
            check(dlls=imports + "\ncoreclr.dll")
        check()

    def test_runtime_only(self):
        dotnet = self.root / "toolchain/dotnet.exe"
        version = "10.0.16"
        framework = f"shared/Microsoft.NETCore.App/{version}/"
        names = ["LICENSE.txt", "ThirdPartyNotices.txt", f"host/fxr/{version}/hostfxr.dll"]
        names += [framework + p for p in ("hostpolicy.dll", "coreclr.dll", "System.Private.CoreLib.dll", "clrjit.dll")]
        stage = self.root / "stage"
        for name in names:
            for folder in (dotnet.parent, stage / "dotnet"):
                path = folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(name.encode())
        for name in (build.ENTRY, *build.win._MANAGED_FILES):
            (stage / name).write_bytes(name.encode())
        original = build._deployment(stage, dotnet)
        for extra in ("p/startup.pack", "q/catalog.json", "dotnet/sdk/build.dll", "Game.cs"):
            path = stage / extra
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"unexpected")
            with self.assertRaisesRegex(ValueError, "unexpected application files"):
                build._deployment(stage, dotnet)
            path.unlink()
        self.assertEqual(build._deployment(stage, dotnet), original)


if __name__ == "__main__":
    unittest.main()
