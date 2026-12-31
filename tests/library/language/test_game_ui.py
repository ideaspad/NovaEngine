"""LBLANG-02. Run the managed UI with real GameFrame decoding in an isolated consumer."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
SDK = HERE.parents[2] / "sdk/csharp"


class GameUiTests(unittest.TestCase):
    def test_pointer_routing_and_layout(self):
        dotnet = shutil.which("dotnet")
        if not dotnet:
            self.skipTest("dotnet SDK required for managed execution")
        with tempfile.TemporaryDirectory(prefix="nova-ui-") as work:
            root = Path(work)
            env = dict(os.environ, DOTNET_CLI_HOME=str(root / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                       DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                       DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(root / "packages"))
            out = root / "consumer"
            subprocess.run([sys.executable, "-I", "-B", SDK / "generate.py", "--no-halo",
                            "--platform", "windows", "--build-id", "ab" * 32, "--out", out],
                           cwd=root, check=True)
            for src in (SDK / "Nova.Game.cs", SDK / "Nova.UI.cs", HERE / "ui/Program.cs"):
                shutil.copyfile(src, out / src.name)

            version = subprocess.check_output([dotnet, "--version"], cwd=out, env=env, text=True)
            major = int(version.split(".")[0])
            (out / "NuGet.Config").write_text(
                "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
            (out / "Ui.csproj").write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>net{major}.0</TargetFramework>
    <OutputType>Exe</OutputType>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <UseSharedCompilation>false</UseSharedCompilation>
  </PropertyGroup>
</Project>
""", encoding="utf-8")
            result = subprocess.run([dotnet, "run", "--configuration", "Release"], cwd=out, env=env,
                                    capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("UI checks passed", result.stdout)


if __name__ == "__main__":
    unittest.main()
