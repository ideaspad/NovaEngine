"""PLRACE, PLROUND. Point-in-time observations of our own Windows child only."""
from __future__ import annotations

import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timedelta, timezone
from hashlib import file_digest
import json
import os
from pathlib import Path
import re
import struct
import subprocess
from time import monotonic


def _check(condition, detail):
    if not condition:
        raise ValueError(detail)


def digest(path):
    with path.open("rb") as src:
        return file_digest(src, "sha256").hexdigest()


def _bind(lib, name, result, *args):
    f = getattr(lib, name)
    f.restype, f.argtypes = result, args
    return f


def _ok(value):
    if not value:
        raise c.WinError(c.get_last_error())
    return value


# Only the final ownership field of each OS row is used. Retain four counts
# for our child. No addresses, remote peers or other processes are reported.
# MIB_{TCP,TCP6,UDP,UDP6}ROW_OWNER_PID sizes in bytes.
_TABLES = {"tcp4": (2, 5, 24), "tcp6": (23, 5, 56), "udp4": (2, 1, 12), "udp6": (23, 1, 28)}


def _owned_count(buf, stride, pid):
    _check(len(buf) >= 4, "incomplete endpoint header")
    rows, = struct.unpack_from("<I", buf)
    _check(rows * stride + 4 <= len(buf), "incomplete endpoint table")
    return sum(struct.unpack_from("<I", buf, offset)[0] == pid for offset in range(stride, rows*stride + 1, stride))


def _ports(child):
    lib = c.WinDLL("iphlpapi.dll", use_last_error=True)
    counts = {}
    for kind, (family, category, stride) in _TABLES.items():
        name = "GetExtendedTcpTable" if kind.startswith("tcp") else "GetExtendedUdpTable"
        query = _bind(lib, name, w.DWORD, c.c_void_p, w.LPDWORD, w.BOOL, w.ULONG, c.c_int, w.ULONG)
        capacity = w.DWORD()
        for _ in range(6):  # table size may change between calls
            buf = c.create_string_buffer(capacity.value) if capacity.value else None
            status = query(buf, c.byref(capacity), False, family, category, 0)
            if not status and buf is not None:
                counts[kind] = _owned_count(buf, stride, child.pid)
                break
            _check(status == 122 and 4 <= capacity.value <= 64 << 20, f"{kind} owner query status {status}")
        else:
            raise TimeoutError("unstable endpoint table")
    return counts


_CLR = {"coreclr.dll", "hostfxr.dll", "hostpolicy.dll", "clrjit.dll"}
_GPU = {"dxgi.dll", "d3d12.dll", "d3d12core.dll"}
_PREVIEW = "novadirectpreview.dll"


def _loaded(child, exe):
    # The handle belongs to the exact Popen child. Do not reopen an arbitrary
    # ID after the fact. Fail closed if its entry or process identity diverge.
    kernel = c.WinDLL("kernel32", use_last_error=True)
    pid = _bind(kernel, "GetProcessId", w.DWORD, w.HANDLE)
    modules = _bind(kernel, "K32EnumProcessModules", w.BOOL, w.HANDLE, c.POINTER(w.HMODULE), w.DWORD, w.LPDWORD)
    filename = _bind(kernel, "K32GetModuleFileNameExW", w.DWORD, w.HANDLE, w.HMODULE, w.LPWSTR, w.DWORD)
    process = w.HANDLE(int(child._handle))  # Owned by Popen.
    _check(_ok(pid(process)) == child.pid and child.poll() is None, "lost child")
    handles, length = (w.HMODULE * 2048)(), w.DWORD()
    _ok(modules(process, handles, c.sizeof(handles), c.byref(length)))
    _check(0 < length.value <= c.sizeof(handles) and length.value % c.sizeof(w.HMODULE) == 0,
           "incomplete native module list")
    result = {}
    buffer = c.create_unicode_buffer(32768)
    for i, handle in enumerate(handles[:length.value // c.sizeof(w.HMODULE)]):
        size = _ok(filename(process, handle, buffer, len(buffer)))
        _check(size < len(buffer), "truncated native module name")
        file = Path(buffer.value)
        name = file.name.lower()
        if i == 0:
            _check(file.resolve(strict=True) == exe, "different live executable")
        if (file.is_relative_to(exe.parent) or name in _GPU | _CLR | {"nethost.dll", "clr.dll", "mscoree.dll"}
                or name.startswith(("nova", "msvcp", "vcruntime", "ucrtbase", "mscord", "game.business"))
                or "driverstore" in {part.lower() for part in file.parts}):
            _check(name not in result, f"ambiguous native module {name}")
            result[name] = file.resolve(strict=True)
    return result


def _pins(exe, profile, loaded, manifest):
    root, entry = exe.parent, exe.name.lower()
    _check(profile in ("pack", "preview") and manifest["baseline"]["profile"] == profile, "profile mismatch")
    _check(loaded.get(entry) == exe and {"d3d12.dll", "dxgi.dll", "novasurface.dll"} <= loaded.keys(),
           "missing surface, D3D12 or apphost")
    _check((_PREVIEW in loaded) == (profile == "preview"), "DirectPreview profile mismatch")
    _check(_CLR <= loaded.keys() and "clr.dll" not in loaded, "private CoreCLR not observed")
    _check(all(loaded[k].is_relative_to(root / "runtime") for k in _CLR), "external CoreCLR")
    _check(all(not path.is_relative_to(root) for name, path in loaded.items() if name in _GPU),
           "local D3D12 override")
    pins = {}
    for name, path in loaded.items():
        if name.startswith("nova"):
            _check(path.parent == root, f"external game module {name}")
        if path.is_relative_to(root):
            relative = path.relative_to(root).as_posix()
            pins[name] = digest(path)
            _check(pins[name] == manifest["baseline"]["files"].get(relative), f"unexpected module {relative}")
    return pins


def observe(child: subprocess.Popen, exe: Path, *, profile: str) -> dict:
    """Check the selected child and profile. The caller evaluates the endpoint counts."""
    _check(os.name == "nt" and c.sizeof(c.c_void_p) == 8, "requires Windows x64")
    _check(isinstance(child, subprocess.Popen) and isinstance(child.args, (list, tuple)) and child.args
           and child.poll() is None, "expected the live apphost child")
    exe = Path(exe).resolve(strict=True)
    _check(Path(child.args[0]).resolve(strict=True) == exe and exe.suffix.lower() == ".exe", "different apphost")
    _check(profile == "preview" or (profile == "pack" and len(child.args) == 1), "unexpected launch mode")
    manifest = json.loads((exe.parent / "business/manifest.json").read_bytes())
    start = monotonic()
    loaded = _loaded(child, exe)
    pins = _pins(exe, profile, loaded, manifest)
    counts = _ports(child)
    _check(child.poll() is None, "game ended during observation")
    return dict(pid=child.pid, profile=profile, start=start, time=monotonic(),
                utc=datetime.now(timezone.utc).isoformat(),
                modules={key: str(path) for key, path in loaded.items()}, modulePins=pins, ports=counts)


def _birth(child):
    kernel = c.WinDLL("kernel32", use_last_error=True)
    fp = c.POINTER(w.FILETIME)
    times = _bind(kernel, "GetProcessTimes", w.BOOL, w.HANDLE, fp, fp, fp, fp)
    creation, end, kernel_time, user_time = (w.FILETIME() for _ in range(4))
    _ok(times(w.HANDLE(int(child._handle)), c.byref(creation), c.byref(end),
              c.byref(kernel_time), c.byref(user_time)))
    ticks = creation.dwHighDateTime << 32 | creation.dwLowDateTime
    # datetime.fromisoformat truncates .NET's seventh fractional digit.
    return datetime(1601, 1, 1, tzinfo=timezone.utc) + timedelta(microseconds=ticks // 10)


def business_identity(app, expected_business=None):
    """Keep the bundled A intact even when the executing code is an update."""
    business = app / "business"
    manifest = json.loads((business / "manifest.json").read_bytes())
    installed = ("A", digest(business / "Game.Business.dll"), digest(business / "manifest.json"))
    _check(manifest["version"] == "A" and manifest["moduleSha256"] == installed[1]
           and manifest["entry"] == "Project.Game", "invalid bundled business A")
    if expected_business is None:
        return manifest, installed
    _check(type(expected_business) is tuple and len(expected_business) == 3
           and all(type(value) is str for value in expected_business)
           and re.fullmatch(r"[A-Za-z0-9]{1,64}", expected_business[0])
           and all(re.fullmatch(r"[a-f0-9]{64}", pin) for pin in expected_business[1:]),
           "invalid expected business")
    _check(expected_business == installed if expected_business[0] == "A" else
           all(left != right for left, right in zip(expected_business[1:], installed[1:])),
           "expected business disagrees with bundled A")
    return manifest, expected_business


def _receipt(folder, app, pid, birth, *, expected_business=None):
    matches = []
    for candidate in folder.glob("health-[0-9][0-9].json"):
        _check(candidate.resolve(strict=True) == candidate and candidate.stat().st_size <= 8192,
               "unexpected health receipt")
        data = candidate.read_bytes()
        item = json.loads(data)
        if item["pid"] == pid and datetime.fromisoformat(item["startUtc"]) == birth:
            matches.append((item, data))
    if not matches:
        raise FileNotFoundError("first business frame not yet confirmed for this process")
    _check(len(matches) == 1, "ambiguous process receipt")
    entry, data = matches[0]
    manifest, expected = business_identity(app, expected_business)
    _check(entry["schema"] == "nova.business.health.v1"
           and datetime.fromisoformat(entry["confirmUtc"]) >= birth
           and type(entry["submission"]) is int and entry["submission"] > 0
           and entry["application"] == manifest["baseline"]["application"]
           and entry["profile"] == manifest["baseline"]["profile"]
           and entry["entry"] == manifest["entry"] == "Project.Game"
           and entry["baselineSha256"] == manifest["baselineSha256"]
           and (entry["version"], entry["moduleSha256"], entry["manifestSha256"]) == expected,
           "receipt does not bind to the expected business")
    return entry, data


def health(child: subprocess.Popen, save_root: Path, work: Path, *, expected_business=None) -> dict:
    """Keep the original health bytes for this exact process, even after the slot rolls over."""
    _check(isinstance(child, subprocess.Popen) and isinstance(child.args, (list, tuple)) and child.args
           and child.poll() is None, "expected the live apphost child")
    app = Path(child.args[0]).resolve(strict=True).parent
    item, raw = _receipt(Path(save_root).resolve() / "business", app, child.pid, _birth(child),
                         expected_business=expected_business)
    _check(child.poll() is None, "game exited while confirming business")
    copy = Path(work) / "health.json"
    with copy.open("xb") as file:
        file.write(raw)
    return dict(healthFile=copy.name, healthPin=digest(copy), health=item)
