"""Strict package checks and offline replay of Windows desktop observations."""

import hashlib
import json
import math
import re
import stat
from pathlib import Path, PureWindowsPath


INITIAL = (640, 360)
LARGE = (800, 450)
# Each press/capture toggles the character. Keep both controls held into minimize.
STEPS = (
    ("boot", INITIAL, 0),
    ("press", INITIAL, 1), ("release", INITIAL, None),
    ("capture", INITIAL, 0), ("uncapture", INITIAL, None),
    ("resize", LARGE, 0),
    ("press", LARGE, 1), ("capture", LARGE, 0),
    ("minimize", LARGE, None), ("restore", LARGE, 0),
    ("capture", LARGE, 1), ("uncapture", LARGE, None),
    ("resize", INITIAL, 1),
    ("press", INITIAL, 0), ("release", INITIAL, None),
    ("close", INITIAL, None),
)
INPUTS = {"press": 0, "release": 0, "capture": 1, "uncapture": 1}
RGB = ((255, 0, 0), (0, 255, 0))
HALF_RGB = ((128, 0, 0), (0, 128, 0))
PPM = b"P6\n3 3\n255\n"
RUNS = ("first", "restart")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def unique(pairs):
    result = {}
    for key, value in pairs:
        require(key not in result, "duplicate key " + key)
        result[key] = value
    return result


def load(path):
    return json.loads(path.read_bytes(), object_pairs_hook=unique)


def expected_color(identity, version):
    return (HALF_RGB if identity["variantHalf"] else RGB)[version]


def _check_delivery(directory, delivery, declaration, inventory):
    name = directory.name
    require(declaration == {"delivery": inventory[f"{name}/delivery.json"],
                            "buildId": delivery["buildId"], "compatibility": delivery.get("compatibility"),
                            "contentRevision": delivery["contentRevision"]}, "content identity " + name)
    packs = delivery.get("packs")
    require(isinstance(packs, dict) and set(packs) in ({"startup"}, {"startup", "onDemand"})
            and load(directory / "catalog.json").get("packs") == packs, "pack declarations " + name)
    expected = {"delivery.json", "catalog.json"}
    if delivery["profile"] == "development":
        expected.add("sources.json")
    for group, descriptor in packs.items():
        filename = group + ".pack"
        expected.add(filename)
        key = f"{name}/{filename}"
        require(key in inventory and isinstance(descriptor, dict) and descriptor.get("file") == filename
                and descriptor.get("sha256") == inventory[key] and type(descriptor.get("size")) is int
                and descriptor["size"] == (directory / filename).stat().st_size, "wrong pack " + key)
    require({p.name for p in directory.iterdir()} == expected, "unexpected pack files in " + name)


def unpack(package, pin, variant_half=False):
    """Pin the original receipt and every deployed byte, independent of the build tree."""
    receipt = package / "receipt.json"
    raw = receipt.read_bytes()
    require(re.fullmatch("[0-9a-f]{64}", pin) and hashlib.sha256(raw).hexdigest() == pin,
            "receipt pin")
    data = json.loads(raw, object_pairs_hook=unique)
    require(data["target"] == "windows" and data["entry"] == "NovaGame.exe"
            and data["profile"] in ("development", "shipping")
            and data["language"] in ("native", "managed"), "unsupported package identity")
    require(data["backend"] == "d3d12" and data["linked"] is True
            and data["languageBuildId"] == data["sdkBuildId"]
            and all(re.fullmatch("[a-f0-9]{64}", data[key]) for key in ("buildId", "sdkBuildId")),
            "unlinked or inconsistent SDK build")
    app = package / "app"
    inventory = {}
    total = 0
    pending = [app]
    while pending:
        path = pending.pop()
        info = path.lstat()
        require(not path.is_symlink() and
                not getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT,
                "linked payload " + str(path))
        if path.is_dir():
            pending.extend(path.iterdir())
            continue
        require(path.is_file(), "non-file payload")
        inventory[path.relative_to(app).as_posix()] = digest(path)
        total += info.st_size
    require(data["files"] == inventory and data["entry"] in inventory, "deployed files")
    # A single revision must be explicit in both the pinned receipt and the
    # build inputs. Earlier desktop captures without declarations remain pairs.
    slots = ("p", "q")
    content = data.get("content")
    if "content" in data or "inputs" in data:
        require(isinstance(content, dict) and set(content) in ({"p"}, {"p", "q"})
                and isinstance(data.get("inputs"), dict) and data["inputs"].get("content") == content,
                "content declarations")
        if "q" not in content:
            slots = ("p",)
        require(all((app / name).is_dir() for name in slots) and ("q" in content) == (app / "q").exists(),
                "content directories")
    deliveries = []
    for name in slots:
        directory = app / name
        delivery = load(directory / "delivery.json")
        require(delivery["target"] == "windows" and delivery["profile"] == data["profile"]
                and delivery["contentRevision"] == inventory[f"{name}/catalog.json"]
                and delivery["catalog"]["sha256"] == delivery["contentRevision"],
                "wrong delivery " + name)
        development = data["profile"] == "development"
        require(("sourceMap" in delivery) == development
                and (f"{name}/sources.json" in inventory) == development, "source map profile")
        if development:
            require(delivery["sourceMap"] == {"file": "sources.json",
                                              "sha256": inventory[f"{name}/sources.json"]},
                    "source map hash")
            mapping = load(directory / "sources.json")
            require(all(mapping[k] == delivery[k] for k in ("buildId", "contentRevision")),
                    "source map identity")
        if content is not None:
            _check_delivery(directory, delivery, content[name], inventory)
        deliveries.append(delivery)
    if len(deliveries) == 2:
        require(deliveries[0]["buildId"] == deliveries[1]["buildId"]
                and deliveries[0].get("compatibility") == deliveries[1].get("compatibility")
                and deliveries[0]["contentRevision"] != deliveries[1]["contentRevision"],
                "incompatible or identical content pair")
    else:
        require(not variant_half, "half-opacity diagnostic requires two revisions")
    managed = data["language"] == "managed"
    for filename in ("Game.dll", "Game.deps.json", "Game.runtimeconfig.json"):
        require((filename in inventory) == managed, "unexpected payload for " + filename)
    require(not variant_half or (managed and data["profile"] == "development"),
            "half-opacity diagnostic requires a managed development package")
    runtime = data["runtime"]
    if managed:
        require(runtime["mode"] == "app-local-jit" and runtime["hostfxr"] in inventory
                and re.fullmatch(r"10\.0\.\d+", runtime["version"])
                and f"dotnet/shared/Microsoft.NETCore.App/{runtime['version']}/coreclr.dll" in inventory,
                "missing app-local CoreCLR")
    else:
        require(runtime is None and not any(f.startswith("dotnet/") for f in inventory),
                "runtime in native package")
    return {"profile": data["profile"], "mode": data["language"], "receipt": pin,
            "languageBuild": data["languageBuildId"], "runtime": runtime,
            "variantHalf": variant_half,
            "purpose": "half-opacity-diagnostic" if variant_half else
                       "single-revision" if len(deliveries) == 1 else "desktop-acceptance",
            "hostBuild": data["buildId"], "contentBuild": deliveries[0]["buildId"],
            "revisions": [d["contentRevision"] for d in deliveries],
            "bytes": total, "files": len(inventory), "exe": inventory[data["entry"]]}


def parse(line):
    tag, *parts = line.split()
    require(tag.startswith("WIN_") and tag not in ("WIN_FAIL", "WIN_ERROR"), line)
    values = unique(part.split("=", 1) for part in parts)
    require("_tag" not in values, "reserved key")
    return {"_tag": tag[4:], **values}


def num(item, key):
    value = item[key]
    require(isinstance(value, str) and re.fullmatch(r"[0-9]+", value) is not None,
            f"invalid {key} {value!r}")
    return int(value)


def select(rows, event, **filters):
    return [row for row in rows if row["_tag"] == event and
            all(row.get(k) == str(v) for k, v in filters.items())]


def one(rows, event, **filters):
    values = select(rows, event, **filters)
    require(len(values) == 1, f"expected one {event} {filters}, got {len(values)}")
    return values[0]


def ready(rows, action, size, version):
    """Returns the matching target readback, True for a nonvisual step, or None."""
    if action in INPUTS:
        candidates = select(rows, "INPUT", action=action)
        receipts = select(rows, "RECEIPT", serial=candidates[0]["serial"]) if candidates else []
        if not receipts or not select(rows, "PRESENT", frame=receipts[0]["frame"]):
            return None
    if action == "minimize":
        if not (select(rows, "FOCUS", focused=0) and select(rows, "SIZE", minimized=1)
                and select(rows, "CANCEL")):
            return None
    elif action == "restore":
        if not (select(rows, "FOCUS", focused=1) and select(rows, "SIZE", minimized=0)):
            return None
    if version is None:
        return True
    hits = select(rows, "PRESENT", width=size[0], height=size[1],
                  version=version, desired=version)
    return hits[0] if hits else None


def distribution(values):
    if not values:
        return {"samples": 0, "status": "unavailable"}
    ordered = sorted(values)
    return {"samples": len(values), "zeros": ordered.count(0), "max": ordered[-1],
            **{f"p{p}": ordered[math.ceil(p * len(values) / 100) - 1] for p in (50, 95, 99)}}


def check_modules(app, mode, modules, *, captured_app=None, runtime=None):
    # The original drive may be offline. Compare recorded names lexically and
    # open files only inside the freshly verified, receipt-pinned payload.
    original = captured_app or PureWindowsPath(app)
    require({"novagame.exe", "d3d12.dll", "dxgi.dll"} <= modules.keys(), "graphics modules")
    require(PureWindowsPath(modules["novagame.exe"]) == original / "NovaGame.exe", "wrong running image")
    require("clr.dll" not in modules, "unexpected desktop CLR")
    if mode == "managed":
        require("coreclr.dll" in modules, "missing active CoreCLR")
    for name in ("hostfxr.dll", "hostpolicy.dll", "coreclr.dll"):
        if name in modules:
            path = PureWindowsPath(modules[name])
            require(mode == "managed" and path.name.lower() == name and ".." not in path.parts
                    and path.is_relative_to(original / "dotnet"),
                    "unexpected runtime source " + name)
            relative = path.relative_to(original)
            if runtime:
                expected = (runtime["hostfxr"] if name == "hostfxr.dll"
                            else f"dotnet/shared/Microsoft.NETCore.App/{runtime['version']}/{name}")
                require(relative == PureWindowsPath(expected), "unexpected runtime version " + name)
            require(all(":" not in part for part in relative.parts) and app.joinpath(*relative.parts).is_file(),
                    "missing runtime source " + name)


def check_patch(directory, number, item, present, expected):
    patch = directory / f"{number:02}.ppm"
    raw = patch.read_bytes()
    require(len(raw) == len(PPM) + 27 and raw.startswith(PPM)
            and digest(patch) == item["sha256"], "patch format or hash")
    center = tuple(raw[-15:-12])
    require(tuple(num(present, k) for k in "rgb") == expected
            and num(present, "a") == 255, "D3D12 readback")
    require(all(abs(a - b) <= 3 for a, b in zip(center, expected)), "desktop center pixel")
    require(item["present"] == num(present, "present")
            and item["frame"] == num(present, "frame") and item["dpi"] > 0,
            "capture identity")
    return list(center)


def check_session(rows, start, stop, identity):
    expected_vm = int(identity["mode"] == "managed")
    require(num(start, "vm") == num(stop, "vm") == expected_vm, "VM mismatch")
    require(num(stop, "closed") == 1 and all(num(stop, key) == 0 for key in ("open", "run", "stop")),
            "failed lifecycle")
    require(num(stop, "inputs") == num(stop, "receipts") == len(select(rows, "INPUT")),
            "input count mismatch")
    require(num(stop, "samples") == len(select(rows, "SAMPLE")) and num(stop, "dropped") == 0,
            "truncated timing log")
    require(not select(rows, "UNAVAILABLE"), "unexpected presentation gap")
    for row in select(rows, "PRESENT") + select(rows, "RECEIPT"):
        require(all(num(row, key) == num(start, key) for key in ("id", "runtimeGeneration")),
                "cross-instance response")
    require(num(start, "abi") == (1 if identity["profile"] == "development" else 3),
            "wrong content ABI")
    require(start["build"] == identity["hostBuild"]
            and start["languageBuild"] == identity["languageBuild"], "unexpected host or SDK build")
    first = select(rows, "PRESENT")[0]
    revisions = {}
    for row in select(rows, "PRESENT"):
        version = num(row, "version")
        revision = revisions.setdefault(version, row["revision"])
        require(all(row[k] == first[k] for k in ("build", "target", "device"))
                and revision == row["revision"], "content or target changed")
        require(num(row, "records") > 0 and num(row, "doneNs") >= num(row, "nowNs"),
                "empty or mis-timed draw")
    require(first["build"] == identity["contentBuild"]
            and revisions == dict(enumerate(identity["revisions"])), "wrong deployed content")
    require(len(set(revisions.values())) == 2 and all(
        re.fullmatch("[a-f0-9]{64}", value) and int(value, 16)
        for value in (first["build"], *revisions.values())), "missing content identity")
    return {"runtime": num(start, "id"), "runtimeGeneration": num(start, "runtimeGeneration"),
            "target": num(first, "target"), "device": num(first, "device"),
            "build": first["build"], "revisions": [revisions[0], revisions[1]]}


def sdk_costs(samples, stop):
    """E11 records are cumulative. Do not time the shutdown cancellation as a callback."""
    frames = len(samples)
    require(num(stop, "frames") == frames and num(stop, "callbacks") == frames - 1
            and num(stop, "settled") == frames and num(stop, "cancelled") == 1,
            "callback or frame settlement count")
    ticks = {"empty": [], "single": [], "batch": [], "callback": []}
    previous = {key: 0 for key in ("managedBytes", "gc0", "gc1", "gc2",
                                   "emptyTicks", "singleTicks", "batchTicks", "callbackTicks")}
    for index, sample in enumerate(samples, 1):
        require(num(sample, "sdkCalls") == index * 8 and num(sample, "batched") == index * 3
                and num(sample, "copiedBytes") == index * 24, "wrong per-frame SDK workload")
        for name in ticks:
            key = name + "Ticks"
            delta = num(sample, key) - previous[key]
            clock = "callbackFrequency" if name == "callback" else "batchFrequency"
            frequency = num(sample, clock)
            require(frequency > 0 and frequency == num(stop, clock), "invalid SDK timebase")
            if name == "callback" and index == 1:
                require(delta == 0, "callback before first delivery")
                continue
            ticks[name].append(delta * 1_000_000_000 / frequency)
        for key in previous:
            value = num(sample, key)
            require(value >= previous[key], "regressed SDK counter " + key)
            previous[key] = value
    for key in (*previous, "sdkCalls", "batched", "copiedBytes"):
        require(num(stop, key) == num(samples[-1], key), "changed final counter " + key)
    return {name + "Ns": distribution(values) for name, values in ticks.items()}


def check_samples(rows, identity):
    samples = select(rows, "SAMPLE")
    require(samples, "no timing samples")
    by_id = {}
    for row in samples:
        number = num(row, "present")
        require(number == len(by_id) + 1, "missing or repeated presentation sample")
        by_id[number] = row
    presentations = select(rows, "PRESENT")
    previous = (0, 0)
    for row in presentations:
        current = (num(row, "present"), num(row, "frame"))
        require(all(a < b for a, b in zip(previous, current)), "non-increasing presentation")
        previous = current
        sample = by_id.get(current[0])
        require(sample and all(num(row, key) == num(sample, key)
                               for key in ("frame", "generation", "width", "height", "elapsedNs",
                                           "version", "mount", "submission"))
                and num(sample, "readback") == 1,
                "presentation and timing disagree")
        version = num(row, "version")
        require(version in (0, 1) and num(row, "desired") in (0, 1)
                and tuple(num(row, k) for k in "rgba") == expected_color(identity, version) + (255,),
                "inconsistent presented outfit")
    def timings(group):
        return {field: distribution([num(r, field) for r in group
                                     if r.get(field, "unavailable") != "unavailable"])
                for field in ("elapsedNs", "tickNs", "cpuNs", "cpuCycles", "gpuNs")}

    return {**timings(samples), "withReadback": timings(select(samples, "SAMPLE", readback=1)),
            "withoutReadback": timings(select(samples, "SAMPLE", readback=0))}


def review(directory, package, identity, *, captured_package=None):
    """Recalculate the result from raw stdout, observation ranges and external patches."""
    trace = load(directory / "trace.json")
    require(trace["package"] == identity and trace["returncode"] == 0
            and "error" not in trace and "forcedStop" not in trace, "wrong/failed process")
    for name in ("stdout.log", "stderr.log"):
        require(digest(directory / name) == trace[name], "changed " + name)
    require(not any(line.startswith((b"WIN_ERROR", b"WIN_LOAD")) for line in
                    (directory / "stderr.log").read_bytes().splitlines()), "runtime diagnostic")
    rows = [parse(line) for line in (directory / "stdout.log").read_text("ascii").splitlines()]
    start = one(rows, "START", mode=identity["mode"], profile=identity["profile"], backend="d3d12")
    require(num(start, "pid") == trace["pid"] and num(start, "id") > 0
            and num(start, "runtimeGeneration") > 0, "runtime identity mismatch")
    vendor, device = num(start, "vendor"), num(start, "device")
    require(vendor and device and (vendor, device) != (0x1414, 0x8C), "software or unknown GPU")
    stop = one(rows, "STOP", ok=1, released=1)
    require(num(stop, "sdkCalls") > 0, "no SDK activity")
    require(num(stop, "sourceReferences") == 0, "resources retained after stop")
    require(len(select(rows, "START")) == len(select(rows, "STOP")) == 1, "multiple sessions")
    require(len(trace["steps"]) == len(STEPS), "incomplete exercise")
    session = check_session(rows, start, stop, identity)
    require(trace["pid"] > 0 and trace["hwnd"] > 0, "missing process identity")
    offset = serial = generation = mount = development_present = 0
    last_ns = trace["launchNs"]
    observations = []
    measures = []
    input_generation = first_use = 0
    for i, ((action, size, version), step) in enumerate(zip(STEPS, trace["steps"])):
        require(step["action"] == action and last_ns <= step["beginNs"] <= step["endNs"],
                f"step {i} timing or order")
        last_ns = step["endNs"]
        end = step["endLine"]
        require(offset < end <= len(rows), f"step {i} log range")
        events = rows[offset:end]
        offset = end
        matched = ready(events, action, size, version)
        require(matched, f"incomplete {action} step {i}")
        require(len(select(events, "INPUT")) == int(action in INPUTS), "unplanned input")
        require(len(select(events, "RECEIPT")) == int(action in INPUTS), "input receipt count")
        if action in INPUTS:
            event = one(events, "INPUT", action=action, code=INPUTS[action], status=0)
            require(num(event, "serial") == serial + 1, "input sequence")
            require((num(event, "width"), num(event, "height")) == size
                    and num(event, "dpi") > 0, "wrong input dimensions")
            serial = num(event, "serial")
            require(num(event, "generation") >= input_generation, "retired input generation")
            input_generation = num(event, "generation")
            receipt = one(events, "RECEIPT", serial=serial, result="game")
            require(events.index(event) < events.index(receipt), "receipt out of order")
            feedback = one(events, "PRESENT", frame=receipt["frame"])
            require(num(feedback, "edges") == 1 and num(feedback, "event") >= num(event, "event")
                    and num(feedback, "nowNs") >= num(event, "ns"), "input was not consumed")
            if INPUTS[action]:
                require((num(event, "x"), num(event, "y")) == (size[0] // 2, size[1] // 2),
                        "wrong mouse coordinates")
            if version is not None:
                require(num(feedback, "desired") == version
                        and num(receipt, "frame") <= num(matched, "frame"), "stale feedback")
        if action == "minimize":
            hidden = select(events, "SIZE", minimized=1)[0]
            cancel = one(events, "CANCEL", pressed=1, captured=1, pressedMask=1,
                         capturedMask=2, clearedPressed=0, clearedCaptured=0)
            require(num(cancel, "generation") > input_generation,
                    "cancel did not invalidate input")
            input_generation = num(cancel, "generation")
            require(select(events, "FOCUS", message=8, focused=0, suspended=1),
                    "missing WM_KILLFOCUS")
            require(step["iconic"] and not select(events[events.index(hidden):], "PRESENT"),
                    "presented when minimized")
        if action == "restore":
            require(select(events, "FOCUS", message=7)
                    and select(events, "FOCUS", focused=1, suspended=0), "did not regain focus")
            restored = select(events, "SIZE", minimized=0)[0]
            require(all(num(hidden, field) == num(restored, field)
                        for field in ("present", "submitted")), "rendering during minimize")
            require(num(matched, "present") == num(hidden, "present") + 1
                    and num(matched, "elapsedNs") == 0, "resume clock or first present")
        if action in ("restore", "resize"):
            change = one(events, "SURFACE", action="resize", status=0,
                         width=size[0], height=size[1], generation=matched["generation"])
            require(num(change, "deviceBefore") == num(change, "deviceAfter") == session["device"]
                    and num(change, "present") + 1 == num(matched, "present"),
                    "wrong device or first frame after surface rebuild")
        if action == "close":
            one(events, "FOCUS", message=16, focused=0, suspended=1)
            one(events, "STOP", ok=1, released=1)
        if version is not None:
            if action in ("resize", "restore", "boot"):
                require(num(matched, "generation") > generation, "stale surface generation")
            else:
                require(num(matched, "generation") == generation, "unexpected surface change")
            generation = num(matched, "generation")
            if action == "boot":
                require(num(matched, "present") == 1 and start in events, "missing first frame")
            if action in ("boot", "press", "capture"):
                require(num(matched, "mount") > mount, "old content mount")
                mount = num(matched, "mount")
                first_use = num(matched, "frame")
                if action != "boot":
                    require(num(matched, "effective") == first_use, "late outfit publication")
            require(num(matched, "first") == first_use and num(matched, "mount") == mount,
                    "first-use frame or mount mismatch")
            if action in ("boot", "restore"):
                signature, live, invalid, reserved = step["query"]
                require(invalid == reserved == 0, "invalid query accepted")
                if identity["profile"] == "development":
                    require(signature == 0x4E4F5601 and live >= num(matched, "present")
                            and live > development_present, "development query failed")
                    development_present = live
                else:
                    require(signature == live == 0, "development query available in shipping")
            require(step["beginNs"] <= step["observedNs"] <= step["endNs"], "capture time")
            desktop_color = check_patch(directory, i, step, matched, expected_color(identity, version))
            metric = step["metric"]
            require(metric["pid"] == trace["pid"]
                    and step["beginNs"] <= metric["timeNs"] <= step["endNs"]
                    and metric["peakWorkingBytes"] >= metric["workingBytes"] > 0
                    and metric["privateBytes"] > 0, "invalid process sample")
            if measures:
                require(all(metric[k] >= measures[-1][k] for k in ("userNs", "kernelNs")),
                        "process clock regressed")
            if action == "boot":
                require(metric["machine"] == metric["nativeMachine"] == 0x8664,
                        "expected a native x64 Windows process")
                check_modules(package / "app", identity["mode"], metric["modules"],
                              captured_app=captured_package / "app" if captured_package else None,
                              runtime=identity["runtime"])
            measures.append(metric)
            point = {key: num(matched, key) for key in (
                "present", "frame", "generation", "submission", "mount", "version",
                "first", "effective", "width", "height")}
            point.update(action=action, rgba=[num(matched, key) for key in "rgba"],
                         desktopRgb=desktop_color, patch=f"{i:02}.ppm")
            observations.append(point)
    require(offset == len(rows), "unaccounted log tail")
    return {"vendor": vendor, "device": device, "observed": observations, "session": session,
            "launchToFirstObservationNs": trace["steps"][0]["observedNs"] - trace["launchNs"],
            "launchToFeedbackObservationNs": trace["steps"][1]["observedNs"] - trace["launchNs"],
            "processUserNs": measures[-1]["userNs"], "processKernelNs": measures[-1]["kernelNs"],
            "peakWorkingBytes": max(m["peakWorkingBytes"] for m in measures),
            "sampledMaxPrivateBytes": max(m["privateBytes"] for m in measures),
            "timing": check_samples(rows, identity),
            "sdkTiming": sdk_costs(select(rows, "SAMPLE"), stop),
            "frameCount": num(stop, "frames"),
            "sampleCount": len(select(rows, "SAMPLE")),
            "game": {key: num(stop, key) for key in (
                "sdkCalls", "managedBytes", "batched", "gc0", "gc1", "gc2", "copiedBytes",
                "batchTicks", "batchFrequency", "emptyTicks", "singleTicks",
                "callbackTicks", "callbackFrequency", "callbacks", "settled", "cancelled")},
            "trace": digest(directory / "trace.json")}
