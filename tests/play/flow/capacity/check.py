"""Check the installed preview DLL with both consumers. Only --device opens windows."""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import time


ROOT = Path(__file__).resolve().parents[4]
SPEC = importlib.util.spec_from_file_location("preview_checks", ROOT / "tests/refactor/consumer/preview/check.py")
legacy = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(legacy)
require, digest, inventory = legacy.require, legacy.digest, legacy.inventory
CASES = (("multi", "check/preview_capacity.exe", ["--device"]), ("legacy", "old-ready/preview_probe.exe", []))


def receipts(text):
    rows = text.splitlines()
    require(len(rows) == 11 and rows[0] == "contract ok (no window)", "incomplete capacity log")
    devices = set()
    board = None
    for index, count in enumerate((3, 1, 16, 32, 3)):
        for seq in (1, 2):
            row = re.fullmatch(r"capacity=(\d+) device=(\d+) frame=(\d+) vendor=(\d+) adapter=(\d+) "
                               r"draws=(\d+) pixels=(\d+)", rows[index * 2 + seq], re.ASCII)
            require(row is not None, "invalid receipt")
            capacity, device, frame, vendor, adapter, draws, pixels = map(int, row.groups())
            require((capacity, frame, draws, pixels) == (count, seq, count + 1, 132 * 8), "wrong frame")
            if seq == 1:
                require(0 < device < 2**64 and device not in devices, "display reused")
                devices.add(device)
                current = device
            board = board or (vendor, adapter)
            require(device == current and board == (vendor, adapter) and 0 < vendor < 2**32 and
                    0 < adapter < 2**32, "display changed")
    return board


def programs(work, dll_pin):
    require(digest(work / "sdk/bin/NovaDirectPreview.dll") == dll_pin, "wrong installed DLL")
    for name, path, args in CASES:
        exe = work / path
        require(digest(exe.parent / "NovaDirectPreview.dll") == dll_pin, "wrong deployed DLL")
        yield name, exe, dict(program=exe.name, pin=digest(exe), dll=dll_pin, args=args)


def record(work, out, dll_pin):
    require(not out.is_relative_to(ROOT) and not out.exists(), "use a new external output")
    results = {}
    inputs = list(programs(work, dll_pin))
    out.mkdir()
    env = {key: os.environ[key] for key in ("SYSTEMROOT", "WINDIR", "PROGRAMDATA", "SYSTEMDRIVE")}
    env.update(PATH=str(Path(env["SYSTEMROOT"]) / "System32"), TEMP=str(work / "tmp"), TMP=str(work / "tmp"))
    for name, exe, program in inputs:
        folder = out / name
        folder.mkdir()
        start = time.time()
        with (folder / "stdout.log").open("xb") as log, (folder / "stderr.log").open("xb") as err:
            case = subprocess.run([exe, *program["args"]], cwd=folder, env=env, stdout=log, stderr=err, timeout=90)
        results[name] = dict(program, rc=case.returncode, start=start, end=time.time(), files=inventory(folder))
    (out / "raw.json").write_text(json.dumps(results, indent=2) + "\n", encoding="utf-8")
    return digest(out / "raw.json")


def verify(work, out, pin, dll_pin):
    require(digest(out / "raw.json") == pin, "wrong receipt pin")
    records = json.loads((out / "raw.json").read_bytes())
    require(set(records) == {"multi", "legacy"}, "missing or extra case")
    for name, _, program in programs(work, dll_pin):
        case = records[name]
        require(case == dict(program, rc=0, start=case["start"], end=case["end"], files=inventory(out / name)),
                "unexpected executable, result or files")
        require(case["start"] <= case["end"], "clock mismatch")
    require(records["multi"]["end"] <= records["legacy"]["start"], "overlapping probes")
    require(set(records["multi"]["files"]) == {"stdout.log", "stderr.log"} and
            not (out / "multi/stderr.log").read_bytes(), "unexpected capacity diagnostics")
    board = receipts((out / "multi/stdout.log").read_text(encoding="ascii"))
    old = legacy.validate(out / "legacy")
    require(all(tuple(row[4:6]) == board for row in old["frames"]), "different adapters")
    methods = legacy.native.preview_exports((work / "exports.log").read_text(encoding="utf-8", errors="replace"))
    return dict(adapter=board, multiFrames=10, legacyFrames=len(old["frames"]), exports=sorted(methods), pin=pin)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--work", type=Path, required=True)
    parser.add_argument("--dll-pin", required=True)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--device", type=Path, help="new directory for a reserved Windows-GPU session")
    group.add_argument("--verify", type=Path, help="replay a prior session offline")
    parser.add_argument("--pin", help="expected raw.json SHA-256 (required for --verify)")
    args = parser.parse_args()
    if bool(args.verify) != (args.pin is not None):
        parser.error("supply --pin only with --verify")
    directory = (args.device or args.verify).resolve()
    build = args.work.resolve(strict=True)
    pin = record(build, directory, args.dll_pin) if args.device else args.pin
    print(json.dumps(verify(build, directory, pin, args.dll_pin)))
