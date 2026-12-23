#!/usr/bin/env python3
"""Emscripten wasm32/Node acceptance for LANG-01..03, LOC-01..04 and C13-01.

Build and run the localization tests and purity probe with the default stack.
Verify public headers, dependency boundaries, WASM imports and repository gates.
Use NOVA_TOOLCHAIN_ROOT for an isolated SDK and EM_CACHE for its external cache.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FLAGS = ["-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti"]
TARGETS = ("nova_localization_tests", "nova_localization_purity_probe")
HEADERS = ("localization.hpp", "complex_text.hpp", "locale_id.hpp", "message_format.hpp", "string_table.hpp",
           "localization_server.hpp")
EXPECTED_GROUP_LINES = [f"{gid} ok" for gid in ("LANG-01", "LANG-02", "LANG-03", "LOC-01", "LOC-02", "LOC-03", "LOC-04",
                                               "C13-graph", "C13-index", "C13-transactions", "C13-cost",
                                               "C13-complex-text")]
IMPORTS_SCRIPT = """const fs=require('fs');
const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));
console.log(JSON.stringify(WebAssembly.Module.imports(mod)))"""


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def which_tool(name, env):
    return shutil.which(name, path=env.get("PATH")) or name


def build_env(out: Path):
    env = dict(os.environ)
    root = env.get("NOVA_TOOLCHAIN_ROOT")
    if root:
        sdk = Path(root) / "emsdk"
        candidates = [sdk / "install/emscripten", sdk / "install/bin",
                      sdk / "upstream/emscripten", sdk / "upstream/bin",
                      Path(root) / "ninja", Path(root)]
        env["PATH"] = os.pathsep.join([str(p) for p in candidates if p.is_dir()] + [env.get("PATH", "")])
        if (sdk / ".emscripten").is_file():
            env.setdefault("EM_CONFIG", str(sdk / ".emscripten"))
    env.setdefault("EM_CACHE", str(out / "em_cache"))
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def run_logged(logs_dir, name, command, cwd, env, timeout=900):
    values = wrap_command(command)
    readable = subprocess.list2cmdline(values) if os.name == "nt" else " ".join(values)
    try:
        completed = subprocess.run(values, cwd=str(cwd), env=env, capture_output=True, timeout=timeout)
        stdout = completed.stdout.decode("utf-8", "replace")
        stderr = completed.stderr.decode("utf-8", "replace")
        code = completed.returncode
    except (OSError, subprocess.TimeoutExpired) as exc:
        stdout, stderr, code = "", str(exc), -1
    (logs_dir / f"{name}.log").write_text(
        f"command: {readable}\nexit: {code}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
        encoding="utf-8", newline="\n")
    return code, stdout, stderr


def normalize(text):
    return "\n".join(line.rstrip() for line in text.replace("\r\n", "\n").replace("\r", "\n").strip().splitlines())


def snapshot_sources():
    result = {}
    for path in sorted(HERE.rglob("*")):
        if path.is_file() and "__pycache__" not in path.parts:
            result[path.relative_to(ROOT).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    out = args.output.resolve()
    if out.is_relative_to(ROOT):
        parser.error("--output must be a fresh directory outside the repository")
    out.mkdir(parents=True, exist_ok=True)
    build = out / "build"
    if build.resolve() != build:
        parser.error("build must not be an external link")
    if build.is_dir():
        shutil.rmtree(build)
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    (out / "outputs").mkdir(parents=True, exist_ok=True)
    env = build_env(out)
    before = snapshot_sources()
    (out / "sources_before.json").write_text(json.dumps(before, indent=2), encoding="utf-8", newline="\n")

    checks = []
    failures = []

    def record(condition, message):
        checks.append({"ok": bool(condition), "message": message})
        if condition:
            print(f"PASS {message}")
        else:
            print(f"FAIL {message}")
            failures.append(message)
        return bool(condition)

    # ---- zero-STL source scan ------------------------------------------------
    sys.path.insert(0, str(ROOT / "scripts"))
    import check_docs
    source_files = sorted(p for p in HERE.rglob("*") if p.is_file() and p.suffix.lower() in check_docs.CPP_SUFFIXES)
    stl_violations = []
    for path in source_files:
        stl_violations.extend(check_docs.cpp_violations(path.relative_to(ROOT).as_posix(),
                                                        path.read_text(encoding="utf-8-sig")))
    record(not stl_violations, f"zero-STL source scan files={len(source_files)} violations={len(stl_violations)}")
    if stl_violations:
        failures.extend(stl_violations)

    # ---- standalone public header compilation --------------------------------
    header_dir = build / "header_probes"
    header_dir.mkdir(parents=True, exist_ok=True)
    forbidden_trace = re.compile(
        r"[/\\](windows\.h|vulkan\.h|vulkan_core\.h|gl\.h|GLES\w*|SDL|GLFW)[/\\\s]?", re.IGNORECASE)
    project_root_text = ROOT.as_posix() + "/"
    tool = which_tool("em++", env)
    code, version_text, _ = run_logged(logs_dir, "wasm_compiler_version", [tool, "--version"], out, env)
    record(code == 0 and "3.1." in version_text,
           f"em++ 3.1.x: {version_text.splitlines()[0] if version_text else ''}")
    for header_name in HEADERS:
        probe = header_dir / f"{Path(header_name).stem}.cpp"
        probe.write_text(f'#include "{header_name}"\nint main() {{ return 0; }}\n', encoding="utf-8")
        code, _, stderr = run_logged(
            logs_dir, f"header_{Path(header_name).stem}",
            [tool, *FLAGS, "-I", HERE, "-I", ROOT / "engine/foundation", "-H", "-c", probe,
             "-o", header_dir / f"{probe.stem}.o"], out, env)
        trace = stderr
        leaked = forbidden_trace.search(trace)
        foreign_project_headers = []
        for line in trace.splitlines():
            cleaned = line.lstrip(". ")
            if cleaned.replace("\\", "/").startswith(project_root_text):
                normalized_path = cleaned.replace("\\", "/")
                if "/engine/localization/" not in normalized_path and "/engine/foundation/" not in normalized_path:
                    foreign_project_headers.append(cleaned)
        ok = code == 0 and leaked is None and not foreign_project_headers
        if not ok:
            failures.append(
                f"header {header_name} em++: exit={code} leaked="
                f"{leaked.group(0) if leaked else None} foreign={foreign_project_headers}")
        record(ok, f"public header standalone {header_name} with em++")
    # Header purity scan: no platform, STL or extra engine includes.
    bad_header_includes = []
    for header_name in HEADERS:
        text = (HERE / header_name).read_text(encoding="utf-8")
        for line in text.splitlines():
            stripped = line.strip()
            if stripped.startswith("#include"):
                if "<foundation.hpp>" in stripped:
                    continue
                match = re.match(r'#include\s+"([^"]+)"', stripped)
                if match and match.group(1) in HEADERS:
                    continue
                bad_header_includes.append(f"{header_name}: {stripped}")
    record(not bad_header_includes, "public headers include only foundation.hpp and peer localization headers")
    if bad_header_includes:
        failures.extend(bad_header_includes)

    # ---- WASM build, link audit and Node execution -----------------------------
    cmake = which_tool("cmake", env)
    node = which_tool("node", env)
    group_results = {line.split(" ")[0]: False for line in EXPECTED_GROUP_LINES}
    configure = [which_tool("emcmake", env), cmake, "-G", "Ninja", "-S", HERE, "-B", build,
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    code, stdout, stderr = run_logged(logs_dir, "wasm_configure", configure, out, env)
    if record(code == 0, f"wasm configure exit={code}"):
        code, stdout, stderr = run_logged(
            logs_dir, "wasm_build",
            [cmake, "--build", build, "--target", *TARGETS, "--parallel",
             env.get("CMAKE_BUILD_PARALLEL_LEVEL") or "6", "--verbose"], out, env)
        record(code == 0, f"wasm build exit={code}")
    links_text = None
    if code != 0:
        failures.append(f"wasm configure/build failed: {(stderr + stdout)[-1500:]}")
    else:
        links_file = build / "localization_links.txt"
        links_text = links_file.read_text(encoding="utf-8").strip() if links_file.is_file() else ""
        record(links_text == "nova_foundation", f"wasm direct library links = '{links_text}'")
        commands_path = build / "compile_commands.json"
        if commands_path.is_file():
            commands = json.loads(commands_path.read_text(encoding="utf-8"))
            flagged = 0
            for item in commands:
                source = Path(item["file"]).resolve()
                if source.is_relative_to(HERE.resolve()):
                    flagged += 1
                    tokens = item["command"].split()
                    missing = [flag for flag in FLAGS if flag not in tokens]
                    if missing:
                        record(False, f"wasm compile flags {source.name}: missing={missing}")
                    else:
                        record(True, f"wasm compile flags {source.name}")
            record(flagged >= 6, f"wasm compile commands found for module sources ({flagged})")
        else:
            record(False, f"wasm compile_commands.json missing")
        nm_code, symbols, _ = run_logged(
            logs_dir, "wasm_symbols", [which_tool("llvm-nm", env), "-C", build / "libnova_localization.a"], out, env)
        stl_symbol = re.search(r"std::(?:__\w+::)?(?:vector|basic_string|map|unordered_map|function|shared_ptr)<", symbols)
        record(nm_code == 0 and symbols.strip() and not stl_symbol, "WASM archive has no STL container symbols")
        outputs = {}
        for target in TARGETS:
            link_map = build / f"{target}.map"
            link_text = link_map.read_text(encoding="utf-8", errors="replace") if link_map.is_file() else ""
            foreign = set(re.findall(r"libnova_[\w-]+\.a", link_text)) - {"libnova_localization.a", "libnova_foundation.a"}
            record(link_text and not foreign and not re.search(r"vulkan-1|opengl32|glfw|SDL2", link_text, re.I),
                   f"wasm {target} link map only allowed dependencies (foreign={sorted(foreign)})")
            artifact = build / (target + ".js")
            if not record(artifact.is_file(), f"wasm {target} artifact exists"):
                continue
            imports_code, imports_out, _ = run_logged(
                logs_dir, f"wasm_{target}_imports", [node, "-e", IMPORTS_SCRIPT, artifact.with_suffix(".wasm")], out, env)
            (out / "outputs" / f"wasm_{target}.imports.json").write_text(imports_out, encoding="utf-8")
            imported = json.loads(imports_out) if imports_code == 0 else []
            bad_imports = [item for item in imported if item.get("module") not in ("env", "wasi_snapshot_preview1")]
            record(imports_code == 0 and not bad_imports, f"wasm {target} imports are Emscripten/WASI only")
            if bad_imports:
                failures.append(f"wasm imports unexpected: {bad_imports}")
            run_code, stdout, stderr = run_logged(logs_dir, f"wasm_{target}", [node, artifact], out, env)
            combined = stdout + stderr
            (out / "outputs" / f"wasm_{target}.txt").write_text(combined, encoding="utf-8", newline="\n")
            if not record(run_code == 0, f"wasm {target} run exit={run_code}"):
                failures.append(f"wasm {target} failed: {combined[-1200:]}")
            outputs[target] = normalize(combined)
        tests_output = outputs.get(TARGETS[0], "")
        for group_line in EXPECTED_GROUP_LINES:
            group_results[group_line.split()[0]] = record(group_line in tests_output.splitlines(),
                                                         f"wasm test group line '{group_line}'")
        result = re.search(r"^NOVA_LOCALIZATION_TESTS groups=(\d+) checks=(\d+) failures=0$", tests_output, re.M)
        record(result and int(result[1]) >= len(EXPECTED_GROUP_LINES) and int(result[2]) >= 711,
               f"wasm summary: {result[0] if result else 'missing passing summary'}")
        record(outputs.get(TARGETS[1]) == "NOVA_LOCALIZATION_PURITY ok", "wasm purity probe marker")

    # ---- repository gates -----------------------------------------------------
    python = sys.executable
    code, stdout, stderr = run_logged(logs_dir, "check_docs", [python, "-B", "scripts/check_docs.py"], ROOT, env, timeout=180)
    docs_text = (stdout + stderr).strip()
    record(code == 0 and docs_text.startswith("OK "), f"python -B scripts/check_docs.py exit={code} ({docs_text.splitlines()[-1] if docs_text else ''})")
    if code != 0:
        failures.append(f"check_docs failed: {docs_text[-800:]}")
    code, stdout, stderr = run_logged(
        logs_dir, "scripts_unittest",
        [python, "-B", "-m", "unittest", "discover", "-s", "scripts", "-p", "test_*.py"], ROOT, env, timeout=180)
    unit_text = (stdout + stderr).strip()
    count = re.search(r"Ran (\d+) tests?\b", unit_text)
    unit_count = int(count[1]) if count else 0
    record(code == 0 and unit_count >= 43 and unit_text.splitlines()[-1] == "OK",
           f"python -B -m unittest discover -s scripts exit={code} ({unit_count} tests)")
    if code != 0:
        failures.append(f"scripts unittest failed: {unit_text[-800:]}")

    after = snapshot_sources()
    record(before == after, "source tree hash unchanged by verification")
    if before != after:
        failures.append("source tree changed during verification")

    all_ok = not failures and all(item["ok"] for item in checks)
    summary = {
        "result": "PASS" if all_ok else "FAIL",
        "output": str(out),
        "checks_total": len(checks),
        "checks_passed": sum(1 for item in checks if item["ok"]),
        "failures": failures,
        "target": "Emscripten wasm32/Node",
        "direct_links": links_text,
        "test_groups": group_results,
        "checks": checks,
        "docs": docs_text.splitlines()[-1] if docs_text else "",
        "scripts_unittest": unit_count,
    }
    (out / "verification_summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8", newline="\n")
    print("----")
    print(f"checks={summary['checks_passed']}/{summary['checks_total']} failures={len(failures)}")
    print(f"summary={out / 'verification_summary.json'}")
    for failure in failures:
        print(f"FAILURE {failure}")
    print("RESULT " + summary["result"])
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
