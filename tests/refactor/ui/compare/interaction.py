"""RFUI-03, separate from timing. Run both adapters in their own inactive HWND.

Only the seeded private HIMC supplies the first committed string. Pointer and
escape messages are deliberate replay. The later preedits and retry commit use
the common test adapter directly. No system input or keyboard setting changes.
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import platform
import subprocess
import sys


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
SOURCES = {"legacy": "comparison.rml#claim17", "candidate": "17/4/9/11"}


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def unique(pairs):
    data = dict(pairs)
    require(len(pairs) == len(data), "duplicate JSON key in interaction log")
    return data


def same(actual, expected, name):
    # JSON false, integer zero and a floating-point zero are different evidence.
    if json.dumps(actual, sort_keys=True, allow_nan=False) != json.dumps(expected, sort_keys=True, allow_nan=False):
        raise ValueError(f"unexpected {name}: {actual!r}, expected {expected!r}")


def verify(record, backend):
    """Reject even a common defect in both adapters against fixed expectations."""
    require(type(record) is dict and type(record.get("system")) is dict, "missing IMM32 report")
    system = record["system"]
    size = system.get("preeditBytes")
    require(type(size) is int and (size == -1 or 0 <= size <= 64 and size % 2 == 0), "invalid preedit size")
    require(type(system.get("ime")) is bool and type(system.get("open")) is bool, "missing input configuration")
    count = system.get("unsolicited")
    require(type(count) is int and 0 <= count < 2**32, "invalid unsolicited message count")
    same(system, dict(privateHimc=True, seeded=True, ime=system["ime"], open=system["open"],
                      preeditBytes=size, preeditReads=int(size > 0), resultBytes=4, readBytes=4,
                      utf16=[ord(c) for c in "你好"], applied=1, unsolicited=count), "private HIMC")
    clicks = record.get("clicks")
    require(type(clicks) is list and len(clicks) == 3, "incomplete click sequence")
    previous = 0
    for i, (x, width, action) in enumerate(((760, 80, 0), (760, 120, 1017), (780, 120, 0))):
        click = clicks[i]
        require(type(click) is dict, "invalid click record")
        version = click.get("version")
        require(type(version) is int and 0 < version < 2**64 and
                (version > previous if i < 2 else version == previous), "wrong visible version")
        # The locked RmlUi adapter includes precisely the right edge. Pin the
        # observed trace separately from the half-open interaction contract.
        observed = 1017 if backend == "legacy" and i == 2 else action
        same(click, dict(point=[x, 270], box=[660, 238, width, 64], version=version,
                         source=SOURCES[backend], down=0, up=observed), f"click {i}")
        previous = version
    expected = dict(backend=backend, hidden=True, physicalKeyboard=False, softKeyboardShown=False,
                    system=system, directed=10 + int(size > 0), clicks=clicks,
                    focused=[True, "", ""], immCommit=[True, "你好", ""],
                    injectedPreedit=[True, "你好", "拼音"], replayedEscape=[True, "你好", ""],
                    injectedRetry=[True, "你好", "重来"], injectedCommit=[True, "你好剑", ""],
                    readBack=[True, "你好剑", ""])
    for field, value in expected.items():
        same(record.get(field), value, field)
    require(record.keys() == expected.keys(), "unexpected interaction fields")


def run(legacy, candidate, out):
    require(sys.platform == "win32", "requires Windows IMM32")
    paths = dict(legacy=Path(legacy), candidate=Path(candidate))
    require(all(p.is_absolute() and p.is_file() and not p.resolve().is_relative_to(ROOT)
                for p in paths.values()), "use two absolute external executable paths")
    require(not paths["legacy"].samefile(paths["candidate"]), "two distinct programs required")
    out = Path(out)
    require(out.is_absolute() and not out.resolve().is_relative_to(ROOT), "use a fresh external output")
    out = out.resolve()
    out.mkdir(parents=True)
    files = [HERE / name for name in ("interaction.cpp", "interaction.py", "compare.hpp")]

    def pins():
        return {p.name: digest(p) for p in files} | {k: digest(p) for k, p in paths.items()}

    before = pins()
    require(before["candidate"] != before["legacy"], "identical adapter binaries")
    summary = dict(task="RFUI-03-INPUT", inputs=before, platform=platform.platform(), python=sys.version)
    for backend, path in paths.items():
        log, errors = out / (backend + ".log"), out / (backend + ".err")
        argv = [str(path.resolve(strict=True)), "--interaction"]
        with log.open("xb") as stdout, errors.open("xb") as stderr:
            process = subprocess.run(argv, cwd=out, stdin=subprocess.DEVNULL, stdout=stdout, stderr=stderr,
                                     creationflags=subprocess.DETACHED_PROCESS, timeout=30)
        summary[backend] = dict(exe=before[backend], stdout=digest(log), stderr=digest(errors), exit=process.returncode)
    require(before == pins(), "inputs changed during the replay")
    try:
        for backend in paths:
            entry = summary[backend]
            require(entry["exit"] == 0 and (out / (backend + ".err")).stat().st_size == 0,
                    f"{backend} failed, inspect {out}")
            data = (out / (backend + ".log")).read_bytes()
            require(sha256(data).hexdigest() == entry["stdout"], "replay changed")
            entry["record"] = json.loads(data, object_pairs_hook=unique)
            verify(entry["record"], backend)
        # Real preedit availability can vary by system. The two runs must still
        # have received the same inputs including the optional extra message.
        for key in ("preeditBytes", "preeditReads", "ime", "open"):
            same(summary["legacy"]["record"]["system"][key], summary["candidate"]["record"]["system"][key],
                 "IMM32 comparison " + key)
    except ValueError as exc:
        summary.update(passed=False, firstDifference=str(exc))
        (out / "failure.json").write_text(json.dumps(summary, indent=2) + "\n", "utf-8")
        raise
    legacy_edge = summary["legacy"]["record"]["clicks"][2]
    new_edge = summary["candidate"]["record"]["clicks"][2]
    difference = dict(point=legacy_edge["point"], field="up", expected=0, legacy=legacy_edge["up"],
                      candidate=new_edge["up"]) if legacy_edge["up"] != new_edge["up"] else None
    summary.update(passed=True, semanticPass=difference is None, firstDifference=difference,
                   scope="Verified the recorded inputs and known boundary behavior. No hardware keyboard or display.")
    report = out / "summary.json"
    report.write_text(json.dumps(summary, ensure_ascii=False, sort_keys=True, indent=2) + "\n", "utf-8")
    return dict(out=str(out), pin=digest(report))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("legacy", "candidate", "out"):
        parser.add_argument("--" + key, required=True, type=Path)
    print(json.dumps(run(**vars(parser.parse_args()))))
