"""TEST-010-06. Build the Windows x64 SDK without a sample package, relocate and consume it.

Requires CMake, Ninja, VS 2022 v143 and .NET SDK 10. Pass --work <new absolute
directory outside the checkout> [--vs-root <VS installation>] [--dotnet <dotnet.exe>].
"""

import argparse
import json
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE.parent))
from embed.run_isolated import Run, digest, inventory, normalized, require, write_json


OPTIONS = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
           "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF"]
MANAGED = {"Nova.Language.g.cs", "Nova.Language.cs", "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs"}


def build_sdk(run):
    producer = run.work / "producer"
    source = producer / "src"
    for part in ("cmake/library", "engine/library", "engine/scripting/language"):
        shutil.copytree(ROOT / part, source / part)
    shutil.copyfile(ROOT / "cmake/NovaMsvcIncludes.cmake", source / "cmake/NovaMsvcIncludes.cmake")
    cs = source / "sdk/csharp"
    cs.mkdir(parents=True)
    for name in ("generate.py", "abi.json", "Nova.Language.cs", "Nova.Game.cpp",
                 "Nova.Game.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs"):
        shutil.copyfile(ROOT / "sdk/csharp" / name, cs / name)
    inputs = inventory(source)
    write_json(run.work / "inputs.json", inputs)
    prefix = run.work / "prefix"
    for name, path, options in (
        ("runtime", "cmake/library", []),
        ("language", "engine/scripting/language",
         ["-DNOVA_LANGUAGE_HALO=OFF", "-DCMAKE_DISABLE_FIND_PACKAGE_NovaHalo=ON",
          f"-DPython3_EXECUTABLE={sys.executable}", f"-DCMAKE_PREFIX_PATH={prefix}"]),
    ):
        build = producer / name
        run(name + "-configure", "cmake", "-S", source / path, "-B", build, *OPTIONS, *options)
        run(name + "-build", "cmake", "--build", build, "--parallel", "2", "--verbose")
        run(name + "-install", "cmake", "--install", build, "--prefix", prefix)
    require(inventory(source) == inputs, "provider modified staged sources")
    require(all(digest(ROOT / path) == value for path, value in inputs.items()), "provider source drift")
    sdk = run.work / "moved SDK"
    producer.rename(run.work / "retired")
    prefix.rename(sdk)
    return sdk


def regenerate(run, sdk):
    share = sdk / "share/NovaLanguage"
    manifest = json.loads((share / "manifest.json").read_text(encoding="utf-8"))
    require(manifest["types"] == [] and manifest["descriptionVersion"] == 0 and
            manifest["abiDigest"] == digest(share / "abi.json"), "unexpected generic ABI manifest")
    out = run.work / "regenerated"
    run("regenerate", sys.executable, "-I", "-B", share / "generate.py", "--no-halo", "--platform", "windows",
        "--build-id", manifest["buildId"], "--out", out)
    for name in ("include/nova/language.h", "Nova.Language.g.cs", "Nova.Language.cs", "abi.json", "manifest.json"):
        installed = (sdk if name.startswith("include/") else share) / name
        require(b"halo" not in installed.read_bytes().lower(), f"sample leaked into {name}")
        require(digest(out / name) == digest(installed), f"regeneration mismatch: {name}")
    return manifest["buildId"]


def build_consumer(run, sdk):
    source = run.work / "consumer"
    build = run.work / "native"
    shutil.copytree(HERE / "installed", source)
    run("consumer-configure", "cmake", "-S", source, "-B", build, *OPTIONS,
        f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_FIND_ROOT_PATH={sdk}", "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY")
    run("consumer-build", "cmake", "--build", build, "--verbose")
    commands = normalized(run("commands", "ninja", "-C", build, "-t", "commands"))
    for forbidden in (ROOT, run.work / "producer", run.work / "prefix", run.work / "retired"):
        require(normalized(str(forbidden)) + "/" not in commands, f"consumer used {forbidden}")
    for archive in ("nova_runtime.lib", "nova_language.lib"):
        require(normalized(str(sdk / "lib" / archive)) in commands, f"not linked from moved SDK: {archive}")
    dump = run("symbols", "dumpbin", "/symbols", sdk / "lib/nova_language.lib")
    # The dump header contains the full path, which may itself include "no-halo".
    symbols = [line.partition("|")[2].strip() for line in dump.splitlines() if "|" in line]
    require("NovaLangBind" in symbols and not any("halo" in s.lower() for s in symbols),
            "unexpected language symbols")
    build_id, *paths = (build / "sources.txt").read_text(encoding="utf-8").splitlines()
    sources = [Path(path).resolve(strict=True) for path in paths]
    require(len(sources) == len(MANAGED) and set(sources) == {sdk / "share/NovaLanguage" / n for n in MANAGED},
            f"unexpected CMake source exports: {sources}")
    for path in sources:
        shutil.copyfile(path, source / path.name)
    return build_id


def exercise(run, dotnet, build_id):
    work = run.work
    home = work / "home"
    home.mkdir()
    run.env.update(DOTNET_ROOT=str(dotnet.parent), DOTNET_CLI_HOME=str(home),
                   DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1", DOTNET_GENERATE_ASPNET_CERTIFICATE="false",
                   DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true", NUGET_PACKAGES=str(work / "packages"),
                   APPDATA=str(home / "Roaming"), LOCALAPPDATA=str(home / "Local"),
                   NUGET_HTTP_CACHE_PATH=str(home / "http"))
    run("dotnet-info", dotnet, "--info")
    (work / "NuGet.Config").write_text(
        "<configuration><packageSources><clear/></packageSources></configuration>", encoding="utf-8")
    out = work / "managed"
    run("managed-build", dotnet, "build", work / "consumer/Consumer.csproj", "-c", "Release",
        "--disable-build-servers", "-o", out)
    host = work / "native/installed_host.dll"
    wrong_id = build_id[:-1] + format(int(build_id[-1], 16) ^ 1, "x")
    run("reject-identity", dotnet, out / "Consumer.dll", host, wrong_id,
        expected_error="SDK build identity mismatch before binding")
    receipt = run("session", dotnet, out / "Consumer.dll", host, build_id)
    require(receipt.strip() == f"installed-session build={build_id} sessions=2", "missing session receipt")
    return receipt.strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--dotnet", type=Path)
    args = parser.parse_args()
    work = args.work.resolve()
    require(args.work.is_absolute() and not work.is_relative_to(ROOT), "expected external absolute work directory")
    dotnet = args.dotnet or shutil.which("dotnet")
    require(dotnet and Path(dotnet).is_file(), "supply --dotnet <dotnet.exe>")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    sdk = build_sdk(run)
    files = inventory(sdk)
    build_id = regenerate(run, sdk)
    require(build_consumer(run, sdk) == build_id, "CMake and managed build identities differ")
    receipt = exercise(run, Path(dotnet).resolve(), build_id)
    require(inventory(sdk) == files, "SDK changed during consumption")
    write_json(work / "summary.json", {"receipt": receipt, "installed": files,
                                       "host": digest(work / "native/installed_host.dll"),
                                       "assembly": digest(work / "managed/Consumer.dll")})
    print(receipt, digest(work / "summary.json"))


if __name__ == "__main__":
    main()
