"""TEST-010-04: install and relocate the generator, then build an external tool.

Run with --out <new external directory>, Python 3.11+, CMake 3.23+, Ninja
and VS 2022 x64. The tool uses no Runtime SDK or game implementation.
"""

import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
HELPER = ROOT / "tests/library/embed/run_isolated.py"
spec = importlib.util.spec_from_file_location("embed", HELPER)
embed = importlib.util.module_from_spec(spec)
spec.loader.exec_module(embed)
require = embed.require
GENERATOR = "tools/binding_generator/library_metadata.py"
REGISTRATION = "engine/bridges/registration/generate.py"
GUID = "a001002003004005"


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def stage(work):
    source, app = work / "source", work / "project"
    files = {source / name: ROOT / name for name in (
        "engine/extension/package/CMakeLists.txt", "engine/extension/package/NovaModulesConfig.cmake.in",
        "engine/extension/public/nova/modules.hpp", REGISTRATION,
        "engine/reflection/package/CMakeLists.txt", "engine/reflection/package/NovaMetadataConfig.cmake.in",
        "engine/reflection/public/nova/metadata.hpp", GENERATOR)}
    files[app / "CMakeLists.txt"] = HERE / "CMakeLists.txt"
    for name in ("halo.json", "history.json", "references.json", "tool.cpp"):
        files[app / name] = HERE.parent / name
    inputs = {p.relative_to(ROOT).as_posix(): embed.digest(p)
              for p in [*files.values(), HELPER, Path(__file__).resolve()]}
    for dest, src in files.items():
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)
        require(embed.digest(dest) == inputs[src.relative_to(ROOT).as_posix()], f"input changed: {src}")
    embed.write_json(work / "inputs.json", inputs)
    return inputs


def options(*prefixes):
    roots = ";".join(p.as_posix() for p in prefixes)
    return ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
            f"-DCMAKE_PREFIX_PATH={roots}", f"-DCMAKE_FIND_ROOT_PATH={roots}",
            "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY", "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF",
            "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF", "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"]


def install(run, inputs):
    work = run.work
    empty = work / "empty"
    empty.mkdir()
    for name, folder, extra in (("modules", "extension", ["-DNOVA_BUILD_SERVICES=OFF"]),
                                ("metadata", "reflection", [])):
        build = work / "provider" / name
        run(name + "-configure", "cmake", "-S", work / "source/engine" / folder / "package",
            "-B", build, *options(empty), *extra)
        run(name + "-install", "cmake", "--install", build, "--prefix", work / "original" / name)
    original, moved = work / "original", work / "relocated packages"
    inventory = embed.inventory(original)
    for path, name in (("modules/share/NovaModules/generate.py", REGISTRATION),
                       ("metadata/share/NovaMetadata/library_metadata.py", GENERATOR),
                       ("modules/include/nova/modules.hpp", "engine/extension/public/nova/modules.hpp"),
                       ("metadata/include/nova/metadata.hpp", "engine/reflection/public/nova/metadata.hpp")):
        require(inventory[path] == inputs[name], f"wrong installed file: {path}")
    require(not any(p.endswith((".lib", ".cpp", "/runtime.hpp", "/services.hpp")) for p in inventory),
            "unexpected Runtime, services or source dependency")
    embed.write_json(work / "install.json", inventory)
    original.rename(moved)
    for name in ("source", "provider"):
        (work / name).rename(work / ("retired-" + name))
    require(embed.inventory(moved) == inventory, "installation changed during relocation")
    return moved / "metadata", moved / "modules"


def generation(build, development):
    output = build / "generated"
    manifest = read(output / "manifest.json")
    files = embed.inventory(output)
    files.pop("manifest.json")
    require(files == manifest["generated"] and manifest["development"] is development, "manifest mismatch")
    desc = read(output / "description.json")
    require(manifest["digest"] == files["description.json"] and manifest["signature"] == desc["signature"]
            and manifest["version"] == desc["version"], "public identity mismatch")
    plan = read(output / "tool/plan.json")
    require(plan["target"] == "tool" and plan["platform"] == "windows"
            and plan["modules"] == desc["targets"]["tool"] == ["RuntimeCore", "ImportHelpers", "Glow"]
            and len(plan["types"]) == 1 and plan["types"][0]["guid"] == GUID
            and plan["types"][0]["entry"] == "nova::halo::kHaloImporter", plan)
    require(len(desc["types"]) == 1 and desc["types"][0]["guid"] == GUID
            and [f["id"] for f in desc["types"][0]["fields"]] == [1, 2], "unexpected public fields")
    require(("development.json" in files) == development, "wrong inspection profile")
    if development:
        dev = read(output / "development.json")
        require(dev["digest"] == manifest["digest"] and
                [f["id"] for f in dev["types"][0]["fields"]] == [1, 2, 3], "invalid inspection description")
    return manifest


def audit(run, label, build, metadata, modules):
    work = run.work
    output = build / "generated"
    app = work / "project"
    resolved = [Path(line).resolve() for line in (build / "resolved.txt").read_text(encoding="utf-8").splitlines()]
    require(resolved == [metadata / "include", modules / "include",
                         metadata / "share/NovaMetadata/library_metadata.py", modules / "share/NovaModules/generate.py"],
            f"unexpected package resolution: {resolved}")
    db = read(build / "compile_commands.json")
    units = {(Path(row["directory"]) / row["file"]).resolve() for row in db}
    records = [read(p)["Data"] for p in (build / "compiler-inputs").glob("*.json")]
    require(units == {app / "tool.cpp", output / "tool/registry.cpp", output / "tool/halo.cpp"}
            and len(records) == len(db) == 3 and {Path(row["Source"]).resolve() for row in records} == units,
            "unexpected sources or missing dependency records")
    includes = {Path(name).resolve() for record in records for name in record["Includes"]}
    required = {metadata / "include/nova/metadata.hpp", modules / "include/nova/modules.hpp",
                output / "tool/provider.hpp", output / "include/nova/halo.hpp"}
    system = [Path(p).resolve() for p in run.env["INCLUDE"].split(os.pathsep) if p]
    require(required <= includes, f"not compiled from relocated headers: {required - includes}")
    for path in includes - required:
        require(any(path.is_relative_to(root) for root in system), f"unexpected header {path}")
    commands = run(label + "-commands", "ninja", "-C", build, "-t", "commands")
    deps = run(label + "-deps", "ninja", "-C", build, "-t", "deps")
    configs = "".join(p.read_text(encoding="utf-8") for p in metadata.parent.rglob("*.cmake"))
    paths = embed.normalized(commands + deps + configs + (build / "CMakeCache.txt").read_text(encoding="utf-8"))
    for hidden in (ROOT, work / "source", work / "provider", work / "original",
                   work / "retired-source", work / "retired-provider"):
        require(embed.normalized(str(hidden)) + "/" not in paths, f"source or old prefix used: {hidden}")
    exe = build / "halo_authoring.exe"
    symbols = (build / "halo_authoring.map").read_text(encoding="utf-8", errors="replace")
    imports = run(label + "-imports", "dumpbin", "/imports", exe)
    require("SelectedTypes" in symbols and "kHaloImporter" in symbols, "missing tool registration")
    require(not re.search(r"nova_(runtime|services)\.lib|CreateRuntime|ServiceSet|kHaloFactory|"
                          r"Runtime2D|hostfxr|coreclr|daScript|mscoree", symbols + commands + imports, re.I),
            "unexpected runtime or game dependency")
    return {"executable": embed.digest(exe), "compilerRecords": len(records),
            "includes": sorted(str(p) for p in required)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    work = args.out.resolve()
    require(not work.is_relative_to(ROOT), "use a fresh directory outside the repository")
    work.mkdir(parents=True, exist_ok=False)
    inputs = stage(work)
    run = embed.Run(work, vs_root=args.vs_root)
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    run("compiler", "cl")
    metadata, modules = install(run, inputs)
    app = work / "project"
    results = {}

    def consume(label, build, development=False, error=None):
        run(label + "-configure", "cmake", "-S", app, "-B", build, *options(metadata, modules),
            f"-DPython3_EXECUTABLE={sys.executable}", "-DAUTHORING_DEVELOPMENT=" + ("ON" if development else "OFF"),
            expected_error=error)
        if error:
            results[label] = {"expectedError": error}
            return
        manifest = generation(build, development)
        records = build / "compiler-inputs"
        records.mkdir(exist_ok=True)
        run.env["_CL_"] = f'/sourceDependencies "{records}"'
        try:
            run(label + "-build", "cmake", "--build", build, "--parallel", "1", "--verbose")
        finally:
            del run.env["_CL_"]
        check = audit(run, label, build, metadata, modules)
        output = run(label + "-test", "ctest", "--test-dir", build, "-V", "--no-tests=error")
        require(f"tool guid={GUID} field=2 rejected=1.5 accepted=0.25 local_id=7" in output,
                "missing real V03 decoder output")
        results[label] = {**check, "digest": manifest["digest"], "signature": manifest["signature"]}
        return manifest

    shipping, development = work / "shipping", work / "development"
    baseline = consume("shipping", shipping)
    dev = consume("development", development, True)
    require(dev["digest"] == baseline["digest"] and dev["signature"] == baseline["signature"]
            and all(dev["generated"][k] == v for k, v in baseline["generated"].items()), "profile drift")
    require(consume("repeat", shipping) == baseline, "same-source generation changed")
    before = embed.inventory(shipping / "generated")
    declaration = app / "halo.json"
    original = declaration.read_bytes()
    bad = read(declaration)
    bad["types"][0]["fields"][1]["id"] = 1
    embed.write_json(work / "duplicate.json", bad)
    try:
        shutil.copyfile(work / "duplicate.json", declaration)
        consume("duplicate", shipping, error="duplicate field id 1")
        require(embed.inventory(shipping / "generated") == before, "invalid input replaced good output")
    finally:
        declaration.write_bytes(original)
    require(consume("restored", shipping) == baseline, "declaration recovery failed")
    registration = modules / "share/NovaModules/generate.py"
    withheld = work / "withheld.py"
    fresh = work / "recovered"
    registration.rename(withheld)
    try:
        consume("missing-registration", fresh, error="NovaModules_GENERATOR")
        require(not (fresh / "generated").exists(), "missing tool published output")
    finally:
        withheld.rename(registration)
    require(consume("recovered", fresh) == baseline, "registration recovery failed")
    require(embed.inventory(metadata.parent) == read(work / "install.json"), "installed SDK was modified")
    embed.write_json(work / "summary.json", results)
    print("PASS: relocated authoring SDK, two profiles, repeat and two recoveries", baseline["digest"])


if __name__ == "__main__":
    main()
