"""TASK-012-08. Recount S3 CPU draw batches and S4 application edit samples offline."""
import argparse
import gzip
from hashlib import sha256
import json
import math
from pathlib import Path
import re
import runpy
from statistics import median
import subprocess
import sys

FLOW = Path(__file__).resolve().parent.parent
EDITS = runpy.run_path(str(FLOW / "editscale/verify.py"))
require = EDITS["require"]
GAMES = ("starfall", "starport")
FAULTS = {"invalid": ("field_out_of_range", "repair"), "bad-edge": ("missing_target", "recover-edge"),
          "missed": ("field_out_of_range", "recovered")}


def pinned(path, pin):
    data = path.read_bytes()
    require(sha256(data).hexdigest() == pin, f"changed {path.name}")
    return json.loads(data)


def batches(root, pin):
    # The existing reader imports top-level metrics and evidence modules. Isolate
    # those imports and only run the checked-in offline verifier on the archive.
    doc = pinned(root / "summary.json", pin)
    tool = FLOW.parent / "loop/measurement/run.py"
    command = [sys.executable, "-I", "-B", "-S", "-X", "utf8", tool, "--verify", root, "--pin", pin]
    call = subprocess.run(command, capture_output=True, encoding="utf-8", timeout=120)
    require(call.returncode == 0, f"S3 verification failed: {call.stdout or call.stderr}")
    plan = pinned(root / "plan.json", doc["plan"])
    deps = pinned(root / "inputs/dependencies.json", plan["inputs"]["dependencies.json"])
    games = doc["games"]
    require(plan["games"] == ["Starfall", "Starport"] and set(plan["games"]) == set(games), "batch games")
    for game in games.values():
        rows = game["routes"]
        require(set(rows) == set(plan["modes"]) and len({v["counters"]["sprites"] for v in rows.values()}) == 1,
                "different batch workloads")
    return dict(summaryPin=pin, windowsSdk=deps["sdkPin"], scene=deps["managed"]["Nova.Scene.dll"],
                dotnet=plan["runtime"]["sha256"], trials=plan["trials"], warmup=plan["warmup"],
                framesPerTrial=plan["frames"], games=games)


def measurement(value, integer=False):
    kinds = (int,) if integer else (int, float)
    require(type(value) in kinds and math.isfinite(value) and value >= 0, "invalid measurement")
    return value


def series(values, *, integer=False):
    values = [measurement(v, integer) for v in values]
    require(values, "missing measurement")
    return dict(count=len(values), median=median(values), max=max(values), samples=values)


def check_transition(row, raw, prior, pending):
    """A refusal must retain the shown scene. A successful repair must publish a fresh instance."""
    tag, error = row["step"], row["fault"]
    code = FAULTS[tag][0] if tag in FAULTS else None
    require(error is None if code is None else error and error["code"] == code, f"{tag}: wrong diagnostic")
    require(row["instance"] == raw["csharpFull"]["instance"], f"{tag}: instance mismatch")
    fall = raw["game"] == "starfall"
    base = 40 if fall else 378
    expected = [dict(id=str(i), value=v, dx=v / 2 if fall else 0)
                for i, v in enumerate((base, base, row["value"]), 16)]
    for key in ("csharp", "csharpFull"):
        response = raw[key]
        require(response["stale"] is bool(error) and response["source"]["runtime"] == row["value"]
                and response["state"] == expected, f"{tag}: inconsistent result")
        if error:
            require(response["instance"] == prior["instance"] and row["input"] != prior["digest"]
                    and response["state"] == prior["state"], f"{tag}: replaced last good scene")
        else:
            require(response["digest"] == row["input"], f"{tag}: old content")
            if pending:
                require(FAULTS[pending["step"]][1] == tag and response["instance"] != prior["instance"]
                        and row["input"] != pending["input"], f"{tag}: missing recovery")


def edits_run(run, trace):
    values, faults = [], []
    previous = pending = None
    for row in run["rows"]:
        raw = json.loads(next(trace))
        require((run["game"], run["unrelated"], row["step"], row["input"]) ==
                (raw["game"], raw["unrelated"], raw["step"], raw["input"]), "mismatched edit sample")
        check_transition(row, raw, previous, pending)
        if row["step"] == "open":
            require(raw["csharp"]["state"] == run["cold"]["state"], "wrong initial load")
        if row["fault"]:
            pending = row
        elif pending:
            faults.append(dict(step=pending["step"], input=pending["input"], diagnostic=pending["fault"],
                               retained=pending["digest"], recovery=row["step"], restored=row["digest"]))
            pending = None
        if row["step"].startswith("value-"):
            for key in ("csharp", "csharpFull"):
                require("allocated" in raw[key], f"{run['game']}/{row['step']}/{key}: missing allocated bytes")
            values.append({key: (raw[key]["ms"], raw[key]["allocated"]) for key in ("csharp", "csharpFull")})
        previous = raw["csharpFull"]
    rows = [r for r in run["rows"] if r["step"].startswith("value-")]
    require(not pending and run["commands"] == 1 + 2 * len(run["rows"]) + 4 * len(rows), "incomplete edit run")
    require(type(run["pid"]) is int and run["pid"] > 0, "missing worker PID")
    result = dict(game=run["game"], unrelated=run["unrelated"], pid=run["pid"],
                  processToFirstReplyMs=measurement(run["processMs"]), initialLoadMs=measurement(run["cold"]["ms"]),
                  clientMs=series(r["clientMs"] for r in rows), failures=faults)
    for key in ("csharp", "csharpFull"):
        result[key] = dict(ms=series(v[key][0] for v in values),
                           threadBytes=series((v[key][1] for v in values), integer=True),
                           perEdit={k: rows[0][key][k] for k in ("reads", "parsed", "inventory")})
    return result


def check_builds(report):
    builds = report["builds"]
    require(set(builds) == set(GAMES) and all(b["profile"] == "app" and b["applicationSdk"] == report["sdk"]
                                              for b in builds.values()), "expected two installed previews on one SDK")
    a, b = (builds[g] for g in GAMES)
    pins = [report[k] for k in ("sdk", "runtime", "dotnet")]
    for item in builds.values():
        pins.extend([item["session"], item["files"]["project/types.json"], *item["libraries"].values()])
    require(all(re.fullmatch("[a-f0-9]{64}", p) for p in pins), "invalid build identity")
    require(a["session"] != b["session"] and a["files"]["project/types.json"] != b["files"]["project/types.json"],
            "duplicated game inputs")
    for name in ("Nova.Scene.dll", "Nova.Language.dll"):
        require(a["libraries"][name] == b["libraries"][name], "different " + name)


def edits(root, pin, apps):
    doc = pinned(root / "summary.json", pin)
    check_builds(doc)
    checked = EDITS["verify"](root, pin, apps)
    with gzip.open(root / "samples.jsonl.gz", "rb") as stream:
        runs = [edits_run(run, stream) for run in doc["runs"]]
        require(next(stream, None) is None, "unexpected samples")
    require(EDITS["digest"](root / "samples.jsonl.gz") == doc["tracePin"], "changed trace")
    require(len({run["clientMs"]["count"] for run in runs}) == 1, "different edit counts")
    return dict(summaryPin=pin, tracePin=doc["tracePin"], applicationSdk=doc["sdk"], runtimeSdk=doc["runtime"],
                scene=doc["builds"]["starfall"]["libraries"]["Nova.Scene.dll"], dotnet=doc["dotnet"],
                applicationInputs=checked["applicationInputs"], changes=checked["edits"], errors=checked["errors"],
                runs=runs)


def main():
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("batch", "edits"):
        cli.add_argument("--" + name, type=Path, required=True)
        cli.add_argument("--" + name + "-pin", required=True)
    for game in GAMES:
        cli.add_argument("--" + game, type=Path)
    cli.add_argument("--out", type=Path, help="new UTF-8 JSON file outside the checkout and inputs")
    args = cli.parse_args()
    if bool(args.starfall) != bool(args.starport):
        cli.error("supply both preview directories, or neither")
    apps = {game: getattr(args, game) for game in GAMES} if args.starfall else None
    changes = edits(args.edits, args.edits_pin, apps)
    draw = batches(args.batch, args.batch_pin)
    result = dict(ok=True, schema="nova.play.flow.cpu.v1", spriteBatch=draw, previewEdits=changes,
                  sameDotnet=draw["dotnet"] == changes["dotnet"], sameScene=draw["scene"] == changes["scene"],
                  unmeasured=["saveToVisible", "gameColdStart", "initialLoadAllocation", "gameAllocation",
                              "gamePause", "gameMemory", "gameFrameIntervals", "displayIntervals"])
    if args.out:
        path = args.out.resolve()
        inputs = (FLOW.parents[2], args.batch, args.edits, *(apps or {}).values())
        require(not any(path.is_relative_to(p.resolve()) for p in inputs), "output overlaps inputs")
        data = (json.dumps(result, sort_keys=True, indent=2, allow_nan=False) + "\n").encode()
        with path.open("xb") as file:
            file.write(data)
        return dict(ok=True, pin=sha256(data).hexdigest(), edits=changes["changes"], expectedErrors=changes["errors"])
    return result


if __name__ == "__main__":
    try:
        print(json.dumps(main(), sort_keys=True, indent=2, allow_nan=False))
    except (ValueError, TypeError, KeyError, IndexError, EOFError, StopIteration, OSError,
            OverflowError, subprocess.SubprocessError) as error:
        print(json.dumps(dict(ok=False, reason=str(error) or type(error).__name__)))
        raise SystemExit(2)
