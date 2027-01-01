"""TEST-010-05/06. Exercise Starfall flight commands on the CPU using a generated core SDK."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SDK = ROOT / "sdk/csharp"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dotnet", required=True, type=Path, help=".NET 10 SDK root")
    parser.add_argument("--out", required=True, type=Path, help="New directory outside the checkout")
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or out.exists():
        parser.error("--out must be a new directory outside the checkout")
    sdk = args.dotnet.resolve(strict=True)
    dotnet = (sdk / ("dotnet.exe" if os.name == "nt" else "dotnet")).resolve(strict=True)
    out.mkdir(parents=True)
    tmp = out / "temp"
    tmp.mkdir()
    env = dict(os.environ, DOTNET_ROOT=str(sdk), DOTNET_CLI_HOME=str(out / "home"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               NUGET_PACKAGES=str(out / "packages"), TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp))
    # No native library is loaded. The build ID identifies this local ABI fixture only.
    fixture = hashlib.sha256((SDK / "abi.json").read_bytes()).hexdigest()
    subprocess.run([sys.executable, "-B", SDK / "generate.py", "--no-halo", "--platform", "windows",
                    "--build-id", fixture, "--out", out], cwd=out, env=env, check=True, timeout=30)
    for path in (HERE / "Program.cs", SDK / "Nova.Game.cs", SDK / "Nova.UI.cs", SDK / "Nova.Vfx.cs"):
        shutil.copyfile(path, out / path.name)
    scripts = ROOT / "games/Starfall/Scripts"
    for path in sorted(scripts.rglob("*.cs")):
        dest = out / "Scripts" / path.relative_to(scripts)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    (out / "FlightTest.csproj").write_text("""<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <OutputType>Exe</OutputType>
    <TargetFramework>net10.0</TargetFramework>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <Nullable>enable</Nullable>
    <TreatWarningsAsErrors>true</TreatWarningsAsErrors>
  </PropertyGroup>
</Project>
""", encoding="utf-8")
    subprocess.run([dotnet, "run", "--project", "FlightTest.csproj", "-c", "Release", "--disable-build-servers"],
                   cwd=out, env=env, check=True, timeout=180)


if __name__ == "__main__":
    main()
