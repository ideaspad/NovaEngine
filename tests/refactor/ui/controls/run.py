"""RFUI-02 for Windows x64 with RFUI-01 and the original RmlUi adapter."""
import argparse
import importlib.util
import os
from pathlib import Path
import platform
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
spec = importlib.util.spec_from_file_location("ui_acceptance", HERE.parent / "run.py")
layout = importlib.util.module_from_spec(spec)
spec.loader.exec_module(layout)
read, digest, write, require, execute = layout.read, layout.digest, layout.write, layout.require, layout.execute


def inputs(types):
    result = layout.inputs(types)
    files = [
        *(layout.LIB / name for name in ("public/nova/ui_controls.hpp", "public/nova/ui_controls.h",
                                         "public/nova/ui_win32_ime.hpp", "src/controls.cpp",
                                         "src/controls_binding.inl", "src/win32_ime.cpp")),
        *(HERE / name for name in ("run.py", "install.py", "CMakeLists.txt", "main.cpp", "cases.hpp", "oracle.py",
                                   "bridge.c", "windows.cpp", "windows.py", "reference.py")),
        ROOT / "probes/common/baseline.lock.json", ROOT / "tests/library/build/run_web.py",
        ROOT / "tests/ui/test_ui.cpp", ROOT / "engine/ui/CMakeLists.txt",
    ]
    if types:
        files += [*(HERE / "binding" / name for name in ("run.py", "Program.cs", "Controls.csproj")),
                  *(ROOT / "sdk/presentation/ui" / name for name in (
                      "install_controls.py", "Nova.Ui.Controls.cs", "Nova.Ui.Controls.props"))]
    for directory in (ROOT / "engine/ui", ROOT / "tests/ui_window_stack"):
        files += [path for path in directory.rglob("*") if path.is_file()
                  and not path.is_relative_to(layout.LIB)
                  and (path.suffix in {".h", ".hpp", ".cpp"} or path.name == "CMakeLists.txt")]
    result["repo"].update({p.relative_to(ROOT).as_posix(): digest(p) for p in files})
    return result


def installed(out, compiler):
    native = out / "native"
    execute(out, "install", HERE / "install.py", "--out", native, *compiler)
    package = read(native / "install.json")
    require(not package["smokeOnly"] and package["legacyConsumer"], "missing legacy binary")
    execute(out, "cases", HERE / "oracle.py", "--out", out / "cases", "--exe", native / "bin/ui_controls_cases.exe")
    cases = read(out / "cases/summary.json")
    require(cases["records"] >= 147 and cases["eventsSha256"] == package["events"], "control replay mismatch")
    checks = read(native / "bridge.json")
    require(checks["status"] == "pass" and checks["checks"] >= 66
            and checks == read(native / "no-text/bridge.json"), "C ABI mismatch")
    execute(out, "ime", HERE / "windows.py", "--out", out / "ime", "--exe", native / "bin/ui_windows.exe")
    ime = read(out / "ime/summary.json")
    require(ime["exe"] == digest(native / "bin/ui_windows.exe"), "IME binary changed")
    return dict(install=digest(native / "install.json"), records=cases["records"], events=package["events"],
                bridge=checks, ime=ime["record"], windows=digest(out / "ime/summary.json"))


def regress(out, compiler, managed):
    prior = out / "prior"
    execute(out, "layout", HERE.parent / "run.py", "--out", prior, *compiler, *(managed or ["--native-only"]))
    layout_result = read(prior / "summary.json")
    require(layout_result["nativeOnly"] == (not managed) and layout_result["native"]["records"] == 85,
            "incomplete layout regression")
    result = dict(layout=digest(prior / "summary.json"), stl=layout_result["native"]["stl"],
                  events=layout_result["native"]["events"])
    if managed:
        bridge = out / "native/sdk/bin/NovaUiBinding.dll"
        legacy = out / "native/legacy/sdk/bin/NovaUiBinding.dll"
        app = out / "app"
        execute(out, "controls", HERE / "binding/run.py", "--out", app, *managed,
                "--native", bridge, "--layout-native", legacy)
        application = read(app / "summary.json")
        require(application["passed"] and application["files"][bridge.name] == digest(bridge) and
                application["inputs"]["layout"] == digest(legacy), "unexpected control bridge")
        require(application["base"] == layout_result["managed"]["assemblies"], "base SDK drift")
        result.update(app=digest(app / "summary.json"), dotnet=application["dotnet"],
                      report=application["report"], rejected=application["rejected"])
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("out", "rmlui"):
        parser.add_argument("--" + flag, required=True, type=Path)
    for flag in ("vs-root", "dotnet", "types", "toolchain"):
        parser.add_argument("--" + flag, type=Path)
    parser.add_argument("--native-only", action="store_true")
    args = parser.parse_args()
    require(os.name == "nt" and sys.version_info >= (3, 11), "requires Windows and Python 3.11+")
    out = args.out.resolve()
    source = args.rmlui.resolve(strict=True)
    require(args.out.is_absolute() and not os.path.lexists(args.out) and
            not any(out.is_relative_to(p) for p in (ROOT, source)), "use a fresh external output folder")
    types = None
    managed = []
    if not args.native_only:
        if not args.dotnet or not args.types:
            parser.error("supply --dotnet and --types for a managed run")
        types = args.types.resolve(strict=True)
        dotnet = args.dotnet.resolve(strict=True)
        require(not any(out.is_relative_to(p.parent) for p in (types, dotnet)), "output overlaps SDK or catalog")
        managed = ["--dotnet", dotnet, "--types", types]
    compiler = ["--vs-root", args.vs_root.resolve(strict=True)] if args.vs_root else []
    web = ["--toolchain", args.toolchain.resolve(strict=True)] if args.toolchain else []
    pins = inputs(types)
    out.mkdir(parents=True)
    write(out / "inputs.json", pins)
    controls = installed(out, compiler)
    regression = regress(out, compiler, managed)
    reference = out / "reference"
    execute(out, "reference", HERE / "reference.py", "--out", reference, "--rmlui", source, *compiler, *web)
    require(inputs(types) == pins, "source inputs changed during acceptance")
    result = dict(task="RFUI-02", nativeOnly=args.native_only, platform=platform.platform(), python=sys.version,
                  inputs=digest(out / "inputs.json"), commands=digest(out / "commands.jsonl"),
                  native=controls, regression=regression, reference=read(reference / "summary.json"))
    write(out / "summary.json", result)
    print("RFUI-02", "native only" if args.native_only else "full", out / "summary.json", digest(out / "summary.json"))


if __name__ == "__main__":
    main()
