"""Build the Windows x64 Release providers together in a fresh, external prefix."""
import argparse
import json
from pathlib import Path
import re
import shutil
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    work = args.work.resolve()
    repo = args.repo.resolve(strict=True)
    sys.path.insert(0, str(repo / "tests/library"))
    from embed.run_isolated import Run, digest, inventory, require, write_json

    require(args.work.is_absolute() and not work.is_relative_to(repo), "external work directory required")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run.env.update(PYTHONDONTWRITEBYTECODE="1", DOTNET_CLI_TELEMETRY_OPTOUT="1",
                   DOTNET_NOLOGO="1", DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true",
                   DOTNET_CLI_HOME=str(work / "home"))
    dotnet = Path(shutil.which("dotnet") or "dotnet.exe").resolve(strict=True)
    versions = re.findall(r"^Microsoft\.NETCore\.App (10\.0\.[0-9]+) ", run("runtimes", dotnet, "--list-runtimes"), re.M)
    require(versions, "expected .NET 10 runtime")
    version = max(versions, key=lambda v: int(v.rsplit(".", 1)[1]))
    pack = dotnet.parent / "packs/Microsoft.NETCore.App.Host.win-x64" / version / "runtimes/win-x64/native"
    require((pack / "hostfxr.h").is_file(), f"missing host pack in {pack}")
    provider_dirs = ("cmake/library", "engine/library", "engine/scripting/language", "sdk/csharp",
                     "engine/extension/public", "engine/reflection/public", "engine/modules/coreclr")
    provider_files = ("tools/binding_generator/library_metadata.py", "engine/bridges/registration/generate.py",
                      "tests/library/embed/run_isolated.py", "cmake/NovaMsvcIncludes.cmake")
    files = [p for directory in provider_dirs for p in (repo / directory).rglob("*")
             if p.is_file() and "__pycache__" not in p.parts]
    files += [repo / p for p in provider_files]
    files += [p for p in (repo / "tests/library/metadata").iterdir() if p.is_file()]
    snapshot = work / "provider_source"
    sources = {p.relative_to(repo).as_posix(): digest(p) for p in sorted(files)}
    write_json(work / "inputs.json", sources)
    for name, sha in sources.items():
        dest = snapshot / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(repo / name, dest)
        require(digest(dest) == sha, f"changed input {name}")
    run("cmake-version", "cmake", "--version")
    run("cl-version", "cl")
    prefix = work / "installed"
    for package, source in (("Runtime", "cmake/library"), ("Halo", "tests/library/metadata"),
                            ("Language", "engine/scripting/language"), ("CoreClr", "engine/modules/coreclr")):
        build = work / package
        options = []
        if package in ("Halo", "Language"):
            options += [f"-DPython3_EXECUTABLE={sys.executable}"]
        if package == "CoreClr":
            options += [f"-DHOSTFXR_INCLUDE={pack.as_posix()}"]
        run(f"{package}-configure", "cmake", "-S", snapshot / source, "-B", build, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_INSTALL_PREFIX={prefix.as_posix()}",
            f"-DCMAKE_PREFIX_PATH={prefix.as_posix()}", "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
            "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", *options)
        run(f"{package}-build", "cmake", "--build", build, "--parallel", "2")
        if package == "Halo":
            run("halo-tests", "ctest", "--test-dir", build, "--output-on-failure", "-j", "1")
        run(f"{package}-install", "cmake", "--install", build)
    manifest = json.loads((prefix / "share/NovaLanguage/manifest.json").read_text(encoding="utf-8"))
    require(all(digest(repo / n) == sha == digest(snapshot / n) for n, sha in sources.items()),
            "provider sources changed")
    write_json(work / "packages.json", inventory(prefix))
    write_json(work / "summary.json", {"platform": manifest["platform"], "id": manifest["buildId"],
               "source": digest(work / "inputs.json"), "packages": digest(work / "packages.json"),
               "hostPack": str(pack), "sdkBuilder": digest(Path(__file__))})
    print(manifest["buildId"], digest(work / "summary.json"))


if __name__ == "__main__":
    main()
