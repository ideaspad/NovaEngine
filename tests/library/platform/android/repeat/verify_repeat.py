"""Read-only replay of a supplemental Android five-recovery capture.

This format describes one installation and one process. It cannot fill a cell
of the separate Android device matrix, which requires two application launches.
All artifact digests, including the external collector's, come from the caller.
"""
from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import NamedTuple

_ANDROID = Path(__file__).resolve().parents[1]
if str(_ANDROID) not in sys.path:
    sys.path.insert(0, str(_ANDROID))

import check_device_matrix as matrix
from check_device_matrix import canonical, require
import run_device as rd
import verify_vulkan_caps as vc
import verify_vulkan_log as vk

SCHEMA = "nova.supplement.android.repeat5.v1"
ROUNDS = 5
LOST = rd.FLAG_LOST | rd.FLAG_CANCEL
HIDDEN = rd.FLAG_SIZED | rd.FLAG_CANCEL
VISIBLE = rd.FLAG_VISIBLE | rd.FLAG_SIZED
SURFACE = ("width", "height", "device", "targetGeneration")
CONTENT = ("r", "g", "b", "a", "revision", "build", "mount", "outfit", "desired")
COUNTERS = ("frame", "submission", "present", "sdkCalls", "batched", "copiedBytes", "callbacks", "settled")
HEADER = re.compile(r"^(\d\d-\d\d \d\d:\d\d:\d\d\.\d{3})\s+([1-9]\d*)\s+([1-9]\d*)\s+I\s+"
                    r"(NovaAndroid|NovaGraphics)\s*:\s*(NOVA_ANDROID|NOVA_GLES_SURFACE|NOVA_VULKAN|NOVA_VK_CAPS) (.*)$")
GLES = re.compile(r"requested=(\d+)x(\d+) live=(\d+)x(\d+) chain=(\d+)x(\d+) rebound=(\d+)x(\d+) status=([01])")

# Successful v1 captures never include the collector's failure evidence.
REPORT_FIELDS = set("""
    activity adbCommandCount apkSha256 backend buildId capture device deviceExecution formalMatrix language
    logcatSha256 observed packageName profile receiptPin schema sources status supplementOnly
""".split())
CAPTURE_FIELDS = set("""
    adbCommandCount adbPort apkSha256 cleanUninstall cleanupErrors completedRounds device dispatches
    expectedVulkanTier installed manualInput originalRotation packageName pid receiptPin retryConfirmedDrop
    rotationRestored since stage steps tapProofs transitions until user windowChecks
""".split())


class Prefixes(NamedTuple):
    counts: dict[str, int]  # All raw line ends, including capability records.
    lines: list[int]        # Raw line number of each Android event.
    digests: list[str]      # Exact digest at the end of that Android event.
    events: list[dict]


def check_surface(body, events, count, line):
    """MatchWindow may log a pending rebind. A new chain uses 0x0 on open."""
    match = GLES.fullmatch(body)
    require(match, f"line {line}: malformed GLES surface diagnostic")
    values = tuple(map(int, match.groups()))
    requested, live, chain, rebound = (values[i:i + 2] for i in range(0, 8, 2))
    require(max(values) <= 0xFFFFFFFF and min(requested) > 0 and live != requested
            and all(min(dim) > 0 or dim == (0, 0) for dim in (live, chain, rebound))
            and (rebound == requested) == (values[-1] == 0), f"line {line}: impossible GLES rebind")
    # Startup can log a mismatch before application. During a resize the
    # diagnostic must precede the new surface, not an unrelated present.
    index = count if count else 1
    require(index < len(events) and events[index]["event"] == "state"
            and (events[index]["width"], events[index]["height"]) == requested,
            f"line {line}: GLES rebind does not match next state")
    if chain != (0, 0):
        prior = next((e for e in reversed(events[:count]) if e["event"] == "state"), None)
        require(prior and chain == (prior["width"], prior["height"]), f"line {line}: wrong previous chain")


def sha(raw: bytes) -> str:
    return hashlib.sha256(raw).hexdigest()


def same(a, b, fields):
    return all(a[k] == b[k] for k in fields)


def center(e):
    require(e["width"] > 1 and e["height"] > 1, "invalid center")
    return str(e["width"] // 2), str(e["height"] // 2)


def prefix_table(raw: str, backend: str, events: list[dict]) -> tuple[int, Prefixes]:
    """Return the PID and rolling hash of each exact full-line prefix."""
    digest = hashlib.sha256()
    prefixes = Prefixes({}, [], [], events)
    pid = prior = None
    year = 2000
    count = 0
    for n, line in enumerate(raw.splitlines(keepends=True), 1):
        require(line.endswith("\n") and "\r" not in line, f"line {n}: incomplete or noncanonical line")
        digest.update(line.encode("utf8"))
        if n == 1 and line == "--------- beginning of main\n":
            continue
        m = HEADER.fullmatch(line[:-1])
        require(m, f"line {n}: unexpected record in scoped log")
        stamp, process, thread, tag, name, body = m.groups()
        process = int(process)
        if pid is None:
            pid = process
        require(process == int(thread) == pid <= 0x7FFFFFFF, f"line {n}: changed process or thread")
        if prior and prior.month == 12 and prior.day == 31 and stamp.startswith("01-01 "):
            year += 1
        now = datetime.fromisoformat(f"{year}-{stamp}")
        require(prior is None or prior <= now, f"line {n}: log time regressed")
        prior = now
        if name == "NOVA_ANDROID":
            require(tag == "NovaAndroid" and body.startswith("{") and body.endswith("}"), f"line {n}: wrong stream")
            count += 1
            prefixes.lines.append(n)
            prefixes.digests.append(digest.hexdigest())
        else:
            require(tag == "NovaGraphics", f"line {n}: wrong graphics tag")
            if backend == "gles3":
                require(name == "NOVA_GLES_SURFACE", f"line {n}: foreign graphics log")
                check_surface(body, events, count, n)
            else:
                require(name in ("NOVA_VULKAN", "NOVA_VK_CAPS"), f"line {n}: foreign graphics log")
        prefixes.counts[digest.hexdigest()] = count
    require(pid is not None and count > 0 and name == "NOVA_ANDROID", "missing final app record")
    return pid, prefixes


def vulkan(raw: str, parsed: dict, tier: str) -> dict:
    """Check one initial and five re-entry negotiations without manufacturing a cold launch."""
    rows = vc._parse(raw)
    starts = [i for i, r in enumerate(rows) if r.event == "NOVA_VULKAN"]
    versions = parsed["vulkanEvents"]
    require(len(starts) == ROUNDS + 1 and starts[0] == 0, "need six independent Vulkan negotiations")
    context = rd._verify_vulkan_negotiations(versions, tier, ROUNDS + 1)
    require(all(v == versions[0] for v in versions), "Vulkan negotiated context changed")
    require([i for i, r in enumerate(rows) if r.event == "NOVA_VK_CAPS"] == [n + 1 for n in starts],
            "missing, duplicated or detached Vulkan capability record")
    result = []
    for i, n in enumerate(starts):
        v, caps = rows[n:n + 2]
        version = vk.validate_vulkan_event(v.data, line=v.line, expected_policy=versions[0]["policy"])
        vc._check_caps(caps.data, version, caps.line)
        require(version["ready"], "Vulkan not ready")
        if i:
            prev = rows[n - 1]
            require(prev.event == "state" and prev.data["flags"] in (0, rd.FLAG_VISIBLE, LOST)
                    and prev.data["suspended"] and not prev.data["active"],
                    "unexpected Vulkan negotiation outside LOST")
        else:
            require(rows[n + 2].event == "application", "missing Vulkan application after initial negotiation")
        first = n + (2 if i else 3)
        last = starts[i + 1] if i + 1 < len(starts) else len(rows)
        s = rows[first].data
        require(rows[first].event == "state" and s["gpuState"] == 1 and not s["flags"] & rd.FLAG_LOST
                and same(s, caps.data, ("width", "height")), "capabilities disagree with first state")
        first_present = None
        for row in rows[first:last]:
            e = row.data
            if row.event == "state":
                require(e["device"] == s["device"] and e["vendor"] == caps.data["vendor"]
                        and e["adapter"] == caps.data["device"], "Vulkan state adapter/device changed")
            if row.event == "present" and first_present is None:
                require(e["frame"] == s["frame"] + 1 and same(e, s, SURFACE), "bad Vulkan first present")
                first_present = row.line
        require(first_present, "no Vulkan readback")
        result.append(dict(device=s["device"], vulkanLine=v.line, capsLine=caps.line, stateLine=rows[first].line,
                           firstPresentLine=first_present, caps=caps.data))
    return dict(context=context, windows=result)


def active(s):
    return (s["event"] == "state" and s["active"] and s["focused"] and not s["suspended"]
            and s["gpuState"] == 1 and s["flags"] == rd.FLAG_ACTIVE and s["pressed"] == s["captured"] == 0)


def stable(e, slot):
    return (e.get("event") == "present" and e.get("desired") == e.get("outfit") == slot
            and rd._color_label(e) == ("red", "green")[slot])


def check_resume(previous: dict, lost: dict, states: list[dict], recovered: dict) -> None:
    # A destroyed native surface can send flags 0 or VISIBLE before the new
    # surface is sized. Neither transition may advance the paused frame.
    require(lost["event"] == "state" and lost["flags"] == LOST
            and lost["suspended"] and not lost["active"] and not lost["focused"]
            and lost["pressed"] == lost["captured"] == 0 and same(previous, lost, SURFACE),
            "missing matching, cancelled surface loss")
    require(states and active(states[-1]) and all(
        s["event"] == "state" and s["gpuState"] == 1 and s["frame"] == lost["frame"]
        and s["generation"] == lost["generation"]
        and ((s["flags"] in (0, rd.FLAG_VISIBLE) and same(s, lost, SURFACE) and s["suspended"] and not s["active"])
             or (s["flags"] in (VISIBLE, rd.FLAG_ACTIVE) and same(s, recovered, SURFACE)))
        and s["pressed"] == s["captured"] == 0 for s in states),
        "unexpected state, input, frame or target before first recovery present")
    require(stable(recovered, previous["outfit"]) and same(previous, recovered, CONTENT),
            "recovery lost the active mount, revision or color")
    require(recovered["frame"] == lost["frame"] + 1 and recovered["device"] > lost["device"]
            and recovered["targetGeneration"] > lost["targetGeneration"],
            "stale device/target or missed first frame on recovery")


def check_stream(events: list[dict], pin: dict) -> list[int]:
    """No resets of sequence, frame, generation or content counters across HOME."""
    require(events and events[0]["event"] == "application" and events[-1]["event"] == "release"
            and sum(e["event"] == "application" for e in events) == 1
            and sum(e["event"] == "release" for e in events) == 1, "expected one application and one release")
    require(events[0]["runtime"] > 0 and events[0]["generation"] > 0, "no active runtime")
    frame = generation = serial = 0
    last = state = None
    pending = {}
    losses = []
    for i, e in enumerate(events[1:], 1):
        kind = e["event"]
        require(e["frame"] >= frame, f"event {i}: frame counter regressed")
        frame = e["frame"]
        if kind == "state":
            # LOST describes the app window. It never excuses a failed GPU.
            require(e["gpuState"] == vk.GPU_STATE_READY, f"event {i}: GPU not ready")
            require(e["generation"] >= generation and e["pressed"] == e["captured"] == 0,
                    f"event {i}: stale generation or leaked input")
            if e["flags"] & rd.FLAG_LOST:
                require(not pending and e["flags"] == LOST
                        and not e["active"] and not e["focused"] and e["suspended"],
                        f"event {i}: improper loss")
                losses.append(i)
            if state:
                require(e["device"] >= state["device"] and e["targetGeneration"] >= state["targetGeneration"],
                        f"event {i}: state generation regressed")
            else:
                require(frame == 0 and e["device"] == e["targetGeneration"] == 1, "not a fresh launch")
            state, generation = e, e["generation"]
        elif kind == "input":
            require(state and state["active"] and e["generation"] == generation and e["serial"] > serial
                    and e["code"] == 1 and (str(e["x"]), str(e["y"])) == center(state),
                    f"event {i}: invalid coordinates, serial or input generation")
            serial = e["serial"]
            pending[serial] = e
        elif kind == "receipt":
            origin = pending.pop(e["serial"], None)
            require(origin and ((e["result"] == rd.INPUT_RESULT_GAME and origin["frame"] < e["deliveredFrame"] <= frame)
                                or (e["result"] == rd.INPUT_RESULT_CANCELLED and e["deliveredFrame"] == 0)),
                    f"event {i}: invalid input receipt")
        elif kind == "present":
            require(state and state["active"] and not state["suspended"] and state["gpuState"] == 1
                    and same(state, e, SURFACE), f"event {i}: stale, suspended or unmatched surface")
            require(e["outfit"] in (0, 1) and e["desired"] in (0, 1)
                    and rd._color_label(e) == ("red", "green")[e["outfit"]]
                    and e["revision"] == pin[("pRevision", "qRevision")[e["outfit"]]]
                    and e["build"] == pin["contentBuildId"]
                    and e["managed"] == (pin["receipt"]["language"] == "managed"),
                    f"event {i}: wrong content, version, language or RGBA")
            if last:
                require(all(e[k] > last[k] for k in COUNTERS[:3])
                        and all(e[k] >= last[k] for k in COUNTERS[3:])
                        and e["mount"] == last["mount"] + int(e["outfit"] != last["outfit"]),
                        f"event {i}: reset counter or unexpected mount change")
            else:
                require(frame == e["present"] == e["submission"] == e["mount"] == 1 and stable(e, 0),
                        "expected a fresh P")
            last = e
    release = events[-1]
    require(last and not pending and release["frame"] == release["gameFrames"] == release["settled"]
            == release["callbacks"] + release["cancelled"] and release["sourceReferences"] == 0,
            "unfinished receipts, callback counts or source references at release")
    require(len(losses) == ROUNDS + 1 and all(e["event"] == "state" and e["flags"] == 0
            and e["suspended"] and not e["active"] and same(e, events[losses[-1]], SURFACE + ("frame", "generation"))
            for e in events[losses[-1] + 1:-1]),
            "expected five HOME losses plus one final loss on BACK")
    return losses


def next_index(events, start, predicate, what):
    for i in range(start + 1, len(events)):
        if predicate(events[i]):
            return i
    raise ValueError(f"missing {what}")


def check_switch(events, origin, end):
    """Exactly one fresh pair, two Game receipts, then a settled opposite frame."""
    old, new = events[origin], events[end]
    segment = events[origin + 1:end + 1]
    edges = [e for e in segment if e["event"] == "input"]
    receipts = [e for e in segment if e["event"] == "receipt"]
    require([e["kind"] for e in edges] == [rd.KIND_CAPTURE, rd.KIND_UNCAPTURE]
            and [e["serial"] for e in edges] == [e["serial"] for e in receipts]
            and all(e["result"] == rd.INPUT_RESULT_GAME and e["frame"] <= new["frame"] for e in receipts),
            "missing capture, uncapture or Game receipts")
    require(segment[0]["event"] == "input" and all(e["event"] in ("input", "receipt", "present") for e in segment)
            and all((str(e["x"]), str(e["y"])) == center(old) for e in edges),
            "unexpected event or wrong point between tap and settled frame")
    target = 1 - old["outfit"]
    require(stable(old, 1 - target) and stable(new, target) and new["mount"] == old["mount"] + 1,
            "tap failed to settle on opposite mount")
    for e in segment[:-1]:
        if e["event"] == "present":
            require(e["outfit"] == old["outfit"] and e["desired"] == target and e["mount"] == old["mount"]
                    and same(e, old, SURFACE), "unexpected intermediate frame")
    require(same(old, new, SURFACE), "surface changed during tap")
    return dict(serials=[e["serial"] for e in edges], deliveredFrames=[e["deliveredFrame"] for e in receipts],
                center=list(map(int, center(old))), generation=edges[0]["generation"])


def check_pause(events, start, loss):
    origin, lost = events[start], events[loss]
    prior = next(s for s in reversed(events[:start]) if s["event"] == "state")
    require(lost["generation"] > prior["generation"] and same(lost, origin, SURFACE),
            "missing input generation advance or changed target before loss")
    require(all(e["event"] == "state" and e["suspended"] and not e["active"]
                and e["flags"] in (HIDDEN, HIDDEN | rd.FLAG_FOCUS, LOST) and same(e, lost, SURFACE + ("frame", "generation"))
                for e in events[start + 1:loss + 1]), "unexpected activity after tap and before loss")


def protocol(events: list[dict], losses: list[int]) -> tuple[list, list, list]:
    """Derive the expected steps from raw events without trusting any reported indexes."""
    steps, actions, cycles = [], [], []

    def mark(label, pos):
        steps.append((label, pos))
        return pos

    def tap(pos, label, proof):
        actions.append((["tap", *center(events[pos])], pos, proof))
        slot = 1 - events[pos]["outfit"]
        end = next_index(events, pos, lambda e: stable(e, slot), label)
        touch = check_switch(events, pos, end)
        return mark(label, end), touch

    def present(start, label):
        return mark(label, next_index(events, start, lambda e: e["event"] == "present", label))

    first = present(0, "first red present")
    require(all(e["event"] == "state" for e in events[1:first]) and active(events[first - 1]),
            "unexpected input before initial P")
    q, _ = tap(first, "touch changed to green", True)
    actions += [(["motionevent", kind, *center(events[first])], q, False) for kind in ("DOWN", "CANCEL")]
    cancel = mark("active touch cancellation", next_index(events, q, lambda e: e["event"] == "state", "cancel"))
    state, span = events[cancel], events[q + 1:cancel]
    require(state["flags"] == rd.FLAG_ACTIVE | rd.FLAG_CANCEL and state["active"] and state["focused"]
            and not state["suspended"] and len(span) >= 2 and state["generation"] > span[0]["generation"]
            and same(state, events[first], SURFACE) and span[0]["event"] == "input"
            and span[0]["kind"] == rd.KIND_CAPTURE and span[1]["event"] == "receipt"
            and span[1]["serial"] == span[0]["serial"] and all(e["event"] == "present" for e in span[2:]),
            "missing an active capture, its receipt or an active cancellation")
    after = mark("present after cancellation", next_index(events, cancel,
                 lambda e: stable(e, 0) or stable(e, 1), "stable canceled state"))
    require(events[after]["frame"] > state["frame"] and same(events[after], state, SURFACE)
            and all(e["event"] == "present" for e in events[cancel + 1:after + 1]), "bad post-cancel frame")
    if stable(events[after], 0):
        after, _ = tap(after, "restore green before rotation", False)
    rotated = present(after, "rotated present")
    a, b = events[after], events[rotated]
    require(stable(b, 1) and same(a, b, CONTENT + ("device",)) and b["targetGeneration"] > a["targetGeneration"]
            and (a["width"] > a["height"]) != (b["width"] > b["height"]) and rotated > after + 1
            and all(active(e) for e in events[after + 1:rotated]), "rotation lost Q or changed process/target")
    current = rotated
    for turn, lost in enumerate(losses[:-1], 1):
        check_pause(events, current, lost)
        mark(f"home {turn}", lost)
        i = present(lost, f"restore {turn}")
        check_resume(events[current], events[lost], events[lost + 1:i], events[i])
        switched, touch = tap(i, f"touch {turn}", True)
        before, restored, now = events[current], events[i], events[switched]
        cycles.append(dict(round=turn, lostIndex=lost, restoredIndex=i, settledIndex=switched,
                           priorFrame=before["frame"], suspendedFrame=events[lost]["frame"],
                           restoredFrame=restored["frame"], settledFrame=now["frame"],
                           device=restored["device"], targetGeneration=restored["targetGeneration"],
                           size=[restored["width"], restored["height"]], touch=touch,
                           preserved={k: restored[k] for k in CONTENT},
                           changed={k: now[k] for k in CONTENT}))
        current = switched
    check_pause(events, current, losses[-1])
    actions.append((["keyevent", "KEYCODE_BACK"], current, False))
    mark("clean release", len(events) - 1)
    require(events[-1]["frame"] == events[losses[-1]]["frame"], "frame advanced after final surface loss")
    return steps, actions, cycles


def audit_log(raw: str, pin: dict, tier: str) -> tuple[dict, list, list, Prefixes]:
    backend = pin["receipt"]["backend"]
    parsed = rd.parse_logcat(raw)
    require(not parsed["errors"], "fatal application failure")
    events = parsed["androidEvents"]
    pid, prefixes = prefix_table(raw, backend, events)
    require(prefixes.counts[sha(raw.encode())] == len(events), "structured log record count mismatch")
    # The unmodified backend verifier sees the whole original stream.
    original = rd._strict_first_launch(raw, pin)
    losses = check_stream(events, pin)
    steps, actions, cycles = protocol(events, losses)
    if backend == "vulkan":
        context = vulkan(raw, parsed, tier)
    else:
        require(tier == "auto" and not parsed["vulkanEvents"], "tier or negotiations do not match GLES3")
        context = None
    summary = dict(pid=pid, launches=1, recoveries=ROUNDS, eventCount=len(events), first=events[0],
                   release=events[-1], cycles=cycles, backendVerifier=original, vulkan=context)
    return summary, steps, actions, prefixes



def check_installation(report: dict, pin: dict, pid: int) -> None:
    """Match the physical host, installation, cleanup, and the log process."""
    info, c = report["device"], report["capture"]
    require(all(isinstance(info[k], str) and info[k].strip()
                for k in ("serial", "manufacturer", "hardware", "model", "fingerprint", "osVersion"))
            and not info["serial"].casefold().startswith("emulator-")
            and info["hardware"].casefold() not in rd._EMULATOR_HARDWARE
            and not any(t in info["model"].casefold() for t in rd._EMULATOR_MODEL_TOKENS)
            and info["abi"] == "arm64-v8a" and info["osVersion"].startswith("Android ")
            and type(info["sdkInt"]) is int and info["sdkInt"] >= 29
            and len(info["displaySize"]) == 2 and all(type(v) is int and v > 0 for v in info["displaySize"]),
            "invalid physical Android context")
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

    require(c["cleanUninstall"] is True and c["cleanupErrors"] == [] and c["manualInput"] is False
            and c["stage"] == "single-launch verification" and c["completedRounds"] == ROUNDS
            and type(c["adbPort"]) is int and 1 <= c["adbPort"] <= 65535
            and type(c["pid"]) is int and c["pid"] == pid and c["user"] == installed["user"]
            and c["packageName"] == pin["packageName"] and c["apkSha256"] == pin["apkSha256"]
            and c["receiptPin"] == pin["receiptPin"] and canonical(c["device"]) == canonical(info)
            and c["adbCommandCount"] == report["adbCommandCount"], "incomplete identity or cleanup")


def check_home(mark: dict, lost_index: int, prefixes: Prefixes) -> None:
    """A poll may include several old inactive states, but no new surface."""
    end = mark["eventCount"] - 1
    lost = prefixes.events[lost_index]
    # Event counts cannot distinguish an old state from the same state
    # followed by NOVA_VULKAN, NOVA_VK_CAPS or a GLES diagnostic.
    require(mark["prefix"] == prefixes.digests[end]
            and prefixes.lines[end] - prefixes.lines[lost_index] == end - lost_index,
            "HOME contains graphics records after loss")
    for state in prefixes.events[lost_index + 1:end + 1]:
        require(state["event"] == "state" and state["flags"] in (0, rd.FLAG_VISIBLE)
                and state["suspended"] and not state["active"] and not state["focused"]
                and same(state, lost, SURFACE + ("frame", "generation", "gpuState", "vendor", "adapter")),
                "HOME moved past the paused surface")


def check_command_count(c: dict, actions: list) -> None:
    """Lower bound for the v1 collector. Waiting longer may add more polls."""
    # Probe 11, user 1, saved settings 2, absence twice, install/uninstall,
    # identity twice (3 calls each), and two boundary clock samples.
    fixed = 11 + 1 + 2 + 2 + 2 + 6 + 2
    transitions = len(c["transitions"]) * 3  # start and two clock samples
    reads = len(c["steps"]) + ROUNDS + len(actions) - 1  # HOME guard, DOWN/CANCEL share a guard
    proofs = sum(len(p["appSamples"]) + int("markers" in p) for p in c["tapProofs"])
    minimum = fixed + transitions + reads + proofs + len(c["windowChecks"]) + len(c["dispatches"])
    require(type(c["adbCommandCount"]) is int and c["adbCommandCount"] >= minimum,
            f"inconsistent ADB command count, expected at least {minimum}")


def check_steps(report, summary, steps, prefixes):
    marks = report["capture"]["steps"]
    require(len(marks) == len(steps), "wrong step count")
    elapsed = seen = 0
    for (label, idx), m in zip(steps, marks, strict=True):
        require(m["step"] == label and type(m["eventIndex"]) is int and m["eventIndex"] == idx
                and type(m["elapsedNs"]) is int and m["elapsedNs"] > elapsed
                and type(m["eventCount"]) is int and m["eventCount"] == prefixes.counts.get(m["prefix"])
                and seen <= m["eventCount"] and idx < m["eventCount"] <= summary["eventCount"],
                f"invalid observed prefix or milestone for {label}")
        if not label.startswith("home ") and label != "active touch cancellation":
            require(idx + 1 == m["eventCount"], "post-action events attached to the wrong step")
        if label == "active touch cancellation":
            require(m["eventCount"] <= dict(steps)["present after cancellation"] + 1,
                    "input already present before cancel settled")
        if label.startswith("home "):
            before_restore = summary["cycles"][int(label.split()[1]) - 1]["restoredIndex"]
            require(m["eventCount"] < before_restore, "recovery already active at HOME")
            check_home(m, idx, prefixes)
        else:
            require(m["prefix"] == prefixes.digests[m["eventCount"] - 1], "step crossed a graphics record")
        elapsed, seen = m["elapsedNs"], m["eventCount"]
    require(marks[-1]["prefix"] == report["logcatSha256"], "release not at raw log boundary")


def check_transitions(c, pin, prefixes):
    """Bind HOME/restore commands to log prefixes. Return the six foreground intervals."""
    commands, marks = c["transitions"], c["steps"]
    require(len(commands) == 2 * ROUNDS + 1, "wrong HOME or resume count")
    ns = rd._device_ns
    by_name = {m["step"]: m for m in marks}
    last = ns(c["since"])
    for i, change in enumerate(commands):
        turn = (i + 1) // 2
        home = i % 2 == 1
        label = "first red present" if i == 0 else (f"home {turn}" if home else f"restore {turn}")
        target = "android.intent.category.HOME" if home else pin["component"]
        mark = by_name[label]
        require(change["step"] == label and change["target"] == target and change["ok"] is True
                and last <= ns(change["begin"]) < ns(change["end"]) <= ns(c["until"])
                and type(change["first"]) is int and change["first"] <= mark["eventIndex"]
                and ((i == 0 and change["first"] == 0 and change["prefix"] == sha(b""))
                     or (i and prefixes.counts.get(change["prefix"]) == change["first"])),
                f"bad transition receipt for {label}")
        if home:
            prior = by_name["rotated present" if turn == 1 else f"touch {turn - 1}"]
            require(change["first"] == prior["eventIndex"] + 1 and change["prefix"] == prior["prefix"],
                    f"HOME {turn} received stale events")
        elif i:
            prior = by_name[f"home {turn}"]
            require(change["first"] == prior["eventCount"] and change["prefix"] == prior["prefix"],
                    f"restore {turn} did not follow actual LOST")
        last = ns(change["end"])
    ends = [ns(change["begin"]) for change in commands[1::2]] + [ns(c["until"])]
    return [(ns(change["end"]), end) for change, end in zip(commands[::2], ends, strict=True)]


def check_dispatches(c, summary, steps, actions, intervals, prefixes):
    windows, sent = c["windowChecks"], c["dispatches"]
    ns = rd._device_ns
    retry = c["retryConfirmedDrop"]
    require(type(retry) is bool and len(c["tapProofs"]) == (ROUNDS + 1 if retry else 0), "invalid retry count")
    proofs = iter(c["tapProofs"])
    prev = ns(c["since"])
    i, j = 0, 0
    for args, origin, eligible in actions:
        proof = next(proofs) if eligible and retry else None
        period = sum(origin >= cycle["restoredIndex"] for cycle in summary["cycles"])
        begin, end = intervals[period]
        prev = max(prev, begin)
        # DOWN and CANCEL share a single stable-window observation.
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
            require(target["enabled"] is True and target["pid"] == summary["pid"]
                    and target["uid"] == c["installed"]["uid"],
                    "wrong target process")
            if args[0] != "keyevent":
                x, y = map(int, args[-2:])
                left, top, right, bottom = target["touchable"]
                require(all(type(v) is int for v in target["touchable"])
                        and left <= x < right and top <= y < bottom, "touch outside the app window")
            if proof is not None:
                require(proof["appSamples"][0]["events"] == origin + 1, "unexpected pre-tap app input")
                limit = next(pos + 1 for _, pos in steps if pos > origin)
                require(all(origin + 1 <= s["events"] <= limit for s in proof["appSamples"]),
                        "tap sample belongs to a different action")
                extra = matrix.check_tap(proof, sent, i, windows, j - 2, prefixes.counts, origin)
                j += extra
        for _ in range(2 if proof and proof["decision"] == "confirmed drop" else 1):
            d = sent[i]
            require(all(type(d[k]) is int for k in ("returnCode", "stderrBytes", "shellCode", "stdoutLines"))
                    and d["args"] == args and d["focusedBefore"] is True and type(d["focusedAfter"]) is bool
                    and (d["focusedAfter"] or args[0] == "keyevent")
                    and d["returnCode"] == d["stderrBytes"] == d["shellCode"] == 0 and d["stdoutLines"] == 2
                    and prev <= ns(d["start"]) < ns(d["end"]), "invalid input dispatch")
            i, prev = i + 1, ns(d["end"])
        if proof and len(proof["windowIndices"]) == 4:
            prev = max(prev, ns(windows[j - 1]["time"]))
        require(prev <= end, "input crossed a HOME or release boundary")
    require(len(sent) == i and len(windows) == j, "unexpected input evidence")
    require(ns(c["until"]) >= prev and ns(c["until"]) > ns(c["since"]), "bad final device clock")


def verify(report: dict, raw: bytes, pin: dict, *, sources: dict, serial: str, port: int, tier: str) -> dict:
    """Verify original artifacts. No simulated mode and no evidence rewriting."""
    require(report["schema"] == SCHEMA and report["status"] == "PASSED"
            and report["supplementOnly"] is True and report["formalMatrix"] is False
            and report["deviceExecution"] == "physical_arm64", "expected a physical supplemental run")
    require(sources.keys() == {"repeat5.py", "repeat_verify.py", "before.json"}
            and all(rd._is_digest(v) for v in sources.values()) and sources == report["sources"],
            "external collector, original verifier or baseline digest mismatch")
    capture = report["capture"]
    require(report.keys() == REPORT_FIELDS, "invalid success report fields")
    require(capture.keys() == CAPTURE_FIELDS,
            f"invalid success capture fields: {sorted(capture.keys() ^ CAPTURE_FIELDS)}")
    require(report["device"]["serial"] == serial and serial.strip() == serial
            and type(port) is int and capture["adbPort"] == port
            and capture["expectedVulkanTier"] == tier, "wrong device, port or tier")
    require(report["logcatSha256"] == sha(raw)
            and all(report[k] == pin[k] for k in ("receiptPin", "packageName", "activity", "apkSha256"))
            and all(report[k] == pin["receipt"][k] for k in ("buildId", "backend", "profile", "language")),
            "log or package identity mismatch")
    summary, steps, actions, prefixes = audit_log(raw.decode("utf8"), pin, tier)
    require(canonical(summary) == canonical(report["observed"]), "raw and report differ")
    check_installation(report, pin, summary["pid"])
    check_steps(report, summary, steps, prefixes)
    intervals = check_transitions(capture, pin, prefixes)
    check_dispatches(capture, summary, steps, actions, intervals, prefixes)
    check_command_count(capture, actions)
    return summary


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("package", "report", "log", "out"):
        parser.add_argument("--" + name, type=Path, required=True)
    for name in ("pin", "report-pin", "log-pin", "serial", "collector-pin", "collector-audit-pin", "baseline-pin"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--adb-port", type=int, required=True, help="Recorded server port, never opened")
    parser.add_argument("--expected-vulkan-tier", choices=("auto", "1.1", "1.3"), default="auto")
    args = parser.parse_args(argv)
    if args.out.exists() or args.out.is_symlink():
        parser.error("refusing to overwrite evidence")

    sources = {"repeat5.py": args.collector_pin, "repeat_verify.py": args.collector_audit_pin,
               "before.json": args.baseline_pin}
    result = dict(schema=SCHEMA + ".offline", status="FAILED", supplementOnly=True, formalMatrix=False,
                  receiptPin=args.pin, reportPin=args.report_pin, logPin=args.log_pin,
                  collectorSources=sources, verifierSha256=sha(Path(__file__).read_bytes()))
    try:
        report = matrix.load_json(args.report, args.report_pin)
        raw = matrix.read_pinned(args.log, args.log_pin)
        pin = rd.pin_package(args.package, args.pin)
        observed = verify(report, raw, pin, sources=sources, serial=args.serial, port=args.adb_port,
                          tier=args.expected_vulkan_tier)
        result.update(status="PASSED", observed=observed, apkSha256=pin["apkSha256"],
                      packageName=pin["packageName"], serialSha256=sha(args.serial.encode()),
                      adbPort=args.adb_port, expectedVulkanTier=args.expected_vulkan_tier)
    except (ValueError, KeyError, TypeError, IndexError, AttributeError, OSError, StopIteration, RecursionError) as exc:
        result["error"] = str(exc) or type(exc).__name__
    args.out.parent.mkdir(parents=True, exist_ok=True)
    with args.out.open("x", encoding="utf8", newline="\n") as out:
        json.dump(result, out, sort_keys=True, indent=2, allow_nan=False)
        out.write("\n")
    print(json.dumps(result, sort_keys=True, allow_nan=False))
    return int(result["status"] != "PASSED")


if __name__ == "__main__":
    raise SystemExit(main())

