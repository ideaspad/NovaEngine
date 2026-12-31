"""Rebuild only the language adapter and SDK against one installed Windows graphics prefix."""
import argparse
from pathlib import Path
import shutil
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True, help="The Windows installation tree from the graphics suite")
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    repo = args.repo.resolve(strict=True)
    sdk = args.sdk.resolve(strict=True)
    work = args.work.resolve()
    sys.path.insert(0, str(repo / "tests/library"))
    from embed.run_isolated import Run, digest, inventory, require, write_json
    from language.coreclr.run_coreclr import runtime

    require(args.work.is_absolute() and not work.is_relative_to(repo) and not work.is_relative_to(sdk),
            "use a new external work directory")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run.env.update(DOTNET_PROCESSOR_COUNT="2")
    engine = runtime(run)
    pack = (Path(engine["dotnet"]).parent / "packs/Microsoft.NETCore.App.Host.win-x64" /
            engine["version"] / "runtimes/win-x64/native")
    require((pack / "hostfxr.h").is_file(), "missing hostfxr header")
    providers = ("engine/scripting/language", "engine/modules/coreclr", "sdk/csharp")
    source = work / "source"
    files = {path.relative_to(repo).as_posix(): digest(path) for folder in providers
             for path in sorted((repo / folder).rglob("*")) if path.is_file() and "__pycache__" not in path.parts}
    write_json(work / "providers.json", files)
    for name, sha in files.items():
        target = source / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(repo / name, target)
        require(digest(target) == sha, f"changed source {name}")
    packages = work / "installed"
    names = ("runtime", "ship", "world", "resources", "graphics/ship")
    for name in names:
        before = inventory(sdk / name)
        shutil.copytree(sdk / name, packages / name)
        require(before and inventory(packages / name) == before, f"invalid installation {name}")
    run("cl-version", "cl")
    run("cmake-version", "cmake", "--version")
    for name, src in zip(("language", "coreclr"), providers[:2], strict=True):
        build = work / ("build-" + name)
        options = [f"-DNovaRuntime_DIR={packages.as_posix()}/runtime/lib/cmake/NovaRuntime",
                   f"-DNovaHalo_DIR={packages.as_posix()}/ship/lib/cmake/NovaHalo"]
        if name == "coreclr":
            options += [f"-DHOSTFXR_INCLUDE={pack.as_posix()}",
                        f"-DNovaLanguage_DIR={packages.as_posix()}/language/lib/cmake/NovaLanguage"]
        else:
            options += [f"-DPython3_EXECUTABLE={sys.executable}"]
        run(name + "-configure", "cmake", "-S", source / src, "-B", build, "-G", "Ninja",
            "-DCMAKE_BUILD_TYPE=Release", f"-DCMAKE_INSTALL_PREFIX={(packages / name).as_posix()}",
            "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF", *options)
        run(name + "-build", "cmake", "--build", build, "--parallel", "2")
        run(name + "-install", "cmake", "--install", build)
    require(all(digest(repo / n) == sha == digest(source / n) for n, sha in files.items()), "provider drift")
    require(all(inventory(sdk / name) == inventory(packages / name) for name in names), "package drift")
    write_json(work / "packages.json", inventory(packages))
    write_json(work / "receipt.json", {"input": str(sdk), "script": digest(Path(__file__)),
               "source": digest(work / "providers.json"), "sdk": digest(work / "packages.json"),
               "runtime": digest(work / "runtime.json")})
    print(digest(work / "receipt.json"))


if __name__ == "__main__":
    main()
