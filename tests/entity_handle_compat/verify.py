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

import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
import re
import runpy
import shutil
import stat
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/entity_handle_compat")
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)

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


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        pass
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            pass
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            pass
    try:
        st = os.lstat(path)
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_fs_or_drive_root(path: Path) -> bool:
    if path == path.parent or not path.name:
        return True
    if path.anchor and path == Path(path.anchor):
        return True
    return len(path.parts) <= 1


def validate_output_dir(raw_output: Path | str, repo_root: Path) -> Path:
    text = os.fspath(raw_output)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError("--output must be a non-empty path")
    if "\x00" in text or any(ord(ch) < 32 or ord(ch) == 127 for ch in text):
        raise ValueError("--output contains NUL or control characters")

    raw_path = Path(text)
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"--output must not be a drive-relative path: {raw_output}")

    non_drive_parts = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive_parts):
        raise ValueError(f"--output contains invalid colon or alternate data stream: {raw_output}")

    probe = raw_path if raw_path.is_absolute() else (Path.cwd() / raw_path)
    if probe.parts:
        anchor_str = probe.anchor
        cur = Path(anchor_str) if anchor_str else Path()
        for part in probe.parts[1:] if anchor_str else probe.parts:
            if part == ".":
                continue
            if part == "..":
                cur = cur.parent
                continue
            cur = cur / part
            if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
                continue
            if _is_reparse_point(cur):
                raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {cur}")
            try:
                cur_st = os.lstat(cur)
            except FileNotFoundError:
                cur_st = None
            except NotADirectoryError as exc:
                raise ValueError(f"--output traverses a non-directory path component: {cur}") from exc
            if cur_st is not None and not stat.S_ISDIR(cur_st.st_mode):
                raise ValueError(f"--output exists or traverses a non-directory path: {cur}")

    abs_path = Path(os.path.abspath(text))
    if _is_fs_or_drive_root(abs_path):
        raise ValueError(f"--output must not be a drive or filesystem root: {abs_path}")

    anchor = Path(abs_path.anchor) if abs_path.anchor else None
    for ancestor in (abs_path, *abs_path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"--output must not be or traverse a symlink or NTFS junction: {ancestor}")

    try:
        st = os.lstat(abs_path)
    except FileNotFoundError:
        st = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output traverses a non-directory path: {abs_path}") from exc
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {abs_path}")

    resolved = abs_path.resolve(strict=False)
    if _is_fs_or_drive_root(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")

    try:
        st_res = os.lstat(resolved)
    except FileNotFoundError:
        st_res = None
    except NotADirectoryError as exc:
        raise ValueError(f"--output resolves through a non-directory path: {resolved}") from exc
    if st_res is not None and not stat.S_ISDIR(st_res.st_mode):
        raise ValueError(f"--output resolves to a non-directory: {resolved}")

    forbidden: list[Path] = [repo_root, repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        forbidden.extend((repo_root.parent, repo_root.parent.resolve()))
    for root in forbidden:
        for path_item in (abs_path, resolved):
            if path_item.is_relative_to(root):
                raise ValueError(f"--output must be outside repository root ({root}): {path_item}")
            if root.is_relative_to(path_item):
                raise ValueError(f"--output must not be an ancestor of repository root ({root}): {path_item}")

    return resolved


def _reject_json_constant(token: str):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _unique_json_object(pairs: list[tuple[str, object]]) -> dict[str, object]:
    obj: dict[str, object] = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        obj[key] = value
    return obj


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON number not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray):
    if isinstance(raw, (bytes, bytearray)):
        if b"\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        try:
            text = raw.decode("utf-8", errors="strict")
        except UnicodeDecodeError as exc:
            raise ValueError("JSON payload is not valid UTF-8") from exc
    elif isinstance(raw, str):
        if "\x00" in raw:
            raise ValueError("NUL byte not allowed in JSON input")
        text = raw
    else:
        raise TypeError("JSON input must be str, bytes, or bytearray")
    return json.loads(
        text,
        parse_constant=_reject_json_constant,
        object_pairs_hook=_unique_json_object,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj, *, indent: int | None = 2, sort_keys: bool = False, ensure_ascii: bool = True) -> str:
    return json.dumps(obj, indent=indent, sort_keys=sort_keys, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout: int | float) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: list[str] | tuple[str, ...]) -> list[str]:
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    validated: list[str] = []
    for idx, item in enumerate(cmd):
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else None
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess command argument at index {idx}: {item!r}")
        if idx == 0 and not text.strip():
            raise ValueError("subprocess executable must be non-empty")
        validated.append(text)
    return validated


def _child_env(env: dict[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if env is None else env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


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


def run_cmd(cmd, env, cwd=ROOT, timeout: int | float = 300):
    valid_timeout = _validate_timeout(timeout)
    argv_cmd = _validate_cmd(wrap_command(cmd))
    proc = subprocess.run(
        argv_cmd,
        cwd=str(cwd),
        env=_child_env(env),
        shell=False,
        timeout=valid_timeout,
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


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Verify RFC-0005 EntityHandle compat prototype (Emscripten wasm32)")
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Out-of-repo build/report directory")
    args = parser.parse_args(argv)

    try:
        out_dir = validate_output_dir(args.output, ROOT)
    except ValueError as exc:
        parser.error(str(exc))
    out_dir.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out_dir) or not out_dir.is_dir():
        parser.error(f"--output must be a real directory: {out_dir}")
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
            w_imports = strict_json_loads(out_wi) if rc_wi == 0 and out_wi.strip() else []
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
    summary_path.write_text(strict_json_dumps(summary, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print(f"\nRESULT: {'PASS' if failed == 0 else 'FAIL'} ({passed}/{len(checks)} checks, summary={summary_path})")
    return 0 if failed == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
