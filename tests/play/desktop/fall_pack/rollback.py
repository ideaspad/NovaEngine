"""Temporarily deny reads to the single confirmed module in this run's isolated save."""
from contextlib import contextmanager
import ctypes
from ctypes import wintypes
import json
from time import monotonic
from uuid import UUID

from accounts import require, sha


@contextmanager
def hold(path):
    kernel = ctypes.WinDLL("kernel32", use_last_error=True, winmode=0x800)
    open_file = kernel.CreateFileW
    open_file.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                          wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    open_file.restype = wintypes.HANDLE
    close = kernel.CloseHandle
    close.argtypes = [wintypes.HANDLE]
    close.restype = wintypes.BOOL
    invalid = ctypes.c_void_p(-1).value
    lock = open_file(str(path), 0x80000000, 0, None, 3, 0x80, None)  # read only, OPEN_EXISTING
    if lock == invalid:
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        second = open_file(str(path), 0x80000000, 7, None, 3, 0x80, None)
        if second != invalid:
            close(second)
            raise ValueError("module unexpectedly readable during exclusive hold")
        error = ctypes.get_last_error()
        require(error == 32, f"expected ERROR_SHARING_VIOLATION, got {error}")
        yield error
    finally:
        if not close(lock):
            raise ctypes.WinError(ctypes.get_last_error())


@contextmanager
def fault(save, folder, inputs, confirmed):
    slot = UUID(confirmed["journal"]["Current"]["Id"]).hex
    store = save / "business" / inputs["baselinePin"]
    module = store / slot / "Game.Business.dll"
    require(module.resolve(strict=True) == module and module.stat().st_nlink == 1,
            "expected a regular module belonging to the isolated save")
    digest = sha(module.read_bytes())
    require(digest == inputs["B"]["modulePin"], "unexpected active module")
    with hold(module) as error:
        start = monotonic()
        yield
        stop = monotonic()
    require(sha(module.read_bytes()) == digest, "module changed")
    journal = (store / "selection.json").read_bytes()
    with (folder / "quarantine.json").open("xb") as stream:
        stream.write(journal)
    with (folder / "hold.json").open("x", encoding="utf8") as stream:
        json.dump(dict(start=start, end=stop, error=error, slot=slot, modulePin=digest), stream)


def verify(read, folder, work, inputs, before, proof):
    check = read(folder / "hold.json")
    require(check["slot"] == UUID(before["journal"]["Current"]["Id"]).hex
            and check["modulePin"] == inputs["B"]["modulePin"] and check["error"] == 32
            and 0 < check["start"] <= proof["start"] < proof["end"] <= check["end"],
            "lock does not cover fallback launch")
    health = read(work / "health.json")
    require(health["version"] == "A" and health["baselineSha256"] == inputs["baselinePin"]
            and health["generation"] == 4 and health["attempt"] is None
            and health["recovery"] == "confirmed_changed", "missing recovery from unavailable confirmed B")
    file = folder / "quarantine.json"
    require(read(file) == dict(Generation=4, Current=None, Previous=None, Ready=None, Attempt=None,
                               Quarantined=[inputs["B"]["manifestPin"]]), "missing quarantine of B")
    proof["rollback"] = dict(before=before, quarantinePin=sha(file.read_bytes()),
                             lockPin=sha((folder / "hold.json").read_bytes()), hold=check)
    return health
