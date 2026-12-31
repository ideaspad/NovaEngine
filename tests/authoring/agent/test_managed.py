"""RFC-0022-UIFX. Run the SDK on host-memory input and draw commands only."""
import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SDK = ROOT / "sdk/csharp"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("generated", type=Path)
    parser.add_argument("work", type=Path)
    args = parser.parse_args()
    reward = (args.generated / "reward.json").resolve(strict=True)
    work = args.work.resolve()
    if work.is_relative_to(ROOT):
        parser.error("work must be outside the checkout")
    work.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=work, prefix="RFC-0022-UIFX-") as tmp:
        out = Path(tmp)
        env = dict(os.environ, DOTNET_CLI_HOME=tmp, DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1",
                   DOTNET_GENERATE_ASPNET_CERTIFICATE="false", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="1",
                   NUGET_PACKAGES=str(out / "packages"), TEMP=tmp, TMP=tmp, TMPDIR=tmp)
        major = int(subprocess.check_output(["dotnet", "--version"], cwd=out, env=env, text=True,
                                            timeout=30).split(".")[0])
        if major < 10:
            parser.error(".NET SDK 10 or newer required")
        fixture = hashlib.sha256((SDK / "abi.json").read_bytes()).hexdigest()
        subprocess.run([sys.executable, "-I", "-B", SDK / "generate.py", "--no-halo", "--platform", "windows",
                        "--build-id", fixture, "--out", out], cwd=out, env=env, check=True, timeout=30)
        for src in (HERE / "managed/Consumer.csproj", HERE / "managed/Program.cs",
                    SDK / "Nova.Game.cs", SDK / "Nova.UI.cs", SDK / "Nova.Vfx.cs"):
            shutil.copyfile(src, out / src.name)
        (out / "NuGet.Config").write_text(
            "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
        subprocess.run(["dotnet", "build", "Consumer.csproj", "-c", "Release", "-o", "app",
                        f"-p:SdkMajor={major}", "--disable-build-servers"],
                       cwd=out, env=env, check=True, stdout=sys.stderr, timeout=120)
        return subprocess.run(["dotnet", "app/Consumer.dll", reward], cwd=out, env=env, timeout=30).returncode


if __name__ == "__main__":
    sys.exit(main())
