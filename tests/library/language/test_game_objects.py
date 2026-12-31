"""TEST-010-06. Execute GameFrame v2 commands with the generated core SDK."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
SDK = HERE.parents[2] / "sdk/csharp"


class GameObjectsTests(unittest.TestCase):
    def test_frames(self):
        self.run_consumer("GameObjectConsumer.cs")

    def test_registration_and_faults(self):
        self.run_consumer("GameLifetimeConsumer.cs")

    def run_consumer(self, consumer):
        dotnet = shutil.which("dotnet")
        if not dotnet:
            self.skipTest("dotnet SDK required for managed execution")
        with tempfile.TemporaryDirectory(prefix="nova-game-objects-") as work:
            root = Path(work)
            out = root / "consumer"
            subprocess.run([sys.executable, "-I", "-B", SDK / "generate.py", "--no-halo",
                            "--platform", "windows", "--build-id", "62" * 32, "--out", out],
                           cwd=root, check=True)
            shutil.copyfile(SDK / "Nova.Game.cs", out / "Nova.Game.cs")
            shutil.copyfile(HERE / "generic" / consumer, out / "Program.cs")
            env = dict(os.environ, DOTNET_CLI_HOME=str(root / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                       DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                       DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(root / "packages"))
            version = subprocess.check_output([dotnet, "--version"], cwd=out, text=True, env=env)
            major = int(version.split(".")[0])
            (out / "NuGet.Config").write_text(
                "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
            (out / "Consumer.csproj").write_text(f"""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net{major}.0</TargetFramework>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
    <UseSharedCompilation>false</UseSharedCompilation>
  </PropertyGroup>
</Project>
""", encoding="utf-8")
            run = subprocess.run([dotnet, "run", "--configuration", "Release"], cwd=out, env=env,
                                 capture_output=True, text=True, timeout=180)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
