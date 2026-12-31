"""TEST-010-06/13. Exercise Starfall's real C# rules on the CPU, without a platform host."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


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
    for src in [HERE / "ModelTests.csproj", HERE / "ModelTests.cs",
                ROOT / "samples/library/Starfall/Simulation.cs"]:
        dest = out / src.name
        shutil.copyfile(src, dest)
        print(src.name, hashlib.sha256(dest.read_bytes()).hexdigest(), flush=True)
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    subprocess.run([dotnet, "build", "ModelTests.csproj", "-c", "Release", "-o", "app",
                    "-p:UseSharedCompilation=false"], cwd=out, env=env, check=True, timeout=120)
    subprocess.run([dotnet, "app/ModelTests.dll"], cwd=out, env=env, check=True, timeout=30)


if __name__ == "__main__":
    main()
