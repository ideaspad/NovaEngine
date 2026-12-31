"""Read-only provenance checks on RFLOAD-02 and a separate preview of A."""

import argparse
from hashlib import file_digest, sha256
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CLI = ROOT / "tools/qa_cli/inspect_impact.py"
sys.path.insert(0, str(HERE))
try:
    from observation import observe, verify_observation
    from test_impact import check_api, check_candidate, check_frame, require
finally:
    del sys.path[0]


def fingerprint(root):
    """Include paths and modification times so an identical rewrite is visible."""
    result = {}
    for p in sorted([root, *root.rglob("*")]):
        require(not p.is_symlink() and p.resolve() == p, f"indirect input: {p}")
        meta = p.stat()
        digest = None
        if p.is_file():
            with p.open("rb") as stream:
                digest = file_digest(stream, "sha256").hexdigest()
        result[p.relative_to(root).as_posix()] = (meta.st_mtime_ns, digest)
    return result


def write(path, data):
    raw = (json.dumps(data, sort_keys=True, indent=2, ensure_ascii=False, allow_nan=False) + "\n").encode()
    with path.open("xb") as stream:
        stream.write(raw)
    return sha256(raw).hexdigest()


def project_files(root):
    return {p.relative_to(root).as_posix(): p.read_bytes() for p in root.rglob("*") if p.is_file()}


def invoke(out, label, project, observation, status, *, reason=None, options=(), bad_pin=False):
    case = out / label
    case.mkdir()
    packet = case / "observation.json"
    pin = write(packet, observation)
    command = [sys.executable, "-B", "-X", "utf8", str(CLI), "--project", str(project),
               "--observation", str(packet), "--pin", "0" * 64 if bad_pin else pin,
               "--out", str(case / "inspection"), *options]
    if sys.flags.optimize:
        command.insert(1, "-O")
    env = dict(os.environ, TEMP=str(case), TMP=str(case), TMPDIR=str(case), PYTHONDONTWRITEBYTECODE="1")
    with (case / "stdout.log").open("xb") as stdout, (case / "stderr.log").open("xb") as stderr:
        result = subprocess.run(command, cwd=ROOT, env=env, stdout=stdout, stderr=stderr, timeout=60)
    require(sha256(packet.read_bytes()).hexdigest() == pin, "CLI rewrote its input")
    report = case / "inspection/report.json"
    wanted = {"candidate": 0, "refused": 3, "invalid": 2}[status]
    require(result.returncode == wanted,
            f"{label}: expected exit {wanted}, got {result.returncode}. Check {case}.")
    event = dict(argv=command, code=result.returncode, observation=pin)
    if status == "invalid":
        require(not report.exists(), "invalid input produced an impact report")
        require(b"pin mismatch" in (case / "stderr.log").read_bytes(), "unexpected reason for refusal")
        return event
    raw = report.read_bytes()
    item = json.loads(raw)
    result = json.loads((case / "stdout.log").read_bytes())
    require(item["status"] == result["status"] == status and item["writesAuthorized"] is False,
            f"{label}: result or authorization")
    require(item["observationPin"] == pin and result["report"] == sha256(raw).hexdigest(), "CLI digest mismatch")
    require(item["hostClosed"] is True and item["liveRevalidationRequired"] is True
            and item["candidateScope"] == "observed_frame_only", "unsupported live-session claim")
    require(item["observation"] == observation["selection"], "CLI lost the original observation")
    if reason:
        require(reason in item["reasons"], f"{label}: expected {reason}, got {item['reasons']}")
    if status == "candidate":
        check_candidate(project_files(project), observation, item)
    else:
        require(item["candidate"] is None and item["reasons"], f"{label}: refusal exposed a candidate")
        if label == "archive-a":
            require(item["target"] == observation["selection"]["address"]
                    and item["source"]["layer"] == "default" and item["source"]["runtime"] == 1,
                    "stale evidence must still identify the original source")
    event.update(report=result["report"], status=status, reasons=item["reasons"],
                 pixel=observation["pixel"], frame=observation["selection"]["frame"])
    return event


def tool_hashes():
    sources = (Path(__file__).resolve(), HERE / "test_impact.py", HERE / "observation.py", CLI,
               ROOT / "tools/asset_baker/nova_baker/asset_impact.py",
               HERE.parent / "load/windows/inspect_frame.py")
    return {p.relative_to(ROOT).as_posix(): sha256(p.read_bytes()).hexdigest() for p in sources}


def run(archive, archive_pin, current, current_pin, out):
    require(all(not out.is_relative_to(p) for p in (ROOT, archive, current)),
            "use a fresh output directory outside the repository and both input trees")
    initial = {root / name: fingerprint(root / name)
               for root in (archive, current) for name in ("project", "work")}
    tools = tool_hashes()
    out.mkdir(parents=True)
    cases = {}

    def inspect(name, live, frame, x, y, status, reason=None):
        root, pin = (current, current_pin) if live else (archive, archive_pin)
        data = observe(root, pin=pin, frame=frame, x=x, y=y)
        packet = verify_observation(root, data, pin=pin)
        require(packet["mode"] == ("current" if live else "archive"), f"{name}: wrong recording")
        require(packet["summaryPin"] == pin and packet["selection"]["frame"] == frame, f"{name}: wrong source")
        project = root / ("work" if live or frame == 59 else "project")
        cases[name] = invoke(out, name, project, packet, status, reason=reason)
        return packet

    try:
        a = inspect("current-a", True, 1, 680, 258, "candidate")
        first = inspect("archive-a", False, 1, 680, 258, "refused", "stale")
        b = inspect("archive-b", False, 59, 680, 258, "candidate")
        for row, changed in ((a, False), (first, False), (b, True)):
            check_frame(row, changed)
        require(a["selection"]["session"] != first["selection"]["session"], "A needs a new preview session")
        require(a["selection"]["readback"] == first["selection"]["readback"], "A first frame differs")
        require(project_files(current / "work") == project_files(archive / "project"),
                "recorded A inputs differ from the new preview")
        ui = inspect("ui-only", True, 1, 720, 270, "refused", "no_local_placement")
        require(ui["pixel"] == [96, 0, 0, 255] and [h["tag"] for h in ui["selection"]["hits"]] == [17],
                "UI-only control point")
        inspect("background", True, 1, 5, 5, "refused", "no_scene_contributor")
        left = inspect("current-left", True, 1, 200, 258, "candidate")
        require(left["selection"]["address"]["placements"] == ["16", "4"], "wrong left placement")
        inspect("old-left", False, 59, 200, 258, "refused", "old_binding")
        missing = inspect("unpresented", False, 33, 680, 258, "refused", "unpresented")
        require(missing["pixel"] is None and missing["selection"]["readback"] is None, "false readback")
        project = current / "work"
        cases["wrong-pin"] = invoke(out, "wrong-pin", project, a, "invalid", bad_pin=True)
        cases["wrong-session"] = invoke(out, "wrong-session", project, a, "refused",
                                        reason="scope_mismatch", options=("--session", first["selection"]["session"]))
        cases["wrong-project"] = invoke(out, "wrong-project", archive / "work", a, "refused",
                                        reason="source_changed")
        checks = check_api(project_files(project), a)
    finally:
        for folder, before in initial.items():
            require(fingerprint(folder) == before, f"input changed: {folder}")
    require(tool_hashes() == tools, "impact analysis source changed during verification")
    summary = dict(task="RFEDIT-01-CASES", archive=archive_pin, current=current_pin, cases=cases, tools=tools,
                   api=checks, writesAuthorized=False, inputTreesChecked=len(initial), argv=sys.orig_argv)
    pin = write(out / "summary.json", summary)
    print(json.dumps(dict(out=str(out), pin=pin, cli=len(cases), api=len(checks))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("archive", "current"):
        parser.add_argument("--" + name, type=Path, required=True)
        parser.add_argument("--" + name + "-pin", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    run(args.archive.resolve(strict=True), args.archive_pin, args.current.resolve(strict=True), args.current_pin,
        args.out.resolve())
