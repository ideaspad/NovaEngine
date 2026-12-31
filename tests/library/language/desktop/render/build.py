"""Build four project consumers. This script never starts a game or opens a window."""
import argparse
import json
from pathlib import Path
import shutil
import sys


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--prepared", type=Path, required=True)
    parser.add_argument("--data", type=Path, required=True, help="The data directory with argv.json and out/")
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="absolute VS 2022 installation root instead of vswhere")
    args = parser.parse_args()
    repo = args.repo.resolve(strict=True)
    inputs = args.prepared.resolve(strict=True)
    data = args.data.resolve(strict=True)
    work = args.work.resolve()
    here = Path(__file__).resolve().parent
    sys.path.insert(0, str(repo / "tests/library"))
    from embed.run_isolated import Run, digest, inventory, normalized, require, write_json
    from language.coreclr.run_coreclr import runtime

    require(args.work.is_absolute() and all(not work.is_relative_to(p) for p in (repo, inputs, data, here)),
            "fresh external build directory required")
    work.mkdir(parents=True, exist_ok=False)
    run = Run(work, vs_root=args.vs_root)
    run.env.update(DOTNET_PROCESSOR_COUNT="2")
    engine = runtime(run)
    receipt = read(inputs / "receipt.json")
    require(digest(work / "runtime.json") == receipt["runtime"], "wrong toolchain")
    require(digest(inputs / "packages.json") == receipt["sdk"], "SDK inventory changed")
    sdk = work / "relocated SDK"
    shutil.copytree(inputs / "installed", sdk)
    expected = read(inputs / "packages.json")
    require(inventory(sdk) == expected == inventory(inputs / "installed"), "SDK drift")
    source = work / "consumer"
    (source / "project").mkdir(parents=True)
    files = {here / name: name for name in ("host.cpp", "native.cpp", "CMakeLists.txt", "Game.cs", "Desktop.csproj")}
    files.update({repo / "tests/library/resources/project" / p: "project/" + p for p in ("io.cpp", "io.hpp")})
    for path, name in files.items():
        shutil.copyfile(path, source / name)
    original = inventory(source)
    write_json(work / "sources.json", original)
    require(digest(data / "argv.json") == read(data / "summary.json")["argv"], "wrong data")
    row = read(data / "argv.json")["s/windows/v05"]
    require(len(row) == 6 and row[:4] == ["s/windows/v05", "windows", "shipping", "3"], "wrong V05 target")
    shutil.copytree(data / "out/s/windows/v05", work / "pack")
    delivery = read(work / "pack/delivery.json")
    require(digest(work / "pack/delivery.json") == row[-1] and delivery["compatibility"] == row[-2] and
            digest(work / "pack/catalog.json") == delivery["contentRevision"], "V05 delivery mismatch")
    for key, pack in delivery["packs"].items():
        require(pack["file"] == key + ".pack" and digest(work / "pack" / pack["file"]) == pack["sha256"],
                "pack changed")
    write_json(work / "input.json", {"row": row, "files": inventory(work / "pack"),
               "revision": delivery["contentRevision"], "contentBuild": delivery["buildId"]})
    packages = {"Graphics": "graphics/ship", "World": "world", "Resources": "resources", "Runtime": "runtime",
                "Halo": "ship", "Language": "language", "CoreClr": "coreclr"}
    locations = [f"-DNova{k}_DIR={sdk.as_posix()}/{v}/lib/cmake/Nova{k}" for k, v in packages.items()]
    out = work / "bin"
    run("configure", "cmake", "-S", source, "-B", out, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON", *locations, f"--graphviz={out / 'links.dot'}")
    resolved = (out / "packages.txt").read_text("utf-8").splitlines()
    package_paths = [sdk / folder / "lib" / ("nova_" + name.lower() + ".lib") for name, folder in packages.items()]
    package_paths.insert(1, sdk / "resources/lib/nova_world_resources.lib")
    require([Path(line).resolve() for line in resolved[:-1]] == package_paths, "import path mismatch")
    manifest = read(out / "sdk/manifest.json")
    require(manifest["buildId"] == resolved[-1] and manifest["platform"] == "windows" and
            manifest["callConvention"] == "cdecl", "language SDK mismatch")
    require(inventory(out / "sdk") == inventory(sdk / "language/share/NovaLanguage"), "SDK source changed")
    run("build", "cmake", "--build", out, "--parallel", "2")
    commands = normalized(run("commands", "ninja", "-C", out, "-t", "commands"))
    require(all(normalized(str(path)) + "/" not in commands for path in (repo, inputs, here)), "uninstalled input")
    outputs = {}
    for mode in ("cpu", "d3d"):
        for lang in ("native", "managed"):
            target = mode + "_" + lang
            mapping = (out / (target + ".map")).read_text("utf-8", errors="replace").lower()
            imports = run(target + "-imports", "dumpbin", "/imports", out / (target + ".exe")).lower()
            require(all("nova_" + name in mapping for name in ("world", "resources", "runtime", "language", "halo")),
                    "missing linked provider")
            require(("nova_coreclr" in mapping) == (lang == "managed"), "adapter mismatch")
            require(("nova_graphics" in mapping) == (mode == "d3d"), "graphics mismatch")
            require(("d3d12.dll" in imports) == (mode == "d3d"), "unexpected D3D12 imports")
            require("coreclr.dll" not in imports and "hostfxr.dll" not in imports, "unexpected static VM import")
            for ext in (".exe", ".map"):
                outputs[f"bin/{target}{ext}"] = digest(out / (target + ext))
    for variant in ("baseline", "edited"):
        project = work / "projects" / variant
        project.mkdir(parents=True)
        shutil.copyfile(source / "Desktop.csproj", project / "Desktop.csproj")
        content = (source / "Game.cs").read_bytes()
        before = b"const float TargetOpacity = 0.25f;"
        require(content.count(before) == 1, "ambiguous constant edit")
        if variant == "edited":
            content = content.replace(before, b"const float TargetOpacity = 0.50f;")
        (project / "Game.cs").write_bytes(content)
        destination = work / variant
        run(variant, engine["dotnet"], "build", project / "Desktop.csproj", "-c", "Release", "-m:1",
            "--configfile", work / "NuGet.Config", "--disable-build-servers", "-p:UseSharedCompilation=false",
            f"-p:NovaSdkDir={out / 'sdk'}", "-o", destination)
        outputs[f"projects/{variant}/Game.cs"] = digest(project / "Game.cs")
        outputs.update({variant + "/" + name: sha for name, sha in inventory(destination).items()})
    require(outputs["baseline/Desktop.dll"] != outputs["edited/Desktop.dll"], "assembly did not change")
    require(inventory(sdk) == expected and inventory(source) == original and
            all(digest(path) == original[name] for path, name in files.items()), "source or SDK drift")
    write_json(work / "artifacts.json", outputs)
    write_json(work / "summary.json", {"buildId": resolved[-1], "sdk": receipt["sdk"],
               "receipts": {name: digest(work / name) for name in ("artifacts.json", "sources.json", "input.json",
                            "runtime.json", "commands.jsonl")}, "script": digest(Path(__file__)), "executed": False})
    print(digest(work / "summary.json"), flush=True)


if __name__ == "__main__":
    main()
