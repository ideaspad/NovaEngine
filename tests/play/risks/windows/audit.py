"""Read-only PLRISK-01 verification. Does not load the probe or any DLL."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import statistics
import uuid


LINKER = "134764dcc75bf66ab8e69ac8326eeb580df4ed6ac149a997db5e94bf38c38e45"
POINTS = [9, 10, 11, 12]
RESULTS = {"A": [False, True, True, True], "B": [False, False, False, True],
           "C": [False, False, True, True], "C2": [False, False, True, True]}
CUTS = ("attempt.before", "attempt.after", "confirmed.before", "confirmed.after")
FRAME = ["selected", "frame"]
TRIAL = [*CUTS[:2], *FRAME, "healthy", *CUTS[2:]]
HOLD = [*FRAME, "hold", "frame"]
REJECT = ["reject.before", "reject.after", *FRAME]
STAGE = ["ready.before", "ready.after", "staged"]
SOURCES = {"Eligibility/Eligibility.csproj", "Eligibility/Score.cs", "Rule/Rule.csproj", "Rule/Reward.cs"}
INITIAL = {"A.running", "B.stage", "B.commit", "B.offline", "B.running", "C.stage", "C.commit", "C.offline"}


def check(ok, reason):
    if not ok:
        raise AssertionError(reason)


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def read(path):
    return json.loads(path.read_bytes())


def files(root):
    return {p.relative_to(root).as_posix(): digest(p) for p in root.rglob("*") if p.is_file()}


def package(root, version):
    return root / ("install/baseline" if version == "A" else "publications/" + version)


def check_frame(tag, rows, version, reason, root):
    chosen, = [row for row in rows if row["kind"] == "selected"]
    check((chosen["version"], chosen["reason"]) == (version, reason), f"{tag} selection")
    module = package(root, version) / "Rule.dll"
    check(chosen["module"] == digest(module), f"{tag} module")
    check(Path(chosen["runtime"]) == root / "runtime/shared/Microsoft.NETCore.App/10.0.16",
          f"{tag} external runtime")
    frames = [row for row in rows if row["kind"] == "frame"]
    check(frames and all(frame["allowed"] == RESULTS[version] and
                         all(type(bit) is bool for bit in frame["allowed"]) and
                         frame["elapsedMs"] > 0 and frame["peakBytes"] > 0
                         for frame in frames), f"{tag} rule")


def plan():
    """Expected process order, in-process observations and terminal status."""
    for before, after in (("A", "B"), ("B", "C")):
        yield before + ".running", HOLD, before, None
        yield after + ".stage", STAGE, after, None
        yield after + ".commit", TRIAL, after, None
        yield after + ".offline", FRAME, after, None
    yield "missing.stage", ["error"], None, "missing_dependency"
    yield "missing.keep", FRAME, "B", None
    yield "missing.correct", STAGE, "C", None
    yield "missing.retry", TRIAL, "C", None
    for case in ("changed", "denied", "busy", "race", *CUTS):
        yield case + ".stage", STAGE, "C", None
        if case == "busy":
            yield "busy.keep", [CUTS[0], "reject.before", *FRAME], "B", "attempt_write"
            yield "busy.repeat", ["reject.before", *FRAME], "B", "unconfirmed"
            yield "busy.release", REJECT, "B", "unconfirmed"
        elif case == "race":
            yield "race.old", [*TRIAL[:5], "error"], "C", "stale_health"
            yield "race.keep", ["reject.before", *FRAME], "B", "unconfirmed"
            yield "race.release", REJECT, "B", "unconfirmed"
        elif case in CUTS:
            yield case + ".cut", TRIAL[:TRIAL.index(case) + 1], "C", None
            if case == "confirmed.after":
                yield case + ".offline", FRAME, "C", None
                yield case + ".previous", REJECT, "B", "confirmed_changed"
                yield case + ".baseline", REJECT, "A", "confirmed_changed"
                continue
            yield case + ".keep", REJECT, "B", "unconfirmed"
        else:
            yield case + ".keep", REJECT, "B", "candidate_changed" if case == "changed" else "attempt_write"
        yield case + ".refuse", ["error"], None, "quarantined"
        yield case + ".stable", FRAME, "B", None
        yield case + ".correct", STAGE, "C2", None
        yield case + ".retry", TRIAL, "C2", None
        yield case + ".offline", FRAME, "C2", None


def manifest(state, key):
    return ((state or {}).get(key) or {}).get("Manifest")


def replay(rows, root, hashes):
    epochs = {}
    commands = {}
    authoring = []
    frames, starts = [], []
    final = {}
    for event in rows:
        action, tag = event["action"], event.get("tag")
        if action in ("issued", "authored", "sealed", "issuer-exited"):
            authoring.append((action, event.get("version")))
        if action == "reference":
            authoring.append((action, event["operation"]))
        if action == "start":
            check(tag not in commands, f"repeated {tag}")
            commands[tag] = []
        if tag:
            check(tag in commands, f"unexpected {tag}")
            commands[tag].append(event)
            if action == "event" and event["row"]["kind"] == "frame" and tag.endswith(".running"):
                authoring.append(("live", tag[0]))
    check(authoring == [("issued", "A"), ("sealed", None), ("reference", "boot"),
                        ("live", "A"), ("authored", "B"), ("issued", "B"), ("live", "A"),
                        ("live", "B"), ("authored", "C"), ("issued", "C"), ("live", "B"),
                        ("reference", "stage"), ("authored", "C2"), ("issued", "C2"), ("issuer-exited", None)],
          "module creation order")
    check(list(commands) == [tag for tag, *_ in plan()], "missing or reordered process")
    for tag, kinds, version, reason in plan():
        start, *events, end = commands[tag]
        check(start["action"] == "start" and end["action"] == "exit" and
              start["pid"] == end["pid"], f"{tag} process")
        data = [event["row"] for event in events if event["action"] == "event"]
        check(len(data) == len(events) and [e["kind"] for e in data] == kinds and
              all(e["pid"] == start["pid"] for e in data), f"{tag} order")
        before, after = start["before"], end["after"]
        case = "initial" if tag in INITIAL else tag.rsplit(".", 1)[0]
        check(start["case"] == case, f"{tag} case")
        final[case] = after
        by_kind = {e["kind"]: e for e in data}
        if tag.endswith(".cut"):
            check(end["status"] != 0 and start["pause"] == kinds[-1] and
                  commands[case + (".offline" if case == "confirmed.after" else ".keep")][0]["before"] == after,
                  f"{tag} interruption")
        elif "error" in kinds:
            check(end["status"] == 1 and data[-1]["reason"] == reason and
                  (before == after or tag == "race.old"), f"{tag} failure")
        else:
            check(end["status"] == 0, f"{tag} exit")
        if tag.endswith(".offline"):
            check(not start["source"] and before == after, f"{tag} external publication")
        if kinds == STAGE:
            check(data[0]["journal"] == before and data[1]["journal"] == after and
                  data[-1]["manifest"] == manifest(after, "Pending") == hashes[version] and
                  after["Generation"] == (before or {}).get("Generation", 0) + 1 and
                  not after["Attempt"] and manifest(before, "Current") == manifest(after, "Current"),
                  f"{tag} stage")
        if kinds == HOLD:
            nested = commands["B.stage" if version == "A" else "C.stage"]
            check(nested[0]["before"] == before == by_kind["hold"]["journal"] and
                  after == nested[-1]["after"] and nested[0]["pid"] != start["pid"] and
                  events[2]["timeNs"] <= nested[0]["timeNs"] <= nested[-1]["timeNs"] <= events[3]["timeNs"],
                  f"{tag} staging outside original process")
        if "reject.before" in kinds:
            check(by_kind["reject.before"]["journal"] == before, f"{tag} old generation")
            if "reject.after" in kinds:
                check(by_kind["reject.after"]["journal"] == after and
                      after["Generation"] == before["Generation"] + 1 and
                      (manifest(before, "Pending") or manifest(before, "Current")) in after["Quarantined"]
                      and not after["Pending"] and not after["Attempt"], f"{tag} quarantine")
            else:
                check(before == after, f"{tag} replacement despite lock")
            if reason != "confirmed_changed":
                check(manifest(before, "Current") == hashes["B"] and
                      manifest(before, "Pending") == hashes["C"], f"{tag} missing B or C")
        if "attempt.before" in kinds:
            check(before == data[0]["journal"], f"{tag} initial selection")
            if kinds == ["attempt.before"]:
                check(before == after, f"{tag} uncommitted attempt")
        if "attempt.after" in kinds:
            intent = data[1]["journal"]
            check(intent["Attempt"] and intent == dict(before, Attempt=intent["Attempt"],
                                                       Generation=before["Generation"] + 1)
                  and manifest(intent, "Pending") == hashes[version], f"{tag} durable intent")
            epochs[tag] = intent
            if "healthy" in kinds:
                check(by_kind["healthy"]["journal"] == intent, f"{tag} premature confirmation")
            if "confirmed.before" in kinds:
                check(by_kind["confirmed.before"]["journal"] == intent, f"{tag} confirm state")
            if "confirmed.after" in kinds:
                check(by_kind["confirmed.after"]["journal"] == after == dict(
                    intent, Generation=intent["Generation"] + 1, Current=intent["Pending"],
                    Previous=intent["Current"], Pending=None, Attempt=None), f"{tag} confirmation")
            else:
                check(after == intent, f"{tag} stale writer")
        if "frame" in kinds:
            check_frame(tag, data, version, None if tag == "race.old" else reason, root)
            selected = by_kind["selected"]
            expected = epochs.get(tag, before if kinds == HOLD else after)
            check(selected["generation"] == (expected or {}).get("Generation", 0) and
                  selected["attempt"] == (expected["Attempt"] if tag in epochs else None),
                  f"{tag} attempt identity")
            if tag not in epochs:
                check(manifest(expected, "Current") == (None if version == "A" else hashes[version]),
                      f"{tag} current")
            samples = [e for e in data if e["kind"] == "frame"]
            frames.extend(samples)
            starts.append(samples[0]["elapsedMs"])
    intent, = [row for row in rows if row["action"] == "intent"]
    old = commands["busy.keep"][0]["before"]
    check(intent["journal"] == old and intent["intent"]["Attempt"] and
          intent["intent"] == dict(old, Attempt=intent["intent"]["Attempt"],
                                   Generation=old["Generation"] + 1), "attempt write did not reach replacement")
    check(epochs["race.old"] == commands["race.keep"][0]["before"], "race history")
    for case, state in final.items():
        directory = root / "cases" / case
        check(state == read(directory / "selection.json") and not state["Pending"] and
              not state["Attempt"], f"{case} final durable history")
        for kind in ("Current", "Previous"):
            if state[kind]:
                location = directory / uuid.UUID(state[kind]["DirectoryId"]).hex
                expected, = [name for name, sha in hashes.items() if sha == manifest(state, kind)]
                check(files(location) == files(package(root, expected)), f"{case} {kind} slot")
    confirmed = commands["B.commit"][-1]["after"]
    for tag in ("B.offline", "B.running", "missing.stage", *(x + ".stage" for x in
                ("changed", "denied", "busy", "race", *CUTS))):
        check(commands[tag][0]["before"] == confirmed, f"{tag} did not start from confirmed B")
    return dict(processes=len(commands), frames=len(frames), cuts=len(CUTS), boots=len(starts),
                medianFirstFrameMs=statistics.median(starts), maxPeakBytes=max(e["peakBytes"] for e in frames))


def contrast(rows, root, install):
    live, failed = [e for e in rows if e["action"] == "reference"]
    control = files(root / "control")
    check(live["status"] == 0 and not live["stderr"] and control == live["client"] == failed["client"] and
          [e["kind"] for e in live["events"]] == FRAME, "control did not run A")
    check_frame("control", live["events"], "A", None, root)
    exception, = failed["events"]
    qualified, = [e["row"] for e in rows if e.get("tag") == "missing.stage" and e["action"] == "event"]
    check(failed["status"] == 1 and not failed["stderr"] and exception["kind"] == "error" and
          exception["exception"] == "FileNotFoundException" and "Eligibility.dll" in exception["reason"]
          and qualified["exception"] == "InvalidDataException" and qualified["reason"] == "missing_dependency",
          "missing-dependency control")
    check(control.keys() == install.keys() and {key for key in control if control[key] != install[key]}
          == {"Host.dll", "baseline/manifest.json", "baseline/manifest.sig"}, "unrelated control change")
    original = root / "publications/incomplete"
    alternate = root / "control-incomplete"
    check(not (original / "Eligibility.dll").exists() and not (alternate / "Eligibility.dll").exists()
          and digest(original / "Rule.dll") == digest(alternate / "Rule.dll")
          and read(alternate / "manifest.json") == dict(read(original / "manifest.json"), host=control["Host.dll"]),
          "control candidate differs")
    return dict(processes=2, defaultLink=exception["exception"], preserveChecks=qualified["reason"])


def verify(root):
    rows = [json.loads(line) for line in (root / "events.jsonl").read_bytes().splitlines()]
    meta = rows[0]
    check(meta["linker"] == LINKER and meta["expected"] == POINTS and meta["results"] == RESULTS and
          meta["runtime"] == digest(root / "runtime.json") and
          read(root / "runtime.json") == files(root / "runtime"), "runtime or expected rules changed")
    install = files(root / "install")
    sealed, = [e for e in rows if e["action"] == "sealed"]
    check(sealed["digests"] == install == read(root / "installed.json") and
          read(root / "install/scores.json") == POINTS and sealed["runtime"] == "10.0.16", "fixed client")
    sizes = {e["name"]: (e["before"], e["after"]) for e in rows if e["action"] == "trim"}
    check(set(sizes) == {"Host.dll", "Binding.dll"} and
          all(x > y > 0 for x, y in sizes.values()), "trimmed client")
    for event in rows:
        if event["action"] == "trim":
            name = event["name"]
            path = root / "build/Host/bin/Release/net10.0" / name
            check(event["afterHash"] == install[name] and event["beforeHash"] == digest(path) and
                  sizes[name] == (path.stat().st_size, (root / "install" / name).stat().st_size),
                  f"{name} linked bytes")
    warnings = re.findall(rb"\bIL\d{4}\b", (root / "build.log").read_bytes())
    check(all(code in (b"IL2026", b"IL2072") for code in warnings), "unexpected linker diagnostic")
    confirmed, = [e for e in rows if e["action"] == "confirmed"]
    check(confirmed["files"] == files(root / "confirmed"), "confirmed copy")
    hashes, modules = {}, {}
    for name in RESULTS:
        pub = package(root, name)
        issued, = [e for e in rows if e["action"] == "issued" and e["version"] == name]
        fields = issued["fields"]
        check(issued["digests"] == files(pub) and fields == read(pub / "manifest.json")
              and fields["version"] == name and fields["target"] == "win-x64"
              and fields["host"] == install["Host.dll"] and fields["binding"] == install["Binding.dll"]
              and fields["content"] == install["scores.json"] and fields["module"] == digest(pub / "Rule.dll")
              and fields["eligibility"] == ("" if name == "A" else digest(pub / "Eligibility.dll")),
              f"{name} identity")
        if name != "A":
            authored, = [e for e in rows if e["action"] == "authored" and e["version"] == name]
            check(set(authored["source"]) == SOURCES, f"{name} generated input inventory")
            for path, pin in authored["source"].items():
                check(digest(root / "build" / name / path) == pin, f"{name} source")
        hashes[name] = digest(pub / "manifest.json")
        modules[name] = fields["module"]
    check(len(set(modules.values())) == 4, "expected distinct images")
    return dict(task="PLRISK-01", modules=modules, sizes={k: list(v) for k, v in sizes.items()},
                control=contrast(rows, root, install),
                warnings={code.decode(): warnings.count(code) for code in sorted(set(warnings))},
                pins={name: digest(root / name) for name in
                      ("runtime.json", "installed.json", "inputs.json", "events.jsonl", "build.log", "stderr.log")},
                **replay(rows, root, hashes))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("run", type=Path)
    parser.add_argument("--pin", required=True)
    args = parser.parse_args()
    report = args.run / "result.json"
    check(digest(report) == args.pin, "result pin")
    check(verify(args.run.resolve()) == read(report), "replay divergence")
    print("PLRISK-01 verified", args.pin)
