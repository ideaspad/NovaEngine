"""TEST-010-05/06/13. Starport portrait input and drawing command regression, Windows CPU only."""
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
    parser.add_argument("--out", required=True, type=Path, help="Fresh directory outside the checkout")
    parser.add_argument("--dotnet", required=True, type=Path, help=".NET 10 SDK root")
    args = parser.parse_args()
    out = args.out.resolve()
    if out.is_relative_to(ROOT) or out.exists():
        parser.error("--out must be a fresh directory outside the checkout")
    sdk = args.dotnet.resolve(strict=True)
    dotnet = (sdk / ("dotnet.exe" if os.name == "nt" else "dotnet")).resolve(strict=True)
    out.mkdir(parents=True)
    tmp = out / "tmp"
    tmp.mkdir()
    env = dict(os.environ, DOTNET_ROOT=str(sdk), DOTNET_CLI_HOME=str(out / "home"),
               DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
               DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
               NUGET_PACKAGES=str(out / "packages"), TMP=str(tmp), TEMP=str(tmp), TMPDIR=str(tmp))
    # Build a local transport fixture. It does not identify a native game package.
    fixture = hashlib.sha256((SDK / "abi.json").read_bytes()).hexdigest()
    subprocess.run([sys.executable, "-B", SDK / "generate.py", "--no-halo", "--platform", "windows",
                    "--build-id", fixture, "--out", out], cwd=out, env=env, check=True, timeout=30)
    scripts = ROOT / "games/Starport/Scripts"
    for path in (HERE / "PortTests.cs", HERE / "Lifecycle.cs", HERE / "PortTests.csproj",
                 *sorted(scripts.rglob("*.cs")), SDK / "Nova.Game.cs", SDK / "Nova.UI.cs", SDK / "Nova.Vfx.cs"):
        dest = out / (path.relative_to(scripts.parent) if path.is_relative_to(scripts) else path.name)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)
        print(dest.relative_to(out).as_posix(), hashlib.sha256(dest.read_bytes()).hexdigest(), flush=True)
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    subprocess.run([dotnet, "build", "PortTests.csproj", "-c", "Release", "-o", "app",
                    "-p:UseSharedCompilation=false"], cwd=out, env=env, check=True, timeout=120)
    subprocess.run([dotnet, "app/PortTests.dll"], cwd=out, env=env, check=True, timeout=30)


if __name__ == "__main__":
    main()
