"""RFCORE-03 managed batch producer. Build one assembly for every comparison mode."""
from hashlib import file_digest
import json
from pathlib import Path
import shutil


def _sha(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def build(run, language: Path) -> tuple[Path, Path, Path]:
    work = run.work.resolve(strict=True)
    app = work / "app"
    installed = language.resolve(strict=True) / "share/NovaLanguage"
    runtime = json.loads((work / "runtime.json").read_text("utf-8-sig"))
    hostfxr = Path(runtime["hostfxr"]).resolve(strict=True)
    if _sha(hostfxr) != runtime["hostfxrSha256"]:
        raise ValueError("hostfxr differs from the recorded runtime")
    sources = [app / "Managed.cs", app / "Managed.csproj"]
    sources.extend(installed / name for name in (
        "manifest.json", "Nova.Language.cs", "Nova.Language.g.cs", "Nova.Game.cs", "Nova.Game.cpp"))
    pins = {item.name: _sha(item) for item in sources}
    bridge = work / "managed-src"
    bridge.mkdir()
    shutil.copyfile(installed / "Nova.Game.cpp", bridge / "Nova.Game.cpp")
    (bridge / "project.h").write_text("#pragma once\n#define NOVA_GAME_TEXTURE 0x1720000000000001ull\n",
                                      encoding="ascii")

    output = work / "managed-bin"
    output.mkdir()
    run("managed-build", runtime["dotnet"], "build", app / "Managed.csproj",
        "--configuration", "Release", "--output", output, "--disable-build-servers", "-m:1",
        f"-p:RestoreConfigFile={work / 'NuGet.Config'}", "-p:UseSharedCompilation=false",
        "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
        f"-p:BaseIntermediateOutputPath={(work / 'managed-obj').as_posix()}/",
        f"-p:NovaRuntimeVersion={runtime['version']}", f"-p:NovaLanguageDir={installed.as_posix()}")
    config = output / "Managed.runtimeconfig.json"
    assembly = output / "Managed.dll"
    options = json.loads(config.read_bytes())["runtimeOptions"]
    if options["rollForward"] != "Disable" or options["framework"] != {
            "name": "Microsoft.NETCore.App", "version": runtime["version"]}:
        raise ValueError("managed runtime version mismatch")
    if any(_sha(p) != pins[p.name] for p in sources) or _sha(bridge / "Nova.Game.cpp") != pins["Nova.Game.cpp"]:
        raise ValueError("managed SDK or fixture changed during compilation")
    artifacts = [assembly, config, output / "Managed.deps.json", bridge / "project.h"]
    record = {"inputs": pins, "artifacts": {p.name: _sha(p) for p in artifacts},
              "hostfxr": runtime["hostfxrSha256"], "runtime": runtime["version"]}
    (work / "managed-build.json").write_text(json.dumps(record, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return hostfxr, config, assembly
