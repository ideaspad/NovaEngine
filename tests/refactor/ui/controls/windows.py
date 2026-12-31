"""Run the installed RFUI-02 private HWND fixture on Windows.

The fixture requires IMM32 to return a nonempty result for the isolated input
context. It neither selects a system IME nor opens the touch keyboard. Directed
test messages and the separately supplied UTF-16 edits are not hardware input.
"""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[4]


def require(ok, message):
    if not ok:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def verify(record):
    require(record["passed"] is True and record["hidden"] is True, "private window replay failed")
    require(record["physicalKeyboard"] is False and record["softKeyboardShown"] is False,
            "unexpected OS input claim")
    result = record["system"]
    require(result["set"] == result["complete"] == 1 and result["resultApplied"] is True,
            "failed to set and complete private HIMC")
    require(result["resultBytes"] == result["readBytes"] == 4 and result["utf16"] == [ord(c) for c in "你好"],
            "actual IMM32 result mismatch")
    size = result["preeditBytes"]
    require(type(size) is int and (size == -1 or 0 <= size <= 131072 and size % 2 == 0)
            and result["preeditRuns"] == int(size > 0), "unexpected IMM32 preedit report")
    require(type(result["observedMessages"]) is int and result["observedMessages"] >= 0 and
            record["injectedMessages"] == 19 + result["preeditRuns"], "wrong directed message count")
    keyboard = record["keyboard"]
    first, second = keyboard["tokens"]
    require(type(first) is int and type(second) is int and first > 0 and second > 0 and first != second and
            keyboard["stoppedOnBlur"] is True, "stale keyboard request")
    require(keyboard["placement"] == [[24, 32, 184, 72], [240, 96, 400, 136]], "wrong candidate exclusion")
    require(record["finalText"] == ["你好", "中🚀好"], "late, missing or duplicated text")


def run(exe, out):
    require(sys.platform == "win32", "requires Windows IMM32")
    exe = Path(exe).resolve(strict=True)
    out = Path(out)
    require(out.is_absolute() and not out.exists(), "expected a new absolute output directory")
    out = out.resolve()
    require(exe.is_file() and not exe.is_relative_to(ROOT) and not out.is_relative_to(ROOT),
            "use an external installed consumer and output directory")
    out.mkdir(parents=True)
    output, errors = out / "stdout.log", out / "stderr.log"
    before = digest(exe)
    runner = Path(__file__).resolve()
    source = digest(runner)
    with output.open("xb") as stdout, errors.open("xb") as stderr:
        process = subprocess.run([exe], cwd=out, stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr,
                                 creationflags=subprocess.DETACHED_PROCESS, timeout=30)
    require(digest(exe) == before and digest(runner) == source, "fixture changed during run")
    require(process.returncode == 0, f"IME fixture failed ({process.returncode}), see {out}")
    require(not errors.stat().st_size, "unexpected fixture diagnostics")
    record = json.loads(output.read_bytes())
    verify(record)
    report = dict(task="RFUI-02-IME", exe=before, runner=source, exit=process.returncode,
                  stdout=digest(output), stderr=digest(errors), record=record)
    path = out / "summary.json"
    path.write_bytes((json.dumps(report, sort_keys=True, indent=2, ensure_ascii=False) + "\n").encode())
    return dict(out=str(out), pin=digest(path))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    print(json.dumps(run(**vars(parser.parse_args()))))
