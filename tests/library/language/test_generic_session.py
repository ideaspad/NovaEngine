"""LBLANG-01. Compile and exercise the generated managed session without project metadata."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
GENERATOR = HERE.parents[2] / "sdk/csharp/generate.py"


class GenericSessionTests(unittest.TestCase):
    def test_standalone_consumer(self):
        with tempfile.TemporaryDirectory(prefix="nova-session-") as work:
            root = Path(work)
            out = root / "consumer"
            subprocess.run([sys.executable, "-I", "-B", GENERATOR, "--no-halo", "--platform", "windows",
                            "--build-id", "1a" * 32, "--out", out], cwd=root, check=True)
            for name in ("Nova.Language.cs", "Nova.Language.g.cs"):
                self.assertNotIn("halo", (out / name).read_text(encoding="utf-8").lower())

            dotnet = shutil.which("dotnet")
            if not dotnet:
                self.skipTest("dotnet SDK required for managed execution")
            env = dict(os.environ, DOTNET_CLI_HOME=str(root / "home"), DOTNET_CLI_TELEMETRY_OPTOUT="1",
                       DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                       DOTNET_GENERATE_ASPNET_CERTIFICATE="false", NUGET_PACKAGES=str(root / "packages"))
            version = subprocess.check_output([dotnet, "--version"], cwd=out, env=env, text=True)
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
            shutil.copyfile(HERE / "generic/SessionConsumer.cs", out / "Program.cs")
            run = subprocess.run([dotnet, "run", "--configuration", "Release"], cwd=out, env=env,
                                 capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)


if __name__ == "__main__":
    unittest.main()
