"""Offline recount of the installed-assembly CPU runs. An optional pair of apps must match exactly."""
import argparse
import gzip
from hashlib import sha256
import json
from pathlib import Path
from statistics import median


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def check_app(path, game, baseline):
    """Compare independently supplied unedited preview app inputs without launching any code."""
    config = json.loads((path / "application.json").read_bytes())
    require(config["project"] == game and config["profile"] == "preview", "wrong application")
    require(digest(path / "authoring.json") == config["authoringPin"] == baseline["session"], "session")
    if baseline.get("applicationSdk"):
        require(config["sdkId"] == baseline["applicationSdk"], "application SDK")
    types = path / "project/Types"
    code = json.loads((path / "authoring.json").read_bytes())["files"]["code"]
    require({p.relative_to(types).as_posix(): digest(p) for p in types.rglob("*") if p.is_file()} == code, "types")
    for name, pin in {**baseline["files"], **baseline["libraries"]}.items():
        require(digest(path / name) == pin, "input differs " + name)
    assets = path / "project/Assets"
    require({p.relative_to(path).as_posix() for p in assets.rglob("*") if p.is_file()} ==
            {k for k in baseline["files"] if k.startswith("project/Assets/")}, "asset membership")


def check_value(game, extras, data, row):
    """One target change, two unrelated placements, four independent reader paths."""
    fall = game == "starfall"
    default = 40 if fall else 378
    target = (80 if fall else 420) if int(row["step"].split("-")[1]) % 2 == 0 else default
    expected = [dict(id=str(i), value=v, dx=v / 2 if fall else 0)
                for i, v in enumerate([default, default, target], 16)]
    require(target == row["value"] and data["current"]["state"] == expected, "current loader")
    size = 5 + extras
    scene = "Assets/hangar.json" if fall else "Assets/port.json"
    names = {scene, "Assets/ship.json" if fall else "Assets/launch.json", "assets.ids.json",
             "types.json", "nova.project.json"}
    for role in ("python", "csharp", "pythonFull", "csharpFull"):
        full = role.endswith("Full")
        now, raw = row[role], data[role]
        stats = raw["stats"]
        files = stats["readFiles"]
        decoded = stats["parsedFiles"]
        require(raw["digest"] == data["input"] == data["current"]["digest"], "wrong revision")
        if role.startswith("csharp"):
            require(raw["state"] == expected, "wrong live placement or displacement")
        require(now["mode"] == stats["mode"] == ("full" if full else "incremental"), "index")
        require(now["inventory"] == stats["inventoryCount"] == 2 * size, "inventory")
        require(now["bytes"] == stats["bytesRead"] and now["ms"] == raw["ms"], "bytes or time")
        require(now["reads"] == len(files) == 2 * (size if full else 5), "reads")
        require(now["parsed"] == len(decoded) == (size - 3 if full else 1), "parsed")
        require(now["ledgerBytes"] == data["ledger"]["bytes"] and files.count("assets.ids.json") == 2, "ledger")
        if not full:
            require(set(files) == names and decoded == [scene], "unexpected ordinary read")
        else:
            require(len(set(decoded)) == size - 3 and len(set(files)) == size, "incomplete full check")
    for op, title in [("edit", "checkedMs"), ("scope", "scopeMs")]:
        sample = data["noWrite-" + op]
        require(sample["state"] == expected and sample["digest"] == data["input"] and
                sample["stats"]["parsedCount"] == 0 and sample["ms"] == row[title], "no-write control")
    require(row["ledgerMs"] == data["ledger"]["ms"] and row["clientMs"] == data["current"]["ms"], "controls")


def verify(root, pin, apps=None):
    require(digest(root / "summary.json") == pin, "summary pin")
    report = json.loads((root / "summary.json").read_bytes())
    require(digest(root / "samples.jsonl.gz") == report["tracePin"], "raw pin")
    require(len(report["launches"]) == len(report["runs"]), "process count")
    cases, errors, values, cold = set(), 0, 0, []
    if apps:
        for game, path in apps.items():
            check_app(path, game, report["builds"][game])
    with gzip.open(root / "samples.jsonl.gz", "rb") as trace:
        for run in report["runs"]:
            game, extras = run["game"], run["unrelated"]
            require((game, extras) not in cases, "duplicate run")
            cases.add((game, extras))
            require(run["version"]["before"] != run["version"]["after"], "same-byte replacement")
            rows = run["rows"]
            require(run["cold"]["digest"] == rows[0]["input"] and run["processMs"] >= run["cold"]["ms"], "cold")
            previous, measured = None, []
            for row in rows:
                raw = json.loads(next(trace))
                tag = row["step"]
                require((game, extras, tag, row["input"]) ==
                        (raw["game"], raw["unrelated"], raw["step"], raw["input"]), "sequence")
                if row["fault"]:
                    errors += 1
                    require(row["digest"] == previous["digest"] and row["instance"] == previous["instance"], "old view")
                    require(raw["csharp"]["stale"] and raw["csharpFull"]["stale"], "previous ticket not invalid")
                if tag.startswith("value-"):
                    check_value(game, extras, raw, row)
                    measured.append(row)
                    values += 1
                for key in ("csharp", "python", "csharpFull", "pythonFull"):
                    require(raw[key]["source"] == raw["csharp"]["source"] and
                            raw[key]["digest"] == row["digest"] and raw[key]["fault"] == row["fault"], "reader mismatch")
                previous = row
            expected = ["open"] + (["add-override"] if game == "starfall" else [])
            expected += ["value-" + str(i) for i in range(len(measured))] + ["invalid", "repair", "renamed",
                                                                          "bad-edge", "recover-edge"]
            expected += (["missed", "recovered"] if extras else []) + ["same-bytes"]
            require(measured and [r["step"] for r in rows] == expected and rows[-1]["input"] == rows[-2]["input"],
                    "missing control")
            for key, ms in run["medianMs"].items():
                require(ms == median(r[key] if key.endswith("Ms") else r[key]["ms"] for r in measured), "median")
            cold.append(dict(game=game, unrelated=extras, firstMs=run["processMs"], medianMs=run["medianMs"]))
        require(next(trace, None) is None, "unexpected extra samples")
    require({game for game, _ in cases} == {"starfall", "starport"} and
            {n for game, n in cases if game == "starfall"} == {n for game, n in cases if game == "starport"},
            "game coverage")
    return dict(ok=True, applicationInputs=bool(apps), runs=cold, edits=values, errors=errors, pin=pin)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--starfall", type=Path)
    parser.add_argument("--starport", type=Path)
    args = parser.parse_args()
    if bool(args.starfall) != bool(args.starport):
        parser.error("supply both app directories, or neither")
    apps = dict(starfall=args.starfall, starport=args.starport) if args.starfall else None
    print(json.dumps(verify(args.root, args.pin, apps)))
