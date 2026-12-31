"""Build and run one two-type project against fresh NovaModules and NovaMetadata packages."""

import argparse
from copy import deepcopy
import json
from pathlib import Path
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE.parents[1] / "embed"))
from run_isolated import Run, digest, inventory, require, write_json


def make_project(folder):
    for name in ("CMakeLists.txt", "badge.cpp", "game.cpp", "tool.cpp"):
        shutil.copy2(HERE / name, folder)
    for name in ("history.json", "halo_impl.hpp", "halo_impl.cpp"):
        shutil.copy2(HERE.parent / name, folder)
    project = json.loads((HERE.parent / "halo.json").read_text(encoding="utf-8"))
    references = json.loads((HERE.parent / "references.json").read_text(encoding="utf-8"))
    project["modules"].append("Marks")
    project["definitions"].append({"name": "Marks", "private": ["Glow"], "public": ["RuntimeCore"]})
    guid = "a001002003004006"
    project["types"].append({
        "guid": guid, "name": "Badge", "provider": "Marks",
        "ownership": "Caller owns the input and output values", "thread": "Synchronous on caller",
        "capabilities": ["Texture"], "retired": [],
        "fields": [{"id": 1, "name": "texture", "type": "Texture", "required": True,
                    "direction": "inout", "unit": "asset", "permissions": ["create", "prefab", "read"]}],
        "methods": [{"id": 1, "name": "copy", "phase": "active",
                     "parameters": ["const Definition&", "Definition&"],
                     "effect": "Copy the validated badge", "failure": "Leave output unchanged"}],
    })
    references.append({"source": "badge.json", "field": "icon", "guid": guid,
                       "name": "Badge", "members": ["texture"]})
    write_json(folder / "project.json", project)
    write_json(folder / "references.json", references)
    duplicate = deepcopy(project)
    duplicate["types"][1]["guid"] = duplicate["types"][0]["guid"]
    write_json(folder / "duplicate.json", duplicate)
    project["modules"].remove("Marks")
    write_json(folder / "removed.json", project)
    project["definitions"].pop()
    project["types"].pop()
    write_json(folder / "deleted.json", project)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, help="Absolute VS 2022 installation path if absent from vswhere")
    args = parser.parse_args()
    out = args.out.resolve()
    require(not out.is_relative_to(ROOT), "use a fresh directory outside the checkout")
    out.mkdir(parents=True, exist_ok=False)
    run = Run(out, vs_root=args.vs_root)
    sdk = out / "sdk"
    project = out / "project"
    project.mkdir()
    make_project(project)
    build = out / "build"
    generated = build / "generated"
    config = ["-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release"]
    files = [HERE / "run_multiple.py", HERE.parents[1] / "embed/run_isolated.py",
             HERE.parent / "halo.json", HERE.parent / "references.json",
             ROOT / "tools/binding_generator/library_metadata.py", ROOT / "engine/bridges/registration/generate.py"]
    for package in ("extension", "reflection"):
        files.extend((ROOT / "engine" / package / "package").glob("*.*"))
    sources = {p.relative_to(ROOT).as_posix(): digest(p) for p in files}
    for package in ("extension", "reflection"):
        flags = ["-DNOVA_BUILD_SERVICES=OFF"] if package == "extension" else []
        run(package, "cmake", "-S", ROOT / "engine" / package / "package", "-B", out / package, *config, *flags)
        run(package + "-install", "cmake", "--install", out / package, "--prefix", sdk)

    run("configure", "cmake", "-S", project, "-B", build, *config, f"-DPython3_EXECUTABLE={sys.executable}",
        f"-DNovaModules_DIR={sdk / 'lib/cmake/NovaModules'}", f"-DNovaMetadata_DIR={sdk / 'lib/cmake/NovaMetadata'}")
    baseline = inventory(generated)
    generator = sdk / "share/NovaMetadata/library_metadata.py"
    registration = sdk / "share/NovaModules/generate.py"
    require(digest(generator) == sources["tools/binding_generator/library_metadata.py"]
            and digest(registration) == sources["engine/bridges/registration/generate.py"], "generator mismatch")
    inputs = ["--registration", registration, "--platform", "windows", "--history", project / "history.json",
              "--references", project / "references.json", "--out", generated]
    for case, expected, details in (
        ("duplicate", "duplicate TypeGUID", ("Glow", "Marks")),
        ("removed", "badge.json/icon", ("Badge", "a001002003004006", "Marks")),
        ("deleted", "badge.json/icon", ("Badge", "a001002003004006", "declared by []")),
    ):
        message = run(case, sys.executable, "-I", "-S", "-B", generator, *inputs,
                      "--project", project / (case + ".json"), expected_error=expected)
        require(all(detail in message for detail in details), message)
        require(inventory(generated) == baseline, f"{case} changed prior artifacts")
        run(case + "-restore", sys.executable, "-I", "-S", "-B", generator, *inputs, "--project", project / "project.json")
        require(inventory(generated) == baseline, f"{case} recovery differs")

    for role in ("tool", "game"):
        plan = json.loads((generated / role / "plan.json").read_text(encoding="utf-8"))
        require([t["name"] for t in plan["types"]] == ["Halo", "Badge"], "wrong type order")
        require(plan["modules"].count("RuntimeCore") == 1 and plan["modules"].count("Glow") == 1,
                "shared dependencies were not deduplicated")
        require(("ImportHelpers" in plan["modules"]) == (role == "tool"), "tool-only dependency mismatch")

    run("compile", "cmake", "--build", build, "--parallel", "2", "--verbose")
    tests = run("ctest", "ctest", "--test-dir", build, "-V", "--no-tests=error")
    require("100% tests passed" in tests and "out of 3" in tests, "unexpected CTest result")
    products = {}
    for target in ("multiple_tool", "glow_first", "marks_first"):
        require(f": {target} " in tests, f"test missing: {target}")
        symbols = (build / (target + ".map")).read_text(encoding="utf-8", errors="replace")
        require(symbols.count(" ?SelectedTypes@modules@nova@@") == 1, f"{target} registry count")
        for kind in ("Halo", "Badge"):
            require((f"k{kind}Importer" in symbols) == (target == "multiple_tool"), f"{target} importer")
            require((f"k{kind}Factory" in symbols) == (target != "multiple_tool"), f"{target} factory")
        products[target] = digest(build / (target + ".exe"))
    write_json(out / "summary.json", {"ctest": "3/3", "products": products, "generated": baseline,
                                      "project": inventory(project), "sdk": inventory(sdk),
                                      "sources": sources})


if __name__ == "__main__":
    main()
