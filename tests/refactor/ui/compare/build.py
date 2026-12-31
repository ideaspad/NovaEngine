"""Build the two RFUI-03 Windows CPU probes. This command never runs them.

Use --out <fresh absolute directory> --vs-root <VS 2022> --rml-root <locked
RmlUi checkout>. The build exports the exact Git tree, uses separate CMake
projects and records installed EXE bytes separately from static archive sizes.
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import zipfile


HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("controls_install", HERE.parent / "controls/install.py")
controls = importlib.util.module_from_spec(spec)
spec.loader.exec_module(controls)
ui = controls.layout
ROOT, require, digest, inventory = ui.ROOT, ui.require, ui.digest, ui.inventory
LOCK = ROOT / "probes/common/baseline.lock.json"
MODULES = ("foundation", "platform/core", "kernel", "scene", "rendering/rhi", "rendering/core",
           "camera/2d", "rendering/renderer_2d", "runtime_2d/scene_extract", "ui")
COMMON = ("CMakeLists.txt", "compare.hpp", "driver.cpp", "interaction.cpp")


def export_rml(out, checkout):
    lock = json.loads(LOCK.read_bytes())["dependencies"]["RmlUi"]
    revision = lock["commit"]
    require(re.fullmatch("[0-9a-f]{40}", revision) and lock["patches"] == [] and lock["license"] == "MIT",
            "expected unpatched RmlUi pin")
    git = ["git", "--no-optional-locks", "--no-replace-objects", "-c", "core.autocrlf=false", "-C", str(checkout)]
    head = subprocess.check_output([*git, "rev-parse", "--verify", "HEAD"], text=True).strip()
    require(head == revision, f"RmlUi HEAD {head} does not match {revision}")
    # Export Git objects, never the checkout's worktree or any prebuilt library.
    archive = out / "rml.zip"
    subprocess.run([*git, "archive", "--format=zip", "-0", f"--output={archive}", revision], check=True)
    source = out / "rml"
    with zipfile.ZipFile(archive) as files:
        require(files.comment == revision.encode("ascii"), "unidentified RmlUi archive")
        for entry in files.infolist():
            if entry.is_dir():
                continue
            target = source / entry.filename
            require(target.resolve().is_relative_to(source), "invalid RmlUi path")
            target.parent.mkdir(parents=True, exist_ok=True)
            with files.open(entry) as src, target.open("xb") as dest:
                shutil.copyfileobj(src, dest)
    files = inventory(source)
    require({"LICENSE.txt", "CMakeLists.txt", "Include/RmlUi/Core.h"} <= files.keys(), "incomplete RmlUi")
    ui.write_json(out / "rml.json", files)
    return dict(**lock, sourceSha256=digest(out / "rml.json"), archiveSha256=digest(archive), files=len(files))


def legacy_source(out, inputs):
    # Stage the existing adapter and its build dependencies without unrelated
    # backends, tests, or the replacement UI library.
    repo = out / "legacy-src"
    files = ["cmake/NovaFoundation.cmake", "cmake/NovaMsvcIncludes.cmake"]
    for module in MODULES:
        base = ROOT / "engine" / module
        for path in sorted(base.rglob("*")):
            rel = path.relative_to(base)
            if {"library", "tests"} & set(rel.parts):
                continue
            if rel.parts[0] == "backends" and "null" not in rel.parts:
                continue
            if path.is_file() and (path.suffix in (".cpp", ".h", ".hpp", ".inl", ".inc", ".cmake") or
                                   path.name == "CMakeLists.txt"):
                files.append(path.relative_to(ROOT).as_posix())
    ui.stage(ROOT, files, repo, inputs)
    return repo


def install_sdk(run, inputs):
    out = run.work
    producer = out / "provider"
    src, build, original, prefix = producer / "src", producer / "build", out / "initial", out / "sdk"
    ui.stage(ui.LIB, controls.CONTROLS + controls.TEXT, src, inputs)
    run("sdk-configure", "cmake", "-S", src, "-B", build, *ui.COMMON,
        "-DNOVA_UI_CONTROLS=ON", "-DNOVA_UI_TEXT_WIN32=ON")
    run("sdk-build", "cmake", "--build", build, "--parallel", "4", "--verbose")
    run("sdk-install", "cmake", "--install", build, "--prefix", original)
    original_files = inventory(original)
    producer.rename(out / "retired")
    original.rename(prefix)
    files, _ = controls.verify_package(run, "sdk", prefix, text=True, binding=False, ime=False)
    require(files == original_files, "changed SDK during relocation")
    return files


def audit_headers(run, tag, build, source):
    records = [json.loads(p.read_text(encoding="utf-8-sig"))["Data"] for p in (build / "headers").glob("*.json")]
    units = {"driver.cpp", "interaction.cpp", tag + ".cpp"}
    if tag == "legacy":
        units.add("win32_glyph.cpp")
    require(len(records) == len(units) and {Path(r["Source"]).name for r in records} == units,
            f"missing {tag} translation unit")
    public = run.work / ("sdk/include" if tag == "candidate" else "legacy-src/engine")
    system = [Path(root).resolve() for root in run.env["INCLUDE"].split(os.pathsep) if root]
    seen = {}
    for record in records:
        name = Path(record["Source"]).name
        headers = {Path(p).resolve() for p in record["Includes"]}
        for header in headers:
            require(header == source / "compare.hpp" or header.is_relative_to(public) or
                    any(header.is_relative_to(root) for root in system), f"unexpected {tag} header {header}")
        seen[name] = sorted(h.relative_to(public).as_posix() for h in headers if h.is_relative_to(public))
    if tag == "candidate":
        require({"nova/ui_controls.hpp", "nova/ui_win32_text.hpp"} <= set(seen["candidate.cpp"]),
                "candidate does not use installed controls and text")
    else:
        require("ui/ui.hpp" in seen["legacy.cpp"] and "ui/internal/win32_glyph.hpp" in seen["win32_glyph.cpp"],
                "missing legacy layout or glyph provider")
    return seen


def audit_binary(run, tag, build):
    out = run.work
    exe = out / "bin" / ("ui_" + tag + ".exe")
    require(digest(build / exe.name) == digest(exe), f"changed installed {tag} binary")
    imports = run(tag + "-imports", "dumpbin", "/imports", exe)
    dlls = sorted(set(re.findall(r"^\s*([\w.-]+\.dll)\s*$", imports, re.I | re.M)))
    require({"dwrite.dll", "user32.dll", "imm32.dll"} <= {s.lower() for s in dlls} and
            "DWriteCreateFactory" in imports, f"{tag} missing window, input or DirectWrite dependency")
    runtime = r"(kernel32|dwrite|user32|imm32|psapi|vcruntime[\d_]+|msvcp[\d_]+|api-ms-win-crt-[\w-]+|ucrtbase)\.dll"
    require(all(re.fullmatch(runtime, s, re.I) for s in dlls), f"unexpected runtime: {dlls}")
    link_map = build / ("ui_" + tag + ".map")
    symbols = link_map.read_text(encoding="utf-8", errors="replace")
    for label, owner in (("rmlui:", "legacy"), ("nova_ui:", "legacy"), ("nova_ui_layout:", "candidate"),
                         ("nova_ui_controls:", "candidate"), ("nova_ui_text_win32:", "candidate")):
        require((label in symbols) == (tag == owner), f"{tag} incorrect map entry: {label}")
    libraries = build if tag == "legacy" else out / "sdk/lib"
    archives = {}
    for path in sorted(libraries.rglob("*.lib")):
        require(path.name not in archives, f"duplicate archive name {path.name}")
        archives[path.name] = dict(path=path.relative_to(out).as_posix(), bytes=path.stat().st_size,
                                   sha256=digest(path), inMap=path.stem + ":" in symbols)
    required = ({"nova_ui.lib", "rmlui.lib"} if tag == "legacy" else
                {"nova_ui_controls.lib", "nova_ui_layout.lib", "nova_ui_text_win32.lib"})
    require(required <= archives.keys(), f"missing {tag} archives")
    return dict(exe=exe.relative_to(out).as_posix(), bytes=exe.stat().st_size, sha256=digest(exe),
                imports=dlls, archives=archives, mapSha256=digest(link_map))


def compile_app(run, tag, inputs, options):
    out = run.work
    source, build = out / (tag + "-app"), out / tag
    ui.stage(HERE, COMMON + (tag + ".cpp",), source, inputs)
    run(tag + "-configure", "cmake", "-S", source, "-B", build, *ui.COMMON, f"-DUI_VARIANT={tag}", *options)
    run(tag + "-build", "cmake", "--build", build, "--target", "ui_" + tag, "--parallel", "4", "--verbose")
    run(tag + "-install", "cmake", "--install", build, "--prefix", out)
    return dict(**audit_binary(run, tag, build), headers=audit_headers(run, tag, build, source))


def build(out, vs_root, rml_root):
    require(out.is_absolute() and not os.path.lexists(out) and not out.resolve().is_relative_to(ROOT),
            "use a new absolute output directory outside the checkout")
    out, rml_root = out.resolve(), rml_root.resolve(strict=True)
    require(not out.is_relative_to(rml_root), "do not build into the RmlUi checkout")
    out.mkdir(parents=True)
    run = ui.Run(out, vs_root=vs_root)
    run("cmake", "cmake", "--version")
    run("ninja", "ninja", "--version")
    run("compiler", "cl")
    helper = ROOT / "tools/project_builder/nova_builder"
    scripts = (Path(__file__).resolve(), Path(controls.__file__), Path(ui.__file__), LOCK,
               ROOT / "tests/library/embed/run_isolated.py", helper / "cmake_work.py", helper / "__init__.py")
    inputs = {p.relative_to(ROOT).as_posix(): digest(p) for p in scripts}
    rml = export_rml(out, rml_root)
    repo = legacy_source(out, inputs)
    sdk = install_sdk(run, inputs)
    legacy = compile_app(run, "legacy", inputs, [f"-DLEGACY_ROOT={repo}", f"-DRMLUI_SOURCE_DIR={out / 'rml'}",
                                                *(f"-D{k}={v}" for k, v in rml["cmake"].items())])
    candidate = compile_app(run, "candidate", inputs, [f"-DUI_PREFIX={out / 'sdk'}"])
    require(inventory(out / "sdk") == sdk, "installed SDK changed")
    require(inventory(out / "rml") == json.loads((out / "rml.json").read_bytes()), "RmlUi source changed")
    exe = inventory(out / "bin")
    require(exe == {"ui_legacy.exe": legacy["sha256"], "ui_candidate.exe": candidate["sha256"]},
            "unexpected installed files")
    for name, expected in inputs.items():
        require(digest(ROOT / name) == expected, f"changed input {name}")
    result = dict(task="RFUI-03-BUILD", configuration="Windows x64 Release", inputs=inputs, rml=rml, sdk=sdk,
                  size=dict(legacy=legacy["bytes"], candidate=candidate["bytes"]), exe=exe,
                  legacy=legacy, candidate=candidate, commands=digest(out / "commands.jsonl"))
    ui.write_json(out / "build.json", result)
    print("Built", out / "bin", result["size"], digest(out / "build.json"))
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--vs-root", type=Path, required=True)
    parser.add_argument("--rml-root", type=Path, required=True)
    build(**vars(parser.parse_args()))
