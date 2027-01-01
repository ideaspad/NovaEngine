"""PLPORT-01. Sample OS settings only. No window, graphics device or game input."""
import argparse
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[5]
DISCONNECTED = 1167
QUERY = """
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
if ((Get-Service -Name Winmgmt).Status -ne 'Running') { throw 'WMI unavailable' }
[ordered]@{
    os = Get-CimInstance Win32_OperatingSystem -Property Caption,Version,OSArchitecture |
        Select-Object Caption,Version,OSArchitecture
    cpu = @(Get-CimInstance Win32_Processor -Property Name,NumberOfCores,NumberOfLogicalProcessors |
        Select-Object Name,NumberOfCores,NumberOfLogicalProcessors)
    video = @(Get-CimInstance Win32_VideoController -Property Name,DriverVersion |
        Select-Object Name,DriverVersion)
} | ConvertTo-Json -Depth 4 -Compress
"""


class Mode(c.Structure):
    # DEVMODEW, display union. Device and form names are deliberately discarded.
    _fields_ = [("device", w.WCHAR * 32), ("versions", w.WORD * 2),
                ("size", w.WORD), ("extra", w.WORD), ("fields", w.DWORD),
                ("display", w.DWORD * 4), ("print", w.WORD * 5), ("form", w.WCHAR * 32),
                ("dpi", w.WORD), ("bits", w.DWORD), ("width", w.DWORD),
                ("height", w.DWORD), ("flags", w.DWORD), ("hz", w.DWORD),
                ("remaining", w.DWORD * 8)]


def require(value, message):
    if not value:
        raise ValueError(message)


def capture():
    require(sys.platform == "win32" and c.sizeof(c.c_void_p) == 8 and c.sizeof(Mode) == 220,
            "Windows x64 Python required")
    system = Path(os.environ["SystemRoot"]) / "System32"
    now = datetime.now(timezone.utc).isoformat()
    machine = json.loads(subprocess.check_output(
        [str(system / "WindowsPowerShell/v1.0/powershell.exe"), "-NoProfile", "-NonInteractive",
         "-Command", QUERY], timeout=30, creationflags=subprocess.CREATE_NO_WINDOW).decode("utf-8-sig"))
    user = c.WinDLL("user32", winmode=0x800)  # LOAD_LIBRARY_SEARCH_SYSTEM32
    mode = Mode(size=c.sizeof(Mode))
    require(user.EnumDisplaySettingsW(None, -1, c.byref(mode)), "primary display unavailable")
    user.MonitorFromPoint.argtypes = [w.POINT, w.DWORD]
    user.MonitorFromPoint.restype = w.HANDLE
    primary = user.MonitorFromPoint(w.POINT(0, 0), 1)
    scale = c.c_int()
    get_scale = c.WinDLL("shcore", winmode=0x800).GetScaleFactorForMonitor
    get_scale.argtypes = [w.HANDLE, c.POINTER(c.c_int)]
    scale_ok = primary and get_scale(primary, c.byref(scale)) == 0
    display = dict(width=mode.width, height=mode.height, nominalHz=mode.hz,
                   scalePercent=scale.value if scale_ok else None,
                   callerSystemDpi=user.GetDpiForSystem(), callerDpiAware=bool(user.IsProcessDPIAware()),
                   remoteSession=bool(user.GetSystemMetrics(0x1000)))

    # SYSTEM_POWER_STATUS, persist only ACLineStatus. No battery identifier.
    power = (c.c_ubyte * 12)()
    ac = power[0] if c.WinDLL("kernel32", winmode=0x800).GetSystemPowerStatus(power) else None
    try:
        caps = c.WinDLL("xinput1_4", winmode=0x800).XInputGetCapabilities
    except (OSError, AttributeError):
        slots = None
    else:
        caps.restype = w.DWORD
        # XINPUT_FLAG_GAMEPAD. Keep only return codes, never poll button or stick state.
        slots = [caps(i, 1, (w.DWORD * 5)()) for i in range(4)]
    return dict(startUtc=now, endUtc=datetime.now(timezone.utc).isoformat(),
                machine=machine, primary=display, acLine=ac, xinputStatus=slots)


def fields(row, keys):
    require(type(row) is dict and set(row) == set(keys.split()), "unexpected fields")


def uint(value):
    return type(value) is int and 0 <= value <= 0xffffffff


def label(value):
    return type(value) is str and bool(value.strip())


def encode(value):
    return (json.dumps(value, ensure_ascii=False, indent=2, sort_keys=True, allow_nan=False)
            + "\n").encode("utf-8")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def summarize(raw):
    fields(raw, "startUtc endUtc machine primary acLine xinputStatus")
    start, end = (datetime.fromisoformat(raw[k]) for k in ("startUtc", "endUtc"))
    require(start.tzinfo == end.tzinfo == timezone.utc and start <= end, "UTC capture interval")
    machine = raw["machine"]
    fields(machine, "os cpu video")
    fields(machine["os"], "Caption Version OSArchitecture")
    require(all(map(label, machine["os"].values())), "missing Windows version")
    require(type(machine["cpu"]) is list and machine["cpu"], "missing CPU")
    for cpu in machine["cpu"]:
        fields(cpu, "Name NumberOfCores NumberOfLogicalProcessors")
        require(label(cpu["Name"]) and all(uint(cpu[k]) and cpu[k] > 0
                for k in ("NumberOfCores", "NumberOfLogicalProcessors")), "invalid processor")
    require(type(machine["video"]) is list, "invalid adapter list")
    for gpu in machine["video"]:
        fields(gpu, "Name DriverVersion")
        require(label(gpu["Name"]) and (gpu["DriverVersion"] is None or label(gpu["DriverVersion"])),
                "invalid video metadata")
    d = raw["primary"]
    fields(d, "width height nominalHz scalePercent callerSystemDpi callerDpiAware remoteSession")
    require(all(uint(d[k]) and d[k] > 0 for k in ("width", "height", "callerSystemDpi"))
            and uint(d["nominalHz"]) and type(d["callerDpiAware"]) is bool
            and type(d["remoteSession"]) is bool, "invalid primary display")
    scale = d["scalePercent"]
    require(scale is None or (uint(scale) and scale > 0), "invalid scale")
    ac, slots = raw["acLine"], raw["xinputStatus"]
    require(ac is None or (uint(ac) and ac in (0, 1, 255)), "invalid power status")
    require(slots is None or (type(slots) is list and len(slots) == 4 and all(map(uint, slots))),
            "invalid XInput sample")
    return dict(schema="PLPORT-01.environment.v1", rawSha256=digest(encode(raw)),
                primaryNominalHz=d["nominalHz"] if d["nominalHz"] > 1 else None,
                primaryScaleDpiEstimate=96 * scale / 100 if scale else None,
                acConnected={0: False, 1: True}.get(ac),
                gamepads=[True if code == 0 else False if code == DISCONNECTED else None
                          for code in slots] if slots else [None] * 4,
                processAdapter=None, d3dFeatureLevel=None, windowDpi=None, physicalPresentHz=None,
                gamepadGameplay=None, releaseApproval=None)


def verify(out, pin):
    report = (out / "report.json").read_bytes()
    require(digest(report) == pin, "report pin mismatch")
    data = (out / "raw.json").read_bytes()
    raw = json.loads(data)
    require(encode(raw) == data and encode(summarize(raw)) == report, "raw or report mismatch")


def record(out):
    out = out.resolve()
    require(not out.is_relative_to(ROOT), "use a fresh external output directory")
    out.mkdir(parents=True, exist_ok=False)
    raw = capture()
    report = encode(summarize(raw))
    (out / "raw.json").write_bytes(encode(raw))
    (out / "report.json").write_bytes(report)
    pin = digest(report)
    verify(out, pin)
    return pin


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    modes = cli.add_subparsers(required=True, dest="mode")
    for op in ("capture", "verify"):
        command = modes.add_parser(op)
        command.add_argument("--out", required=True, type=Path)
        if op == "verify":
            command.add_argument("--pin", required=True)
    args = cli.parse_args()
    if args.mode == "capture":
        print("reportPin", record(args.out))
    else:
        verify(args.out, args.pin)
        print("verified", args.pin)
