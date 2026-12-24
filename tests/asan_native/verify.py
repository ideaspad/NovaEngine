"""N02 CPU-only Windows x64 MSVC ASan. Run in an x64 developer prompt."""
import sys

sys.dont_write_bytecode = True

import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import re
import runpy
import shutil
import stat
import subprocess


ROOT = Path(__file__).resolve().parents[2]
SUST = runpy.run_path(str(ROOT / "tests/sust01_container_san/verify.py"))
DEFECTS = {"asan_hbo": "heap-buffer-overflow", "asan_uaf": "heap-use-after-free",
           "asan_nova_uaf": "heap-use-after-free"}
DLL = "clang_rt.asan_dynamic-x86_64.dll"
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def _is_reparse_point(path):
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


def _is_fs_or_drive_root(path):
    if path == path.parent or not path.name:
        return True
    if path.anchor and path == Path(path.anchor):
        return True
    return len(path.parts) <= 1


def validate_output_dir(raw_output, repo_root, *, must_be_empty=True):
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

    forbidden = [repo_root, repo_root.resolve()]
    if (repo_root.parent / ".git").exists():
        forbidden.extend((repo_root.parent, repo_root.parent.resolve()))
    for root in forbidden:
        for path_item in (abs_path, resolved):
            if path_item.is_relative_to(root):
                raise ValueError(f"--output must be outside repository root ({root}): {path_item}")
            if root.is_relative_to(path_item):
                raise ValueError(f"--output must not be an ancestor of repository root ({root}): {path_item}")

    if must_be_empty and resolved.exists() and any(resolved.iterdir()):
        raise ValueError(f"requires a fresh out-of-tree --output: {resolved}")

    return resolved


def _reject_json_constant(token):
    raise ValueError(f"non-standard JSON constant not allowed: {token!r}")


def _unique_json_object(pairs):
    obj = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in obj:
            raise ValueError(f"duplicate JSON key not allowed: {key!r}")
        obj[key] = value
    return obj


def _strict_json_float(token):
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"non-finite JSON number not allowed: {token!r}")
    return value


def strict_json_loads(raw):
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


def strict_json_dumps(obj, *, indent=2, sort_keys=False, ensure_ascii=True):
    return json.dumps(obj, indent=indent, sort_keys=sort_keys, ensure_ascii=ensure_ascii, allow_nan=False)


def _validate_timeout(timeout):
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd):
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, (list, tuple)) or not cmd:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    validated = []
    for idx, item in enumerate(cmd):
        text = os.fspath(item) if isinstance(item, (str, os.PathLike)) else None
        if not isinstance(text, str) or "\x00" in text:
            raise ValueError(f"invalid subprocess command argument at index {idx}: {item!r}")
        if idx == 0 and not text.strip():
            raise ValueError("subprocess executable must be non-empty")
        validated.append(text)
    return validated


def _child_env(env=None):
    merged = dict(os.environ if env is None else env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def validate_probe(mode, code, text):
    if mode == "clean":
        require(code == 0 and text.strip() == "SUST01_SAN_PROBE mode=clean ok=1 leaks=0",
                "clean ASan probe failed or emitted unexpected diagnostics")
        return
    expected = DEFECTS[mode]
    require(code == 86 and re.findall(r"ERROR: AddressSanitizer: (\S+)", text) == [expected]
            and f"SUMMARY: AddressSanitizer: {expected} " in text
            and "sust01_san_probe.cpp:" in text and "ABORTING" in text
            and "DEFECT_NOT_CAUGHT" not in text, f"{mode}: missing live ASan {expected}, exit={code}")


def validate_suite(name, code, text):
    require(code == 0 and "AddressSanitizer" not in text, f"{name} failed, exit={code}")
    data = SUST["parse_suite_output"](text, name)
    require(text.splitlines() == data["normalized"], f"{name}: extra or reordered output")
    suites, summary = data["suites"], data["summary"]
    require(len(suites) == 8 and summary["suites"] == "8"
            and all(row["cases"] == "1" and int(row["checks"]) > 0 for row in suites.values())
            and sum(int(row["checks"]) for row in suites.values()) == int(summary["checks"])
            and re.fullmatch("[0-9a-f]{16}", summary["overall_hash"]), f"{name}: incomplete SUST01 run")
    return data


def run(out, asan_root, report):
    require(sys.platform == "win32" and os.environ.get("VSCMD_ARG_TGT_ARCH") == "x64",
            "requires Windows x64 MSVC developer environment (vcvars64.bat)")
    compiler = shutil.which("cl.exe")
    require(compiler and os.environ.get("VCToolsInstallDir"), "missing MSVC compiler directory")
    vc = Path(os.environ["VCToolsInstallDir"]).resolve()
    require(Path(compiler).resolve().is_relative_to(vc), "cl.exe is outside VCToolsInstallDir")
    sdk = asan_root.resolve() if asan_root is not None else vc
    lib, tools = sdk / "lib/x64", sdk / "bin/Hostx64/x64"
    symbolizer = tools / "llvm-symbolizer.exe"
    required = [Path(compiler), tools / DLL, symbolizer, lib / "clang_rt.asan_dynamic-x86_64.lib",
                lib / "clang_rt.asan_dynamic_runtime_thunk-x86_64.lib", lib / "vcasan.lib"]
    for path in required:
        require(path.is_file(), f"missing x64 ASan component {path}, check --asan-root")
    report["toolchain"] = {str(path): digest(path) for path in required}
    report["purity"] = SUST["check_stl_purity"]()
    sources = set(SUST["PROBE_COMPILE_SOURCES"] + SUST["TEST_COMPILE_SOURCES"] + SUST["OWN_SOURCES"])
    report["sources"] = {p.relative_to(ROOT).as_posix(): digest(p) for p in sorted(sources)}
    shutil.copyfile(tools / DLL, out / DLL)
    env = _child_env(dict(os.environ, TEMP=str(out), TMP=str(out), ASAN_SYMBOLIZER_PATH=str(symbolizer),
                          ASAN_OPTIONS="halt_on_error=1:abort_on_error=0:exitcode=86",
                          LIB=f"{lib};{os.environ['LIB']}"))
    for var in ("CL", "_CL_", "LINK", "_LINK_", "ASAN_SAVE_DUMPS"):
        env.pop(var, None)

    def execute(name, command, timeout=180):
        valid_timeout = _validate_timeout(timeout)
        argv_cmd = _validate_cmd(command)
        log = out / f"{name}.log"
        with log.open("wb") as fh:
            proc = subprocess.run(
                argv_cmd,
                cwd=out,
                env=_child_env(env),
                shell=False,
                stdout=fh,
                stderr=subprocess.STDOUT,
                timeout=valid_timeout,
            )
        report["commands"].append(dict(name=name, argv=argv_cmd, exit_code=proc.returncode,
                                       log=log.name, sha256=digest(log)))
        return proc.returncode, log.read_text(encoding="utf-8", errors="replace")

    def build(name, files, sanitize):
        exe = out / (name + ".exe")
        args = [compiler, "/nologo", "/std:c++20", "/W4", "/WX", "/EHs-c-", "/GR-", "/utf-8",
                "/O2", "/MD", "/Zi", f"/Fd:{name}-compile.pdb", f"/Fe:{exe}"]
        if sanitize:
            args.append("/fsanitize=address")
        args.extend(f"/I{ROOT / folder}" for folder in
                    ("engine/foundation", "engine/scene", "tests/sust01_container_san"))
        code, _ = execute("build-" + name, [*args, *map(str, files), "/link", "/INCREMENTAL:NO", "/DEBUG:FULL"])
        require(code == 0 and exe.is_file(), f"see build-{name}.log")
        binary = exe.read_bytes()
        offset = int.from_bytes(binary[60:64], "little")
        require(binary[:2] == b"MZ" and binary[offset:offset + 6] == b"PE\0\0\x64\x86"
                and (DLL.encode() in binary.lower()) == sanitize, f"{name}: wrong machine or ASan linkage")
        report["binaries"][name] = digest(exe)
        return str(exe)

    probe = build("probe", SUST["PROBE_COMPILE_SOURCES"], True)
    for mode in ("clean", *DEFECTS):
        validate_probe(mode, *execute(mode, [probe, mode]))
        report["probes"][mode] = "PASS" if mode == "clean" else "LIVE"
    for name in ("release", "asan"):
        exe = build(name, SUST["TEST_COMPILE_SOURCES"], name == "asan")
        report[name] = validate_suite(name, *execute(name, [exe]))
    require(report["release"] == report["asan"], "SUST01 release and ASan outputs differ")
    require(all(digest(ROOT / rel) == sha for rel, sha in report["sources"].items()),
            "SUST01 sources changed during verification")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--output", type=Path, required=True, help="Fresh out-of-tree evidence directory")
    parser.add_argument("--asan-root", type=Path, default=os.environ.get("NOVA_MSVC_ASAN_ROOT"),
                        help="MSVC ASan root containing lib/x64 and bin/Hostx64/x64 (default VCToolsInstallDir)")
    args = parser.parse_args(argv)
    try:
        out = validate_output_dir(args.output, ROOT, must_be_empty=True)
    except ValueError as exc:
        parser.error(str(exc))
    out.mkdir(parents=True, exist_ok=True)
    if _is_reparse_point(out) or not out.is_dir():
        parser.error(f"--output must be a real directory: {out}")
    report = {"scope": "N02 Windows x64 MSVC SUST01 CPU memory", "status": "FAIL",
              "commands": [], "binaries": {}, "probes": {}}
    try:
        run(out, args.asan_root, report)
        report["status"] = "PASS"
    except (RuntimeError, KeyError, ValueError, OSError, subprocess.SubprocessError) as exc:
        report["error"] = str(exc)
    path = out / "summary.json"
    path.write_text(strict_json_dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"{report['scope']} {report['status']} {report.get('error', '')} {path}")
    return int(report["status"] != "PASS")


if __name__ == "__main__":
    raise SystemExit(main())
