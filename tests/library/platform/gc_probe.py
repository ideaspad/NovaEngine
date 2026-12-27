"""Generate and audit a V05 GC positive control. Python 3.11+, no app execution.

prepare NEW_DIRECTORY creates a managed diagnostic input for both development builds.
check PACKAGE RECEIPT_SHA256 REPORT REPORT_SHA256 consumes an independently pinned
Windows report.json or desktop Web summary.json with its original adjacent records.
Run the platform's full interaction verifier separately. Forced collections and
allocations are diagnostic only and must not enter standard performance results.
"""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys

from windows import evidence as win
from windows.evidence import require

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools/project_builder"))
from nova_builder import platform as builder


PROBE = b"""            // Diagnostic input only. One array and one full collection on each marked frame.
            int probeBytes = 0;
            if (scope->frameId == 2 || scope->frameId == 4)
            {
                int highest = GC.MaxGeneration;
                if (highest < 0 || highest > 2) return Failed;
                probeBytes = scope->frameId == 2 ? 4096 : 5120 + highest * 1024;
                var probe = new byte[probeBytes];
                GC.Collect();
                GC.KeepAlive(probe);
            }
"""
GUARD = b"""            // Check the actual reported delta, including array overhead, before publishing.
            if (probeBytes != 0 && (words[15] != 0 || words[14] < probeBytes || words[14] >= probeBytes + 1024))
                return Failed;
"""
READINGS = b"""            Pair(words + 14, (ulong)(GC.GetAllocatedBytesForCurrentThread() - before));
            words[16] = (uint)(GC.CollectionCount(0) - current.Gen0);
            words[17] = (uint)(GC.CollectionCount(1) - current.Gen1);
            words[18] = (uint)(GC.CollectionCount(2) - current.Gen2);
"""
FIELDS = ("managedBytes", "gc0", "gc1", "gc2")


def project():
    root = Path(__file__).resolve().with_name("project")
    names = {"Game.cs", "native.cpp", "project.cpp", "project.h"}
    require({p.name for p in root.iterdir()} == names, "expected the four V05 project files")
    files = {name: (root / name).read_bytes() for name in sorted(names)}
    game = files["Game.cs"]
    eol = b"\r\n" if b"\r\n" in game else b"\n"
    marker = READINGS.replace(b"\n", eol)
    require(game.count(marker) == 1 and b"GC.Collect();" not in game, "expected original V05 Frame readings")
    files["Game.cs"] = game.replace(marker, (PROBE + READINGS + GUARD).replace(b"\n", eol))
    return files


def hashes(files):
    return {name: sha256(data).hexdigest() for name, data in files.items()}


def prepare(out):
    require(not out.resolve().is_relative_to(ROOT), "choose a new directory outside the checkout")
    files = project()
    out.mkdir(parents=True)
    for name, data in files.items():
        with (out / name).open("xb") as stream:
            stream.write(data)
    expected = hashes(files)
    require(builder._files(out) == expected, "diagnostic copy mismatch")
    return expected


def integer(row, key):
    # JSON false, 0 and 0.0 compare equal in Python but carry different evidence.
    value = row[key]
    require(type(value) is int and value >= 0, f"invalid integer {key}")
    return value


def counters(sample):
    values = [integer(sample, key) for key in FIELDS]
    require(values[0] < 2**64 and max(values[1:]) < 2**32, "invalid counter value")
    return values


def measure(samples):
    """Each sample has the running allocation sum and the latest GC deltas since Start."""
    require(len(samples) >= 5, "need the first four frames and a subsequent frame")
    for frame, row in enumerate(samples, 1):
        require(integer(row, "frame") == frame, "missing or duplicate frame")
    rows = [counters(row) for row in samples]
    require(all(all(a <= b for a, b in zip(prev, cur)) for prev, cur in zip(rows, rows[1:])),
            "decreasing cumulative counter")
    second, fourth = ([b - a for a, b in zip(rows[i - 1], rows[i])] for i in (1, 3))
    # The game rejects an increment outside its selected 1024-byte window.
    highest = (fourth[0] - 5120) // 1024
    require(4096 <= second[0] < 5120 and 0 <= highest <= 2,
            f"unexpected allocation steps {second[0]}, {fourth[0]}")
    supported = list(range(highest + 1))
    positive = [i for i in supported if second[i + 1] and fourth[i + 1]]
    points = [*rows[:4], rows[-1]]
    above = {str(i): [p[i + 1] for p in points] for i in range(highest + 1, 3)}
    stable = rows[2] == rows[1] and all(row == rows[3] for row in rows[4:])
    return dict(samples=len(rows), firstFourAndLast=points, frame2Delta=second, frame4Delta=fourth,
                inferredMaxGeneration=highest, supported=supported, positiveAtBoth=positive,
                missingPositiveAtBoth=[i for i in supported if i not in positive], aboveMaxRaw=above,
                retained=stable, passed=stable and bool(positive))


def windows(package, pin, folder, report):
    identity = win.unpack(package, pin)
    require(report["package"] == identity and set(report["runs"]) == set(win.RUNS),
            "Windows identity or runs")
    sessions = {}
    for name in win.RUNS:
        expected = report["runs"][name]
        path = folder / name
        trace = builder._read(path / "trace.json", expected["trace"])
        require(trace["package"] == identity and integer(trace, "returncode") == 0 and "error" not in trace
                and "forcedStop" not in trace, "wrong or failed process")
        data = (path / "stdout.log").read_bytes()
        require(sha256(data).hexdigest() == trace["stdout.log"], "Windows log digest")
        rows = [win.parse(line) for line in data.decode("ascii").splitlines()]
        start = win.one(rows, "START", mode="managed", profile="development")
        stop = win.one(rows, "STOP", ok=1, released=1)
        require(win.num(start, "pid") == integer(trace, "pid") > 0 and rows[0] == start and rows[-1] == stop
                and win.num(stop, "sourceReferences") == 0,
                "wrong Windows process or order")
        win.check_session(rows, start, stop, identity)
        samples = win.select(rows, "SAMPLE")
        win.sdk_costs(samples, stop)
        result = measure([{k: win.num(row, k) for k in ("frame", *FIELDS)} for row in samples])
        require(integer(expected, "frameCount") == integer(expected, "sampleCount") == len(samples)
                and counters(expected["game"]) == result["firstFourAndLast"][-1], "Windows report mismatch")
        sessions[name] = dict(result, rawSha256=trace["stdout.log"])
    require(sessions["first"]["rawSha256"] != sessions["restart"]["rawSha256"], "reused Windows run")
    return sessions


def web_visit(visit, build_id, stats):
    require(visit["errors"] == [] and visit["cache"] == stats["cache"], "failed or mixed Web visit")
    require(not any(r.get("type") == "error" for r in visit["console"]), "Web console error")
    events = [json.loads(r["text"][9:], object_pairs_hook=win.unique) for r in visit["console"]
              if r.get("text", "").startswith("NOVA_WEB {")]
    require(not any(e["event"] in ("error", "stopInputError", "interrupted") for e in events),
            "Web error event")
    names = ("application", "startup", "sample", "present", "release", "stopped")
    events = [e for e in events if e["event"] in names]
    app, start, *body, release, stop = events
    require(tuple(e["event"] for e in (app, start, release, stop)) == names[:2] + names[-2:]
            and app["appBuildId"] == build_id and integer(app, "status") == 0
            and start["language"] == "managed" and start["profile"] == "dev", "Web startup mismatch")
    samples, draws = [], []
    for e in body:
        frame = integer(e, "frame")
        if e["event"] == "sample":
            require(type(e["readback"]) is bool, "invalid Web readback flag")
            require(integer(e, "sdkCalls") == frame * 8 and integer(e, "batched") == frame * 3
                    and integer(e, "copiedBytes") == frame * 24, "Web workload")
            samples.append(e)
        else:
            require(e["event"] == "present" and samples and e["managed"] is True
                    and frame == len(samples) and counters(e) == counters(samples[-1]),
                    "Web draw mismatch")
            draws.append(frame)
    require(draws and draws == [s["frame"] for s in samples if s["readback"]],
            "missing or duplicate Web draw")
    result = measure(samples)
    require(stop["ok"] is True and integer(stop, "status") == 0
            and all(integer(release, k) == 0 for k in ("status", "runtime", "sourceReferences"))
            and release["display"] is False and release["state"] is False
            and integer(release, "frame") == integer(release, "gameFrames") == len(samples)
            and integer(stop, "frame") == len(samples), "Web shutdown")
    require(isinstance(stats["gc"], list) and len(stats["gc"]) == 3, "expected three Web GC counters")
    final = dict(zip(FIELDS, [stats["managedBytes"], *stats["gc"]]))
    require(integer(stats, "sampleFrame") == len(samples)
            and counters(final) == result["firstFourAndLast"][-1], "Web stats mismatch")
    return result


def web(receipt, pin, folder, summary):
    tag = "dev-managed"
    package = summary["packages"][tag]
    require(summary["errors"] == [] and summary["startupOnly"] is False and summary["variantHalf"] is False
            and package["receipt"] == pin and package["buildId"] == receipt["buildId"]
            and package["sdkBuildId"] == receipt["sdkBuildId"], "wrong Web package or exercise")
    run, = [r for r in summary["runs"] if r["tag"] == tag]
    require(run["name"] == "dev-managed-1", "unexpected Web run")
    raw = builder._read(folder / "dev-managed-1/raw.json", run["sha256"])
    require(all(raw[k] is False for k in ("connected", "listening", "profileRetained"))
            and raw["lifecycle"] == ["listening", "launched", "context-closed", "disconnected", "server-closed"],
            "unfinished Web run")
    require(raw["errors"] == [] and integer(raw, "pid") > 0 and raw["tag"] == tag and raw["receipt"] == pin
            and [v["cache"] for v in raw["visits"]] == ["first", "repeat"], "Web run or visits mismatch")
    return {v["cache"]: dict(web_visit(v, receipt["buildId"], stat), rawSha256=run["sha256"])
            for v, stat in zip(raw["visits"], run["stats"], strict=True)}


def check(package, pin, report, report_pin):
    receipt = builder._read(package / "receipt.json", pin)
    inputs = receipt["inputs"]
    expected = hashes(project())
    require(receipt["language"] == "managed" and receipt["profile"] == "development"
            and inputs["project"] == expected
            and all(inputs["sources"]["project/" + k] == v for k, v in expected.items()),
            "expected the diagnostic managed development project")
    builder.verify(package=package, pin=pin)
    evidence = builder._read(report, report_pin)
    if receipt["target"] == "windows":
        sessions = windows(package, pin, report.parent, evidence)
    else:
        sessions = web(receipt, pin, report.parent, evidence)
    return dict(scope="diagnostic-only", target=receipt["target"], receipt=pin, report=report_pin,
                buildId=receipt["buildId"], fields=FIELDS, sessions=sessions,
                passed=all(s["passed"] for s in sessions.values()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    commands.add_parser("prepare").add_argument("out", type=Path)
    audit = commands.add_parser("check")
    audit.add_argument("package", type=Path)
    audit.add_argument("receipt_sha256")
    audit.add_argument("report", type=Path)
    audit.add_argument("report_sha256")
    args = parser.parse_args()
    try:
        if args.action == "prepare":
            result = prepare(args.out)
        else:
            result = check(args.package, args.receipt_sha256, args.report, args.report_sha256)
    except (OSError, ValueError, TypeError, KeyError, IndexError, AttributeError) as error:
        parser.error(str(error))
    print(json.dumps(result, indent=2))
    return 0 if result.get("passed", True) else 1


if __name__ == "__main__":
    sys.exit(main())
