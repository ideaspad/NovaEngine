"""Offline LBSHIP-04 device replay. Supply the frozen matrix and eight packages.

Repeat --run for each independently pinned report and log. The four Vulkan
packages must each run on both tiers. A partial matrix exits 2. The result
checks consistency with trusted digests. It cannot establish provenance or approve release.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
import zipfile

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_android_matrix as builds
import run_device as device
from verify_gles3_log import verify_gles3_contexts, verify_gles3_log
from verify_vulkan_log import verify_vulkan_log

SCHEMA = "nova.platform.android.device_matrix.v1"
TIERS = {"gles3": ("gles3",), "vulkan": ("vulkan-1.1", "vulkan-1.3")}
# run_device writes separate success and failure envelopes for device_run.v1.
# Both manual and automated successes emit exactly these two sets of keys.
_SUCCESS_KEYS = frozenset({
    "schema", "status", "deviceExecution", "backend", "profile", "language", "buildId", "receiptPin",
    "apkSha256", "packageName", "activity", "device", "vulkan", "scenarios", "launches",
    "adbCommandCount", "capture", "logcatSha256",
})
_CAPTURE_KEYS = frozenset({
    "since", "steps", "installed", "originalRotation", "rotationRestored", "manualInput", "windowChecks",
    "dispatches", "retryConfirmedDrop", "dropCheck", "recoveryDropCheck", "strictFirstLaunch",
})
_THREAD = re.compile(r"\s*\d\d-\d\d \d\d:\d\d:\d\d\.\d+\s+([1-9]\d*)\s+\d+\s+I\s+"
                     r"(NovaAndroid|NovaGraphics)\s*:\s*(NOVA_ANDROID|NOVA_VULKAN)\s+\{")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def canonical(obj):
    # Python equality would allow True in place of the integer 1.
    return json.dumps(obj, sort_keys=True, allow_nan=False)


def plain(path: Path):
    require(".." not in path.parts and (not path.drive or path.is_absolute()), "ambiguous path")
    for entry in (*reversed(path.parents), path):
        device._check_plain(entry)


def read_pinned(path: Path, pin: str) -> bytes:
    require(device._is_digest(pin), f"invalid SHA-256 for {path}")
    plain(path)
    require(path.is_file(), f"regular file required: {path}")
    data = path.read_bytes()
    require(hashlib.sha256(data).hexdigest() == pin, f"SHA-256 mismatch: {path}")
    return data


def load_json(path: Path, pin: str) -> dict:
    data = device._parse_json_unique(read_pinned(path, pin).decode("utf-8"), str(path))
    canonical(data)  # Reject non-finite numbers in all fields.
    return data


def pin_builds(matrix: dict, apps) -> dict:
    require(matrix["schema"] == builds.MATRIX_SCHEMA and matrix["target"] == "android"
            and matrix["status"] == "PASSED_OFFLINE_ONLY" and matrix["deviceExecution"] == "not_run",
            "a verified offline Android matrix is required")
    size = len(builds.REQUIRED_VARIANTS)
    expected = dict(expected=size, verified=size, backends=builds.BACKENDS,
                    profiles=builds.PROFILES, languages=builds.LANGUAGES)
    require(canonical(matrix["matrix"]) == canonical(expected), "incorrect build matrix summary")
    kit = matrix["kit"]
    require(all(device._is_digest(kit[k]) for k in ("pin", "languageBuildId", "sdkSha256")),
            "invalid kit identity")
    rows = matrix["builds"]
    require(len(apps) == len(rows) == size and builds.group(list(rows.values())) == rows,
            "supply all eight Android builds exactly once")
    pinned = {}
    for folder, pin in apps:
        plain(Path(folder))
        package = device.pin_package(Path(folder), pin)
        receipt = package["receipt"]
        key = "/".join(receipt[k] for k in ("target", "backend", "profile", "language"))
        row = rows[key]
        inputs = receipt["inputs"]
        require(row["receipt"] == pin and pin not in pinned and row["kit"] == inputs["kit"] == kit["pin"]
                and inputs["sdkSha256"] == kit["sdkSha256"] and inputs["languageBuildId"] == kit["languageBuildId"]
                and device._is_digest(row["buildId"]), f"wrong package or duplicate receipt: {key}")
        for field in ("buildId", "archives", "content", "files"):
            require(canonical(row[field]) == canonical(receipt[field]), f"wrong {field}: {key}")
        require(canonical(inputs["project"]) == canonical(matrix["project"])
                and canonical(inputs["tools"]) == canonical(row["tools"]), f"wrong inputs: {key}")
        # The host, backend libraries, VM and P/Q content must match the frozen APK.
        # Never follow paths contained in a report or launch SDK tools on replay.
        slots = {}
        for slot in ("p", "q"):
            root = package["apkPath"].parent / slot
            for name in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                read_pinned(root / name, receipt["files"][f"{slot}/{name}"])
            slots[slot] = builds.assets(root)
        require(canonical(slots) == canonical(row["assets"]), f"wrong P/Q asset identities: {key}")
        apk = builds.inspect_apk_payload(package["apkPath"], receipt)
        require(all(canonical(row["apk"][k]) == canonical(v) for k, v in apk.items() if k != "toolchain"),
                f"wrong APK metadata: {key}")
        pinned[pin] = package
    return pinned


def check_launches(text: str, parsed: dict, vk: dict | None):
    """Bind events to the two app processes, including Vulkan records before startup."""
    lines = text.splitlines(keepends=True)
    pids, prefixes, negotiated = [], {}, []
    digest = hashlib.sha256()
    by_line = {r["line"]: r for r in parsed["timeline"]}
    count, process, started = 0, None, False
    for number, line in enumerate(lines, 1):
        digest.update(line.encode("utf-8"))
        record = by_line.get(number)
        if record:
            event = record["data"]
            header = _THREAD.match(line)
            graphics = record["stream"] == "NOVA_VULKAN"
            require(header and header[2] == ("NovaGraphics" if graphics else "NovaAndroid")
                    and header[3] == record["stream"], "unscoped log entry")
            pid = int(header[1])
            if process is None:
                require(pid not in pids and graphics == bool(vk), "missing negotiation or reused launch")
                pids.append(pid)
                process = pid
            require(process == pid, "event from a different application process")
            if graphics:
                negotiated.append(pid)
                require(all(event[k] == vk[k] for k in ("policy", "vendor", "device", "driver", "deviceApi",
                                                       "enabledApi", "loaderApi", "instanceApi")),
                        "negotiated Vulkan context changed")
            else:
                count += 1
                if event["event"] == "application":
                    require(not started, "duplicate launch")
                    started = True
                require(started, "missing launch")
                if event["event"] == "release":
                    if len(pids) == 1:
                        # Stop before the cold process opens its EGL/Vulkan context.
                        cut = number
                    process, started = None, False
        else:
            require("NOVA_ANDROID" not in line and "NOVA_VULKAN" not in line, "malformed log entry")
        prefixes[digest.hexdigest()] = count
    require(len(pids) == 2 and process is None, "incomplete two-process run")
    if vk:
        require(negotiated == [pids[0], pids[0], pids[1]], "wrong Vulkan negotiation windows")
    return pids, prefixes, "".join(lines[:cut])


def check_steps(marks, events, pin):
    """Recheck the observations made by run_device._exercise beyond the common log verifier."""
    order = ["first red present", "touch changed to green", "active touch cancellation",
             "present after cancellation", "rotated present", "background surface loss", "recovered present",
             "post-recovery touch changed to red", "clean release", "first red present", "clean release"]
    extra = len(marks) == len(order) + 1
    if extra:
        order.insert(4, "touch changed to green")
    require([m["step"] for m in marks] == order, "incomplete capture sequence")
    last, total, elapsed = -1, 0, -1
    selected = []
    for mark in marks:
        index, n, t = mark["eventIndex"], mark["eventCount"], mark["elapsedNs"]
        require(all(type(v) is int for v in (index, n, t)) and last < index < n <= len(events)
                and total <= n and elapsed <= t and t >= 0, "out-of-order capture steps")
        selected.append(events[index])
        last, total, elapsed = index, n, t
    first, green, cancel, settled = selected[:4]
    rotated, lost, restored, red, end, relaunched, final = selected[-7:]
    require(end["event"] == final["event"] == "release" and last == len(events) - 1, "bad release marks")
    require(cancel["event"] == "state" and cancel["flags"] == device.FLAG_ACTIVE | device.FLAG_CANCEL
            and cancel["active"] is True and cancel["focused"] is True and cancel["suspended"] is False
            and lost["event"] == "state" and lost["suspended"] is True and lost["flags"] & device.FLAG_LOST,
            "invalid cancel or loss marks")
    require(settled["event"] == "present" and settled["frame"] > cancel["frame"]
            and settled["outfit"] == settled["desired"] and extra == (settled["revision"] == pin["pRevision"])
            and all(first[k] == settled[k] for k in ("width", "height", "targetGeneration")),
            "invalid post-cancel frame")
    for start, frame in ((0, first), (marks[-3]["eventIndex"] + 1, relaunched)):
        state = next(e for e in events[start:] if e["event"] == "state")
        require(events[start]["event"] == "application" and state["frame"] == 0
                and state["targetGeneration"] == 1 and frame["frame"] == frame["present"] == 1,
                "missing first-frame evidence")
    for e in (first, red, relaunched):
        require(e["event"] == "present" and e["revision"] == pin["pRevision"]
                and device._color_label(e) == "red", "missing P mark")
    current = selected[4] if extra else settled
    for e in (green, current, rotated, restored):
        require(e["event"] == "present" and e["revision"] == pin["qRevision"]
                and device._color_label(e) == "green", "missing Q mark")
    require((first["width"] > first["height"]) != (rotated["width"] > rotated["height"])
            and first["targetGeneration"] < rotated["targetGeneration"] < restored["targetGeneration"]
            and type(current["mount"]) is int and current["mount"] > 0
            and current["mount"] == rotated["mount"] == restored["mount"], "stale rotation or recovery")
    require(red["targetGeneration"] == restored["targetGeneration"] and red["outfit"] == red["desired"] == 0,
            "invalid post-recovery red frame")

    def center(frame):
        return [str(frame[k] // 2) for k in ("width", "height")]

    return extra, center(first), center(restored)



def check_tap(proof, dispatches, i, windows, start, prefixes, first_event):
    """A retry needs the same app log, one window and the runner's OS drop sequence."""
    decision = proof["decision"]
    trace = dispatches[i]
    samples = proof["appSamples"]
    expected = {"app log advanced": 2, "not confirmed": 2, "late app log change": 3, "confirmed drop": 4}
    require(decision in expected and len(samples) == expected[decision]
            and type(proof["firstDispatch"]) is int and proof["firstDispatch"] == i
            and proof["interval"] == [trace["start"], trace["end"]], "invalid tap evidence")
    require(all(type(s["events"]) is int and prefixes[s["sha256"]] == s["events"] for s in samples)
            and samples[0]["events"] >= first_event + 1
            and samples[-1]["events"] >= samples[0]["events"], "invalid app log samples")
    confirmed = len(samples) > 2
    count = 4 if confirmed else 2
    require(canonical(proof["windowIndices"]) == canonical(list(range(start, start + count))),
            "invalid tap window references")
    if decision == "app log advanced":
        require(samples[0] != samples[1] and "markers" not in proof and "retryDispatch" not in proof,
                "invalid immediate tap result")
        return 0
    markers = proof["markers"]
    require(samples[0] == samples[1]
            and all(type(proof[k]) is int and proof[k] == 0 for k in ("systemReturnCode", "systemStderrBytes"))
            and not any(m["kind"] == "permissionDenied" for m in markers)
            and device._confirmed_drop(markers) == confirmed, "unconfirmed system drop")
    if not confirmed:
        require("retryDispatch" not in proof, "unconfirmed retry")
        return 0
    ns = device._device_ns
    require([(m["priority"], m["tag"]) for m in markers]
            == [("W", "MIUIInput"), ("W", "MIUIInput"), ("I", "InputDispatcher"), ("W", "InputManager")]
            and all(ns(trace["start"]) <= ns(m["time"]) <= ns(trace["end"]) for m in markers),
            "invalid drop markers")
    prior = ns(trace["end"])
    for w in windows[start + 2:start + 4]:
        require(w["action"] == "retryTap" and w["focused"] is True and w["splash"] is False
                and w["windows"] == windows[start]["windows"] and ns(w["time"]) > prior,
                "window changed before retry")
        prior = ns(w["time"])
    if decision == "confirmed drop":
        require(samples[2] == samples[0] and type(proof["retryDispatch"]) is int and proof["retryDispatch"] == i + 1
                and ns(dispatches[i + 1]["start"]) >= prior, "retry after log change")
    else:
        require(samples[2] != samples[0] and "retryDispatch" not in proof, "invalid late change")
    return 2


def check_capture(report, parsed, pin, pids, prefixes):
    info, c = report["device"], report["capture"]
    device.validate_physical_device(info)
    installed, settings = c["installed"], c["originalRotation"]
    require(installed["apkSha256"] == pin["apkSha256"] and installed["uid"].isdecimal()
            and installed["user"].isdecimal() and int(installed["uid"]) // 100000 == int(installed["user"])
            and int(installed["uid"]) % 100000 >= 10000
            and re.fullmatch(r"/data/app/[\w.~+/=-]+/base\.apk", installed["path"])
            and ".." not in installed["path"] and c["rotationRestored"] is True
            and settings["accelerometer_rotation"] in ("0", "1", "null")
            and settings["user_rotation"] in ("0", "1", "2", "3", "null")
            and type(report["adbCommandCount"]) is int and report["adbCommandCount"] > 0,
            "invalid APK installation or cleanup context")

    marks, windows, sent = c["steps"], c["windowChecks"], c["dispatches"]
    extra, initial, recovered = check_steps(marks, parsed["androidEvents"], pin)
    ns, prev = device._device_ns, device._device_ns(c["since"])
    first, resume = c["dropCheck"], c["recoveryDropCheck"]
    retry = c["retryConfirmedDrop"]
    # The runner initializes both proofs to {} and fills both even if no tap is retried.
    require(type(retry) is bool and type(c["manualInput"]) is bool
            and all(isinstance(p, dict) and bool(p) is retry for p in (first, resume)),
            "inconsistent retry evidence")
    if c["manualInput"]:
        require(not retry and windows == sent == [], "unexpected dispatch in manual run")
        return

    resumed = marks[-5]["eventIndex"]
    events = parsed["androidEvents"]
    device._verify_recovery_touch(events[:marks[-3]["eventIndex"] + 1], resumed, pin, closed=True,
                                  expected_xy=tuple(map(int, recovered)))
    require(all([str(e["x"]), str(e["y"])] == initial for e in events[:resumed] if e["event"] == "input"),
            "initial touch disagrees with dispatch")
    # Every request consumes two stable window checks. DOWN and CANCEL form one request.
    actions = [(["tap", *initial], first), (["motionevent", "DOWN", *initial], None),
               (["motionevent", "CANCEL", *initial], None)]
    if extra:
        actions.append((["tap", *initial], None))
    actions.extend([(["tap", *recovered], resume), (["keyevent", "KEYCODE_BACK"], None),
                    (["keyevent", "KEYCODE_BACK"], None)])
    i, j = 0, 0
    for n, (args, proof) in enumerate(actions):
        pid = pids[int(n == len(actions) - 1)]
        if args[1] != "CANCEL":
            start = j
            while j < len(windows) and ns(windows[j]["time"]) <= ns(sent[i]["start"]):
                w = windows[j]
                require(prev <= ns(w["time"]) and w["action"] == args[0], "bad window order")
                prev, j = ns(w["time"]), j + 1
            pair = windows[j - 2:j]
            require(j >= start + 2 and all(w["focused"] is True and w["splash"] is False for w in pair)
                    and len(pair[0]["windows"]) == 1 and pair[0]["windows"] == pair[1]["windows"],
                    "unstable input target")
            target = pair[0]["windows"][0]
            require(target["enabled"] is True and target["pid"] == pid and target["uid"] == installed["uid"],
                    "wrong target process")
            if args[0] != "keyevent":
                x, y = map(int, args[-2:])
                l, t, r, b = target["touchable"]
                require(l <= x < r and t <= y < b, "touch outside the app window")
            if proof is not None and retry:
                mark = marks[0] if n == 0 else marks[-5]
                j += check_tap(proof, sent, i, windows, j - 2, prefixes, mark["eventIndex"])
        for _ in range(2 if proof and proof["decision"] == "confirmed drop" else 1):
            d = sent[i]
            require(all(type(d[k]) is int for k in ("returnCode", "stderrBytes", "shellCode", "stdoutLines"))
                    and d["args"] == args and d["focusedBefore"] is True and type(d["focusedAfter"]) is bool
                    and (d["focusedAfter"] or args[0] == "keyevent")
                    and d["returnCode"] == d["stderrBytes"] == d["shellCode"] == 0 and d["stdoutLines"] == 2
                    and prev <= ns(d["start"]) < ns(d["end"]), "invalid input dispatch")
            i, prev = i + 1, ns(d["end"])
    require(len(sent) == i and len(windows) == j, "unexpected input evidence")



def replay(report, raw, package, log_pin, require_caps=False, require_gles3_context=False):
    receipt = package["receipt"]
    require(isinstance(report, dict) and report.keys() == _SUCCESS_KEYS,
            "invalid device_run.v1 success fields")
    require(isinstance(report["capture"], dict) and report["capture"].keys() == _CAPTURE_KEYS,
            "invalid device_run.v1 capture fields")
    require(report["schema"] == "nova.platform.android.device_run.v1"
            and report["status"] == "PASSED" and report["deviceExecution"] == "physical_arm64"
            and report["logcatSha256"] == log_pin, "invalid run or mismatched log")
    require(all(report[k] == package[k] for k in ("receiptPin", "apkSha256", "packageName", "activity"))
            and all(report[k] == receipt[k] for k in ("backend", "language", "profile", "buildId")),
            "run does not describe the pinned package")
    text = raw.decode("utf-8")
    parsed = device.parse_logcat(text)
    vk = report["vulkan"]
    if vk:
        require("NOVA_GLES3" not in text, "unexpected GLES3 context on Vulkan")
    else:
        verify_gles3_contexts(text, required=require_gles3_context)
    pids, prefixes, first = check_launches(text, parsed, vk)
    # Use the entire first process including negotiation before "application".
    # The independent backend verifiers require touch and color change after recovery.
    verify = verify_vulkan_log if vk else verify_gles3_log
    strict = verify(first, expected_profile=receipt["profile"], expected_language=receipt["language"],
                    expected_build_id=receipt["buildId"],
                    expected_revisions=(package["pRevision"], package["qRevision"]),
                    **({"expected_policy": vk["policy"]} if vk else {}))
    require(canonical(report["capture"]["strictFirstLaunch"]) == canonical(strict),
            "first launch disagrees with backend verifier")
    checked = device.verify_device_logs(parsed, package)
    for field in ("launches", "vulkan"):
        require(canonical(report[field]) == canonical(checked[field]), f"run disagrees with log: {field}")
    require(canonical(report["scenarios"]) == canonical(dict(checked["scenarios"], cleanUninstall=True)),
            "incorrect scenario results")
    check_capture(report, parsed, package, pids, prefixes)
    has_caps = "NOVA_VK_CAPS" in text
    if has_caps or (require_caps and vk):
        require(vk, "unexpected Vulkan capabilities in GLES3 log")
        from verify_vulkan_caps import verify_vulkan_caps
        verify_vulkan_caps(text, expected_policy=vk["policy"], expected_profile=receipt["profile"],
                           expected_language=receipt["language"], expected_build_id=receipt["buildId"])
    if not vk:
        return "gles3"
    # RENDERING_ACCEPTANCE N01/N04 covers physical 1.1 and full enhanced 1.3.
    # A higher device on a reduced path or an experimental modern run cannot fill those cells.
    physical = device._vk_version_parts(int(vk["deviceApi"], 16))[1:3]
    category = "RFC-0017 experiment" if vk["policy"] == "modern" else "diagnostic only"
    require((physical == (1, 1) and vk["policy"] == "classic" and vk["tier"] == "1.1")
            or (physical >= (1, 3) and vk["policy"] == "enhanced" and vk["tier"] == "1.3"),
            f"Vulkan {physical[0]}.{physical[1]} {vk['policy']} is {category}, "
            "expected a physical Vulkan 1.1 classic or full 1.3 enhanced run")
    return "vulkan-" + vk["tier"]


def audit(matrix_input, apps, runs, require_caps=False, require_gles3_context=False):
    source, matrix_pin = matrix_input
    pinned = pin_builds(load_json(Path(source), matrix_pin), apps)
    cells = {}
    for pin, package in pinned.items():
        receipt = package["receipt"]
        for tier in TIERS[receipt["backend"]]:
            key = "/".join((tier, receipt["profile"], receipt["language"]))
            cells[key] = dict(status="NOT_RUN", receiptPin=pin, apkSha256=package["apkSha256"])
    contexts, gpus, seen = {}, {}, set()
    for path, run_pin, log, log_pin in runs:
        require(run_pin not in seen and log_pin not in seen, "repeated report or raw log")
        seen.update((run_pin, log_pin))
        report = load_json(Path(path), run_pin)
        raw = read_pinned(Path(log), log_pin)
        require(report["receiptPin"] in pinned, "unknown receipt")
        package = pinned[report["receiptPin"]]
        try:
            tier = replay(report, raw, package, log_pin, require_caps, require_gles3_context)
        except (ValueError, KeyError, TypeError, AttributeError, IndexError, StopIteration) as exc:
            raise ValueError(f"{path}: {exc}") from exc
        identity = report["device"]
        serial, context = identity["serial"], canonical(identity)
        require(contexts.setdefault(serial, context) == context, "inconsistent device identity")
        gpu = canonical(report["vulkan"] or report["capture"]["strictFirstLaunch"]["gles3"])
        require(gpus.setdefault((serial, report["backend"]), gpu) == gpu,
                "inconsistent GPU identity, driver or negotiated tier on one device")
        key = "/".join((tier, report["profile"], report["language"]))
        cell = cells[key]
        require(cell["status"] == "NOT_RUN" and cell["receiptPin"] == report["receiptPin"],
                f"duplicate or mismatched cell: {key}")
        if report["vulkan"]:
            cell.update(capsVerified=b"NOVA_VK_CAPS" in raw, policy=report["vulkan"]["policy"])
        else:
            context = report["capture"]["strictFirstLaunch"]["gles3"].get("context")
            cell.update(contextVerified=context is not None, gles3Context=context)
        cell.update(status="PASSED", reportPin=run_pin, logPin=log_pin, model=identity["model"],
                    serialSha256=hashlib.sha256(serial.encode("utf-8")).hexdigest())
    missing = sorted(k for k, v in cells.items() if v["status"] == "NOT_RUN")
    return dict(schema=SCHEMA, target="android", scope="device_replay_only", matrixPin=matrix_pin,
                requireVulkanCaps=require_caps,
                requireGles3Context=require_gles3_context,
                verdict="BLOCKED" if missing else "PASSED", totalCells=len(cells),
                passedCells=len(cells) - len(missing), notRunCells=missing, cells=cells)


class Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ValueError(message)


def main(argv=None):
    parser = Parser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--matrix", nargs=2, metavar=("MATRIX_JSON", "SHA256"), required=True)
    parser.add_argument("--app", nargs=2, action="append", metavar=("DIR", "RECEIPT_SHA256"), required=True)
    parser.add_argument("--run", nargs=4, action="append", default=[],
                        metavar=("REPORT_JSON", "REPORT_SHA256", "RAW_LOG", "LOG_SHA256"))
    parser.add_argument("--require-vulkan-caps", action="store_true",
                        help="require queue and extension evidence on every Vulkan run")
    parser.add_argument("--require-gles3-context", action="store_true",
                        help="require GL vendor, renderer and version on every GLES3 run")
    parser.add_argument("--out", type=Path, required=True)
    try:
        args = parser.parse_args(argv)
        plain(args.out.parent)
        require(not args.out.exists() and args.out.parent.is_dir()
                and all(not args.out.resolve().is_relative_to(Path(p).resolve()) for p, _ in args.app),
                "choose a new report outside the packages")
        result = audit(args.matrix, args.app, args.run, args.require_vulkan_caps, args.require_gles3_context)
        payload = json.dumps(result, indent=2, sort_keys=True, allow_nan=False) + "\n"
        with args.out.open("x", encoding="utf-8", newline="\n") as output:
            output.write(payload)
        print(json.dumps(dict(verdict=result["verdict"], passedCells=result["passedCells"],
                              totalCells=result["totalCells"], sha256=hashlib.sha256(payload.encode()).hexdigest())))
        return 2 if result["notRunCells"] else 0
    except (OSError, ValueError, TypeError, KeyError, AttributeError, IndexError, RuntimeError, ImportError,
            OverflowError, StopIteration, zipfile.BadZipFile) as exc:
        print(f"Invalid Android device matrix: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
