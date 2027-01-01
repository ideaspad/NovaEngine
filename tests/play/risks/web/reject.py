"""Reject altered records and optionally challenge files in a new external copy."""
import argparse
from copy import deepcopy
from pathlib import Path
import shutil
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import evidence


def tamper_copies(out, pin, headless, copies):
    root = copies.resolve()
    if root.is_relative_to(out.resolve()) or root.is_relative_to(evidence.run.ROOT):
        raise ValueError("use a new directory outside the archive and checkout")
    root.mkdir(exist_ok=False)
    shutil.copyfile(out / "events.jsonl", root / "events.jsonl")
    for folder in ("install", "packages"):
        shutil.copytree(out / folder, root / folder)
    pristine = evidence.verify(root, pin, headless)
    changes = {
        "install/site/scores.json": None,
        "install/site/boot.js": None,
        "install/site/store.js": None,
        "packages/B3/manifest.sig": "packages/B4/manifest.sig",
        "packages/B5/Rule.dll": "install/site/baseline/Rule.dll",
        "packages/B5/Eligibility.dll": "packages/old.dll",
    }
    for name, other in changes.items():
        target = root / name
        original = target.read_bytes()
        replacement = (root / other).read_bytes() if other else original + b" "
        if replacement == original:
            raise AssertionError("unchanged fixture " + name)
        try:
            target.write_bytes(replacement)
            try:
                evidence.verify(root, pin, headless)
            except AssertionError:
                pass
            else:
                raise AssertionError("accepted altered copy " + name)
        finally:
            target.write_bytes(original)
        if evidence.verify(root, pin, headless) != pristine:
            raise AssertionError("copy did not recover " + name)
    evidence.verify(out, pin, headless)
    print(f"{len(changes)} file substitutions rejected and recovered individually")


def challenges(out, pin, headless=False, copies=None):
    evidence.verify(out, pin, headless)
    events = evidence.run.read_rows(out / "events.jsonl")
    seal, fields = evidence.installation(out, events)
    failures = []

    def rejected(name, mutate, mode=headless):
        trial = deepcopy(events)
        reports = [row["report"] for row in trial if row["action"] == "browser"]
        mutate(trial, reports)
        try:
            evidence.validate(trial, seal, fields, mode)
        except AssertionError:
            failures.append(name)
            return
        raise AssertionError("accepted " + name)

    rejected("desktop mode", lambda e, r: None, not headless)
    rejected("A before B", lambda e, r: e.insert(5, e.pop(6)))
    rejected("issuer version", lambda e, r: r[2]["staged"].update(id=r[8]["staged"]["id"]))
    rejected("missing lock ignored", lambda e, r: r[3]["receipt"].update(version="B"))
    rejected("unknown lock phase", lambda e, r: r[3]["receipt"]["fault"].update(phase="confirm"))
    rejected("candidate lost on unsupported lock", lambda e, r: r[3]["after"].update(pending=None))
    rejected("managed entry after failure", lambda e, r: r[5]["receipt"].update(probe="started"))
    rejected("unknown commit", lambda e, r: r[4].update(error="stack"))
    rejected("no readback", lambda e, r: r[5]["writes"].pop())
    rejected("put without abort", lambda e, r: r[6]["writes"][0].update(outcome="complete"))
    rejected("missing DOMException", lambda e, r: r[6]["writes"][0].pop("error"))
    rejected("error phase", lambda e, r: r[6]["receipt"]["fault"].update(phase="confirm"))
    rejected("candidate identifier", lambda e, r: r[6]["receipt"]["fault"].update(id="0" * 64))
    rejected("reused attempt", lambda e, r: r[6]["writes"][0]["put"].update(attempt=r[5]["writes"][0]["put"]["attempt"]))
    rejected("A not recovered", lambda e, r: r[6]["receipt"].update(version="B"))
    rejected("lost quarantine", lambda e, r: r[7]["after"].update(quarantined=[]))
    rejected("foreign health", lambda e, r: r[10].update(rejection="accepted"))
    rejected("live permit", lambda e, r: r[11]["after"].update(permit=True))
    rejected("late health", lambda e, r: r[12].update(result=dict(confirmation=5)))
    rejected("false owner", lambda e, r: r[17].update(name="B2"))
    rejected("wrong fallback", lambda e, r: r[19].update(receipt=r[1]["receipt"]))
    rejected("second abort lost", lambda e, r: r[19]["writes"].pop(1))
    rejected("wrong revoke candidate", lambda e, r: r[23]["fault"].update(id="0" * 64))
    rejected("revocation skipped", lambda e, r: r[24]["writes"].clear())
    rejected("stale writer kept authority", lambda e, r: r[24]["after"].update(permit=True))
    rejected("stale confirmation", lambda e, r: r[25].update(result=dict(confirmation=13)))
    rejected("wrong recovery", lambda e, r: r[26]["receipt"].update(version="A"))
    rejected("missing host executed", lambda e, r: r[29]["receipt"].update(probe="frame"))
    rejected("corrupt cache accepted", lambda e, r: r[34].update(after=r[37]["after"]))
    rejected("same digest not served",
             lambda e, r: next(x for x in e if x.get("mode") == "repair").update(sha="0" * 64))
    rejected("different repair", lambda e, r: r[37].update(after="0" * 64))
    rejected("stale execution", lambda e, r: r[-1].update(receipt=r[36]["receipt"]))
    rejected("uncached transfer", lambda e, r: r[-1]["receipt"].update(transfer=1))
    rejected("wrong business", lambda e, r: r[-1]["receipt"]["result"]["allowed"].__setitem__(1, True))
    rejected("different site", lambda e, r: r[-1]["receipt"].update(site="0" * 64))
    rejected("missing outage", lambda e, r: e[-5].update(timeNs=e[-4]["timeNs"]))
    try:
        evidence.verify(out, "0" * 64, headless)
    except AssertionError:
        failures.append("wrong input pin")
    else:
        raise AssertionError("accepted wrong input pin")
    evidence.verify(out, pin, headless)
    print(f"{len(failures)} mutations rejected, then original passed")
    if copies is not None:
        tamper_copies(out, pin, headless, copies)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--headless", action="store_true")
    parser.add_argument("--copies", type=Path, help="new external directory for file substitutions")
    challenges(**vars(parser.parse_args()))
