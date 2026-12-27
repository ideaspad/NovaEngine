"""Run build_windows.py --apps D3D12 suites serially on the reserved Windows GPU.

Pass --build <apps output>, --data <make_inputs.py output>, --atlas
<make_atlas.py output> and --out <fresh absolute evidence directory>.
Only the fault executable runs loss.
"""

import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from run_isolated import ROOT, copy_delivery, digest, inventory, read, require, write


PROFILES = ("dev", "ship", "fault")
CASES = ("switch", "hidden", "retire", "direct", "invalid", "control", "load", "atlas")
EXE = "nova_graphics_suite.exe"
MAP = "nova_graphics_suite.map"
TIMEOUT = 120

# Redact in the querying process. The full PNP instance ID never leaves PowerShell.
QUERY = r"""
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$rows = @(Get-CimInstance -ClassName Win32_VideoController -Property Name,PNPDeviceID |
    ForEach-Object {
        if ($_.PNPDeviceID -match '^PCI\\VEN_([0-9A-F]{4})&DEV_([0-9A-F]{4})(?:&|\\|$)') {
            [pscustomobject]@{
                name = $_.Name
                vendor = '0x' + $Matches[1].ToLowerInvariant()
                device = '0x' + $Matches[2].ToLowerInvariant()
            }
        }
    })
ConvertTo-Json -InputObject $rows -Compress
"""
ADAPTER = re.compile(r"adapter vendor=(0x[0-9a-f]{4}) device=(0x[0-9a-f]{4})")
STATS = re.compile(r"statistics ticks=[0-9]+ games=[0-9]+ submitted=([0-9]+) presented=([0-9]+)")
DIAGNOSTIC = re.compile(
    r'D3D12 adapter="([^"]+)" validation=1 presents=([0-9]+) removed=(0x[0-9a-f]{8}) '
    r'errors=0 warnings=0 suppressed=0 leaks=0 audit=1 allocations=0 heaps=0')


def controllers(work):
    path = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    command = [str(path), "-NoProfile", "-NonInteractive", "-Command", QUERY]
    result = subprocess.run(command, capture_output=True, check=True, timeout=30)
    rows = json.loads(result.stdout.decode("utf-8-sig"))
    require(isinstance(rows, list) and rows and not result.stderr, "no PCI video controller inventory")
    for row in rows:
        require(set(row) == {"name", "vendor", "device"} and isinstance(row["name"], str)
                and row["name"].strip() and all(re.fullmatch(r"0x[0-9a-f]{4}", row[k]) for k in ("vendor", "device")),
                "malformed PCI video controller record")
    write(work / "controllers.json", {"command": command, "code": result.returncode, "controllers": rows})
    return rows


def check_build(root):
    summary = read(root / "summary.json")
    require(summary["mode"] == "D3D12" and summary["executed"] is False
            and set(summary["apps"]) == set(PROFILES), "expected build_windows.py --apps output")
    for key, name in (("application", "application.json"), ("sdk", "sdk.json"),
                      ("inputs", "inputs.json"), ("commands", "commands.jsonl")):
        require(digest(root / name) == summary[key], f"changed build manifest: {name}")
    sdk = read(root / "sdk.json")
    require(len({app["executable"] for app in summary["apps"].values()}) == len(PROFILES),
            "identical profile executables")
    for profile, app in summary["apps"].items():
        fault = profile == "fault"
        require((f"graphics/{profile}/include/nova/graphics_test.hpp" in sdk) == fault,
                f"{profile}: wrong test header visibility")
        folder = root / ("build-" + profile)
        for key, name in (("executable", EXE), ("map", MAP)):
            path = folder / name
            require(path.resolve(strict=True) == path and digest(path) == app[key], f"changed artifact: {path}")
        mapped = (folder / MAP).read_text(encoding="utf-8", errors="replace")
        require("__imp_D3D12CreateDevice" in mapped and "__imp_CreateDXGIFactory2" in mapped
                and "nova_graphics:" in mapped and ("loss.cpp.obj" in mapped) == fault,
                f"{profile}: unexpected graphics link map")
    return summary["apps"]


def deliveries(root, dest, profile, names):
    prefix, variant, abi = ("s", "shipping", "3") if profile == "ship" else ("d", "development", "1")
    summary = read(root / "summary.json")
    require(digest(root / "argv.json") == summary["argv"], f"changed arguments: {root}")
    groups = read(root / "argv.json")
    selected = {}
    for name in names:
        key = f"{prefix}/windows/{name}"
        row = groups[key]
        require(isinstance(row, list) and len(row) == 6 and all(isinstance(x, str) for x in row)
                and row[0] == key, f"invalid delivery arguments: {key}")
        copy_delivery(root / "out", dest, row, ("windows", variant, abi))
        for filename, pin in inventory(dest / key).items():
            require(summary["files"][key + "/" + filename] == pin, f"changed payload: {key}/{filename}")
        selected[name] = row
    return selected


def stage(build, data, atlas, work):
    apps = check_build(build)
    plan = []
    for profile in PROFILES:
        cwd = work / "deploy" / profile
        groups = deliveries(data, cwd, profile, ("v05", "v05B", "v05zero", "65", "65B"))
        groups.update(deliveries(atlas, cwd, profile, ("atlasA", "atlasB")))
        for case in CASES + (("loss",) if profile == "fault" else ()):
            names = {"load": ("65", "65B"), "atlas": ("atlasA", "atlasB")}.get(case, ("v05", "v05B", "v05zero"))
            argv = [case, *(arg for name in names for arg in groups[name])]
            binary = build / ("build-" + profile) / EXE
            plan.append({"target": "windows", "profile": profile, "case": case, "argv": argv,
                         "command": [str(binary), *argv], "cwd": str(cwd), "timeout": TIMEOUT,
                         "artifacts": {EXE: apps[profile]["executable"]}, "map": apps[profile]["map"]})
    write(work / "plan.json", plan)
    write(work / "deploy.json", inventory(work / "deploy"))
    return plan


def adapter(lines, cards, *, recovered=False):
    records = [s for s in lines if s.startswith(("adapter ", "recoveredAdapter "))]
    require(records, "missing adapter identity")
    match = ADAPTER.fullmatch(records[0])
    require(match, "invalid adapter identity")
    vendor, device = match.groups()
    expected = [f"recoveredAdapter vendor={vendor} device={device}"] if recovered else []
    require(records[1:] == expected, "unexpected adapter sequence or recovery on a different device")
    # Two identical cards can share both their IDs and display name.
    matches = [c for c in cards if (c["vendor"], c["device"]) == (vendor, device)]
    require("0x0000" not in (vendor, device), "missing physical adapter identifiers")
    require(len(matches) == 1, "unmatched or ambiguous PCI video controller")
    name = matches[0]["name"]
    software = ("software", "warp", "basic render", "basic display", "virtual", "vmware", "remote", "swiftshader")
    require(not any(token in name.lower() for token in software), f"not a physical adapter: {name}")
    return {"vendor": vendor, "device": device, "name": name}


def validate(row, cards):
    lines = row["stdout"]
    case = row["case"]
    require(row["code"] == 0 and not row["stderr"], "failed application or unexpected stderr")
    require([s for s in lines if s.startswith("graphics=")] == [f"graphics=ok case={case}"],
            "missing or conflicting suite termination")
    row["adapter"] = adapter(lines, cards, recovered=case == "loss")
    row["renderer"] = row["adapter"]["name"]
    row["hardware"] = True
    stats = [s for s in lines if s.startswith("statistics ")]
    counts = STATS.fullmatch(stats[0]) if len(stats) == 1 else None
    require(counts and int(counts[1]) == int(counts[2]) > 0, "invalid submission or presentation counts")
    diagnostics = [s for s in lines if s.startswith("D3D12 adapter=")]
    fault = row["profile"] == "fault"
    require(case != "loss" or fault, "loss requires the fault profile")
    require(len(diagnostics) == (2 if case == "loss" else int(fault)), "wrong number of D3D12 audits")
    presents = 0
    for index, line in enumerate(diagnostics):
        match = DIAGNOSTIC.fullmatch(line)
        require(match and match[1] == row["renderer"] and int(match[2]) > 0,
                "failed D3D12 audit or different adapter")
        presents += int(match[2])
        removed = int(match[3], 16)
        expected_loss = case == "loss" and index == 0
        require(removed >= 0x80000000 if expected_loss else removed == 0, "unexpected removal status")
    require(not fault or presents == int(counts[2]), "D3D12 presentation count differs from suite")
    for line in lines:
        if line.startswith("pixels="):
            require(re.fullmatch(r"pixels=[0-9a-f]{16384}", line), "invalid RGBA8 readback")


def execute(work, test, cards):
    folder = work / test["profile"] / test["case"]
    folder.mkdir(parents=True)
    binary = Path(test["command"][0])
    require(binary.resolve(strict=True) == binary and digest(binary) == test["artifacts"][EXE],
            f"executable changed before launch: {binary}")
    row = dict(test, code=None, hardware=False, renderer="", start=time.time(), env={"NOVA_GRAPHICS_SHOW": "0"})
    write(folder / "command.json", row)
    # File streams retain the exact bytes even on an aborted or timed-out host.
    with (folder / "stdout.bin").open("xb") as stdout, (folder / "stderr.bin").open("xb") as stderr:
        try:
            proc = subprocess.run(row["command"], cwd=row["cwd"], env={**os.environ, **row["env"]},
                                  stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr, timeout=TIMEOUT)
            row["code"] = proc.returncode
        except (subprocess.TimeoutExpired, OSError) as exc:
            row["error"] = str(exc)
    row["end"] = time.time()
    for stream in ("stdout", "stderr"):
        path = folder / (stream + ".bin")
        row[stream] = path.read_bytes().decode("utf-8", errors="replace").splitlines()
        row[stream + "Sha256"] = digest(path)
    try:
        require(digest(binary) == test["artifacts"][EXE], "executable changed during execution")
        validate(row, cards)
    except RuntimeError as exc:
        row.setdefault("error", str(exc))
    write(folder / "result.json", row)
    return row


def run(args):
    require(os.name == "nt", "D3D12 suite requires Windows")
    build, data, atlas = (p.resolve(strict=True) for p in (args.build, args.data, args.atlas))
    work = args.out.resolve()
    require(args.out.is_absolute() and not any(work.is_relative_to(root) for root in (ROOT, build, data, atlas)),
            "use a fresh absolute evidence directory outside the checkout and inputs")
    work.mkdir(parents=True)
    result = {"target": "windows", "cases": {}, "start": time.time(), "ok": False, "errors": []}
    try:
        inputs = {"build": build / "summary.json", "data": data / "argv.json", "atlas": atlas / "argv.json",
                  "runner": Path(__file__).resolve()}
        result.update({key: digest(path) for key, path in inputs.items()})
        plan = stage(build, data, atlas, work)
        cards = controllers(work)
        result.update(controllers=digest(work / "controllers.json"), plan=digest(work / "plan.json"),
                      deploy=digest(work / "deploy.json"))
        adapters = set()
        for test in plan:
            key = test["profile"] + "/" + test["case"]
            row = execute(work, test, cards)
            result["cases"][key] = digest(work / key / "result.json")
            if "error" in row:
                result["errors"].append(f"{key}: {row['error']}")
            else:
                adapters.add((row["adapter"]["vendor"], row["adapter"]["device"], row["renderer"]))
            print(key, row.get("error", "ok"), flush=True)
        require(len(result["cases"]) == 25 and len(adapters) == 1, "incomplete run or inconsistent hardware")
        require(inventory(work / "deploy") == read(work / "deploy.json"), "deployed files changed")
        require(all(digest(path) == result[key] for key, path in inputs.items()), "input drift during run")
        check_build(build)
        result.update(renderer=adapters.pop()[2], hardware=not result["errors"], ok=not result["errors"])
    except (OSError, RuntimeError, ValueError, KeyError, TypeError, subprocess.SubprocessError) as exc:
        result["errors"].append(str(exc))
        raise
    finally:
        result["end"] = time.time()
        write(work / "results.json", result)
    require(result["ok"], f"failed D3D12 cases: {result['errors']}")
    print("D3D12 hardware cases", len(result["cases"]), result["renderer"], work / "results.json")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for option in ("build", "data", "atlas", "out"):
        parser.add_argument("--" + option, type=Path, required=True)
    run(parser.parse_args())
