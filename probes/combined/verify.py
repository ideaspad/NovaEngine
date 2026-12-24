"""JOIN-01..04. Run from the engine directory. Costs and SWAP reuse the sealed bytes."""
import os
import sys

sys.dont_write_bytecode = True
os.environ["PYTHONDONTWRITEBYTECODE"] = "1"

import argparse
import ctypes
import gzip
from pathlib import Path
import re
import shutil
import subprocess
import time

_HERE_STR = str(Path(__file__).resolve().parent)
if _HERE_STR not in sys.path:
    sys.path.insert(0, _HERE_STR)

import build as b
from build import (
    HERE,
    MATRIX,
    ROOT,
    WORK,
    check,
    hashes,
    sha,
    strict_json_dumps,
    strict_json_loads,
    validate_output_path,
    write,
)

DEFAULT = WORK / "joined"
BROWSER_TIMEOUT = 180
BROTLI_TIMEOUT = 120
AUDIT_TIMEOUT = 120

_BROTLI_COMPRESS_JS = (
    "const fs=require('node:fs'),zlib=require('node:zlib');"
    "const input=fs.readFileSync(0);"
    "const out=zlib.brotliCompressSync(input,{params:{"
    "[zlib.constants.BROTLI_PARAM_QUALITY]:11,"
    "[zlib.constants.BROTLI_PARAM_LGWIN]:22}});"
    "process.stdout.write(out);"
)
_BROTLI_DECOMPRESS_JS = (
    "const fs=require('node:fs'),zlib=require('node:zlib');"
    "const input=fs.readFileSync(0);"
    "process.stdout.write(zlib.brotliDecompressSync(input));"
)
_BROTLI_VERSION_JS = "process.stdout.write(String(process.versions.brotli || 'unknown'));"


def _sample_process_tree_rss_windows(root_pid: int):
    import ctypes.wintypes as wt

    TH32CS_SNAPPROCESS = 0x00000002
    PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    PROCESS_VM_READ = 0x0010
    INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

    class PROCESSENTRY32W(ctypes.Structure):
        _fields_ = [
            ("dwSize", wt.DWORD),
            ("cntUsage", wt.DWORD),
            ("th32ProcessID", wt.DWORD),
            ("th32DefaultHeapID", ctypes.c_size_t),
            ("th32ModuleID", wt.DWORD),
            ("cntThreads", wt.DWORD),
            ("th32ParentProcessID", wt.DWORD),
            ("pcPriClassBase", wt.LONG),
            ("dwFlags", wt.DWORD),
            ("szExeFile", ctypes.c_wchar * 260),
        ]

    class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
        _fields_ = [
            ("cb", wt.DWORD),
            ("PageFaultCount", wt.DWORD),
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
    kernel32.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
    kernel32.CreateToolhelp32Snapshot.restype = wt.HANDLE
    kernel32.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32FirstW.restype = wt.BOOL
    kernel32.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESSENTRY32W)]
    kernel32.Process32NextW.restype = wt.BOOL
    kernel32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
    kernel32.OpenProcess.restype = wt.HANDLE
    kernel32.CloseHandle.argtypes = [wt.HANDLE]
    kernel32.CloseHandle.restype = wt.BOOL

    get_mem = getattr(kernel32, "K32GetProcessMemoryInfo", None)
    if get_mem is None:
        psapi = ctypes.WinDLL("psapi", use_last_error=True)
        get_mem = psapi.GetProcessMemoryInfo
    get_mem.argtypes = [wt.HANDLE, ctypes.POINTER(PROCESS_MEMORY_COUNTERS), wt.DWORD]
    get_mem.restype = wt.BOOL

    snap = kernel32.CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0)
    if not snap or snap == INVALID_HANDLE_VALUE:
        return None
    children: dict[int, list[int]] = {}
    alive: set[int] = set()
    try:
        entry = PROCESSENTRY32W()
        entry.dwSize = ctypes.sizeof(PROCESSENTRY32W)
        ok = kernel32.Process32FirstW(snap, ctypes.byref(entry))
        while ok:
            pid = int(entry.th32ProcessID)
            ppid = int(entry.th32ParentProcessID)
            alive.add(pid)
            children.setdefault(ppid, []).append(pid)
            ok = kernel32.Process32NextW(snap, ctypes.byref(entry))
    finally:
        kernel32.CloseHandle(snap)

    if root_pid not in alive:
        return None

    tree_pids: list[int] = []
    seen: set[int] = set()
    queue = [root_pid]
    while queue:
        cur = queue.pop(0)
        if cur in seen:
            continue
        seen.add(cur)
        tree_pids.append(cur)
        for child in sorted(children.get(cur, ())):
            if child not in seen:
                queue.append(child)

    total_rss = 0
    measured = 0
    for pid in tree_pids:
        handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, False, pid)
        if not handle:
            handle = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
        if not handle:
            continue
        try:
            pmc = PROCESS_MEMORY_COUNTERS()
            pmc.cb = ctypes.sizeof(PROCESS_MEMORY_COUNTERS)
            if get_mem(handle, ctypes.byref(pmc), pmc.cb):
                total_rss += int(pmc.WorkingSetSize)
                measured += 1
        finally:
            kernel32.CloseHandle(handle)

    if measured <= 0:
        return None
    return {
        "epoch": time.time_ns() // 1_000_000,
        "processes": measured,
        "rss": total_rss,
    }


def _sample_process_tree_rss_posix(root_pid: int):
    proc_root = Path("/proc")
    if not proc_root.is_dir():
        return None
    children: dict[int, list[int]] = {}
    alive: set[int] = set()
    for entry in proc_root.iterdir():
        if not entry.name.isdigit():
            continue
        pid = int(entry.name)
        try:
            stat_text = (entry / "stat").read_text(encoding="utf-8", errors="replace")
            rparen = stat_text.rfind(")")
            if rparen < 0:
                continue
            fields = stat_text[rparen + 2:].split()
            if len(fields) < 2:
                continue
            ppid = int(fields[1])
            alive.add(pid)
            children.setdefault(ppid, []).append(pid)
        except (OSError, ValueError):
            continue
    if root_pid not in alive:
        return None
    tree_pids: list[int] = []
    seen: set[int] = set()
    queue = [root_pid]
    while queue:
        cur = queue.pop(0)
        if cur in seen:
            continue
        seen.add(cur)
        tree_pids.append(cur)
        for child in sorted(children.get(cur, ())):
            if child not in seen:
                queue.append(child)
    total_rss = 0
    measured = 0
    for pid in tree_pids:
        try:
            status_text = (proc_root / str(pid) / "status").read_text(encoding="utf-8", errors="replace")
            match = re.search(r"^VmRSS:\s+(\d+)\s+kB$", status_text, re.M)
            if match:
                total_rss += int(match.group(1)) * 1024
                measured += 1
        except (OSError, ValueError):
            continue
    if measured <= 0:
        return None
    return {
        "epoch": time.time_ns() // 1_000_000,
        "processes": measured,
        "rss": total_rss,
    }


def sample_process_tree_rss(root_pid: int):
    if isinstance(root_pid, bool) or not isinstance(root_pid, int) or root_pid <= 0:
        return None
    try:
        if os.name == "nt":
            return _sample_process_tree_rss_windows(root_pid)
        return _sample_process_tree_rss_posix(root_pid)
    except OSError:
        return None


def _run_node_bytes(script: str, payload: bytes = b"", timeout: float = BROTLI_TIMEOUT) -> bytes:
    limit = b._validate_timeout(timeout)
    result = subprocess.run(
        [str(b.NODE), "-e", script],
        input=payload,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        shell=False,
        timeout=limit,
        env=b._safe_env(),
        check=False,
    )
    if result.returncode != 0:
        err = result.stderr.decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"node brotli helper failed ({result.returncode}): {err}")
    return result.stdout


def brotli_version(timeout: float = BROTLI_TIMEOUT) -> str:
    raw = _run_node_bytes(_BROTLI_VERSION_JS, b"", timeout=timeout).decode("utf-8", errors="strict").strip()
    cleaned = re.sub(r"[^0-9A-Za-z._-]", "_", raw)
    return cleaned or "unknown"


def brotli_compress(payload: bytes, timeout: float = BROTLI_TIMEOUT) -> bytes:
    return _run_node_bytes(_BROTLI_COMPRESS_JS, payload, timeout=timeout)


def brotli_decompress(payload: bytes, timeout: float = BROTLI_TIMEOUT) -> bytes:
    return _run_node_bytes(_BROTLI_DECOMPRESS_JS, payload, timeout=timeout)


def _validate_work_path(raw_path: Path, label: str) -> Path:
    resolved = validate_output_path(raw_path, label=label)
    if os.name == "nt":
        check(resolved.drive.lower() == "c:", f"{label} must be on C: drive: {raw_path}")
    return validate_output_path(raw_path, require_under=WORK, label=label)


def options(name):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=WORK / name)
    parser.add_argument("--joined", type=Path, default=DEFAULT)
    if name == "joined":
        parser.add_argument("--prepared", action="store_true", help="Reuse the staged initial link batch")
        parser.add_argument("--active-only", action="store_true", help="Seal playable cells before cost controls finish")
        parser.add_argument("--match", type=Path, help="Require exact identity to an earlier playable seal")
    args = parser.parse_args()
    args.output = _validate_work_path(args.output, "--output")
    args.joined = _validate_work_path(args.joined, "--joined")
    if name == "joined" and args.match is not None:
        args.match = _validate_work_path(args.match, "--match")
    b.environment()
    args.output.mkdir(parents=True, exist_ok=True)
    check(not any(args.output.iterdir()), "Use a fresh output directory under " + str(WORK))
    return args


def _terminate_process(proc: subprocess.Popen) -> None:
    try:
        proc.terminate()
    except OSError:
        pass
    try:
        proc.wait(timeout=5)
        return
    except subprocess.TimeoutExpired:
        pass
    try:
        proc.kill()
    except OSError:
        pass
    try:
        proc.wait(timeout=10)
    except subprocess.TimeoutExpired:
        pass


def browser(directory, site, plan, bundles=None, *, timeout: float = BROWSER_TIMEOUT):
    dir_path = validate_output_path(directory, label="browser directory")
    limit = b._validate_timeout(timeout)
    dir_path.mkdir(parents=True)
    write(dir_path / "plan.json", plan)
    command = [str(b.NODE), str(Path(site) / "chrome.cjs"), str(b.CHROME), str(site)]
    if bundles:
        command.append(str(bundles))
    start = time.monotonic()
    deadline = start + limit
    samples = []
    with (dir_path / "driver.log").open("wb") as log:
        proc = subprocess.Popen(
            command,
            cwd=str(dir_path),
            stdout=log,
            stderr=subprocess.STDOUT,
            shell=False,
            env=b._safe_env(),
        )
        try:
            if plan.get("empty") or plan.get("steps"):
                pid_file = dir_path / "pid.txt"
                while proc.poll() is None:
                    if time.monotonic() >= deadline:
                        _terminate_process(proc)
                        raise subprocess.TimeoutExpired(command, limit)
                    if pid_file.exists():
                        try:
                            text = pid_file.read_text(encoding="utf-8").strip()
                            if text:
                                sample = sample_process_tree_rss(int(text))
                                if sample is not None:
                                    samples.append(sample)
                        except (OSError, ValueError):
                            pass
                    time.sleep(0.05)
                write(dir_path / "rss.json", samples)
            remaining = max(0.1, deadline - time.monotonic())
            rc = proc.wait(timeout=remaining)
        except subprocess.TimeoutExpired:
            _terminate_process(proc)
            raise
    raw = strict_json_loads((dir_path / "raw.json").read_bytes())
    check(not rc and not raw.get("failure"), (dir_path, raw.get("failure"), raw["console"][-3:]))
    data = raw["result"]
    check(data["leaks"] == 0 and not data["errors"] and data["instances"] == 1, dir_path)
    print(dir_path.name, plan["key"], round(time.monotonic() - start, 2), raw.get("processToFeedbackMs"), flush=True)
    return raw


WEB_HOST_BRIDGE_JS = """(function (root, factory) {
  if (typeof module === 'object' && module.exports) {
    module.exports = factory();
  } else {
    root.NovaHostBridge = factory();
  }
})(typeof globalThis !== 'undefined' ? globalThis : this, function () {
  'use strict';
  function probeHost(host) {
    const caps = {
      hasSystemInfo: false,
      webgl2: false,
      maxTextureSize: 0,
      maxTextureImageUnits: 0,
      webglVersion: '',
      webglRenderer: '',
      wxWebAssembly: false,
    };
    const canvas = host && typeof host.createCanvas === 'function' ? host.createCanvas() : null;
    const gl = canvas && typeof canvas.getContext === 'function' ? canvas.getContext('webgl2') : null;
    if (gl) {
      caps.maxTextureSize = Number(gl.getParameter(gl.MAX_TEXTURE_SIZE)) || 0;
      caps.maxTextureImageUnits = Number(gl.getParameter(gl.MAX_TEXTURE_IMAGE_UNITS)) || 0;
      caps.webglVersion = String(gl.getParameter(gl.VERSION) || '');
      const debug = typeof gl.getExtension === 'function' ? gl.getExtension('WEBGL_debug_renderer_info') : null;
      caps.webglRenderer = String(
        (debug && debug.UNMASKED_RENDERER_WEBGL && gl.getParameter(debug.UNMASKED_RENDERER_WEBGL)) ||
        gl.getParameter(gl.RENDERER) || ''
      );
      caps.webgl2 = caps.maxTextureSize > 0 && caps.maxTextureImageUnits > 0;
    }
    return { capabilities: caps, errors: [] };
  }
  return { probeHost: probeHost };
});
"""


def inputs(site):
    site_path = validate_output_path(site, label="site")
    for name in ("index.html", "play.js", "chrome.cjs"):
        shutil.copyfile(HERE / name, site_path / name)
    (site_path / "host_bridge.js").write_text(WEB_HOST_BRIDGE_JS, encoding="utf-8", newline="\n")
    shutil.copyfile(HERE / "game.das", site_path / "A.das")
    binding = sha(
        b"".join(
            (HERE.parent / path).read_bytes()
            for path in (
                "script/host_state.hpp",
                "restore/restore_host_module.hpp",
                "restore/restore_envelope.hpp",
            )
        )
    )
    a = sha((site_path / "A.das").read_bytes())
    write(
        site_path / "lock.json",
        dict(
            binding=binding,
            a=a,
            dependencies={p.name: v for p, v in sorted(b.LOCK.items(), key=lambda kv: kv[0].name)},
            common=sha((HERE.parent / "common/baseline.lock.json").read_bytes()),
        ),
    )
    write(
        site_path / "A.json",
        dict(binding=binding, hash=a, button="加分", views=["得分 %d", "胜利 %d", "失败 %d"]),
    )


def sizes(site, out):
    out_path = validate_output_path(out, label="compressed output")
    site_path = Path(site)
    result = {}
    cache = validate_output_path(WORK / ("brotli-q11-w22-" + brotli_version()), require_under=WORK, label="brotli cache")
    cache.mkdir(parents=True, exist_ok=True)
    for file in sorted(site_path.iterdir(), key=lambda p: p.name):
        if file.suffix == ".cjs" or not file.is_file():
            continue
        payload = file.read_bytes()
        cached = cache / sha(payload)
        if not cached.exists():
            cached.write_bytes(brotli_compress(payload))
        br = cached.read_bytes()
        check(brotli_decompress(br) == payload, "wrong compressed bytes")
        gz = gzip.compress(payload, compresslevel=9, mtime=0)
        check(gzip.decompress(gz) == payload, "wrong gzip bytes")
        (out_path / (file.name + ".br")).write_bytes(br)
        (out_path / (file.name + ".gz")).write_bytes(gz)
        result[file.name] = {"br": len(br), "gzip": len(gz), "raw": len(payload), "sha256": sha(payload)}
    return dict(sorted(result.items()))


def source_lock():
    paths = [HERE, ROOT / "engine/foundation", b.SCRIPT, b.RESTORE, b.UI, HERE.parent / "common"]
    result = {}
    for folder in paths:
        for p in sorted(folder.rglob("*"), key=lambda item: item.relative_to(ROOT).as_posix()):
            if p.is_file() and p.suffix in (".cpp", ".h", ".hpp", ".cmake", ".das", ".json", ".js", ".html", ".cjs", ".txt"):
                result[p.relative_to(ROOT).as_posix()] = sha(p.read_bytes())
    return dict(sorted(result.items()))


def inventory():
    lock = strict_json_loads((HERE.parent / "common/baseline.lock.json").read_bytes())
    check({d["commit"] for d in lock["dependencies"].values()} == set(b.LOCK.values()), "wrong vendor revision")
    for directory in (HERE, HERE.parent / "new-game", HERE.parent / "cost"):
        for file in sorted(directory.glob("*"), key=lambda p: p.name):
            if file.suffix in (".cpp", ".hpp", ".h", ".cc"):
                check(
                    not re.search(
                        r"\bstd\s*::|using\s+namespace\s+std|#\s*include\s*<(?:vector|string|map|memory|array|"
                        r"optional|deque|functional|list|algorithm|variant|tuple|unordered_map)>",
                        file.read_text(encoding="utf-8"),
                    ),
                    file,
                )
    libs = [
        b.R / "libnova_das_full.a",
        b.R / "libnova_das_uriparser.a",
        b.R / "libnova_das_isolated_oz.a",
        b.U / "librmlui.a",
        b.S / "libnova_das_nano.a",
        b.R / "nova_restore_writer.js",
        b.R / "nova_restore_writer.wasm",
        *sorted(b.OBJS.glob("*.o"), key=lambda p: p.name),
    ]
    check(len(libs) == 17, "unexpected object list")
    return {
        "aot": dict(sorted(hashes(b.GEN).items())),
        "commits": {p.name: v for p, v in sorted(b.LOCK.items(), key=lambda kv: kv[0].name)},
        "inputs": source_lock(),
        "objects": dict(sorted((f.name, sha(f.read_bytes())) for f in libs)),
    }


def confirm(manifest, files, inv):
    check(files == manifest["files"], "frozen bytes changed")
    check(manifest["inventory"] == inv, "dependency or source epoch changed")
    check(manifest["programs"] == ["A"], "initial programs changed")


def sealed(folder):
    manifest = strict_json_loads((Path(folder) / "seal.json").read_bytes())
    confirm(manifest, hashes(Path(folder) / "shell"), inventory())
    return manifest


def freeze(out, prepared, keys=MATRIX, match=None):
    out_path = validate_output_path(out, label="freeze output")
    # Optional split phase for an already linked matrix in the same private workspace.
    if not prepared:
        b.dependencies()
        b.objects()
        b.matrix(out_path)
    else:
        staged = validate_output_path(WORK / "initial", require_under=WORK, label="staged")
        journal = [
            strict_json_loads(line)
            for line in (staged / "links/commands.jsonl").read_text(encoding="utf-8").splitlines()
            if line.strip()
        ]
        (out_path / "shell").mkdir()
        for key in keys:
            command = next(row for row in reversed(journal) if row["log"] == key + ".log")
            args = command["argv"]
            check(command["exit"] == 0 and "-Oz" in args and str(b.EM.as_posix() + "/em++.py") in args, key)
            if key.endswith("1"):
                check((b.U / "librmlui.a").as_posix() in args, "foreign RmlUi build")
            for suffix in [".wasm", ".js"]:
                path = staged / "shell" / (key + suffix)
                check(
                    all(
                        Path(a).stat().st_mtime_ns <= path.stat().st_mtime_ns
                        for a in args
                        if a.endswith((".o", ".a"))
                    ),
                    "newer input " + key,
                )
                shutil.copyfile(path, out_path / "shell" / path.name)
        shutil.copyfile(staged / "shell/A.nvprog", out_path / "shell/A.nvprog")
        (out_path / "links").mkdir()
        for name in [*keys, "serialize"]:
            shutil.copyfile(staged / "links" / (name + ".log"), out_path / "links" / (name + ".log"))
            with (out_path / "links/commands.jsonl").open("a", encoding="utf-8", newline="\n") as f:
                row = next(r for r in reversed(journal) if r["log"] == name + ".log")
                print(strict_json_dumps(row, indent=None, sort_keys=True), file=f)
    site = out_path / "shell"
    inputs(site)
    inv = inventory()
    b.run(
        out_path / "audit",
        "owned",
        b.TC / "emsdk/install/bin/llvm-nm.exe",
        "-C",
        *(b.OBJS / (stem + ".o") for stem in ("foundation", "graphics", "control")),
        timeout=AUDIT_TIMEOUT,
    )
    symbols = (out_path / "audit/owned.log").read_text(encoding="utf-8")
    check(
        "FoundationVersionTag" in symbols
        and not re.search(r"std::(?:__\w+::)?(?:vector|map|list|basic_string|unique_ptr)<", symbols),
        "unexpected own target symbols",
    )
    for name in ("source", "ui", "full", "isolated", "nano", "font", "aot"):
        b.run(
            out_path / "audit",
            name,
            b.TC / "emsdk/install/bin/llvm-nm.exe",
            "-C",
            b.OBJS / (name + ".o"),
            timeout=AUDIT_TIMEOUT,
        )
    files = hashes(site)
    expected = {k + s for k in keys for s in (".js", ".wasm")} | {
        "index.html",
        "play.js",
        "chrome.cjs",
        "host_bridge.js",
        "lock.json",
        "A.json",
        "A.das",
        "A.nvprog",
    }
    check(set(files) == expected, "unexpected shell inventory")
    if match:
        earlier = sealed(match)
        check(
            earlier["inventory"] == inv and all(files.get(k) == v for k, v in earlier["files"].items()),
            "different playable and cost builds",
        )
        write(out_path / "matched.json", earlier["files"])
    check(
        all(
            not re.search(r"\bB\.das\b|B\.json|step_host_b", p.read_text(encoding="utf-8"))
            for p in sorted(site.iterdir(), key=lambda item: item.name)
            if p.suffix in (".js", ".cjs", ".das", ".json")
        ),
        "preinstalled game",
    )
    write(out_path / "seal.json", dict(files=files, inventory=inv, sealed_ns=time.time_ns(), programs=["A"]))
    manifest = sealed(out_path)
    negatives = {}
    for name, bad_files, bad_inv in [
        ("glue", files | {"C11.js": sha((site / "C11.js").read_bytes() + b" ")}, inv),
        ("vendor", files, inv | {"commits": {}}),
        ("missing", {k: v for k, v in files.items() if k != "C41.wasm"}, inv),
    ]:
        try:
            confirm(manifest, bad_files, bad_inv)
        except RuntimeError as exc:
            negatives[name] = str(exc)
        else:
            raise RuntimeError("accepted mixed inputs " + name)
    write(out_path / "negative.json", dict(sorted(negatives.items())))
    return site


def verify(out, site, keys=MATRIX):
    out_path = validate_output_path(out, label="verify output")
    summary = {}
    for key in keys:
        raw = browser(out_path / key, site, {"key": key, "join": True})
        data = raw["result"]
        check([f["score"] for f in data["frames"][:4]] == [0, 10, 10, 0], key)
        check("A.das" not in (out_path / key / "requests.txt").read_text(encoding="utf-8") or key[1] == "1", "unexpected source read")
        summary[key] = dict(
            device=data["device"],
            errors=data["errors"],
            feedback=data["frames"][1],
            leaks=data["leaks"],
            restore=data.get("restore"),
            touch=data["touch"],
        )
    write(out_path / "joined.json", dict(sorted(summary.items())))
    if keys != MATRIX:
        sealed(out_path)
        return
    (out_path / "compressed").mkdir()
    result = sizes(site, out_path / "compressed")
    seal = sealed(out_path)
    check(all(seal["files"][n] == row["sha256"] for n, row in result.items()), "size batch changed")
    write(out_path / "sizes.json", result)


if __name__ == "__main__":
    args = options("joined")
    check(not args.active_only or args.prepared, "active-only uses the staged build")
    keys = ["C11", "C21", "C41"] if args.active_only else MATRIX
    verify(args.output, freeze(args.output, args.prepared, keys, args.match), keys)
