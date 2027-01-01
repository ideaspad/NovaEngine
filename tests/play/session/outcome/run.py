"""Exercise the read-only CLI on two workspaces. S2 window controls require matching S2 sessions."""
import argparse
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
sys.path.insert(0, str(HERE))
from fixtures import reject, scenario, supplement


def check(ok, message):
    if not ok:
        raise AssertionError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def save(folder, name, obj):
    path = folder / (name + ".json")
    path.write_bytes((json.dumps(obj, ensure_ascii=False, indent=2) + "\n").encode())
    return path


def windows(root, game, versions):
    # S2 has physical input and presentation evidence but no protocol-2 action chain.
    # Do not synthesize a session, command or business request in these recordings.
    summary = json.loads((root / (game + ".json")).read_bytes())
    pin = summary["preview"]["pin"]
    capture, = [p for p in root.glob(f"preview-{game}-*/capture.json") if digest(p) == pin]
    header = json.loads(capture.read_bytes())
    path = capture.parent / "observed.json"
    check(digest(path) == header["files"]["observed.json"], "window recording changed")
    data = json.loads(path.read_bytes())
    check(data["game"] == header["game"] == game and data["profile"] == "preview"
          and header["sessionPin"] == data["sessionPin"] == versions["sessionPin"]
          and header["kitPin"] == versions["sdkId"] and data["buildPin"] == header["buildPin"],
          "wrong preview")
    frames = data["frames"]
    check(len(frames) == header["frames"] == summary["preview"]["frames"] and
          all(f["receipt"]["submitted"] == f["receipt"]["presented"] == f["receipt"]["readback"] == 1
              for f in frames), "incomplete device evidence")
    by_name = {f["name"]: f for f in frames}
    if game == "Starfall":
        motion = {i["placement"]: i["dx"] for i in by_name["final-half"]["view"]["items"]}
        check(motion == {"16": 20, "17": 20, "18": 40} and all(not f["edges"] for f in frames),
              "unexpected hangar control")
        observed = dict(displacement=motion, pointerEdges=0)
    else:
        down, up, air = (by_name[k] for k in ("launch-down", "launch-up", "air-language-up"))
        check(down["mouse"] == ["down", 404, 612] and up["mouse"] == ["up", 404, 612]
              and [f["edges"][0]["kind"] for f in (down, up)] == [2, 3]
              and all(f["edges"][0]["injected"] is False for f in (down, up))
              and not down["view"]["launched"] and up["view"]["launched"]
              and up["view"]["consumed"] and air["view"]["height"] > up["view"]["height"],
              "unexpected launch control")
        observed = dict(pointer=[404, 612], launched=True, heights=[up["view"]["height"], air["view"]["height"]])
    return path, dict(capturePin=pin, observedPin=digest(path), frames=len(frames), observed=observed)


def scenarios(game, versions, recording):
    obs, req, ev = scenario(game, versions=versions)
    yield "confirmed", obs, req, ev, "occurred"
    if recording is not None:
        yield "window-control", obs, req, recording, "insufficient"
    yield "expired", obs, req, dict(ev, latestSeq=req["seq"] + 32), "insufficient"
    rows = [ev["rows"][0], {"event": "disconnect"}]
    yield "lost", obs, req, dict(ev, rows=rows), "insufficient"
    yield "queried", obs, req, dict(ev, rows=[*rows, dict(rows[0], op="query")]), "occurred"
    false = deepcopy(ev)
    fact = false["rows"][0]["state"]["outcome"]["facts"][0]
    fact["after"] = fact["before"]
    yield "false-success", obs, req, false, "not_occurred"
    del false["rows"][0]["state"]["outcome"]["facts"][:]
    yield "missing-fact", obs, req, false, "insufficient"
    reject(ev)
    yield "rejected", obs, req, ev, "not_occurred"
    obs, req, ev = scenario(game, failed=True, versions=versions)
    yield "missing-image", obs, req, ev, "insufficient"
    supplement(obs, ev)
    yield "redrawn", obs, req, ev, "occurred"


def run(cli, game, session, captures, folder):
    folder.mkdir()
    project = session / "project"
    before = {f: digest(f) for f in session.rglob("*") if f.is_file()}

    def query(name, operation, *args):
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", *cli, operation, "--project", project, *args]
        child = subprocess.run(cmd, capture_output=True, timeout=30)
        (folder / (name + ".json")).write_bytes(child.stdout)
        check(child.returncode in (0, 3), (game, name, child.stdout, child.stderr))
        result = json.loads(child.stdout)
        check(result["ok"] is (child.returncode == 0), "CLI exit status mismatch")
        return result

    versions = query("discover", "discover")
    recording, control = windows(captures, game, versions) if captures else (None, None)
    rows = {}
    for name, obs, req, events, expected in scenarios(game, versions, recording):
        source = save(folder, name + "-observation", obs)
        command = save(folder, name + "-request", req)
        proof = events if isinstance(events, Path) else save(folder, name + "-events", events)
        r = query(name, "trace", "--observation", source, "--observation-pin", digest(source),
                  "--request", command, "--events", proof, "--events-pin", digest(proof))
        check(r["status"] == expected and r["hostBound"] and not r["replay"]
              and r["ok"] == (expected != "insufficient")
              and r["eventsPin"] == digest(proof) and r["observationPin"] == digest(source),
              (game, name, r))
        rows[name] = {k: r.get(k) for k in ("status", "reason", "receiptDigest", "stages")}
        rows[name]["events"] = "s2-original-recording" if name == "window-control" else "synthetic"
    check(rows["missing-image"]["receiptDigest"] == rows["redrawn"]["receiptDigest"]
          and rows["false-success"]["reason"] == "false_success"
          and rows["false-success"]["stages"]["feedback"] == "occurred"
          and rows["missing-fact"]["stages"]["effect"] == "insufficient"
          and (not captures or rows["window-control"]["reason"] == "missing_history"), "wrong provenance")
    check({f: digest(f) for f in session.rglob("*") if f.is_file()} == before, "session changed")
    return dict(sessionPin=versions["sessionPin"], sdkId=versions["sdkId"], buildId=versions["buildId"],
                windowControl=control, cases=rows)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    for name in ("sessions", "out"):
        p.add_argument("--" + name, required=True, type=Path)
    p.add_argument("--windows", type=Path, help="S2 capture root for the matching sessions only")
    p.add_argument("--cli", type=Path, default=ROOT / "tools/qa_cli/nova_agent.py")
    p.add_argument("--install-pin", help="external pin for the installed CLI launcher")
    args = p.parse_args()
    out = args.out.resolve()
    check(not any(out.is_relative_to(path.resolve()) for path in (ROOT, args.sessions, args.windows,
                                                                 args.cli.parent) if path),
          "choose a fresh output outside checkout and inputs")
    out.mkdir(parents=True, exist_ok=False)
    cli = [args.cli]
    if args.install_pin:
        cli.extend(["--install-pin", args.install_pin])
    result = {game: run(cli, game, args.sessions / game, args.windows, out / game)
              for game in ("Starfall", "Starport")}
    summary = save(out, "summary", dict(syntheticObservations=True, liveBusinessVerified=False,
                                        cliSha256=digest(args.cli), installPin=args.install_pin, games=result))
    print(json.dumps(dict(summary=str(summary), sha256=digest(summary),
                          queries=sum(len(game["cases"]) for game in result.values()))))


if __name__ == "__main__":
    main()
