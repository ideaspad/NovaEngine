"""Stage an installed SDK and build the dual offline consumer without a network source."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys

SOURCE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--prefix", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    work = args.work.resolve()
    repo = args.repo.resolve(strict=True)
    prefix = args.prefix.resolve(strict=True)
    sys.path.insert(0, str(repo / "tests/library"))
    from embed.run_isolated import Run, digest, inventory, normalized, require, write_json
    from language.coreclr.run_coreclr import runtime

    for directory in (repo, prefix, SOURCE):
        require(args.work.is_absolute() and not work.is_relative_to(directory), "fresh external output required")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run.env.update(PYTHONDONTWRITEBYTECODE="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                   DOTNET_PROCESSOR_COUNT="2")
    details = runtime(run)
    sdk_files = inventory(prefix)
    require(not any("halo_dev" in name for name in sdk_files), "expected shipping Halo input")
    write_json(work / "inputs.json", sdk_files)
    original = {name: digest(SOURCE / name) for name in
                ("CMakeLists.txt", "host.cpp", "native.cpp", "Game.cs", "Desktop.csproj", "build_desktop.py")}
    source = work / "consumer"
    source.mkdir()
    for name, sha in original.items():
        shutil.copyfile(SOURCE / name, source / name)
        require(digest(source / name) == sha, f"changed input {name}")
    write_json(work / "sources.json", original)
    build_id = json.loads((prefix / "share/NovaLanguage/manifest.json").read_text("utf-8"))["buildId"]
    require(re.fullmatch("[0-9a-f]{64}", build_id), "invalid BuildId")
    for name in ("native", "managed"):
        sdk = work / ("SDK " + name)
        native = name == "native"
        expected = {p: sha for p, sha in sdk_files.items() if not native or "coreclr" not in p.lower()}
        for filename in expected:
            out = sdk / filename
            out.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(prefix / filename, out)
        require(expected == inventory(sdk), "failed to relocate SDK")
        build = work / name
        run(name + "-configure", "cmake", "-S", source, "-B", build, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_PREFIX_PATH={sdk.as_posix()}",
            "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", f"-DNOVA_DESKTOP_NATIVE_ONLY={'ON' if native else 'OFF'}",
            f"--graphviz={build / 'links.dot'}")
        resolved = (build / "packages.txt").read_text("utf-8").splitlines()
        archives = ["language" if native else "coreclr", "language", "runtime", "halo"]
        require([Path(p).resolve() for p in resolved[:-1]] == [sdk / f"lib/nova_{s}.lib" for s in archives]
                and resolved[-1] == build_id, "unexpected SDK inputs")
        run(name + "-build", "cmake", "--build", build, "--parallel", "2")
        commands = run(name + "-commands", "ninja", "-C", build, "-t", "commands")
        require(all(normalized(str(p)) + "/" not in normalized(commands) for p in (repo, prefix)),
                "consumer build uses source checkout or provider inputs")
        mapping = (build / (name + ".map")).read_text("utf-8", errors="replace").casefold()
        require(all("nova_" + lib in mapping for lib in archives), "missing linked provider")
        require(("nova_coreclr" in mapping) == (not native), "adapter isolation failed")
        imports = run(name + "-imports", "dumpbin", "/imports", build / (name + ".exe"))
        require(not re.search(r"(?i)\b(?:coreclr|hostfxr|hostpolicy|mscoree|d3d12|dxgi)\.dll\b", imports),
                "unexpected VM or graphics import")
        if native:
            continue
        wrappers = ("Nova.Language.g.cs", "Nova.Language.cs", "manifest.json")
        require(inventory(build / "sdk") == {s: digest(prefix / "share/NovaLanguage" / s) for s in wrappers},
                "wrong managed SDK")
        run("managed-game", details["dotnet"], "build", source / "Desktop.csproj", "-c", "Release", "-m:1",
            "--configfile", work / "NuGet.Config", "--disable-build-servers", "-p:UseSharedCompilation=false",
            f"-p:NovaSdkDir={build / 'sdk'}", "-o", work / "app")
    require(sdk_files == inventory(prefix), "provider drift")
    require(original == {name: digest(SOURCE / name) for name in original}, "consumer sources changed")
    artifacts = {name: digest(work / name) for name in (
        "native/native.exe", "native/native.map", "managed/managed.exe", "managed/managed.map",
        "app/Desktop.dll", "app/Desktop.pdb", "app/Desktop.runtimeconfig.json", "app/Desktop.deps.json")}
    write_json(work / "artifacts.json", artifacts)
    write_json(work / "summary.json", {"buildId": build_id, "source": digest(work / "sources.json"),
               "sdk": digest(work / "inputs.json"), "runtime": digest(work / "runtime.json"),
               "artifacts": digest(work / "artifacts.json")})
    print(build_id, digest(work / "summary.json"))


if __name__ == "__main__":
    main()
