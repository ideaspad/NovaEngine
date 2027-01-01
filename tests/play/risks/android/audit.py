"""PLRISK-04. Verify the frozen APK, detached signatures, recorded lifecycle and issue order offline."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from capture import ROOT, SEAL, SESSION, check_a, check_build, document, phone, require, sources, validate_late
from build import FIXED, android_tools, digest, inspect_apk, snapshot


def signed(root, sdk, java, record, baseline):
    apk = root / "client.apk"
    require(digest(apk) == record["apk"], "APK changed")
    info = android_tools(apk, record["package"], sdk, java, dict(os.environ))
    require(info == {k: record["audit"][k] for k in info}, "APK manifest or signer mismatch")
    require(inspect_apk(apk, root / "install") == record["audit"]["coreclr"], "runtime mismatch")
    public = (root / "build/Host/publisher.spki").read_bytes()
    require(public and (root / "install/Host.dll").read_bytes().count(public) == 1,
            "publisher absent from fixed host")
    cmd = ["pwsh", "-NoProfile", "-NonInteractive", "-File", HERE / "verify_signatures.ps1", "-Root", root]
    if baseline:
        cmd.append("-BaselineOnly")
    count = int(subprocess.check_output(cmd, encoding="utf-8", timeout=30))
    require(count == (1 if baseline else 4), "wrong signature count")
    return dict(apk=record["apk"], certificate=info["certificate"], issuer=phone.sha(public),
                host=record["fixed"]["Host.dll"], manifests=count, signatureNegatives=count,
                internetPermission=info["internetPermission"])


def rows(path):
    return [json.loads(line, object_pairs_hook=phone.unique) for line in path.read_bytes().splitlines()]


def sealed(root, pin, before_install=False):
    record = document(root / "sealed.json", pin)
    require(record["schema"] == SEAL and record["sources"] == sources(), "recorder changed")
    check_a(root, record)
    stream = (root / "events.jsonl").read_bytes().splitlines(keepends=True)
    require(phone.sha(b"".join(stream[:4])) == record["events"], "changed seal chronology")
    events = rows(root / "events.jsonl")
    require([e["action"] for e in events[:4]] == ["tools", "environment", "issued", "sealed"]
            and events[2]["version"] == "A" and events[1]["sdk"] == "10.0.405"
            and all(events[3][k] == record[k] for k in ("fixed", "apk", "audit", "inputs")),
            "bad sealed build")
    if before_install:
        require(len(events) == 4 and all(not os.path.lexists(root / name)
                for name in ("late", "offers", "build/B", "build/Missing", "accept.json", "start.json")),
                "unexpected update or session")
    return record


def outcome(events, build):
    # Compute the decisions independently of the original per-argument transcript checker.
    expected = [
        ("A", "boot", 0), ("A", "pause", 0), ("A", "resume", 0),
        ("A", "boot", 0), ("A", "pause", 0), ("A", "resume", 0),
        ("Missing", "entry_failed", 2),
        ("A", "boot", 3), ("A", "pause", 3), ("A", "resume", 3),
        ("B", "cut", 5), ("A", "boot", 6), ("A", "pause", 6), ("A", "resume", 6),
        ("A", "boot", 6), ("A", "pause", 6), ("A", "resume", 6),
        ("B2", "boot", 8), ("B2", "boot", 9),
    ]
    starts = set()
    for row, (version, step, generation) in zip(events, expected, strict=True):
        require((row["version"], row["step"], row["generation"]) == (version, step, generation),
                "wrong activation path")
        module = (build["fixed"]["baseline/Rule.dll"] if version == "A"
                  else build["offers"][version + "/Rule.dll"])
        require(row["module"] == module and row["entry"] == "Business.Reward", "incorrect module or entry")
        flags = [] if step == "entry_failed" else [v >= (10 if version == "A" else 12) for v in (9, 10, 11, 12)]
        require(phone.encode([row["points"], row["allowed"]]) == phone.encode([[9, 10, 11, 12], flags]),
                "incorrect decisions")
        if step in ("pause", "resume"):
            require(row["pid"] == pid and row["nonce"] == nonce, "new instance on resume")
        else:
            pid, nonce = row["pid"], row["nonce"]
            require(pid not in starts, "PID reused")
            starts.add(pid)
    require([e["error"] for e in events if e["error"]] ==
            ["missing_dependency", "missing_entry", "quarantined"], "rejections")
    require([i for i, e in enumerate(events) if e["reason"] == "unconfirmed"] == [7, 8, 9, 11, 12, 13],
            "rollback events")
    require([e["staged"] for e in events if e["staged"]] ==
            [build["offers"][name + "/manifest.json"] for name in ("Missing", "B", "B2")], "staged sequence")
    return dict(starts=len(starts), callbacks=sum(r["step"] in ("pause", "resume") for r in events),
                receipts=len(events), executed=[r["version"] for r in events if r["step"] not in ("pause", "resume")],
                finalGeneration=events[-1]["generation"])


def custody(calls, build):
    # Digest reuse alone cannot prove which package or cold start supplied each sample.
    prefix = ["shell", "-T", "run-as", build["package"]]
    checks = prefix + ["sha256sum", *("files/fixed/" + f for f in FIXED)]
    fixed = [[build["fixed"][name], "files/fixed/" + name] for name in FIXED]
    journals, sampled, identities, installs, writes = [], 0, 0, [], 0
    for item in calls:
        argv = item["argv"][5:]
        if argv[0] in ("install", "uninstall"):
            installs.append(argv)
        if argv == checks:
            require([r.split() for r in item["stdout"].splitlines()] == fixed, "wrong fixed assets")
            sampled += 1
        if argv[:3] == ["shell", "-T", "sha256sum"] and argv[-1].endswith("/base.apk"):
            require(item["stdout"].split() == [build["apk"], argv[-1]], "APK changed on phone")
            identities += 1
        if argv[:5] == prefix + ["cat"] and argv[-1].startswith("files/slots/"):
            journals.append(json.loads(item["stdout"], object_pairs_hook=phone.unique))
        writes += "payload" in item
    require(installs == [["install", "-R", "-t", "--user", "0", "client.apk"],
                         ["uninstall", "--user", "0", build["package"]]], "wrong install lifecycle")
    require(sampled == 9 and identities >= sampled and writes == 20, "missing samples or writes")
    require([j["Generation"] for j in journals] == [5, 6, 5, 6, 9, 9]
            and journals[:2] == journals[2:4] and journals[-1] == journals[-2], "unstable cut or restart")
    require(journals[0]["Pending"]["Manifest"] == build["offers"]["B/manifest.json"]
            and journals[1]["Current"] == journals[0]["Pending"]
            and journals[-1]["Current"]["Manifest"] == build["offers"]["B2/manifest.json"],
            "wrong pending or confirmed slot")
    return dict(fixedSamples=sampled, apkSamples=identities, writes=writes,
                journalReads=[j["Generation"] for j in journals])


def order(events, header, installed, recovered, end):
    values = [e["timeNs"] for e in events[:4]] + [header["startUtcNs"], installed["timeNs"],
              events[4]["timeNs"], recovered["timeNs"], events[5]["timeNs"], end]
    require(all(type(n) is int and n > 0 for n in values)
            and all(a < b for a, b in zip(values, values[1:])), "incorrect issuance order")


def issuing(root, build, events):
    for row, folder in ((events[2], root / "install/baseline"), (events[4], root / "offers/B")):
        require(row["digests"] == snapshot(folder) and row["fields"] == document(folder / "manifest.json"),
                "issued bytes or manifest changed")
    require(events[5]["digests"] == build["offers"] and build["fixed"]["baseline/Rule.dll"]
            not in (build["offers"]["B/Rule.dll"], build["offers"]["Missing/Rule.dll"]),
            "offer identity changed")
    require(len({build["offers"][version + "/Eligibility.dll"] for version in ("B", "B2", "Missing")}) == 1
            and build["offers"]["B/manifest.sig"] != build["offers"]["B2/manifest.sig"],
            "retry must retain its dependency and have a new signature")


def mobile(root, summary_pin, seal_pin, sdk, java, accept_pin=None):
    frozen = sealed(root, seal_pin)
    s = document(root / "session.json", summary_pin)
    require(s["schema"] == SESSION and s["status"] == "PASSED" and s["seal"] == seal_pin
            and not s["errors"] and s["physicalDisconnect"] == "not_tested", "unverified session")
    build = check_build(root, s["build"])
    require(all(build[k] == frozen[k] for k in ("apk", "fixed", "package", "runtime", "target", "audit"))
            and build["inputs"] == frozen["inputs"] | {"probes/refactor/startup/Eligibility/Eligibility.csproj":
                digest(ROOT / "probes/refactor/startup/Eligibility/Eligibility.csproj")}, "build identity")
    request = validate_late(root, document(root / "accept.json", accept_pin), s["installed"])
    require(request["sources"] == build["late"], "wrong late inputs")
    for f in ("B.cs", "Score.cs"):
        copied = root / "build/B" / ("Rule" if f == "B.cs" else "Eligibility") / f
        require(digest(copied) == request["sources"][f], "compiled source mismatch")
    header = document(root / "start.json", s["start"])
    require(header["sources"] == sources() and header["seal"] == seal_pin and header["apk"] == frozen["apk"],
            "wrong recorder")
    require(digest(root / "calls.jsonl") == s["calls"], "changed phone transcript")
    records = rows(root / "calls.jsonl")
    calls = phone.Calls(header["serialSha256"], records=records)
    device = phone.Phone(calls, root, build, header["marker"], header["markerWire"])
    require(device.execute(header["nonces"]) == s["sdk"] == 34 and calls.count == len(records) == s["commandCount"],
            "wrong replay length")
    trace = document(root / "trace.json", s["trace"])
    cleanup = document(root / "cleanup.json", s["cleanup"])
    require(device.cleanup_state == "verified" and cleanup == phone.installation(device)
            and phone.encode(trace) == phone.encode(device.trace() | {"buildPin": s["build"]}),
            "trace, install or cleanup mismatch")
    milestones = {}
    wire = (root / "calls.jsonl").read_bytes().splitlines(keepends=True)
    for key, count in (("installed", 1), ("recovered", 15)):
        mark = document(root / (key + ".json"), s[key])
        length = mark["count"]
        require(0 < length < len(records) and mark["calls"] == phone.sha(b"".join(wire[:length]))
                and mark["installed"] == device.owned and mark["apk"] == frozen["apk"]
                and phone.encode(mark["events"]) == phone.encode(device.events[:count])
                and records[length-1]["argv"][9:11] == ["sha256sum", "files/fixed/Host.dll"],
                "missing launch checkpoint")
        milestones[key] = mark
    require(milestones["installed"]["count"] < milestones["recovered"]["count"], "unordered milestones")
    timing = rows(root / "events.jsonl")
    order(timing, header, milestones["installed"], milestones["recovered"], s["endUtcNs"])
    require(type(request["submittedNs"]) is int
            and milestones["installed"]["timeNs"] < request["submittedNs"] < timing[4]["timeNs"],
            "source was not submitted between first A and signing B")
    issuing(root, build, timing)
    return dict(result="MATCHED_OFFLINE_ONLY", mode="post_install", session=summary_pin,
                **signed(root, sdk, java, build, False), **outcome(device.events, build), **custody(records, build),
                cleanup=device.cleanup_state, cutNs=device.cut["elapsedNs"], build=s["build"], late=build["late"],
                issuedAfterFirstReceipt=True, retryIssuedAfterRecovery=True, physicalDisconnect="not_tested")


def historical(root, history, summary_pin, sdk, java):
    build = check_build(root, phone.BUILD_PIN)
    match = phone.verify(root, phone.BUILD_PIN, history, summary_pin)
    summary = document(history / "summary.json", summary_pin)
    start = document(history / "start.json", summary["start"])
    events = rows(root / "events.jsonl")
    require(events[-1]["timeNs"] < start["startUtcNs"], "expected the historical pre-install batch")
    issuing(root, build, events)
    trace = document(history / "trace.json", summary["trace"])
    return dict(result=match["status"], mode="pre_install", summary=summary_pin,
                **signed(root, sdk, java, build, False), **outcome(trace["events"], build),
                **custody(rows(history / "calls.jsonl"), build), cleanup=match["cleanup"],
                cutNs=trace["cut"]["elapsedNs"], issuedAfterFirstReceipt=False, physicalDisconnect="not_tested")


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("root", "sdk", "java"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--seal-pin")
    parser.add_argument("--summary-pin")
    parser.add_argument("--accept-pin", help="Independent receipt for the source handoff, if retained")
    parser.add_argument("--historical", type=Path)
    args = parser.parse_args()
    require(not args.accept_pin or (args.summary_pin and not args.historical), "no live source handoff")
    root = args.root.resolve(strict=True)
    if args.historical:
        require(args.summary_pin and not args.seal_pin, "provide the historical summary digest only")
        result = historical(root, args.historical, args.summary_pin, args.sdk, args.java)
    else:
        require(args.seal_pin, "frozen APK receipt digest required")
        if args.summary_pin:
            result = mobile(root, args.summary_pin, args.seal_pin, args.sdk, args.java, args.accept_pin)
        else:
            result = signed(root, args.sdk, args.java, sealed(root, args.seal_pin, True), True)
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
