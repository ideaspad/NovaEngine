"""Replay pinned LBSHIP-02 iOS evidence offline. Never signs, runs, or approves a device."""
from __future__ import annotations

import argparse
import ntpath
from pathlib import Path, PurePosixPath, PureWindowsPath
import sys

import check_ios_matrix as matrix
import run_device as device
from check_ios_matrix import require

INPUT_SCHEMA = "nova.platform.ios.device_inputs.v1"
SAMPLE_SCHEMA = "nova.platform.ios.measurements.v1"
METRICS = ("coldStartNs", "warmStartNs", "downloadBytes", "peakMemoryBytes", "cpuFrameNs", "gpuFrameNs")
CONFIG = ("quality", "cache", "workload", "power", "seed", "refreshHz", "scaleMilli")
COUNTERS = ("sdkCalls", "batched", "copiedBytes", "managedBytes", "gc0", "gc1", "gc2", "callbacks", "settled")


def _keys(obj, keys, label):
    require(isinstance(obj, dict) and set(obj) == set(keys), f"{label} must have exactly {sorted(keys)}")


def _number(value, label, *, minimum=0):
    require(type(value) is int and minimum <= value < 2**64, f"invalid {label} integer")
    return value


def _text(value, label):
    require(isinstance(value, str) and bool(value.strip()), f"empty {label}")
    return value


def _read(root, ref, label):
    _keys(ref, ("path", "sha256"), label)
    rel = matrix._validate_rel_posix(ref["path"], label)
    parts = PurePosixPath(rel).parts
    require(parts and "/".join(parts) == rel, f"non-canonical {label} path")
    path = root
    for name in parts:
        # Replay the same Windows component rules on the Mac. Python 3.15 removed Path.is_reserved.
        reserved = ntpath.isreserved(name) if hasattr(ntpath, "isreserved") else PureWindowsPath(name).is_reserved()
        require(not name.endswith((".", " ")) and not reserved, f"unsafe {label} path")
        path = path / name
        matrix._check_plain(path)
    require(path.is_file() and path.resolve().is_relative_to(root.resolve()), f"invalid {label} path")
    raw = path.read_bytes()
    require(matrix._sha_bytes(raw) == ref["sha256"], f"{label} digest mismatch")
    return raw


def _stats(values):
    ordered = sorted(values)
    result = {"n": len(ordered), "max": ordered[-1]}
    for q in (50, 95, 99):
        result[f"p{q}"] = ordered[(len(ordered) * q - 1) // 100]
    return result


def _missing(value, key, gaps):
    if isinstance(value, dict):
        _keys(value, ("missingReason",), key)
        gaps[key] = _text(value["missingReason"], key)
        return True
    require(isinstance(value, list) and value, f"empty {key} sample list")
    return False


def _safe_area(samples, presents, gaps):
    if _missing(samples, "safeArea", gaps):
        return []
    frames = []
    orientations = set()
    for sample in samples:
        _keys(sample, ("frame", "targetGeneration", "windowPx", "insetsPx", "drawablePx"), "safeArea")
        frame = _number(sample["frame"], "frame", minimum=1)
        require(frame in presents and (not frames or frame > frames[-1]), "unknown or duplicate safe-area frame")
        event = presents[frame]
        require(_number(sample["targetGeneration"], "targetGeneration") == event["targetGeneration"],
                "stale safe-area targetGeneration")
        for key, size in (("windowPx", 2), ("insetsPx", 4), ("drawablePx", 4)):
            require(isinstance(sample[key], list) and len(sample[key]) == size, f"invalid {key}")
            for value in sample[key]:
                _number(value, key)
        width, height = sample["windowPx"]
        top, left, bottom, right = sample["insetsPx"]
        x, y, w, h = sample["drawablePx"]
        require((w, h) == (event["width"], event["height"]), "drawable does not match present")
        require(left <= x and top <= y and x + w <= width - right and y + h <= height - bottom,
                "drawable outside safe area")
        require((width > height) == (w > h), "window/drawable orientation mismatch")
        orientations.add(width > height)
        frames.append(frame)
    if len(orientations) != 2:
        gaps["safeArea"] = "missing portrait or landscape"
    return samples


def _costs(events, release, managed):
    # The project calls eight SDK operations, transfers three handles and copies
    # 24 bytes per game frame. host.mm reports cumulative counters, not deltas.
    previous = dict.fromkeys(COUNTERS, 0)
    intervals = []
    for event in events:
        frame = event["frame"]
        current = {key: _number(event.get(key), key) for key in COUNTERS}
        for key, rate in (("sdkCalls", 8), ("batched", 3), ("copiedBytes", 24)):
            require(current[key] == frame * rate, f"{key} disagrees with project frame {frame}")
        require(all(current[k] >= previous[k] for k in COUNTERS), "cumulative counter regressed")
        require(frame - 1 <= current["settled"] <= current["callbacks"] <= frame, "invalid callback counters")
        if not managed:
            require(not any(current[k] for k in ("managedBytes", "gc0", "gc1", "gc2")), "native VM counters")
        previous = current
        intervals.append(_number(event.get("elapsedNs"), "elapsedNs"))
    totals = {k: _number(release.get(k), k) for k in ("frame", "gameFrames", "callbacks", "settled", "cancelled")}
    require(totals["frame"] == totals["gameFrames"] == totals["settled"] >= events[-1]["frame"]
            and totals["callbacks"] + totals["cancelled"] == totals["settled"]
            and totals["callbacks"] >= previous["callbacks"] and totals["cancelled"] <= 1,
            "release frame or callback settlement mismatch")
    return {"lastObservedFrame": events[-1]["frame"], "cumulative": previous, "release": totals,
            "observedElapsedNs": _stats(intervals)}


def _measurements(record, sessions, managed, gaps):
    config = record["configuration"]
    _keys(config, CONFIG, "configuration")
    for key in CONFIG:
        if key in ("refreshHz", "scaleMilli"):
            _number(config[key], key, minimum=1)
        else:
            _text(config[key], key)
    launches = [[e for e in session if e["event"] == "present"] for session in sessions]
    presents = {e["frame"]: e for e in launches[0]}
    _keys(record["metrics"], METRICS, "metrics")
    metrics = {}
    for key, samples in record["metrics"].items():
        if _missing(samples, key, gaps):
            continue
        if key in ("cpuFrameNs", "gpuFrameNs"):
            values = []
            last = 0
            for sample in samples:
                _keys(sample, ("frame", "submission", "ns"), key)
                frame = _number(sample["frame"], key)
                require(frame > last and frame in presents, f"unknown or duplicate {key} sample frame")
                submission = _number(presents[frame].get("submission"), "submission", minimum=1)
                require(_number(sample["submission"], key) == submission, f"{key} submission mismatch")
                values.append(_number(sample["ns"], key, minimum=1))
                last = frame
        else:
            values = [_number(x, key, minimum=0 if key == "downloadBytes" else 1) for x in samples]
        metrics[key] = _stats(values)
    return {
        "configuration": config,
        "firstDrawablePx": [launches[0][0]["width"], launches[0][0]["height"]],
        "safeArea": _safe_area(record["safeArea"], presents, gaps),
        "launchCounters": [_costs(events, session[-1], managed) for session, events in zip(sessions, launches)],
        "metrics": metrics,
    }


def _resume_cycles(session):
    # Check every distinct departure from an active app. Preserve only the
    # preceding present and serial when starting the next recovery check.
    previous = last_input = None
    active = False
    starts = []
    for i, event in enumerate(session):
        if event["event"] == "input":
            last_input = event
        elif event["event"] == "present":
            previous = event
            active = True
        elif (event["event"] == "state" and active and event["suspended"]
              and not (event["active"] or event["interrupted"] or event["lost"])
              and not (event["flags"] & (device.FLAG_VISIBLE | device.FLAG_FOCUS |
                                         device.FLAG_INTERRUPTED | device.FLAG_LOST))):
            context = [session[0], previous]
            if last_input is not None:
                context.append(last_input)
            starts.append((i, context))
            active = False
    ends = [pos for pos, _ in starts[1:]] + [len(session)]
    return [device._verify_first_resume_touch(context + session[start:end])
            for (start, context), end in zip(starts, ends)]


def _run(root, row, build, info):
    udid = device.validate_udid(row["udid"])
    metadata = matrix._unique_json_loads(_read(root, row["device"], "device"), "device")
    hardware = device.validate_physical_ios_device_record(metadata, udid)
    major = hardware["osVersionTuple"][0]
    channel = row["channel"]
    require(channel == "signed_distribution" or (channel == "devicectl" and major >= 17),
            "iOS 15/16 require signed_distribution; devicectl requires iOS 17+")
    raw = _read(root, row["log"], "log")
    parsed = device.parse_ios_logs(raw.decode("utf-8"))
    verified = device.verify_device_logs(parsed, info, device_info=hardware)
    metal = verified["metal"]
    sessions = device._split_launch_sessions(parsed["iosEvents"])
    samples = matrix._unique_json_loads(_read(root, row["measurements"], "measurements"), "measurements")
    pins = {"receiptPin": row["receiptPin"], "logSha256": row["log"]["sha256"],
            "deviceSha256": row["device"]["sha256"], "packageSha256": info["packageSha256"]}
    _keys(samples, ("schema", *pins, "configuration", "safeArea", "metrics"), "measurements")
    require(samples["schema"] == SAMPLE_SCHEMA, "measurement schema mismatch")
    for key, value in pins.items():
        require(samples[key] == value, f"measurements {key} mismatch")
    cycles = _resume_cycles(sessions[0])
    gaps = {}
    if len(cycles) < 5:
        gaps["resumeCycles"] = f"A4 requires five cycles, verified {len(cycles)}"
    return {
        **pins, "measurementSha256": row["measurements"]["sha256"],
        "channel": channel, "osTier": str(major) if major < 17 else "17+",
        "device": hardware, "metal": metal, "buildId": build["buildId"],
        "profile": build["profile"], "language": build["language"],
        "packageBytes": build["package"]["bytes"], "vmRuntime": build["vmRuntime"],
        "scenarios": verified["scenarios"], "resumeCycles": cycles,
        **_measurements(samples, sessions, build["language"] == "managed", gaps),
        "missing": gaps,
    }


def _coverage(rows, pins):
    devices = {}
    tiers = {tier: set() for tier in ("15", "16", "17+")}
    models, families = set(), set()
    missing = []
    pairs = []
    for row in rows:
        hw = row["device"]
        identity = hw["udid"].upper()
        tiers[row["osTier"]].add(row["receiptPin"])
        models.add("iPad" if hw["productType"].startswith("iPad") else "iPhone")
        families.add(row["metal"]["gpuFamilyNumber"])
        group = devices.setdefault(identity, {})
        key = (row["profile"], row["language"])
        require(key not in group, f"duplicate device/variant {identity} {key}")
        if group:
            existing = next(iter(group.values()))
            for field in ("productType", "osVersionTuple", "osBuild", "cpuArchitecture", "platform"):
                require(hw[field] == existing["device"][field], f"device identity drift: {field}")
            for field in ("gpuFamily", "deviceName", "mslVersion"):
                require(row["metal"][field] == existing["metal"][field], f"GPU drift: {field}")
        group[key] = row
        if row["missing"]:
            missing.append(f"{identity}/{key[0]}/{key[1]}: {', '.join(sorted(row['missing']))}")
    for tier, present in tiers.items():
        for pin in sorted(pins - present):
            missing.append(f"iOS {tier} missing receipt {pin}")
    for model in sorted({"iPhone", "iPad"} - models):
        missing.append(f"missing {model}")
    if 3 not in families or not any(n > 3 for n in families):
        missing.append("A4 requires Apple3 and newer GPU")
    if not any(row["channel"] == "devicectl" for row in rows):
        missing.append("no iOS 17+ direct debug record")
    for identity, group in sorted(devices.items()):
        for profile in matrix.PROFILES:
            native = group.get((profile, "native"))
            managed = group.get((profile, "managed"))
            if not native or not managed:
                missing.append(f"{identity}/{profile}: missing language pair")
                continue
            if any(native[k] != managed[k] for k in ("configuration", "firstDrawablePx", "channel")):
                missing.append(f"{identity}/{profile}: incomparable configuration")
                continue
            deltas = {}
            for key in METRICS:
                if key in native["metrics"] and key in managed["metrics"]:
                    deltas[key] = {q: managed["metrics"][key][q] - native["metrics"][key][q]
                                   for q in ("p50", "p95", "p99", "max")}
            pairs.append({"udid": identity, "profile": profile, "managedMinusNative": deltas,
                          "packageBytesDelta": managed["packageBytes"] - native["packageBytes"]})
    return pairs, missing


def audit(kit, kit_pin, packages, project, manifest, manifest_pin):
    offline = matrix.audit_ios_matrix(kit, kit_pin, packages, project)
    builds = {b["receipt"]: b for b in offline["builds"].values()}
    pinned = {pin: device.pin_package(folder, pin) for folder, pin in packages}
    matrix._check_plain(manifest.parent)
    inputs = matrix._read_pinned_json(manifest, manifest_pin, "manifest")
    _keys(inputs, ("schema", "runs"), "manifest")
    require(inputs["schema"] == INPUT_SCHEMA, "wrong input schema")
    require(isinstance(inputs["runs"], list) and inputs["runs"], "empty runs")
    rows = []
    log_pins = set()
    for index, row in enumerate(inputs["runs"]):
        _keys(row, ("udid", "receiptPin", "channel", "device", "log", "measurements"), f"run {index}")
        pin = row["receiptPin"]
        require(device._is_digest(pin) and pin in builds, f"unrecognized receipt pin in run {index}")
        replay = _run(manifest.parent, row, builds[pin], pinned[pin])
        require(replay["logSha256"] not in log_pins, "same captured log reused for multiple runs")
        log_pins.add(replay["logSha256"])
        rows.append(replay)
    pairs, gaps = _coverage(rows, set(builds))
    return {
        "schema": "nova.platform.ios.device_matrix.v1",
        "status": "INCOMPLETE_OFFLINE_ONLY" if gaps else "REPLAYED_OFFLINE_ONLY",
        "deviceExecution": "not_run", "releaseApproved": False,
        "kit": offline["kit"], "project": offline["project"], "manifestSha256": manifest_pin,
        "runs": rows, "comparisons": pairs, "missing": gaps,
        "openGates": [
            "LBPORT-03 and independently verified physical signed installs, device logs and captures",
            "N03/A4 device scenarios beyond replay, actual Metal library loading and fault isolation",
            "Performance collection conditions, sample sufficiency, thermal stability and budget approval",
            "Independent review and release authorization",
        ],
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--kit", nargs=2, required=True, metavar=("FOLDER", "KIT_PIN"))
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--app", nargs=2, action="append", required=True, metavar=("FOLDER", "RECEIPT_PIN"))
    parser.add_argument("--manifest", nargs=2, required=True, metavar=("FILE", "SHA256"))
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args(argv)
    kit = Path(args.kit[0])
    packages = [(Path(path), pin) for path, pin in args.app]
    manifest = Path(args.manifest[0])
    try:
        require(len(packages) == 4, "expected four --app arguments")
        roots = [kit, args.project, manifest.parent, *(p for p, _ in packages)]
        for path in (*roots, manifest, args.out):
            device._reject_drive_relative(path)
        matrix._check_output_disjoint(args.out, roots)
        report = audit(kit, args.kit[1], packages, args.project, manifest, args.manifest[1])
        pin = matrix._write_json_exclusive(args.out, report)
    except (OSError, ValueError) as exc:
        print(f"iOS device evidence rejected: {exc}", file=sys.stderr)
        return 1
    print(f"{report['status']} runs={len(report['runs'])} gaps={len(report['missing'])} sha256={pin}")
    return 2 if report["missing"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
