"""RFEDIT-03 on fresh external NTFS projects using the RFEDIT-02 preview fixture."""

import argparse
from hashlib import sha256
import os
from pathlib import Path
import sys
import traceback

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE))
try:
    from run_proposal import changes, check, compare, fingerprint, pinned, project_files, replay, write
    from test_merge import Source, exercise
finally:
    del sys.path[0]


def inputs():
    names = [HERE / f"{n}.py" for n in ("run_merge", "test_merge", "run_proposal", "test_proposal",
                                        "compare_preview", "observation", "run")]
    names += [ROOT / "tools" / name for name in ("qa_cli/merge_override.py", "qa_cli/preview_override.py",
              "asset_baker/nova_baker/windows_commit.py", "asset_baker/nova_baker/placement_patch.py")]
    return {file.relative_to(ROOT).as_posix(): sha256(file.read_bytes()).hexdigest() for file in names}


def views(pair, pins, folder, reordered):
    comparison = compare(pair / "a", pair / "b", a_pin=pins["a"], b_pin=pins["b"])
    check(comparison["reordered"] is reordered, "wrong order")
    report = pinned(pair / "report.json", pins["report"])
    check(report["request"] == pinned(pair / "request.json", pins["request"])
          and report["status"] == "previewed" and report["writesAuthorized"] is False,
          "requires a verified preview, not an authorization")
    original, candidate = (project_files(pair / x / "work") for x in ("a", "b"))
    changes(original, candidate, comparison, ["17", "16"] if reordered else ["16", "17"])
    proofs = {}
    for name, files in (("a", original), ("b", candidate)):
        proofs[name] = replay.inspect_trace(pair / name, pin=pins[name])
        root = folder / name
        (root / "readbacks").mkdir(parents=True)
        with (root / "readbacks/1.rgba").open("xb") as output:
            output.write((pair / name / "readbacks/1.rgba").read_bytes())
        for key, raw in files.items():
            path = root / "work" / key
            path.parent.mkdir(parents=True, exist_ok=True)
            with path.open("xb") as output:
                output.write(raw)
    return Source(folder, original, candidate, proofs, report)


def run(pair, pin, out):
    check(os.name == "nt", "requires Windows NTFS")
    check(not out.is_relative_to(ROOT) and not out.is_relative_to(pair), "external output required")
    manifest = pinned(pair / "summary.json", pin)
    check(manifest["task"] == "RFEDIT-02-LIVE" and manifest["writesAuthorized"] is False
          and set(manifest["cases"]) == {"normal", "reordered"}, "expected two paired previews")
    sources = inputs()
    for name in ("tools/qa_cli/preview_override.py", "tools/asset_baker/nova_baker/placement_patch.py"):
        check(sources[name] == manifest["scripts"][name], "different preview tools")
    before = {pair / order / role / tree: fingerprint(pair / order / role / tree)
              for order in manifest["cases"] for role in ("a", "b") for tree in ("project", "work")}
    out.mkdir(parents=True)
    start = dict(task="RFEDIT-03-CASES", pair=pin, tools=sources, argv=sys.orig_argv,
                 windows=sys.getwindowsversion().build, python=sys.version, parentPid=os.getpid(),
                 display="recorded-fixture", scope="disposable-projects-only")
    write(out / "inputs.json", start)
    results = {}
    try:
        for name, pins in manifest["cases"].items():
            target = out / name
            source = views(pair / name, pins, target / "views", name == "reordered")
            outcome = exercise(source)
            files = {file.relative_to(target).as_posix(): sha256(file.read_bytes()).hexdigest()
                     for file in target.rglob("*") if file.is_file()}
            results[name] = dict(approvalRefusals=len(outcome["authorization"]),
                                 conflicts=len(outcome["conflicts"]), restarted=outcome["restarted"],
                                 committed=outcome["committed"], results=write(target / "results.json", outcome),
                                 evidence=write(target / "evidence.json", files))
        check(sources == inputs() and manifest == pinned(pair / "summary.json", pin), "changed tool or input")
    except Exception:
        write(out / "failure.json", dict(error=traceback.format_exc()))
        raise
    finally:
        for folder, stamp in before.items():
            check(stamp == fingerprint(folder), f"changed archive: {folder}")
    summary = write(out / "summary.json", dict(start, cases=results, sourceTreesChecked=len(before)))
    print(f"PASS {out} {summary}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pair", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    run(args.pair.resolve(strict=True), args.pin, args.out.resolve())
