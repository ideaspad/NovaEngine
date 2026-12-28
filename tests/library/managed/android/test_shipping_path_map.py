"""Verify the Android host's CodeView path without an Android workload or a device."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

PROJECT = Path(__file__).resolve().parents[4] / "engine/modules/managed/android/NovaAndroid.csproj"


class ShippingPathMapTests(unittest.TestCase):
    def test_codeview_paths_keep_symbols_and_only_map_shipping(self):
        dotnet = shutil.which("dotnet")
        if not dotnet:
            self.skipTest("requires .NET SDK 10")
        sdks = subprocess.check_output([dotnet, "--list-sdks"], text=True)
        installed = re.findall(r"^(10\.0\.\d+) \[(.+)\]$", sdks, re.MULTILINE)
        if not installed:
            self.skipTest("requires .NET SDK 10")
        version, directory = installed[-1]
        msbuild = Path(directory) / version / "MSBuild.dll"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            (root / "NuGet.Config").write_text(
                "<configuration><packageSources><clear/></packageSources></configuration>",
                encoding="utf-8",
            )
            env = dict(os.environ, DOTNET_HOST_PATH=dotnet, DOTNET_CLI_HOME=str(root),
                       NUGET_PACKAGES=str(root / "packages"), DOTNET_CLI_TELEMETRY_OPTOUT="1")
            for profile, development in (("shipping", "false"), ("development", "true")):
                with self.subTest(profile=profile):
                    stage = root / profile
                    (stage / "sdk").mkdir(parents=True)
                    shutil.copyfile(PROJECT, stage / PROJECT.name)
                    for source in ("MainActivity.cs", "Game.cs", "sdk/Nova.Language.cs",
                                   "sdk/Nova.Language.g.cs"):
                        (stage / source).write_text("// compiler input\n", encoding="utf-8")

                    # Exercise the real project and Roslyn, substituting the local BCL for Android.
                    proc = subprocess.run([
                        dotnet, str(msbuild), PROJECT.name, "-restore", "-t:Build", "-nologo",
                        "-nodeReuse:false", "-p:UseSharedCompilation=false", "-p:Configuration=Release",
                        "-p:TargetFramework=net10.0", "-p:RuntimeIdentifier=", "-p:OutputType=Library",
                        "-p:SupportedOSPlatformVersion=", "-p:NovaContentDir=assets",
                        f"-p:NovaDevelopment={development}", "-p:RestoreConfigFile=../NuGet.Config",
                    ], cwd=stage, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
                    self.assertEqual(proc.returncode, 0, proc.stdout.decode(errors="replace"))
                    dll, = (stage / "obj").glob("Release/*/NovaAndroid.dll")
                    record = dll.read_bytes().split(b"RSDS")
                    self.assertEqual(len(record), 2)
                    self.assertIn(record[1][:16], dll.with_suffix(".pdb").read_bytes())
                    path = record[1][20:].split(b"\0", 1)[0].decode().replace("\\", "/")
                    self.assertTrue(path.endswith("/NovaAndroid.pdb"), path)
                    if profile == "shipping":
                        self.assertNotIn(stage.as_posix().casefold(), path.casefold())
                        self.assertRegex(path, r"^/_\d*/")
                    else:
                        self.assertEqual(path.casefold(), dll.with_suffix(".pdb").as_posix().casefold())


if __name__ == "__main__":
    unittest.main()
