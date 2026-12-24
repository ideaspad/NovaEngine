#!/usr/bin/env python3
"""SWAP-01..04. Apply only data to a pre-existing signed-off A-only byte inventory."""
from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
import ctypes
import hashlib
import json
import math
import os
import shutil
import stat
import subprocess
import time
from collections.abc import Mapping, Sequence
from pathlib import Path

os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DEFAULT_WORK = Path("C:/AA/.temp/NovaEngine/M0-WEBGL-COMBINED")
DEFAULT_OUTPUT = DEFAULT_WORK / "swap"
DEFAULT_JOINED = DEFAULT_WORK / "joined"
DEFAULT_BROWSER_TIMEOUT_S = 120.0
POLL_INTERVAL_S = 0.05
TERMINATE_WAIT_S = 5.0

FIRST_SEAL = "fd1bc7c99f41c14e0354849f922c84e9aeda052d5debcfa1d0ec57a4eb783621"
_REPARSE_LINK_TAGS = frozenset((
    getattr(stat, "IO_REPARSE_TAG_SYMLINK", 0xA000000C),
    getattr(stat, "IO_REPARSE_TAG_MOUNT_POINT", 0xA0000003),
))
_FILE_ATTRIBUTE_REPARSE_POINT = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)


def check(ok: object, reason: object) -> None:
    if not ok:
        raise RuntimeError(reason)


def sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _is_reparse_point(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    is_junction = getattr(path, "is_junction", None)
    if callable(is_junction):
        try:
            if is_junction():
                return True
        except OSError:
            return True
    os_isjunction = getattr(os.path, "isjunction", None)
    if callable(os_isjunction):
        try:
            if os_isjunction(path):
                return True
        except OSError:
            return True
    try:
        st = os.lstat(path)
    except (FileNotFoundError, NotADirectoryError):
        return False
    except OSError:
        return True
    if stat.S_ISLNK(st.st_mode):
        return True
    if getattr(st, "st_reparse_tag", 0) in _REPARSE_LINK_TAGS:
        return True
    return bool(getattr(st, "st_file_attributes", 0) & _FILE_ATTRIBUTE_REPARSE_POINT)


def _is_root_path(path: Path) -> bool:
    return (
        path == path.parent
        or not path.name
        or (bool(path.anchor) and path == Path(path.anchor))
        or len(path.parts) <= 1
    )


def _reject_reparse_ancestors(path: Path, label: str = "--output") -> None:
    anchor = Path(path.anchor) if path.anchor else None
    for ancestor in (path, *path.parents):
        if anchor is not None and ancestor == anchor:
            break
        if _is_root_path(ancestor):
            break
        if sys.platform == "darwin" and str(ancestor) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(ancestor):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {ancestor}")


def _validate_path_text(raw_value: str | Path, label: str) -> str:
    if not isinstance(raw_value, (str, Path)):
        raise ValueError(f"{label} must be a path string or Path")
    text = os.fspath(raw_value)
    if not isinstance(text, str) or not text or not text.strip():
        raise ValueError(f"{label} must be a non-empty path")
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text):
        raise ValueError(f"{label} contains NUL, control, or surrogate characters")
    slash_norm = text.replace("/", "\\")
    if slash_norm.startswith(("\\\\?\\", "\\\\.\\")):
        raise ValueError(f"{label} must not use a device namespace prefix: {raw_value}")
    if os.name == "nt" and slash_norm.startswith("\\\\"):
        raise ValueError(f"{label} must not use a UNC network path: {raw_value}")
    raw_path = Path(text)
    if os.name == "nt" and raw_path.drive.replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"{label} must not use a UNC or device drive: {raw_value}")
    if raw_path.drive and not raw_path.root:
        raise ValueError(f"{label} must not be a drive-relative path: {raw_value}")
    non_drive = raw_path.parts[1:] if raw_path.drive else raw_path.parts
    if any(":" in part for part in non_drive):
        raise ValueError(f"{label} contains invalid colon or alternate data stream: {raw_value}")
    return text


def _walk_validate_components(text: str, label: str) -> Path:
    raw_path = Path(text)
    if raw_path.is_absolute():
        cur = Path(raw_path.anchor)
        walk_parts = raw_path.parts[1:] if raw_path.anchor else raw_path.parts
    elif os.name == "nt" and not raw_path.drive and raw_path.root:
        cur = Path(Path.cwd().anchor)
        walk_parts = raw_path.parts[1:]
    else:
        cwd = Path.cwd()
        _reject_reparse_ancestors(cwd, label)
        cur = cwd
        walk_parts = raw_path.parts

    for part in walk_parts:
        if part in ("", "."):
            continue
        if part == "..":
            cur = cur.parent
            if not _is_root_path(cur) and _is_reparse_point(cur):
                raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
            continue
        cur = cur / part
        if sys.platform == "darwin" and str(cur) in ("/var", "/tmp", "/etc"):
            continue
        if _is_reparse_point(cur):
            raise ValueError(f"{label} must not be or traverse a symlink or NTFS junction: {cur}")
        try:
            st_cur = os.lstat(cur)
        except (FileNotFoundError, NotADirectoryError):
            st_cur = None
        if st_cur is not None and not stat.S_ISDIR(st_cur.st_mode):
            raise ValueError(f"{label} or ancestor exists and is not a directory: {cur}")
    return Path(os.path.abspath(text))


def validate_output_dir(raw_output: str | Path, repo_root: Path = ROOT) -> Path:
    text = _validate_path_text(raw_output, "--output")
    normalized = _walk_validate_components(text, "--output")
    if os.name == "nt" and str(normalized).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"--output must not normalize to a UNC or device path: {normalized}")
    if _is_root_path(normalized):
        raise ValueError(f"--output must not be a drive or filesystem root: {normalized}")
    _reject_reparse_ancestors(normalized, "--output")
    try:
        st = os.lstat(normalized)
    except (FileNotFoundError, NotADirectoryError):
        st = None
    if st is not None and not stat.S_ISDIR(st.st_mode):
        raise ValueError(f"--output exists and is not a directory: {normalized}")

    resolved = normalized.resolve(strict=False)
    if os.name == "nt" and str(resolved).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"--output must not resolve to a UNC or device path: {resolved}")
    if _is_root_path(resolved):
        raise ValueError(f"--output resolves to a drive or filesystem root: {resolved}")
    _reject_reparse_ancestors(resolved, "--output")

    roots: list[Path] = []
    for base in (Path(os.path.abspath(str(repo_root))), repo_root.resolve(strict=False)):
        roots.append(base)
        if base.parent != base and (base.parent / ".git").exists():
            roots.append(base.parent)
            roots.append(base.parent.resolve(strict=False))

    for forbidden in roots:
        for candidate in (normalized, resolved):
            if candidate.is_relative_to(forbidden):
                raise ValueError(f"--output must be strictly outside repository ({forbidden}): {candidate}")
            if forbidden.is_relative_to(candidate):
                raise ValueError(f"--output must not be an ancestor of repository ({forbidden}): {candidate}")
    return resolved


def validate_joined_dir(raw_joined: str | Path) -> Path:
    text = _validate_path_text(raw_joined, "--joined")
    normalized = _walk_validate_components(text, "--joined")
    if os.name == "nt" and str(normalized).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"--joined must not normalize to a UNC or device path: {normalized}")
    _reject_reparse_ancestors(normalized, "--joined")
    if not normalized.is_dir():
        raise ValueError(f"--joined sealed A-only directory does not exist: {normalized}")
    resolved = normalized.resolve(strict=True)
    if os.name == "nt" and str(resolved).replace("/", "\\").startswith("\\\\"):
        raise ValueError(f"--joined must not resolve to a UNC or device path: {resolved}")
    _reject_reparse_ancestors(resolved, "--joined")
    return resolved


def _reject_duplicate_json_keys(pairs: list[tuple[str, object]]) -> dict[str, object]:
    result: dict[str, object] = {}
    for key, value in pairs:
        if "\x00" in key:
            raise ValueError("NUL byte not allowed in JSON key")
        if key in result:
            raise ValueError(f"Duplicate JSON key not allowed: {key!r}")
        result[key] = value
    return result


def _reject_json_constant(token: str) -> None:
    raise ValueError(f"Non-standard JSON constant not allowed: {token!r}")


def _strict_json_float(token: str) -> float:
    value = float(token)
    if not math.isfinite(value):
        raise ValueError(f"Non-finite JSON float not allowed: {token!r}")
    return value


def strict_json_loads(raw: str | bytes | bytearray) -> object:
    if isinstance(raw, (bytes, bytearray)):
        data = bytes(raw)
        if data.startswith(b"\xef\xbb\xbf"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if b"\x00" in data:
            raise ValueError("NUL byte is not allowed in JSON")
        text = data.decode("utf-8", errors="strict")
    elif isinstance(raw, str):
        if raw.startswith("\ufeff"):
            raise ValueError("UTF-8 BOM is not allowed in JSON")
        if "\x00" in raw:
            raise ValueError("NUL byte is not allowed in JSON")
        text = raw
    else:
        raise TypeError("JSON input must be str or bytes")
    return json.loads(
        text,
        object_pairs_hook=_reject_duplicate_json_keys,
        parse_constant=_reject_json_constant,
        parse_float=_strict_json_float,
    )


def strict_json_dumps(obj: object, *, indent: int = 2, ensure_ascii: bool = False) -> str:
    return json.dumps(obj, indent=indent, ensure_ascii=ensure_ascii, allow_nan=False)


def write(path: Path, value: object) -> None:
    path.write_text(strict_json_dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def hashes(folder: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for entry in sorted(folder.rglob("*")):
        if _is_reparse_point(entry):
            raise RuntimeError(f"Symlink or NTFS junction not allowed inside inventory: {entry}")
        if entry.is_file():
            result[entry.relative_to(folder).as_posix()] = sha(entry.read_bytes())
    return result


def _validate_timeout(timeout: int | float) -> float:
    if (
        isinstance(timeout, bool)
        or not isinstance(timeout, (int, float))
        or not math.isfinite(timeout)
        or timeout <= 0
    ):
        raise ValueError(f"subprocess timeout must be a positive finite number, got {timeout!r}")
    return float(timeout)


def _validate_cmd(cmd: Sequence[str | os.PathLike[str]]) -> list[str]:
    if isinstance(cmd, (str, bytes)) or not isinstance(cmd, Sequence) or len(cmd) == 0:
        raise ValueError("subprocess command must be a non-empty sequence of strings")
    argv: list[str] = []
    for idx, item in enumerate(cmd):
        if not isinstance(item, (str, os.PathLike)):
            raise ValueError(f"subprocess argv[{idx}] must be str or PathLike")
        token = os.fspath(item)
        if not isinstance(token, str) or "\x00" in token:
            raise ValueError(f"subprocess argv[{idx}] contains invalid or NUL characters")
        if idx == 0 and (not token or not token.strip()):
            raise ValueError("subprocess executable must be non-empty")
        argv.append(token)
    return argv


def _child_env(base_env: Mapping[str, str] | None = None) -> dict[str, str]:
    merged = dict(os.environ if base_env is None else base_env)
    merged["PYTHONDONTWRITEBYTECODE"] = "1"
    return merged


def _sample_process_tree_rss(root_pid: int) -> tuple[int, int] | None:
    if root_pid <= 0:
        return None
    if os.name == "nt":
        return _sample_process_tree_rss_windows(root_pid)
    return _sample_process_tree_rss_posix(root_pid)


def _sample_process_tree_rss_windows(root_pid: int) -> tuple[int, int] | None:
    from ctypes import wintypes

    th32cs_snapprocess = 0x00000002
    invalid_handle = ctypes.c_void_p(-1).value
    process_query_limited = 0x1000
    process_vm_read = 0x0010

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wintypes.DWORD),
            ("cntUsage", wintypes.DWORD),
            ("th32ProcessID", wintypes.DWORD),
            ("th32DefaultHeapID", ctypes.c_size_t),
            ("th32ModuleID", wintypes.DWORD),
            ("cntThreads", wintypes.DWORD),
            ("th32ParentProcessID", wintypes.DWORD),
            ("pcPriClassBase", wintypes.LONG),
            ("dwFlags", wintypes.DWORD),
            ("szExeFile", wintypes.WCHAR * 260),
        ]

    class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateToolhelp32Snapshot.argtypes = [wintypes.DWORD, wintypes.DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
    kernel32.Process32FirstW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32FirstW.restype = wintypes.BOOL
    kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32NextW.restype = wintypes.BOOL
    kernel32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
    kernel32.OpenProcess.restype = wintypes.HANDLE
    kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
    kernel32.CloseHandle.restype = wintypes.BOOL
    get_mem_info = getattr(kernel32, "K32GetProcessMemoryInfo", None)
    if get_mem_info is None:
        psapi = ctypes.WinDLL("psapi", use_last_error=True)
        get_mem_info = psapi.GetProcessMemoryInfo
    get_mem_info.argtypes = [wintypes.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS), wintypes.DWORD]
    get_mem_info.restype = wintypes.BOOL

    snap = kernel32.CreateToolhelp32Snapshot(th32cs_snapprocess, 0)
    if not snap or snap == invalid_handle:
        return None
    children: dict[int, list[int]] = {}
    seen_pids: set[int] = set()
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        ok = kernel32.Process32FirstW(snap, ctypes.byref(entry))
        while ok:
            pid = int(entry.th32ProcessID)
            ppid = int(entry.th32ParentProcessID)
            seen_pids.add(pid)
            children.setdefault(ppid, []).append(pid)
            ok = kernel32.Process32NextW(snap, ctypes.byref(entry))
    finally:
        kernel32.CloseHandle(snap)

    if root_pid not in seen_pids:
        return None

    tree: list[int] = []
    stack = [root_pid]
    visited: set[int] = set()
    while stack:
        pid = stack.pop()
        if pid in visited:
            continue
        visited.add(pid)
        tree.append(pid)
        stack.extend(children.get(pid, ()))

    total_rss = 0
    counted = 0
    for pid in tree:
        handle = kernel32.OpenProcess(process_query_limited | process_vm_read, False, pid)
        if not handle:
            continue
        try:
            counters = PROCESS_MEMORY_COUNTERS()
            counters.cb = ctypes.sizeof(PROCESS_MEMORY_COUNTERS)
            if get_mem_info(handle, ctypes.byref(counters), counters.cb):
                total_rss += int(counters.WorkingSetSize)
                counted += 1
        finally:
            kernel32.CloseHandle(handle)
    return (total_rss, counted) if counted > 0 else None


def _sample_process_tree_rss_posix(root_pid: int) -> tuple[int, int] | None:
    proc_root = Path("/proc")
    if not proc_root.is_dir():
        return None
    page_size = os.sysconf("SC_PAGE_SIZE")
    children: dict[int, list[int]] = {}
    seen: set[int] = set()
    for entry in proc_root.iterdir():
        if not entry.name.isdigit():
            continue
        pid = int(entry.name)
        try:
            stat_text = (entry / "stat").read_text(encoding="utf-8")
            rparen = stat_text.rfind(")")
            if rparen < 0:
                continue
            fields = stat_text[rparen + 2 :].split()
            ppid = int(fields[1])
        except (OSError, ValueError, IndexError):
            continue
        seen.add(pid)
        children.setdefault(ppid, []).append(pid)
    if root_pid not in seen:
        return None
    tree: list[int] = []
    stack = [root_pid]
    visited: set[int] = set()
    while stack:
        pid = stack.pop()
        if pid in visited:
            continue
        visited.add(pid)
        tree.append(pid)
        stack.extend(children.get(pid, ()))
    total_rss = 0
    counted = 0
    for pid in tree:
        try:
            statm = (proc_root / str(pid) / "statm").read_text(encoding="utf-8").split()
            total_rss += int(statm[1]) * page_size
            counted += 1
        except (OSError, ValueError, IndexError):
            continue
    return (total_rss, counted) if counted > 0 else None


def _find_node() -> Path:
    candidates = [
        os.environ.get("NOVA_NODE", ""),
        shutil.which("node") or "",
        "C:/nvm4w/nodejs/node.exe",
    ]
    for item in candidates:
        if item and Path(item).is_file():
            return Path(item).resolve()
    raise RuntimeError("node executable not found (set NOVA_NODE or add node to PATH)")


def _find_chrome() -> Path:
    candidates = [
        os.environ.get("NOVA_CHROME", ""),
        "C:/Program Files/Google/Chrome/Application/chrome.exe",
        shutil.which("chrome") or "",
        shutil.which("chromium") or "",
        shutil.which("google-chrome") or "",
    ]
    for item in candidates:
        if item and Path(item).is_file():
            return Path(item).resolve()
    raise RuntimeError("Chrome executable not found (set NOVA_CHROME or install Chrome)")


def browser(
    directory: Path,
    site: Path,
    plan: dict[str, object],
    bundles: Path | None = None,
    *,
    timeout: float = DEFAULT_BROWSER_TIMEOUT_S,
) -> dict[str, object]:
    validated_timeout = _validate_timeout(timeout)
    directory.mkdir(parents=True)
    write(directory / "plan.json", plan)
    raw_cmd: list[str | Path] = [_find_node(), site / "chrome.cjs", _find_chrome(), site]
    if bundles is not None:
        raw_cmd.append(bundles)
    command = _validate_cmd(raw_cmd)
    start = time.monotonic()
    deadline = start + validated_timeout
    samples: list[dict[str, int]] = []
    with (directory / "driver.log").open("wb") as log:
        proc = subprocess.Popen(
            command,
            cwd=directory,
            env=_child_env(),
            stdout=log,
            stderr=subprocess.STDOUT,
            shell=False,
        )
        try:
            if plan.get("empty") or plan.get("steps"):
                pid_file = directory / "pid.txt"
                while proc.poll() is None:
                    if time.monotonic() > deadline:
                        proc.kill()
                        proc.wait(timeout=TERMINATE_WAIT_S)
                        raise TimeoutError(f"browser driver timed out after {validated_timeout}s: {directory}")
                    if pid_file.exists() and pid_file.stat().st_size:
                        try:
                            root_pid = int(pid_file.read_text(encoding="utf-8").strip())
                            sampled = _sample_process_tree_rss(root_pid)
                            if sampled is not None:
                                rss_bytes, proc_count = sampled
                                samples.append(
                                    dict(
                                        epoch=time.time_ns() // 1_000_000,
                                        rss=rss_bytes,
                                        processes=proc_count,
                                    )
                                )
                        except (OSError, ValueError):
                            pass
                    time.sleep(POLL_INTERVAL_S)
                write(directory / "rss.json", samples)
            remaining = max(0.1, deadline - time.monotonic())
            rc = proc.wait(timeout=remaining)
        except subprocess.TimeoutExpired as exc:
            proc.kill()
            proc.wait(timeout=TERMINATE_WAIT_S)
            raise TimeoutError(f"browser driver timed out after {validated_timeout}s: {directory}") from exc

    raw = strict_json_loads((directory / "raw.json").read_bytes())
    check(isinstance(raw, dict), f"raw.json must be a JSON object: {directory}")
    assert isinstance(raw, dict)
    console_tail = raw.get("console", [])[-3:] if isinstance(raw.get("console"), list) else []
    check(not rc and not raw.get("failure"), (directory, raw.get("failure"), console_tail))
    data = raw.get("result")
    check(isinstance(data, dict), f"raw.json missing result object: {directory}")
    assert isinstance(data, dict)
    check(data["leaks"] == 0 and not data["errors"] and data["instances"] == 1, directory)
    print(directory.name, plan["key"], round(time.monotonic() - start, 2), raw.get("processToFeedbackMs"), flush=True)
    return raw


def sealed(folder: Path) -> dict[str, object]:
    seal_path = folder / "seal.json"
    shell_dir = folder / "shell"
    check(seal_path.is_file() and not _is_reparse_point(seal_path), f"Missing sealed manifest: {seal_path}")
    check(shell_dir.is_dir() and not _is_reparse_point(shell_dir), f"Missing sealed shell directory: {shell_dir}")
    manifest = strict_json_loads(seal_path.read_bytes())
    check(isinstance(manifest, dict), f"seal.json must be a JSON object: {seal_path}")
    assert isinstance(manifest, dict)
    files = manifest.get("files")
    check(isinstance(files, dict) and all(isinstance(k, str) and isinstance(v, str) for k, v in files.items()), "invalid seal files map")
    assert isinstance(files, dict)
    sealed_ns = manifest.get("sealed_ns")
    check(isinstance(sealed_ns, int) and not isinstance(sealed_ns, bool) and sealed_ns > 0, "invalid sealed_ns")
    check(manifest.get("programs") == ["A"], "initial programs changed")
    check("B.das" not in files and "B.json" not in files, "preinstalled game")
    check(hashes(shell_dir) == files, "frozen bytes changed")
    return manifest


def publish(out: Path, joined: Path, seal: dict[str, object]) -> Path:
    script = HERE / "relay.das"
    check(script.is_file() and not _is_reparse_point(script), f"Missing relay.das: {script}")
    stamp = script.stat().st_mtime_ns
    parent = sha((joined / "seal.json").read_bytes())
    first = parent == FIRST_SEAL
    sealed_ns = seal["sealed_ns"]
    check(isinstance(sealed_ns, int) and not isinstance(sealed_ns, bool), "invalid sealed_ns")
    assert isinstance(sealed_ns, int)
    if first:
        check(stamp > sealed_ns, "script predates the first playable seal")
    lock = strict_json_loads((joined / "shell/lock.json").read_bytes())
    check(isinstance(lock, dict), "shell/lock.json must be a JSON object")
    assert isinstance(lock, dict)
    folder = out / "bundle"
    folder.mkdir()
    source = script.read_bytes()
    check(sha(source) != lock["a"], "same program")
    (folder / "B.das").write_bytes(source)
    manifest = dict(
        binding=lock["binding"],
        hash=sha(source),
        button="合拍",
        views=["节拍 %d", "等待", "合奏成功 %d", "错过节拍 %d"],
        parent=parent,
        packed_ns=time.time_ns(),
    )

    def fresh(m: dict[str, object]) -> bool:
        return m["parent"] == parent and isinstance(m["packed_ns"], int) and m["packed_ns"] > sealed_ns

    check(fresh(manifest) and not fresh(manifest | {"packed_ns": sealed_ns - 1}), "stale package admitted")
    write(folder / "B.json", manifest)
    write(
        out / "timeline.json",
        dict(
            seal=parent,
            sealed_ns=sealed_ns,
            source_mtime_ns=stamp,
            packed_ns=manifest["packed_ns"],
            firstSeal=first,
            staleRejected=True,
            files=hashes(folder),
        ),
    )
    return folder


def step(label: str, tick: int | None = None, clicks: int = 0, **expect: object) -> dict[str, object]:
    return dict(label=label, tick=tick, clicks=clicks, expect=expect)


def load(label: str, game: str, fault: str = "", rc: int = 0, **expected: object) -> dict[str, object]:
    if not rc:
        expected = dict(score=0, x=360, y=640, tick=0, actions=0, total=0, slot=0, counter=0, view=0, **expected)
    return dict(label=label, load=game, fault=fault, rc=rc, expect=expected)


def scenarios() -> dict[str, list[dict[str, object]]]:
    dynamic = [
        load("bad checksum", "B", "corrupt", -66, score=10, x=376),
        step("A after corrupt", 2, 1, score=20, x=392, events=1, total=2),
        load("bad binding", "B", "binding", -65, score=20, x=392),
        step("A after binding", 3, 1, score=30, x=408, events=1, total=3),
        load("invalid source", "B", "compile", -11, score=30, x=408),
        step("A wins", 4, 1, score=40, x=424, view=1, events=1, total=4),
        load("restart A", "A"),
        step("A loses", 120, view=2, score=0),
        load("A trace", "A"),
        step("A 10", 10, 1, score=10, x=376),
        step("A 13", 13, 1, score=20, x=392, total=2),
        load("start B", "B", text="节拍 0"),
        step("first feedback", 1, text="等待", score=0, x=360, events=0, slot=1) | {"touch": True},
        load("B boundary", "B"),
        step("B 10", 10, 1, slot=10, score=0, text="等待", x=360),
        step("B 13", 13, 1, score=25, x=344, events=1, total=1, text="节拍 25"),
        step("B 14", 14, 1, score=25, x=344, events=0, total=1, slot=14),
        step("B wins", 15, 1, score=50, x=328, events=1, total=2, view=2),
        load("B expiry", "B"),
        step("set window", 10, 1, slot=10, score=0),
        step("expired", 14, 1, slot=14, x=360, score=0, events=0),
        step("new pair", 15, 1, score=25, x=344, events=1, total=1),
        load("B simultaneous", "B"),
        step("duplicate", 10, 2, slot=10, actions=2, counter=1, total=0),
        step("clear", 14, slot=0, counter=1, text="节拍 0", score=0, x=360),
        step("B loses", 48, view=3, score=0, total=0),
        load("B final", "B"),
        step("pending", 10, 1, slot=10, text="等待"),
        step("queued edge", slot=10, actions=1) | {"queue": True},
        load("back to A", "A", text="得分 0"),
        step("A idle", 1, actions=0, events=0, x=360, score=0),
        step("A clean", 2, 1, score=10, x=376, y=640, slot=0, counter=0, total=1, events=1, actions=1),
    ]
    static = [
        load("static unknown", "B", "", -30, x=376, score=10),
        step("static A survives", 2, 1, score=20, x=392, total=2, events=1),
    ]
    return {"C11": dynamic, "C21": static}


def main(out: Path, joined: Path, *, timeout: float = DEFAULT_BROWSER_TIMEOUT_S) -> int:
    validated_out = validate_output_dir(out, ROOT)
    validated_joined = validate_joined_dir(joined)
    validated_timeout = _validate_timeout(timeout)
    check(
        not validated_out.is_relative_to(validated_joined) and not validated_joined.is_relative_to(validated_out),
        f"--output and --joined must not overlap: output={validated_out} joined={validated_joined}",
    )
    if validated_out.exists():
        check(not any(validated_out.iterdir()), f"Use a fresh output directory: {validated_out}")

    before = sealed(validated_joined)
    validated_out.mkdir(parents=True, exist_ok=True)
    folder = publish(validated_out, validated_joined, before)
    write(validated_out / "before.json", before["files"])
    results: dict[str, dict[str, object]] = {}
    try:
        for key, steps in scenarios().items():
            directory = validated_out / key
            raw = browser(directory, validated_joined / "shell", dict(key=key, steps=steps), folder, timeout=validated_timeout)
            trace = raw["result"]
            assert isinstance(trace, dict)
            requests = (directory / "requests.txt").read_text(encoding="utf-8").splitlines()
            for path in ("index.html", key + ".js", key + ".wasm", "play.js"):
                check(requests.count(path) == 1, "executable reloaded " + path)
            check(all(f["y"] == 640 for f in trace["frames"]), "vertical drift")
            samples = strict_json_loads((directory / "rss.json").read_bytes())
            check(isinstance(samples, list), "rss.json must be a JSON array")
            assert isinstance(samples, list)
            start = trace["origin"] + trace["loads"][1]["start"]
            end = trace["origin"] + trace["memory"][-1]["ms"]
            ticks = [p["rss"] for p in samples if start <= p["epoch"] <= end]
            memory = trace["memory"] + [r[edge] for r in trace["loads"] for edge in ("before", "after")]
            results[key] = dict(
                instances=trace["instances"],
                touchMs=trace.get("feedbackMs"),
                sampledPeakRss=max(ticks, default=None),
                rssSamples=len(ticks),
                maxJs=max(m["jsUsed"] for m in memory),
                maxWasm=max(m["wasm"] for m in memory),
                loads=[r["result"] for r in trace["loads"]],
                frames=len(trace["frames"]),
                leaks=trace["leaks"],
                errors=trace["errors"],
            )
            if key == "C11":
                results[key]["firstSuccessfulLoadMs"] = next(
                    r["ms"] for r in trace["loads"] if r["name"] == "B" and r["result"] == 0
                )
    finally:
        write(validated_out / "after.json", hashes(validated_joined / "shell"))
        check(before == sealed(validated_joined), "shell was modified")
    write(validated_out / "swap.json", results)
    return 0


def options(argv: Sequence[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT, help="Fresh out-of-repo output directory")
    parser.add_argument("--joined", type=Path, default=DEFAULT_JOINED, help="Pre-existing sealed A-only directory")
    parser.add_argument("--timeout", type=float, default=DEFAULT_BROWSER_TIMEOUT_S, help="Positive finite browser timeout in seconds")
    args = parser.parse_args(argv)
    try:
        args.output = validate_output_dir(args.output, ROOT)
        args.timeout = _validate_timeout(args.timeout)
        args.joined = validate_joined_dir(args.joined)
        if args.output.is_relative_to(args.joined) or args.joined.is_relative_to(args.output):
            raise ValueError(f"--output and --joined must not overlap: {args.output} vs {args.joined}")
    except ValueError as exc:
        parser.error(str(exc))
    return args


if __name__ == "__main__":
    parsed = options()
    raise SystemExit(main(parsed.output, parsed.joined, timeout=parsed.timeout))
