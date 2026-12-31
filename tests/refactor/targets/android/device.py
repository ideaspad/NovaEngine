"""RFPORT-02 offline artifact and receipt checks. Never contacts a phone or starts ADB."""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import BCL_ROOTS, FIXED, POINTS, digest, inspect_apk, managed_assemblies, require, require_roots, snapshot
from run import EXPECTED


def unique(pairs):
    data = dict(pairs)
    require(len(pairs) == len(data), "duplicate key")
    return data


def document(path, pin=None):
    data = path.read_bytes()
    if pin is not None:
        require(hashlib.sha256(data).hexdigest() == pin, f"wrong digest for {path.name}")
    return json.loads(data, object_pairs_hook=unique)


def check_build(root, pin):
    build = document(root / "build.json", pin)
    require(build["task"] == "RFPORT-02-PREP" and build["status"] == "PASSED_OFFLINE_ONLY"
            and build["deviceExecution"] == "not_run", "wrong build schema")
    require(re.fullmatch(r"org\.novaengine\.rfport02\.run[0-9a-f]{16}", build["package"]), "package")
    require(build["target"] == "android-arm64" and build["runtime"] == "10.0.16"
            and build["trim"] == "partial", "runtime")
    audit = build["audit"]
    require(audit["internetPermission"] is False and audit["zipalign16K"] is True
            and audit["signatureV3"] is True and re.fullmatch("[a-f0-9]{64}", audit["certificate"]),
            "APK audit missing")
    apk = root / "client.apk"
    require(digest(apk) == build["apk"] and apk.stat().st_size == build["bytes"], "APK changed")
    require(digest(root / "events.jsonl") == build["events"], "event history changed")
    events = [json.loads(line, object_pairs_hook=unique)
              for line in (root / "events.jsonl").read_bytes().splitlines()]
    require([event["action"] for event in events] == ["tools", "environment", "issued", "sealed", "issued", "offers"]
            and events[2]["version"] == "A" and events[4]["version"] == "B"
            and events[3]["apk"] == build["apk"] and events[3]["fixed"] == build["fixed"]
            and events[3]["timeNs"] < events[4]["timeNs"]
            and not any(path.endswith(("/B.cs", "/Score.cs")) for path in events[3]["inputs"]),
            "client was not sealed before B")
    install, offers = root / "install", root / "offers"
    require(snapshot(install) == build["fixed"] and snapshot(offers) == build["offers"], "files changed")
    require(inspect_apk(apk, install) == audit["coreclr"], "runtime image changed")
    managed = audit["managed"]
    with zipfile.ZipFile(apk) as archive:
        packed = managed_assemblies(archive.read("lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"))
    require(managed["packed"] == sorted(packed) and managed["roots"] == sorted(BCL_ROOTS)
            and managed["linked"] == sorted(set(managed["linked"])) and set(managed["linked"]) <= packed
            and events[3]["audit"] == audit, "managed assemblies changed")
    require_roots(set(managed["linked"]))
    require(all(name in build["fixed"] for name in FIXED), "missing asset")
    require(set(build["offers"]) == {v + "/" + name for v in ("B", "B2", "Missing")
                                    for name in ("manifest.json", "manifest.sig", "Rule.dll", "Eligibility.dll")},
            "unexpected offer")
    require(document(install / "scores.json") == POINTS, "wrong score fixture")
    for version in ("A", "B", "Missing", "B2"):
        module = install / "baseline" if version == "A" else offers / version
        manifest = document(module / "manifest.json")
        require(manifest == dict(format="nova-reward/1", app="reward", target=build["target"],
                                 runtime=build["runtime"], host=build["fixed"]["Host.dll"],
                                 binding=build["fixed"]["Binding.dll"], content=build["fixed"]["scores.json"],
                                 entry="Business.Reward", requiredFields="points:int32", version=version,
                                 module=digest(module / "Rule.dll"),
                                 eligibility="" if version == "A" else digest(module / "Eligibility.dll")),
                f"manifest {version}")
        require((module / "manifest.sig").stat().st_size == 64, "signature size")
    require(build["offers"]["B/Rule.dll"] == build["offers"]["B2/Rule.dll"]
            and len({build["fixed"]["baseline/Rule.dll"], build["offers"]["B/Rule.dll"],
                     build["offers"]["Missing/Rule.dll"]}) == 3, "module identities")
    return build


# A separate nonce is used for every cold start. Pause and resume must be in
# that very process. The Missing package deliberately has no Business.Reward.
SEQUENCE = (
    ("A", "boot", None, None, None),
    ("A", "pause", None, None, None),
    ("A", "resume", None, None, "missing_dependency"),
    ("A", "boot", None, None, None),
    ("A", "pause", None, None, None),
    ("A", "resume", None, "Missing", None),
    ("Missing", "entry_failed", None, None, "missing_entry"),
    ("A", "boot", "unconfirmed", None, None),
    ("A", "pause", "unconfirmed", None, None),
    ("A", "resume", "unconfirmed", "B", None),
    ("B", "cut", None, None, None),
    ("A", "boot", "unconfirmed", None, None),
    ("A", "pause", "unconfirmed", None, None),
    ("A", "resume", "unconfirmed", None, "quarantined"),
    ("A", "boot", None, None, None),
    ("A", "pause", None, None, None),
    ("A", "resume", None, "B2", None),
    ("B2", "boot", None, None, None),
    ("B2", "boot", None, None, None),
)
# Stage, attempt, confirm and reject each commit exactly one journal revision.
GENERATIONS = (0, 0, 0, 0, 0, 0, 2, 3, 3, 3, 5, 6, 6, 6, 6, 6, 6, 8, 9)
PLATFORM_FIELDS = ("rawRid", "os", "osArchitecture", "processArchitecture", "framework",
                   "android", "androidPlatform", "linux")


def check_platform(record, target, runtime):
    require(record["target"] == target and record["runtime"] == runtime
            and record["framework"] == ".NET " + runtime and record["linux"] is False,
            "runtime identity")
    if target == "android-arm64":
        require(record["rawRid"] in ("unknown", "android-arm64")
                and record["android"] is True and record["androidPlatform"] is True
                and record["os"] == "Android (API level 34)"
                and record["osArchitecture"] == record["processArchitecture"] == "Arm64",
                "Android platform identity")
    else:
        require(target == record["rawRid"] == "win-x64"
                and record["android"] is False and record["androidPlatform"] is False
                and record["os"].startswith("Microsoft Windows ")
                and record["osArchitecture"] == record["processArchitecture"] == "X64",
                "Windows companion identity")


def check_timeline(events, modules, manifests, target, runtime):
    require(len(events) == len(SEQUENCE), "incomplete timeline")
    starts, attempts = set(), set()
    previous = None
    for record, (version, step, reason, staged, error), generation in zip(events, SEQUENCE, GENERATIONS, strict=True):
        check_platform(record, target, runtime)
        require(all(record[key] == events[0][key] for key in PLATFORM_FIELDS), "mixed platform identities")
        nonce, pid = record["nonce"], record["pid"]
        require(re.fullmatch("[0-9a-f]{24}", nonce) and type(pid) is int and pid > 0, "process identity")
        require(type(record["generation"]) is int and record["generation"] == generation, "journal generation")
        if step in ("pause", "resume"):
            require((nonce, pid) == previous, "process changed on resume")
        else:
            require(nonce not in starts and (not previous or pid != previous[1]), "reused cold start")
            starts.add(nonce)
            previous = nonce, pid
        attempt = record["attempt"]
        if step in ("entry_failed", "cut") or (version == "B2" and generation == 8):
            require(isinstance(attempt, str) and re.fullmatch(
                    "[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}", attempt)
                    and attempt not in attempts, "missing attempt")
            attempts.add(attempt)
        else:
            require(attempt is None, "unexpected retry")
        expected = [] if step == "entry_failed" else EXPECTED["A" if version == "A" else "B"]
        require(all(type(flag) is bool for flag in record["allowed"]) and record["allowed"] == expected,
                f"wrong rule decisions at {step}")
        require(record["version"] == version and record["step"] == step and record["reason"] == reason
                and record["staged"] == (manifests[staged] if staged else None) and record["error"] == error
                and record["module"] == modules[version] and record["entry"] == "Business.Reward"
                and record["points"] == POINTS and all(type(item) is int for item in record["points"])
                and record["target"] == target and record["runtime"] == runtime,
                f"unexpected {version} {step}")
    return len(starts)


def replay(root, pin, trace=None, trace_pin=None):
    build = check_build(root, pin)
    result = dict(status="MATCHED_OFFLINE_ONLY", apk=build["apk"], deviceExecution="not_run")
    require((trace is None) == (trace_pin is None), "provide both trace and independent trace pin")
    if trace is not None:
        report = document(trace, trace_pin)
        require(report["buildPin"] == pin and report["apk"] == build["apk"] and
                report["device"] == "xaga" and report["model"] == "22041216C"
                and report["abi"] == "arm64-v8a", "different target")
        modules = {"A": build["fixed"]["baseline/Rule.dll"]}
        manifests = {}
        for version in ("Missing", "B", "B2"):
            modules[version] = build["offers"][version + "/Rule.dll"]
            manifests[version] = build["offers"][version + "/manifest.json"]
        result["starts"] = check_timeline(report["events"], modules, manifests, build["target"], build["runtime"])
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--trace", type=Path)
    parser.add_argument("--trace-pin")
    args = parser.parse_args()
    print(json.dumps(replay(args.run, args.pin, args.trace, args.trace_pin)))
