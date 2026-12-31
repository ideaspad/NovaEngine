"""Compare the port with the original step bodies and SWAP numeric checkpoints on the CPU."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import runpy
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]


def legacy_method(name: str, path: str, pin: str) -> str:
    """Adapt only the two reviewed integer-only step_host_a bodies to C# syntax.

    No parser or VM equivalence claim. Pin LF-normalized inputs so script changes
    require a new review of range, operators and host calls before translation.
    """
    source = (ROOT / path).read_text(encoding="utf-8")
    if hashlib.sha256(source.encode()).hexdigest() != pin:
        raise ValueError(f"{path} changed: review the reference adapter")
    body = source.split("def step_host_a(", 1)[1].split("{\n", 1)[1].split("\n}", 1)[0]
    lines = [f"public int {name}(int tick, int clicks) {{"]
    for line in body.splitlines():
        line = line.replace("for (i in range(clicks))", "for (int i = 0; i < clicks; ++i)")
        lines.append(line if line.endswith(("{", "}")) else line + ";")
    return "\n".join(lines + ["}"])


def reference(out: Path) -> None:
    methods = [
        legacy_method("Gate", "probes/combined/game.das",
                      "f9f3b472892cc866cc5691b07667084dc7661d6043463cc97f1c255efbc96b42"),
        legacy_method("Relay", "probes/new-game/relay.das",
                      "6b59bc46bea657c0917e28b46961d13594b84ca5bdf5eedd575aa031952df6ef"),
    ]
    (out / "Legacy.cs").write_text(
        "namespace Desktop;\ninternal sealed partial class Legacy {\n" + "\n".join(methods) + "\n}\n",
        encoding="utf-8")
    scenarios = runpy.run_path(str(ROOT / "probes/new-game/verify.py"))["scenarios"]()
    (out / "scenarios.json").write_text(json.dumps(scenarios), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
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
    reference(out)
    for src in (HERE / "Compare.cs", HERE / "Compare.csproj", ROOT / "samples/library/Relay/Game.cs"):
        dest = out / src.name
        shutil.copyfile(src, dest)
        print(src.name, hashlib.sha256(dest.read_bytes()).hexdigest(), flush=True)
    (out / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    subprocess.run([dotnet, "build", "Compare.csproj", "-c", "Release", "-o", "app",
                    "-p:UseSharedCompilation=false"], cwd=out, env=env, check=True, timeout=120)
    subprocess.run([dotnet, "app/Compare.dll"], cwd=out, env=env, check=True, timeout=30)


if __name__ == "__main__":
    main()
