"""RFUI-01 against installed headers, C bridge and optional C# SDK.

Run on Windows x64 with a fresh absolute --out outside the checkout. Supply
--vs-root for an unregistered VS 2022 installation and, for a full check,
--types pointing to RFTYPE-03 full/types.json and --dotnet pointing to .NET 10.
Use --native-only to omit the .NET build and execution explicitly.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import platform
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
SCANNER = ROOT / "scripts/library/check_lib_stl.py"
LIB = ROOT / "engine/ui/library"


def require(condition, reason):
    if not condition:
        raise RuntimeError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def write(path, value):
    path.write_text(json.dumps(value, sort_keys=True, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def read(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def inputs(types):
    files = [
        SCANNER, ROOT / "tests/library/embed/run_isolated.py",
        ROOT / "tools/project_builder/nova_builder/cmake_work.py",
        ROOT / "tools/project_builder/nova_builder/__init__.py",
        *(HERE / name for name in ("run.py", "install.py", "CMakeLists.txt", "cases.hpp",
                                   "oracle.py", "text.cpp", "main.cpp")),
        *(LIB / name for name in ("CMakeLists.txt", "NovaUiLayoutConfig.cmake.in",
                                  "public/nova/ui_layout.hpp", "public/nova/ui_layout.h",
                                  "public/nova/ui_win32_text.hpp", "src/layout.cpp", "src/session.cpp",
                                  "src/win32_text.cpp", "src/binding.cpp")),
    ]
    declarations = {}
    if types:
        files += [
            *(ROOT / "sdk/presentation/ui" / name for name in ("Nova.Ui.cs", "Nova.Ui.props", "install.py")),
            *(HERE / "binding" / name for name in ("Binding.csproj", "Program.cs", "test_install.py", "run.py")),
            *(ROOT / "engine/asset/preview" / name for name in (
                "install.py", "Nova.Assets.props", "SourceStore.cs", "SourceIdentity.cs", "FieldCatalog.cs",
                "AssetReader.cs", "AssetGraph.cs", "PackReader.cs")),
            ROOT / "engine/bridges/resources/PreviewLoader.cs",
            ROOT / "engine/reflection/managed/Nova.Declarations.cs",
            ROOT / "tests/authoring/fixture_project/assets_src/hero.png",
            *(HERE.parent / name for name in ("load/prepare.py", "load/install/Reader.csproj", "types/Health.cs",
                                              "types/Sprite.cs", "data/card_fixture.py")),
        ]
        declarations = {p.name: digest(p) for p in (types, types.with_name("Nova.Types.g.cs"))}
    return dict(repo={p.relative_to(ROOT).as_posix(): digest(p) for p in files}, declarations=declarations)


def execute(out, label, script, *args):
    argv = [str(a) for a in (sys.executable, "-B", "-X", "utf8", script, *args)]
    log = out / f"{label}.log"
    print(label, flush=True)
    with log.open("wb") as stream:
        result = subprocess.run(argv, cwd=out, stdout=stream, stderr=subprocess.STDOUT, timeout=600)
    with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
        stream.write(json.dumps(dict(argv=argv, exit=result.returncode, log=log.name, sha256=digest(log))) + "\n")
    require(result.returncode == 0, f"{label} failed, see {log}")
    return log


def native(out, vs_root):
    check = read(execute(out, "stl", SCANNER, "--root", ROOT, "--target", "engine/ui/library",
                         "--target", "tests/refactor/ui", "--json"))
    require(check["ok"] and check["files_scanned"] >= 10, "incomplete native audit")
    unit = out / "native"
    execute(out, "install", HERE / "install.py", "--out", unit, *(("--vs-root", vs_root) if vs_root else ()))
    installation = read(unit / "install.json")
    require(not installation["smokeOnly"] and set(installation["variants"]) == {"lean", "full", "bridge"},
            "missing installation variant")
    exe = unit / "bin/ui_cases.exe"
    oracle = out / "oracle"
    execute(out, "cases", HERE / "oracle.py", "--exe", exe, "--out", oracle)
    observed = read(oracle / "summary.json")
    require(observed["records"] == 85 and observed["binarySha256"] == digest(exe), "consumer mismatch")
    require((unit / "cases.jsonl").read_bytes().splitlines() == (oracle / "events.jsonl").read_bytes().splitlines(),
            "different observations after relocation")
    text = read(unit / "text.json")
    require(text["recovered"] and text["fallbacks"] > 0 and text["directFallbacks"] == 0 and
            text["wrapLines"] > 1 and text["scaledWidth"] > text["width"], "incomplete DirectWrite results")
    bridge = unit / "sdk/bin/NovaUiBinding.dll"
    require(installation["variants"]["full"]["files"]["bin/NovaUiBinding.dll"] == digest(bridge),
            "installed bridge changed")
    return dict(install=digest(unit / "install.json"), stl=check["surface_counts"],
                events=observed["eventsSha256"], records=observed["records"], text=text, bridge=digest(bridge))


def managed(out, dotnet, types, bridge_pin):
    package = out / "package"
    app = out / "app"
    common = ("--dotnet", dotnet, "--types", types)
    bridge = out / "native/sdk/bin/NovaUiBinding.dll"
    execute(out, "assemblies", HERE / "binding/test_install.py", "--out", package, *common)
    producer = read(package / "summary.json")
    require(producer["controls"] and len(producer["rejected"]) >= 9, "missing negative package tests")
    execute(out, "consumer", HERE / "binding/run.py", "--out", app, *common, "--native", bridge)
    result = read(app / "summary.json")
    require(result["task"] == "RFUI-01-SDK" and result["passed"], "missing real bridge results")
    require(digest(bridge) == bridge_pin == result["files"][bridge.name], "different native bridge deployed")
    require(all(result["files"].get(key) == pin for key, pin in producer["files"].items()),
            "managed assemblies differ between relocated consumers")
    return dict(dotnet=producer["dotnet"], package=digest(package / "summary.json"),
                assemblies=producer["files"], rejected=producer["rejected"],
                app=digest(app / "summary.json"), report=result["report"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--native-only", action="store_true")
    parser.add_argument("--dotnet", type=Path)
    parser.add_argument("--types", type=Path)
    args = parser.parse_args()
    require(os.name == "nt" and sys.version_info >= (3, 11), "requires Windows and Python 3.11+")
    out = args.out.resolve()
    require(args.out.is_absolute() and not os.path.lexists(args.out) and not out.is_relative_to(ROOT),
            "use a new absolute directory outside this checkout")
    types = None
    if not args.native_only:
        if not args.dotnet or not args.types:
            parser.error("--dotnet and --types are required for the full application test")
        types = args.types.resolve(strict=True)
        dotnet = args.dotnet.resolve(strict=True)
        require(not any(out.is_relative_to(p.parent) for p in (types, dotnet)), "output overlaps tool or catalog")
    pins = inputs(types)
    out.mkdir(parents=True)
    write(out / "inputs.json", pins)
    report = dict(task="RFUI-01", platform=platform.platform(), architecture=platform.machine(), python=sys.version,
                  nativeOnly=args.native_only, inputs=digest(out / "inputs.json"),
                  presentation="host receipts only", native=native(out, args.vs_root))
    if not args.native_only:
        report["managed"] = managed(out, dotnet, types, report["native"]["bridge"])
    require(inputs(types) == pins, "source or catalog changed during acceptance")
    report["commands"] = digest(out / "commands.jsonl")
    write(out / "summary.json", report)
    print("RFUI-01", "native only" if args.native_only else "full", out / "summary.json", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
