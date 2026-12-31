"""Install the RFFX-02 libraries and build one package-only A/B consumer."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("compose_sdk", HERE.parent / "compose/managed.py")
sdk = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(sdk)
digest, check = sdk.digest, sdk.check


def build(out: Path, dotnet: Path, types: Path, ui: Path | None = None) -> dict:
    out = out.resolve()
    dotnet, types = dotnet.resolve(strict=True), types.resolve(strict=True)
    roots = [sdk.ROOT, dotnet.parent, types.parent]
    if ui is not None:
        roots.append(ui.resolve(strict=True))
    check(not os.path.lexists(out) and not any(out.is_relative_to(root) for root in roots),
          "expected a new external output")
    names = ("Consumer.csproj", "Game.cs", "Host.cs", "Players.cs", "Workload.cs")
    inputs = [Path(__file__).resolve(), *(HERE / "sample" / name for name in names)]
    pins = {path.relative_to(sdk.ROOT).as_posix(): digest(path) for path in inputs}

    # Reproduce the earlier installation and its two profile checks. Only the
    # five package assembly references are passed to the new consumer.
    baseline = out / "compose"
    installed = sdk.build(baseline, dotnet, types, ui)
    refs, src = out / "references", out / "sample"
    shutil.copytree(baseline / "references/package", refs)
    expected = {k: v for k, v in installed["files"]["package"].items() if not k.startswith("Consumer.")}
    check(len(expected) == 5 and sdk.inventory(refs) == expected, "package SDK mismatch")
    src.mkdir()
    for path in inputs[1:]:
        shutil.copyfile(path, src / path.name)
        check(digest(src / path.name) == pins[path.relative_to(sdk.ROOT).as_posix()], "sample changed")

    temp, dest = out / "temp", out / "bin"
    temp.mkdir()
    command = [str(dotnet), "build", str(src / "Consumer.csproj"), "--disable-build-servers",
               "-m:1", "-c", "Release", "--output", str(dest), "-p:UseSharedCompilation=false",
               "-p:Deterministic=true", "-p:DebugType=none", "-p:DebugSymbols=false",
               "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
               f"-p:RestoreConfigFile={baseline / 'NuGet.Config'}",
               f"-p:BaseIntermediateOutputPath={(out / 'obj').as_posix()}/",
               f"-p:NovaDir={refs.as_posix()}", "-p:NovaPackOnly=true"]
    result = subprocess.run(command, cwd=out, env=sdk.reader._environment(dotnet, temp),
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=180)
    log = out / "consumer.log"
    log.write_bytes(result.stdout)
    check(result.returncode == 0, f"see {log}")
    check(sdk.inventory(refs) == expected, "references changed during build")
    files = {**expected, **{"Consumer." + suffix: digest(dest / ("Consumer." + suffix))
                             for suffix in ("dll", "deps.json", "runtimeconfig.json")}}
    check(sdk.inventory(dest) == files, "unexpected deployment files")
    shutil.copytree(dest, out / "app")
    pins.update(installed["inputs"])
    check(sdk.inventory(out / "app") == files and
          all(digest(sdk.ROOT / name) == value for name, value in pins.items()), "build input drift")
    report = dict(task="RFFX-03-BUILD", buildId=files["Consumer.dll"], files=files, inputs=pins,
                  baseline=digest(baseline / "summary.json"), catalog=installed["catalog"],
                  dotnet=installed["dotnet"], command=command, log=digest(log))
    (out / "summary.json").write_text(json.dumps(report, sort_keys=True, indent=2) + "\n", "utf-8")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("out", "dotnet", "types"):
        parser.add_argument("--" + option, type=Path, required=True)
    parser.add_argument("--ui-root", type=Path, dest="ui")
    print(json.dumps(build(**vars(parser.parse_args()))))
