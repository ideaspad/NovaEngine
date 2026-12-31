"""Install standalone NovaUiLayout variants and rebuild consumers after relocation.

python -B tests/refactor/ui/install.py --out <new absolute directory> --vs-root <VS 2022>
Add --smoke-only to stage just the complete C/C++ package without CASES or TEXT fixtures.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
LIB = ROOT / "engine/ui/library"
sys.path.insert(0, str(ROOT / "tests/library/embed"))
try:
    from run_isolated import Run, digest, inventory, normalized, require, write_json
finally:
    sys.path.pop(0)

PROVIDER = ("CMakeLists.txt", "NovaUiLayoutConfig.cmake.in", "public/nova/ui_layout.hpp",
            "public/nova/ui_layout.h", "public/nova/ui_win32_text.hpp", "src/layout.cpp",
            "src/session.cpp", "src/binding.cpp", "src/win32_text.cpp")
EXPORTS = {"nova_ui_" + suffix for suffix in (
    "create", "destroy", "prepare", "present", "snapshot", "hit_test", "focus", "focused", "invalidate")}
COMMON = ("-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_DISABLE_PRECOMPILE_HEADERS=ON",
          "-DCMAKE_UNITY_BUILD=OFF", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON")


def stage(source, files, destination, inputs):
    for name in files:
        path = source / name
        target = destination / name
        key = path.relative_to(ROOT).as_posix()
        inputs.setdefault(key, digest(path))
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, target)
        require(digest(target) == inputs[key], f"source changed during build: {key}")


def audit_includes(run, sdk, build, source, units):
    records = [json.loads(path.read_text(encoding="utf-8-sig"))["Data"]
               for path in (build / "inputs").glob("*.json")]
    require(len(records) == len(units) and {Path(r["Source"]).name for r in records} == set(units),
            "missing compiler dependency record")
    roots = [Path(path).resolve() for path in run.env["INCLUDE"].split(os.pathsep) if path]
    seen = {}
    for record in records:
        name = Path(record["Source"]).name
        headers = {Path(path).resolve() for path in record["Includes"]}
        for header in headers:
            require(header == source / "cases.hpp" or header.is_relative_to(sdk / "include") or
                    any(header.is_relative_to(root) for root in roots), f"unexpected include: {header}")
        require(sdk / "include/nova" / units[name] in headers, f"{name} missed its installed public header")
        seen[name] = sorted(path.name for path in headers if path.is_relative_to(sdk / "include"))
    return seen


def libraries(run, name, image, *, text=False, bridge=False):
    output = run(name, "dumpbin", "/dependents", image)
    dlls = sorted(re.findall(r"^\s*([\w.-]+\.dll)\s*$", output, re.I | re.M))
    actual = {x.lower() for x in dlls}
    require(actual and ("dwrite.dll" in actual) == text and ("novauibinding.dll" in actual) == bridge,
            f"missing or unexpected optional import in {image}: {dlls}")
    allowed = r"(kernel32|vcruntime[\d_]+|msvcp[\d_]+|api-ms-win-crt-[\w-]+|ucrtbase|dwrite|novauibinding)\.dll"
    require(all(re.fullmatch(allowed, dll) for dll in actual), f"unexpected dependencies: {dlls}")
    return dlls


def check_install(run, tag, sdk, text, binding):
    files = inventory(sdk)
    headers = ["ui_layout.hpp"]
    artifacts = ["lib/nova_ui_layout.lib"]
    if text:
        headers.append("ui_win32_text.hpp")
        artifacts.append("lib/nova_ui_text_win32.lib")
    if binding:
        headers.append("ui_layout.h")
        artifacts += ["lib/NovaUiBinding.lib", "bin/NovaUiBinding.dll"]
    config = "lib/cmake/NovaUiLayout/NovaUiLayout"
    expected = set(artifacts) | {"include/nova/" + h for h in headers} | {
        config + suffix + ".cmake" for suffix in ("Config", "ConfigVersion", "Targets", "Targets-release")}
    require(set(files) == expected, f"{tag} package difference: {set(files) ^ expected}")
    for header in headers:
        require(digest(LIB / "public/nova" / header) == files["include/nova/" + header], "header changed")
    for path in sdk.rglob("*.cmake"):
        content = normalized(path.read_text(encoding="utf-8"))
        require(all(normalized(str(root)) not in content for root in (run.work, ROOT)), f"fixed path in {path}")
    imports = {}
    archive = run(tag + "-layout-symbols", "dumpbin", "/symbols", sdk / "lib/nova_ui_layout.lib")
    require("Focused@Service" in archive and not re.search(
        r"MeasureDirectWrite|DWriteCreateFactory|RmlUi|Runtime2D|GameApplication|CoreCLR|D3D12|nova_ui_create",
        archive, re.I), "layout archive dependencies")
    if binding:
        dll = sdk / "bin/NovaUiBinding.dll"
        imports[dll.name] = libraries(run, tag + "-binding-imports", dll, text=text)
        output = run(tag + "-binding-exports", "dumpbin", "/exports", dll)
        exports = re.findall(r"^ *\d+ +[0-9A-F]+ +[0-9A-F]{8} +(\S+)", output, re.I | re.M)
        require(len(exports) == len(EXPORTS) and set(exports) == EXPORTS, f"bridge exports: {exports}")
    return files, imports


def variant(run, inputs, tag, *, text, binding, cases=False):
    base = run.work if tag == "full" else run.work / tag
    provider = base / "provider"
    src, build = provider / "src", provider / "build"
    sdk, original = base / "sdk", base / "initial"
    stage(LIB, PROVIDER, src, inputs)
    run(tag + "-configure", "cmake", "-S", src, "-B", build, *COMMON,
        f"-DNOVA_UI_TEXT_WIN32={int(text)}", f"-DNOVA_UI_BINDING={int(binding)}")
    run(tag + "-compile", "cmake", "--build", build, "--verbose")
    run(tag + "-install", "cmake", "--install", build, "--prefix", original)
    before = inventory(original)
    run(tag + "-conflict", "cmake", "--install", build, "--prefix", original,
        expected_error="NovaUiLayout installation conflict")
    # Move only paths freshly created by this run. Neither producer nor install
    # paths from configure time may be usable when compiling the consumer.
    provider.rename(base / "retired")
    original.rename(sdk)
    files, imports = check_install(run, tag, sdk, text, binding)
    require(files == before, "installed bytes changed")
    source, build, output = base / "consumer", base / "build", base / "bin"
    inputs_to_copy = ["CMakeLists.txt"] + (["main.cpp", "cases.hpp", "text.cpp"] if cases else [])
    stage(HERE, inputs_to_copy, source, inputs)
    options = [*COMMON, f"-DCMAKE_PREFIX_PATH={sdk}", f"-DCMAKE_FIND_ROOT_PATH={sdk}",
               "-DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY", "-DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF",
               f"-DCMAKE_RUNTIME_OUTPUT_DIRECTORY={output}", f"-DUI_TextWin32={int(text)}",
               f"-DUI_Binding={int(binding)}", f"-DUI_CASES={int(cases)}"]
    run(tag + "-import", "cmake", "-S", source, "-B", build, *options)
    commands = run(tag + "-rebuild", "cmake", "--build", build, "--verbose")
    for path in files:
        if path.endswith(".lib"):
            require(normalized(str(sdk / path)) in normalized(commands), f"not linked from moved prefix: {path}")
    units = {"layout.cpp": "ui_layout.hpp"}
    tests = ["check_layout"]
    if binding:
        units["bridge.c"] = "ui_layout.h"
        tests.append("check_bridge")
        require(digest(output / "NovaUiBinding.dll") == files["bin/NovaUiBinding.dll"], "wrong loaded DLL")
    if text:
        units["measure.cpp"] = "ui_win32_text.hpp"
        tests.append("check_measure")
    if cases:
        units.update({"main.cpp": "ui_layout.hpp", "text.cpp": "ui_win32_text.hpp"})
        tests.extend(["ui_cases", "ui_text"])
    seen = audit_includes(run, sdk, build, source, units)
    maps = {}
    for test in tests:
        exe = output / (test + ".exe")
        uses_text = test in ("check_measure", "ui_text")
        uses_bridge = test == "check_bridge"
        imports[exe.name] = libraries(run, tag + "-" + test + "-imports", exe, text=uses_text, bridge=uses_bridge)
        link_map = build / (test + ".map")
        symbols = link_map.read_text(encoding="utf-8", errors="replace")
        require(("nova_ui_layout:" in symbols) == (not uses_text and not uses_bridge)
                and ("nova_ui_text_win32:" in symbols) == uses_text
                and ("NovaUiBinding:NovaUiBinding.dll" in symbols) == uses_bridge,
                f"wrong archive in {link_map}")
        maps[test] = digest(link_map)
        label = tag + "-" + test
        result = run(label, exe)
        if test in ("ui_cases", "ui_text"):
            raw = run.logs / (label + ".log")
            rows = [json.loads(line) for line in result.splitlines()]
            require(rows and (test == "ui_cases" or len(rows) == 1), f"missing results for {test}")
            shutil.copyfile(raw, base / ("cases.jsonl" if test == "ui_cases" else "text.json"))
    require(inventory(sdk) == files, "consumer changed installation")
    return dict(files=files, imports=imports, includes=seen, programs=inventory(output), maps=maps)


def negative(run):
    for name, symbol in (("layout", "Focused"), ("measure", "MeasureDirectWrite"), ("bridge", "nova_ui_create")):
        output = run("wrong-" + name, "cmake", "--build", run.work / "build", "--target", "bad_" + name,
                     "--verbose", expected_error=symbol)
        require(re.search(r"LNK(?:2019|2001)", output), f"{name}: expected unresolved symbol")
    lean = run.work / "lean/sdk"
    for label, options, reason in (
        ("no-text", ["-DUI_REQUIRE=TextWin32"], "Unavailable NovaUiLayout component"),
        ("no-bridge", ["-DUI_REQUIRE=Binding"], "Unavailable NovaUiLayout component"),
        ("mixed", [f"-DUI_SECOND_PREFIX={run.work / 'sdk'}"], "NovaUiLayout mixed installations"),
    ):
        run(label, "cmake", "-S", run.work / "lean/consumer", "-B", run.work / label, *COMMON,
            f"-DCMAKE_PREFIX_PATH={lean}", *options, expected_error=reason)


def install(out, vs_root, smoke_only=False):
    require(out.is_absolute() and not out.resolve().is_relative_to(ROOT), "new absolute path outside repository required")
    out = out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    run = Run(out, vs_root=vs_root)
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    run("compiler", "cl")
    scripts = (Path(__file__).resolve(), ROOT / "tests/library/embed/run_isolated.py",
               ROOT / "tools/project_builder/nova_builder/cmake_work.py",
               ROOT / "tools/project_builder/nova_builder/__init__.py")
    inputs = {path.relative_to(ROOT).as_posix(): digest(path) for path in scripts}
    variants = {"full": variant(run, inputs, "full", text=True, binding=True, cases=not smoke_only)}
    if not smoke_only:
        variants["lean"] = variant(run, inputs, "lean", text=False, binding=False)
        variants["bridge"] = variant(run, inputs, "bridge", text=False, binding=True)
        negative(run)
    for name, value in inputs.items():
        require(digest(ROOT / name) == value, f"changed source {name}")
    result = dict(task="RFUI-01-INSTALL", smokeOnly=smoke_only, inputs=inputs,
                  sdk=str(out / "sdk"), variants=variants, commands=digest(out / "commands.jsonl"))
    write_json(out / "install.json", result)
    print("Installed", result["sdk"], digest(out / "install.json"))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path)
    parser.add_argument("--smoke-only", action="store_true")
    install(**vars(parser.parse_args()))
