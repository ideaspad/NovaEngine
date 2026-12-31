"""Relocate UI control packages and run installed consumers on Windows x64.

Use --out <fresh absolute directory> --vs-root <VS 2022>. The complete build
also produces bin/ui_windows.exe for the separate private-window test. With
--smoke-only, build just the controls, text and C binding without IME fixtures.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("ui_layout_install", HERE.parent / "install.py")
layout = importlib.util.module_from_spec(spec)
spec.loader.exec_module(layout)
require, inventory, digest = layout.require, layout.inventory, layout.digest
CONTROLS = ("CMakeLists.txt", "NovaUiLayoutConfig.cmake.in", "public/nova/ui_layout.hpp",
            "src/layout.cpp", "src/session.cpp", "public/nova/ui_controls.hpp", "src/controls.cpp")
BINDING = ("public/nova/ui_layout.h", "src/binding.cpp", "public/nova/ui_controls.h", "src/controls_binding.inl")
TEXT = ("public/nova/ui_win32_text.hpp", "src/win32_text.cpp")
IME = ("public/nova/ui_win32_ime.hpp", "src/win32_ime.cpp")


def verify_package(run, tag, sdk, text, binding, ime):
    expected = {"include/nova/ui_layout.hpp", "lib/nova_ui_layout.lib",
                "include/nova/ui_controls.hpp", "lib/nova_ui_controls.lib"}
    expected.update("lib/cmake/NovaUiLayout/NovaUiLayout" + name + ".cmake"
                    for name in ("Config", "ConfigVersion", "Targets", "Targets-release"))
    if ime:
        expected.update(("include/nova/ui_win32_ime.hpp", "lib/nova_ui_ime_win32.lib"))
    if text:
        expected.update(("include/nova/ui_win32_text.hpp", "lib/nova_ui_text_win32.lib"))
    if binding:
        expected.update(("include/nova/ui_layout.h", "include/nova/ui_controls.h", "lib/NovaUiBinding.lib",
                         "bin/NovaUiBinding.dll"))
    files = inventory(sdk)
    require(set(files) == expected, f"{tag} package difference: {set(files) ^ expected}")
    for name in files:
        if name.startswith("include/"):
            require(files[name] == digest(layout.LIB / "public" / name[8:]), f"changed header {name}")
        if name.endswith(".cmake"):
            content = layout.normalized((sdk / name).read_text(encoding="utf-8"))
            require(all(layout.normalized(str(root)) not in content for root in (run.work, layout.ROOT)),
                    f"hardcoded prefix: {name}")
    symbols = run(tag + "-symbols", "dumpbin", "/symbols", sdk / "lib/nova_ui_controls.lib")
    require("Keyboard@Controls" in symbols and not re.search(
        r"MeasureDirectWrite|ImmGetContext|RmlUi|Runtime2D|D3D12|CoreCLR|nova_ui_create", symbols, re.I),
        "unexpected controls archive")
    imports = {}
    if binding:
        dll = sdk / "bin/NovaUiBinding.dll"
        imports[dll.name] = layout.libraries(run, tag + "-dll-imports", dll, text=text)
        output = run(tag + "-dll-exports", "dumpbin", "/exports", dll)
        exports = re.findall(r"^ *\d+ +[0-9A-F]+ +[0-9A-F]{8} +(\S+)", output, re.I | re.M)
        required = layout.EXPORTS | {"nova_ui_controls_batch", "nova_ui_controls_read"}
        require(len(exports) == len(required) and set(exports) == required, f"bridge exports: {exports}")
    return files, imports


def consumer(run, tag, sdk, options, inputs, imports, *, cases, bridge, ime):
    base = sdk.parent
    source, build, output = base / "consumer", base / "build", base / "bin"
    units = {"controls.cpp": "ui_controls.hpp"}
    sources = ["CMakeLists.txt"]
    programs = ["check_controls"]
    if bridge:
        units["check.c"] = "ui_controls.h"
        programs.append("check_controls_c")
    if cases:
        sources.extend(("main.cpp", "cases.hpp"))
        units["main.cpp"] = "ui_controls.hpp"
        programs.append("ui_controls_cases")
    if cases and bridge:
        sources.append("bridge.c")
        units["bridge.c"] = "ui_controls.h"
        programs.append("ui_controls_bridge")
    if ime:
        sources.append("windows.cpp")
        units.update({"ime.cpp": "ui_win32_ime.hpp", "windows.cpp": "ui_win32_ime.hpp"})
        programs.extend(("check_ime", "ui_windows"))
    layout.stage(HERE, sources, source, inputs)
    run(tag + "-import", "cmake", "-S", source, "-B", build, *layout.COMMON, *options,
        f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_FIND_ROOT_PATH={sdk}",
        "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY", "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF",
        f"-DCMAKE_RUNTIME_OUTPUT_DIRECTORY={output}", f"-DUI_Binding={int(bridge)}",
        f"-DUI_ImeWin32={int(ime)}", f"-DUI_CASES={int(cases)}", f"-DUI_BRIDGE_CASES={int(cases and bridge)}")
    commands = run(tag + "-rebuild", "cmake", "--build", build, "--verbose")
    for path in (sdk / "lib").glob("*.lib"):
        if path.name != "nova_ui_text_win32.lib":
            require(layout.normalized(str(path)) in layout.normalized(commands), f"not linked from SDK: {path}")
    if bridge:
        require(digest(output / "NovaUiBinding.dll") == digest(sdk / "bin/NovaUiBinding.dll"), "wrong bridge")
    headers = layout.audit_includes(run, sdk, build, source, units)
    maps = {}
    for name in programs:
        executable = output / (name + ".exe")
        link_map = build / (name + ".map")
        symbols = link_map.read_text(encoding="utf-8", errors="replace")
        direct = name in ("check_controls", "ui_controls_cases")
        method = name in ("check_ime", "ui_windows")
        indirect = name in ("check_controls_c", "ui_controls_bridge")
        require(("NovaUiBinding:NovaUiBinding.dll" in symbols) == indirect and
                ("nova_ui_ime_win32:" in symbols) == method and "nova_ui_text_win32:" not in symbols,
                f"optional library leak: {name}")
        if direct or indirect:
            require(("nova_ui_controls:" in symbols) == direct and ("nova_ui_layout:" in symbols) == direct,
                    f"wrong controls linkage: {name}")
        maps[name] = digest(link_map)
        if method:
            deps = run(tag + "-" + name + "-imports", "dumpbin", "/dependents", executable)
            deps = re.findall(r"^\s*([\w.-]+\.dll)\s*$", deps, re.I | re.M)
            require("imm32.dll" in {s.lower() for s in deps} and not any(
                re.match("DWrite|NovaUiBinding|CoreCLR|RmlUi|D3D12", s, re.I) for s in deps), f"IME imports: {deps}")
        else:
            deps = layout.libraries(run, tag + "-" + name + "-imports", executable, bridge=indirect)
        imports[executable.name] = deps
        # Windows IME events require a separate, explicitly scheduled session.
        if name == "ui_windows":
            continue
        label = tag + "-" + name
        result = run(label, executable)
        if name == "ui_controls_cases":
            rows = [json.loads(line) for line in result.splitlines()]
            require(rows and all(type(row) is list for row in rows), "invalid cases JSONL")
            shutil.copyfile(run.logs / (label + ".log"), base / "cases.jsonl")
        if name == "ui_controls_bridge":
            report = json.loads(result)
            require(report["abi"] == 1 and report["checks"] >= 20 and report["status"] == "pass",
                    f"control bridge rejected: {report}")
            shutil.copyfile(run.logs / (label + ".log"), base / "bridge.json")
    return dict(includes=headers, maps=maps, imports=imports, programs=inventory(output))


def variant(run, inputs, tag, *, text=False, bridge=False, ime=False, cases=False):
    base = run.work if tag == "full" else run.work / tag
    producer = base / "provider"
    src, build = producer / "src", producer / "build"
    sdk, original = base / "sdk", base / "initial"
    sources = CONTROLS + (BINDING if bridge else ()) + (IME if ime else ()) + (TEXT if text else ())
    layout.stage(layout.LIB, sources, src, inputs)
    run(tag + "-configure", "cmake", "-S", src, "-B", build, *layout.COMMON, "-DNOVA_UI_CONTROLS=ON",
        f"-DNOVA_UI_BINDING={int(bridge)}", f"-DNOVA_UI_IME_WIN32={int(ime)}", f"-DNOVA_UI_TEXT_WIN32={int(text)}")
    run(tag + "-compile", "cmake", "--build", build, "--verbose")
    run(tag + "-install", "cmake", "--install", build, "--prefix", original)
    before = inventory(original)
    producer.rename(base / "retired")
    original.rename(sdk)
    files, imports = verify_package(run, tag, sdk, text, bridge, ime)
    require(files == before, "changed package during relocation")
    options = [f"-DUI_TextWin32={int(text)}"]
    if ime:
        options.append(f"-DUI_LEGACY_IMPLIB={run.work / 'legacy/sdk/lib/NovaUiBinding.lib'}")
    result = consumer(run, tag, sdk, options, inputs, imports, cases=cases, bridge=bridge, ime=ime)
    require(inventory(sdk) == files, "consumer modified installed SDK")
    return dict(files=files, **result)


def compatibility(run):
    out = run.work
    old = out / "legacy/bin/check_bridge.exe"
    newer = out / "legacy-against-new/check_legacy.exe"
    newer.parent.mkdir()
    shutil.copyfile(old, newer)
    shutil.copyfile(out / "sdk/bin/NovaUiBinding.dll", newer.parent / "NovaUiBinding.dll")
    require(digest(newer) == digest(old), "legacy consumer changed")
    require(digest(newer.parent / "NovaUiBinding.dll") == digest(out / "sdk/bin/NovaUiBinding.dll"),
            "changed controls bridge")
    run("legacy-exe-with-controls", newer)
    for name, symbol in (("controls", "Keyboard"), ("ime", "PositionWin32Ime"),
                         ("controls_c", "nova_ui_controls_read")):
        log = run("wrong-" + name, "cmake", "--build", out / "build", "--target", "bad_" + name,
                  "--verbose", expected_error=symbol)
        require(re.search(r"LNK(2001|2019)", log), f"{name}: expected link failure")
    run("ime-without-controls", "cmake", "-S", out / "retired/src", "-B", out / "invalid-ime",
        *layout.COMMON, "-DNOVA_UI_IME_WIN32=ON", expected_error="requires Windows and NOVA_UI_CONTROLS")
    for name, prefix, component in (("old-controls", "legacy/sdk", "Controls"),
                                    ("missing-ime", "portable/sdk", "ImeWin32")):
        run(name, "cmake", "-S", out / "consumer", "-B", out / name, *layout.COMMON,
            f"-DNovaUiLayout_DIR={out / prefix / 'lib/cmake/NovaUiLayout'}", f"-DUI_REQUIRE={component}",
            expected_error="Unavailable NovaUiLayout component")
    # A stale header must not make the portable SDK appear to offer the C extension.
    stale = out / "stale"
    shutil.copytree(out / "portable/sdk", stale)
    shutil.copyfile(out / "sdk/include/nova/ui_controls.h", stale / "include/nova/ui_controls.h")
    run("stale-header", "cmake", "-S", out / "consumer", "-B", out / "bad-header", *layout.COMMON,
        f"-DNovaUiLayout_DIR={stale / 'lib/cmake/NovaUiLayout'}",
        expected_error="Unexpected NovaUiLayout control binding header")
    return digest(newer)


def install(out, vs_root, smoke_only=False):
    require(out.is_absolute() and not os.path.lexists(out) and not out.resolve().is_relative_to(layout.ROOT),
            "use a new absolute output directory outside the checkout")
    out = out.resolve()
    out.mkdir(parents=True)
    run = layout.Run(out, vs_root=vs_root)
    run("cmake", "cmake", "--version")
    run("compiler", "cl")
    helper = layout.ROOT / "tools/project_builder/nova_builder"
    scripts = (Path(__file__).resolve(), Path(layout.__file__), layout.ROOT / "tests/library/embed/run_isolated.py",
               helper / "cmake_work.py", helper / "__init__.py")
    inputs = {p.relative_to(layout.ROOT).as_posix(): digest(p) for p in scripts}
    result = dict(task="RFUI-02-INSTALL", smokeOnly=smoke_only, sdk=str(out / "sdk"),
                  inputs=inputs, windowsSession="separate")
    if not smoke_only:
        legacy = layout.install(out / "legacy", vs_root)
        inputs.update(legacy["inputs"])
        result["legacy"] = digest(out / "legacy/install.json")
    result["full"] = variant(run, inputs, "full", text=True, bridge=True, ime=not smoke_only, cases=not smoke_only)
    if not smoke_only:
        result["portable"] = variant(run, inputs, "portable", cases=True)
        result["noText"] = variant(run, inputs, "no-text", bridge=True, cases=True)
        result["events"] = digest(out / "cases.jsonl")
        for tag in ("portable", "no-text"):
            require(digest(out / tag / "cases.jsonl") == result["events"], f"changed control events in {tag}")
        result["legacyConsumer"] = compatibility(run)
    for name, expected in inputs.items():
        require(digest(layout.ROOT / name) == expected, f"changed input {name}")
    result["commands"] = digest(out / "commands.jsonl")
    layout.write_json(out / "install.json", result)
    print("Installed", result["sdk"], digest(out / "install.json"))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--smoke-only", action="store_true")
    install(**vars(parser.parse_args()))
