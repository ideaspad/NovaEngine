"""Match a pinned receipt stream offline. Never certify its provenance or authorize release."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import uuid


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def unique(pairs):
    result = dict(pairs)
    require(len(pairs) == len(result), "duplicate key")
    return result


def read(path, pin):
    raw = path.read_bytes()
    if pin is not None:
        require(hashlib.sha256(raw).hexdigest() == pin, "file pin mismatch")
    return raw


def load_trace(path, pin=None):
    return [json.loads(line, object_pairs_hook=unique) for line in read(path, pin).splitlines()]


def verify(expected, rows, family):
    device = family in ("iPhone", "iPad")
    require(device or family == "host", "unsupported family")
    require(expected["mode"] == ("mac" if device else "host"), "wrong build")
    if device:
        require(expected["signed"] is True and expected["target"] == "ios-arm64", "signed iOS build required")
        require(expected["app"] != "host", "missing iOS bundle ID")
    else:
        require(expected["target"] != "ios-arm64", "host cannot stand in for device")
    modules, manifests = expected["modules"], expected["manifests"]
    require(modules["A"] != modules["B"] and manifests["Trial"] != manifests["B"], "release identities collide")
    for key in ("Trial", "B"):
        require(expected["packages"][key + "/Rule.dll"] == modules["B"] and
                expected["packages"][key + "/manifest.json"] == manifests[key], "package mismatch")
    for sha in (expected["host"], expected["binding"], expected["content"], expected["sdkBuildId"],
                *modules.values(), *manifests.values()):
        require(re.fullmatch("[a-f0-9]{64}", sha), "invalid digest")
    # Selected generations precede any confirmation or staging in that process.
    sessions = [
        ("A", 0, [("started", None), ("rejected", "signature"), ("rejected", "missing_dependency"),
                  ("staged", manifests["Trial"]), ("background", None), ("resumed", None)]),
        ("Trial", 2, [("held", "before-confirm")]),
        ("A", 3, [("started", None), ("rejected", "quarantined"), ("staged", manifests["B"]),
                  ("background", None), ("resumed", None)]),
        ("B", 5, [("started", None)]),
        ("B", 6, [("started", None)]),
    ]
    require(len(rows) == sum(len(seq) for _, _, seq in sessions), "incomplete or extra events")
    platform = {key: rows[0][key] for key in ("os", "dynamicSupported", "dynamicCompiled")}
    require(type(platform["dynamicSupported"]) is bool and type(platform["dynamicCompiled"]) is bool,
            "runtime flags")
    if device:
        require(int(platform["os"].split(".")[0]) >= 15, "unsupported device OS")
        require(platform["dynamicSupported"], "dynamic code support unavailable")
    seen, attempts = set(), set()
    index = 0
    for version, generation, events in sessions:
        first = rows[index]
        boot, pid, attempt = first["boot"], first["pid"], first["attempt"]
        require(str(uuid.UUID(boot)) == boot and boot not in seen and type(pid) is int and pid > 0,
                "invalid or reused start")
        seen.add(boot)
        if generation in (2, 5):
            require(attempt and str(uuid.UUID(attempt)) == attempt and attempt not in attempts, "missing attempt")
            attempts.add(attempt)
        else:
            require(attempt is None, "stale attempt")
        for kind, detail in events:
            record = dict(platform, boot=boot, pid=pid, family=family, app=expected["app"], rid=expected["target"],
                          runtime=expected["runtime"], host=expected["host"], binding=expected["binding"],
                          content=expected["content"], kind=kind, detail=detail, points=[9, 10, 11, 12],
                          allowed=[False, version == "A", version == "A", True], entry="Business.Reward",
                          module=modules["A" if version == "A" else "B"], version=version,
                          generation=generation, attempt=attempt, reason="unconfirmed" if generation == 3 else None)
            # JSON equality must distinguish true from 1, including nested lists.
            require(json.dumps(rows[index], sort_keys=True) == json.dumps(record, sort_keys=True),
                    f"event {index} does not match {version} {kind}")
            index += 1
    return dict(status="matched_offline_only", family=family, starts=len(seen), events=len(rows),
                deviceExecution="not_run", distributionApproved=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plan", nargs=2, metavar=("PATH", "SHA256"), required=True)
    parser.add_argument("--trace", nargs=2, metavar=("PATH", "SHA256"), required=True)
    parser.add_argument("--family", choices=("host", "iPhone", "iPad"), required=True)
    args = parser.parse_args()
    plan = json.loads(read(Path(args.plan[0]), args.plan[1]), object_pairs_hook=unique)
    rows = load_trace(Path(args.trace[0]), args.trace[1])
    print(json.dumps(verify(plan, rows, args.family)))
