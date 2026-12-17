#!/usr/bin/env python3
"""Emscripten WASM (wasm32/Node) zero-STL verification for RFC-0005
EntityHandle / EntityRef unification and compatibility bridge prototype (ADR-0021).

Verifies:
  1. ADR-0012 zero-STL source scan on tests/entity_handle_compat/.
  2. Standalone compilation of unified_entity_handle.hpp on em++ 3.1.41.
  3. Emscripten wasm32/Node build & deterministic execution of:
     - live_bridge               (live engine/scene + engine/reflection bridge)
     - entity_handle_compat_core (layout, sentinels, bridges, 24B Variant zero-leak)
     - scene_header_interop      (against engine/scene/world/entity.hpp)
     - reflection_header_interop (against current engine/reflection/value/variant.hpp)
  4. WASM import purity (standard env/wasi_snapshot_preview1 only).
  5. Original script/reload include pair succeeds in both orders. Legacy duplicate types still fail.

All temporary builds, logs, and reports stay out-of-repo under --output
(default: C:/AA/.temp/NovaEngine/entity_handle_compat).
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import runpy
import shutil
import subprocess
import sys
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/entity_handle_compat")

COMPILE_FLAGS = [
    "-std=c++20",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-fno-exceptions",
    "-fno-rtti",
]
WASM_IMPORTS_JS = (
    "const fs=require('fs');"
    "const mod=new WebAssembly.Module(fs.readFileSync(process.argv[1]));"
    "console.log(JSON.stringify(WebAssembly.Module.imports(mod)));"
)


def wrap_command(command):
    values = [str(item) for item in command]
    if os.name == "nt" and values and values[0].lower().endswith((".bat", ".cmd")):
        return ["cmd", "/c", *values]
    return values


def build_env(out_dir: Path):
    env = dict(os.environ)
    override = env.get("NOVA_TOOLCHAIN_ROOT", "").strip()
    if override:
        root = Path(override)
        candidates = [
            root / "emsdk" / "install" / "emscripten",
            root / "emsdk" / "install" / "bin",
            root / "emsdk" / "upstream" / "emscripten",
            root / "emsdk" / "upstream" / "bin",
            root,
        ]
        em_cfg = root / "emsdk" / ".emscripten"
        if em_cfg.is_file():
            env["EM_CONFIG"] = str(em_cfg)
        base_path = ";".join(p for p in env.get("PATH", "").split(";") if p and not p.upper().startswith("F:"))
    else:
        candidates = [Path(r"F:\emsdk\upstream\emscripten"), Path(r"F:\emsdk\upstream\bin"), Path(r"F:\ninja-win")]
        base_path = env.get("PATH", "")
    parts = [str(p) for p in candidates if p.is_dir()]
    env["PATH"] = ";".join(parts + ([base_path] if base_path else [])) if os.name == "nt" else base_path
    env["TEMP"] = env["TMP"] = env["TMPDIR"] = str(out_dir)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    return env


def which_tool(name: str, env: dict[str, str]) -> str:
    return shutil.which(name, path=env.get("PATH")) or name


def run_cmd(cmd, env, cwd=ROOT):
    proc = subprocess.run(
        wrap_command(cmd),
        cwd=str(cwd),
        env=env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    return proc.returncode, proc.stdout, proc.stderr


def normalize(text: str) -> str:
    return "\n".join(line.rstrip() for line in text.replace("\r\n", "\n").replace("\r", "\n").strip().splitlines())


def sha256_file(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser(description="Verify RFC-0005 EntityHandle compat prototype (Emscripten wasm32)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Out-of-repo build/report directory")
    args = parser.parse_args()

    out_dir = args.output.resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    env = build_env(out_dir)

    emxx = which_tool("em++", env)
    node = which_tool("node", env)

    checks = []

    def record(ok: bool, name: str, detail: str = "") -> None:
        checks.append({"name": name, "ok": bool(ok), "detail": detail})
        status = "PASS" if ok else "FAIL"
        print(f"[{status}] {name}" + (f": {detail}" if detail else ""), flush=True)

    # 1. Toolchain versions
    _, emxx_ver, _ = run_cmd([emxx, "--version"], env)
    _, node_ver, _ = run_cmd([node, "--version"], env)
    toolchain_info = {
        "em++": emxx_ver.splitlines()[0] if emxx_ver else "unknown",
        "node": node_ver.strip() if node_ver else "unknown",
    }
    record("emcc" in toolchain_info["em++"].lower() or "3.1" in toolchain_info["em++"], "toolchain_emxx", toolchain_info["em++"])
    record(toolchain_info["node"].startswith("v"), "toolchain_node", toolchain_info["node"])

    # 2. ADR-0012 zero-STL scan on tests/entity_handle_compat/
    check_docs_mod = runpy.run_path(str(ROOT / "scripts" / "check_docs.py"))
    stl_issues = []
    for path in sorted(HERE.glob("*")):
        if path.suffix.lower() in {".hpp", ".h", ".cpp", ".c"}:
            rel = path.relative_to(ROOT).as_posix()
            stl_issues.extend(check_docs_mod["cpp_violations"](rel, path.read_text(encoding="utf-8-sig")))
    record(not stl_issues, "zero_stl_source_scan", f"violations={len(stl_issues)}" + (f" {stl_issues[:3]}" if stl_issues else ""))

    # 3. Standalone public header compile on wasm32
    standalone_probe = out_dir / "standalone_header_probe.cpp"
    standalone_probe.write_text('#include "unified_entity_handle.hpp"\nint main() { return 0; }\n', encoding="utf-8")
    rc, _, err = run_cmd(
        [emxx, *COMPILE_FLAGS, f"-I{HERE}", "-fsyntax-only", str(standalone_probe)],
        env,
    )
    record(rc == 0, "standalone_header_wasm32", err.strip()[:200] if rc != 0 else "clean")

    # 4. Build & run 4 suites on Emscripten wasm32/Node
    foundation_inc = ROOT / "engine" / "foundation"
    foundation_src = foundation_inc / "nova_foundation.cpp"
    scene_inc = ROOT / "engine" / "scene"
    scene_entity_src = scene_inc / "world" / "entity.cpp"
    refl_inc = ROOT / "engine" / "reflection"
    refl_variant_src = refl_inc / "value" / "variant.cpp"

    targets = [
        (
            "live_bridge",
            [HERE / "test_live_bridge.cpp", scene_entity_src, refl_variant_src, foundation_src],
            [ROOT / "engine", foundation_inc, scene_inc, refl_inc],
        ),
        (
            "compat_core",
            [HERE / "test_entity_handle_compat.cpp", foundation_src],
            [HERE, foundation_inc],
        ),
        (
            "scene_interop",
            [HERE / "test_scene_header_interop.cpp", scene_entity_src, foundation_src],
            [HERE, foundation_inc, scene_inc],
        ),
        (
            "reflection_interop",
            [HERE / "test_reflection_header_interop.cpp", refl_variant_src, foundation_src],
            [HERE, foundation_inc, refl_inc],
        ),
    ]

    suite_outputs = {}
    wasm_imports_report = {}

    for name, sources, includes in targets:
        inc_flags = [f"-I{inc}" for inc in includes]
        src_strs = [str(s) for s in sources]

        wasm_js = out_dir / f"{name}_wasm.js"
        wasm_bin = out_dir / f"{name}_wasm.wasm"
        rc_wb, _, err_wb = run_cmd(
            [
                emxx,
                *COMPILE_FLAGS,
                "-sENVIRONMENT=node",
                "-sALLOW_MEMORY_GROWTH=1",
                *inc_flags,
                *src_strs,
                "-o",
                str(wasm_js),
            ],
            env,
        )
        record(rc_wb == 0 and wasm_js.is_file() and wasm_bin.is_file(), f"build_wasm32_{name}", err_wb.strip()[:240] if rc_wb != 0 else str(wasm_bin.name))

        wasm_out = ""
        det_ok = False
        if rc_wb == 0:
            rc_wr, out_wr, err_wr = run_cmd([node, str(wasm_js)], env)
            wasm_out = normalize(out_wr)
            record(rc_wr == 0 and "failures=0" in wasm_out, f"run_wasm32_{name}", wasm_out.splitlines()[-1] if wasm_out else err_wr.strip()[:200])

            rc_wr2, out_wr2, _ = run_cmd([node, str(wasm_js)], env)
            det_ok = rc_wr == 0 and rc_wr2 == 0 and bool(wasm_out) and wasm_out == normalize(out_wr2)
            record(det_ok, f"determinism_wasm32_{name}", "byte-identical repeat stdout" if det_ok else "MISMATCH")

            # WASM import inspection (ensure only standard env/wasi_snapshot_preview1)
            rc_wi, out_wi, _ = run_cmd([node, "-e", WASM_IMPORTS_JS, str(wasm_bin)], env)
            w_imports = json.loads(out_wi) if rc_wi == 0 and out_wi.strip() else []
            w_modules = sorted({item.get("module", "") for item in w_imports})
            wasm_imports_report[name] = {"modules": w_modules, "count": len(w_imports)}
            allowed_w_mods = {"env", "wasi_snapshot_preview1"}
            record(rc_wi == 0 and all(m in allowed_w_mods for m in w_modules), f"wasm_import_purity_{name}", f"modules={w_modules} count={len(w_imports)}")

        suite_outputs[name] = {"wasm32": wasm_out, "deterministic": det_ok}

    # 5. Keep the original failing source as a positive regression and the old
    # conflicting transport declarations as a separate negative control.
    includes = [foundation_inc, ROOT / "engine/kernel/core", ROOT / "engine/kernel/jobs",
                ROOT / "engine/platform/core", scene_inc, refl_inc, ROOT / "engine/scripting"]
    script = "#include <scripting.hpp>\n"
    reload = "#include <reload/reload_types.hpp>\n"
    legacy = ("namespace nova { struct EntityHandle { uint32_t index, generation; };\n"
              "struct EntityRef { uint64_t worldKey; EntityHandle handle; }; }\n")
    for name, body in (("script_reload", script + reload), ("reload_script", reload + script),
                       ("legacy_duplicate", script + legacy)):
        probe = out_dir / f"{name}.cpp"
        probe.write_text(body + "int main() { return 0; }\n", encoding="utf-8")
        rc, _, err = run_cmd([emxx, *COMPILE_FLAGS, *[f"-I{d}" for d in includes],
                              "-fsyntax-only", str(probe)], env)
        (out_dir / f"{name}_wasm32.log").write_text(err, encoding="utf-8")
        if name == "legacy_duplicate":
            ok = rc != 0 and all(any("redefinition" in line and ident in line
                                     for line in err.splitlines()) for ident in ("EntityHandle", "EntityRef"))
        else:
            ok = rc == 0
        record(ok, f"{name}_wasm32", "expected result" if ok else err[:300])

    passed = sum(1 for c in checks if c["ok"])
    failed = sum(1 for c in checks if not c["ok"])
    summary = {
        "passed": passed,
        "failed": failed,
        "total": len(checks),
        "toolchain": toolchain_info,
        "wasmImports": wasm_imports_report,
        "outputs": suite_outputs,
        "checks": checks,
        "sourcesSha256": {
            p.relative_to(ROOT).as_posix(): sha256_file(p)
            for p in sorted(HERE.glob("*"))
            if p.is_file() and "__pycache__" not in p.parts
        },
    }
    summary_path = out_dir / "summary.json"
    summary_path.write_text(json.dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(f"\nRESULT: {'PASS' if failed == 0 else 'FAIL'} ({passed}/{len(checks)} checks, summary={summary_path})")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
