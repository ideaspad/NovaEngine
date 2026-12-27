"""Exercise the real WebGL2 evidence validators on in-memory changes and private copies."""
import argparse
from copy import deepcopy
from pathlib import Path
import re
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory

import run_window as window
from check import digest, inspect, read, require, write


def mutations(report, other_run):
    """Mutate the observations, not their hashes. This exercises the semantic checks directly."""
    def change(path, value):
        changed = deepcopy(report)
        item = changed
        for name in path[:-1]:
            item = item[name]
        item[path[-1]] = value
        return changed

    yield "other run", change(("run",), other_run)
    yield "wrong game", change(("manifest",), "0" * 64)
    yield "page error", change(("errors",), ["unhandled error"])
    yield "hidden page", change(("tail", "visible"), "hidden")
    yield "headless", change(("tail", "userAgent"), "HeadlessChrome/1")
    yield "canvas or context replaced", change(("tail", "surfaceIntact"), False)
    yield "canvas truthy number", change(("tail", "surfaceIntact"), 1)
    yield "non-finite lifecycle stamp", change(("lifecycle", 0, "at"), float("nan"))
    yield "no tail frames", change(("tail", "frames"), [])
    for index, event in enumerate(report["lifecycle"]):
        steps = report["lifecycle"]
        yield "missing " + event["name"], change(("lifecycle",), steps[:index] + steps[index+1:])
    witness = ("tail", "witness")
    times = report["tail"]["witness"]["frames"]
    yield "repeated RAF", change(witness + ("frames", 1), times[0])
    yield "missing RAF", change(witness + ("frames",), times[:-1])
    yield "boolean status", change(witness + ("status",), False)
    yield "float ticks", change(witness + ("ticks",), float(report["tail"]["witness"]["ticks"]))
    yield "no context", change(witness + ("contexts",), [])
    context = witness + ("contexts", 0)
    for field, value in (("width", 63), ("height", 33), ("width", 64.0), ("version", "WebGL 1.0"),
                         ("vendor", ""), ("vendor", "unidentified"), ("renderer", "unidentified"),
                         ("renderer", "opaque device"), ("renderer", "ANGLE NVIDIA unknown"),
                         ("renderer", ""), ("renderer", "unknown"), ("renderer", "WebKit WebGL"),
                         ("renderer", "ANGLE NVIDIA RTX SwiftShader"), ("renderer", "Mesa llvmpipe"),
                         ("renderer", "ANGLE Microsoft Basic Render Driver"), ("renderer", "lavapipe")):
        yield "context " + field + "=" + str(value), change(context + (field,), value)
    for channel in ("traffic", "responses"):
        records = report[channel]
        for file in ("/index.html", "/pack/delivery.json", "/pack/startup.pack", ".wasm"):
            i = next(i for i, row in enumerate(records) if row["path"].endswith(file))
            yield f"missing {channel} {file}", change((channel,), records[:i] + records[i+1:])
            yield f"changed {channel} {file}", change((channel, i, "sha256"), "0" * 64)
        for i, row in enumerate(records):
            path = row["path"]
            wrong = {".html": "text/plain", ".js": "application/wasm", ".mjs": "application/wasm",
                     ".wasm": "text/javascript"}.get(Path(path).suffix)
            if wrong is not None:
                require(row["contentType"] != wrong, "unexpected original type")
                yield f"wrong MIME {channel} {Path(path).name}", change((channel, i, "contentType"), wrong)

    rows = report["console"]
    for i, row in enumerate(rows):
        if row["type"] not in ("info", "log"):
            continue
        yield f"drop line {i+1}", change(("console",), rows[:i] + rows[i+1:])
        yield f"duplicate line {i+1}", change(("console",), rows[:i+1] + rows[i:])

    def positions(kind):
        return [i for i, row in enumerate(rows) if row["text"].startswith(kind + " ")]

    def field(index, key):
        match = re.search(rf"(?:^| ){key}=([^ ]+)", rows[index]["text"])
        require(match, f"missing input {key}")
        return match[1]

    def altered(index, key, value):
        before = field(index, key)
        require(str(value) != before, f"empty mutation {key}")
        text = rows[index]["text"].replace(f"{key}={before}", f"{key}={value}", 1)
        return change(("console", index, "text"), text)

    starts, values, gpu, draws = map(positions, ("START", "VALUE", "GPU", "DRAW"))
    require(len(starts) == 2 and len(values) == len(gpu) == len(draws) == 4, "expected two three-frame runs")
    yield "registration reused", altered(starts[1], "registration", field(starts[0], "registration"))
    yield "stale ticket accepted", altered(starts[1], "retired", 0)
    for generation in (0, 1):
        a, b = 2 * generation, 2 * generation + 1
        prefix = f"generation {generation+1} "
        yield prefix + "serial reused", altered(values[b], "serial", field(values[a], "serial"))
        yield prefix + "serial overflow", altered(values[b], "serial", 1 << 64)
        yield prefix + "registration overflow", altered(starts[generation], "registration", 1 << 64)
        yield prefix + "value replay", altered(values[b], "bits", field(values[a], "bits"))
        yield prefix + "ticket frame", altered(values[b], "frame", 2)
        yield prefix + "stale submission", altered(draws[b], "submission", 1)
        yield prefix + "wrong generation", altered(draws[b], "generation", field(starts[1-generation], "generation"))
        yield prefix + "CPU mount device", altered(draws[a], "device", 1)
        yield prefix + "absent mount", altered(draws[a], "mount", 0)
        yield prefix + "mount drift", altered(draws[b], "mount", int(field(draws[a], "mount")) + 1)
        yield prefix + "content revision", altered(draws[b], "revision", "0" * 64)
        yield prefix + "content build", altered(draws[a], "contentBuild", "0" * 64)
        yield prefix + "missing device", altered(gpu[a], "device", 0)
        yield prefix + "fence overflow", altered(gpu[b], "fence", 1 << 64)
        yield prefix + "device drift", altered(gpu[b], "device", int(field(gpu[a], "device")) + 1)
        yield prefix + "epoch drift", altered(gpu[b], "epoch", int(field(gpu[a], "epoch")) + 1)
        yield prefix + "fence reused", altered(gpu[b], "fence", field(gpu[a], "fence"))
        yield prefix + "first frame", altered(gpu[b], "first", 3)
        yield prefix + "present count", altered(gpu[b], "presented", 1)
    for image, index in enumerate(gpu, 1):
        original = bytes.fromhex(field(index, "pixels"))
        require(len(original) == 8192, "bad original frame")
        for x, y, channel in ((0, 0, 0), (15, 15, 3), (16, 0, 0), (0, 16, 1), (63, 31, 2)):
            pixels = bytearray(original)
            pixels[(y * 64 + x) * 4 + channel] ^= 1
            yield f"image {image} pixel {x},{y} channel {channel}", altered(index, "pixels", pixels.hex())
        yield f"image {image} truncated", altered(index, "pixels", original[:-1].hex())
    for index in positions("STOP"):
        yield f"release {index}", altered(index, "released", 0)
        yield f"leak {index}", altered(index, "sources", 1)


def reject(test, operation, restore, expected, *, missing=None):
    try:
        operation()
    except FileNotFoundError as error:
        if missing is None or Path(error.filename) != missing:
            raise
        reason = "missing " + missing.name
    except RuntimeError as error:
        reason = str(error)[:230]
    else:
        raise RuntimeError("accepted " + test)
    require(restore() == expected, "did not recover after " + test)
    return dict(case=test, reason=reason, recovered=True)


def process_cases(folder, baseline, target, validate):
    """Keep the pinned input tree immutable even when omitting whole files."""
    for name in baseline["hashes"]:
        require(Path(name).name == name, "invalid evidence name")
        shutil.copyfile(folder / name, target / name)
    require(validate() == baseline, "copy does not reproduce the original run")
    for name in baseline["hashes"]:
        path = target / name
        omitted = target / "omitted"
        def missing():
            path.rename(omitted)
            try:
                return validate()
            finally:
                omitted.rename(path)
        yield reject("missing " + name, missing, validate, baseline, missing=path)

    process, driver = target / "process.json", target / "driver.log"
    process_data = read(process)
    driver_data = driver.read_bytes()
    for test, path, data in (
        ("nonzero driver exit", process, dict(process_data, exit=9)),
        ("boolean driver exit", process, dict(process_data, exit=False)),
        ("wrong observer", process, dict(process_data, command=process_data["command"][:2] + ["other.mjs"])),
        ("Chrome exit", driver, driver_data.replace(b"exitCode=0", b"exitCode=9")),
        ("profile cleanup", driver, driver_data.replace(b"finished temporary directories cleanup", b"interrupted")),
        ("headless launch", driver, driver_data.replace(b"--disable-software-rasterizer", b"--headless")),
    ):
        original = path.read_bytes()
        def altered():
            try:
                if isinstance(data, dict):
                    write(path, data)
                else:
                    path.write_bytes(data)
                return validate()
            finally:
                path.write_bytes(original)
        if isinstance(data, bytes):
            require(data != original, "expected marker not found for " + test)
        yield reject(test, altered, validate, baseline)


def receipt_cases(runs, summary, command, scratch):
    """Recompute the copy's hashes so a stale pin cannot hide a bad semantic check."""
    tools = scratch / "tools.json"
    shutil.copyfile(runs / tools.name, tools)
    for index, entry in enumerate(summary["runs"], 1):
        folder = scratch / f"run-{index}"
        folder.mkdir()
        for name in entry["hashes"]:
            shutil.copyfile(runs / folder.name / name, folder / name)
    receipt = scratch / "summary.json"
    receipt.write_bytes((runs / receipt.name).read_bytes())

    def audit():
        cmd = command + ["--audit", str(scratch), "--summary-pin", digest(receipt)]
        result = subprocess.run(cmd, capture_output=True, timeout=180)
        if result.returncode:
            raise RuntimeError(result.stderr.decode("utf-8", "replace").strip().splitlines()[-1])
        return result.stdout

    original = audit()
    plan = scratch / "run-1/plan.json"
    process = scratch / "run-1/process.json"
    for name, path, field, value, expected in (
        ("boolean source", receipt, ("runs", 0, "result", "draws", 0, 0), True, "replay disagreement"),
        ("float frames", receipt, ("runs", 0, "result", "frames"), 6.0, "replay disagreement"),
        ("other executable", process, ("command", 0), "X:/other.exe", "wrong observer or exit"),
        ("relative driver", process, ("command", 2), "window.mjs", "expected absolute launch path"),
        ("foreign deployment", plan, ("site",), "X:/other/wwwroot", "wrong launch site"),
        ("different build root", plan, ("site",), "X:/other/publish-base/wwwroot", "different tool or build roots"),
        ("empty Playwright path", plan, ("playwright",), "", "expected absolute launch path"),
        ("absent driver digest", tools, ("driver",), "0" * 64, "unexpected tool receipt"),
    ):
        saved = path.read_bytes()
        saved_summary = receipt.read_bytes()

        def alter():
            try:
                data = read(path)
                node = data
                for part in field[:-1]:
                    node = node[part]
                node[field[-1]] = value
                write(path, data)
                if path != receipt:
                    revised = deepcopy(summary)
                    if path == tools:
                        revised["tools"] = digest(path)
                    else:
                        revised["runs"][0]["hashes"][path.name] = digest(path)
                    write(receipt, revised)
                return audit()
            finally:
                path.write_bytes(saved)
                receipt.write_bytes(saved_summary)

        outcome = reject(name, alter, audit, original)
        require(expected in outcome["reason"], f"wrong rejection for {name}: {outcome}")
        yield outcome


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("build", "audit", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    for key in ("pin", "summary-pin"):
        parser.add_argument("--" + key, required=True)
    args = parser.parse_args()
    build, runs, out = args.build.resolve(), args.audit.resolve(), args.out.resolve()
    require(not out.is_relative_to(build) and not out.is_relative_to(runs), "external --out required")
    out.mkdir(parents=True)
    command = [sys.executable, "-B", str(Path(window.__file__).resolve()), "--build", str(build), "--pin", args.pin]

    def audit(step):
        with (out / (step + ".log")).open("wb") as log:
            subprocess.run(command + ["--audit", str(runs), "--summary-pin", args.summary_pin],
                           stdout=log, stderr=subprocess.STDOUT, timeout=180, check=True)
        require(digest(runs / "summary.json") == args.summary_pin, "summary drift")

    audit("before")
    receipt, delivery = inspect(build, args.pin, True)
    summary = read(runs / "summary.json")
    require(len(summary["runs"]) == len(window.CASES) == 4, "missing run")
    totals = []
    for index, (mode, label) in enumerate(window.CASES, 1):
        folder = runs / f"run-{index}"
        baseline = summary["runs"][index-1]
        base = window.setup(build, args.pin, receipt, mode, label)
        report = read(folder / "observed.json")
        plan = read(folder / "plan.json")
        plan["site"] = base["site"]
        def validate(row=report):
            return window.validate_window(plan, row, delivery, receipt["buildId"])
        expected = validate()
        other = summary["runs"][index % 4]["run"]
        rejected = [reject(test, lambda: validate(bad), validate, expected)
                    for test, bad in mutations(report, other)]
        with TemporaryDirectory(dir=out) as scratch:
            copy = Path(scratch)
            def replay():
                return window.replay(copy, base, delivery, receipt["buildId"])
            rejected.extend(process_cases(folder, baseline, copy, replay))
        evidence = out / f"run-{index}.json"
        write(evidence, dict(run=report["run"], cases=rejected))
        totals.append(dict(run=report["run"], cases=len(rejected), sha256=digest(evidence)))
    with TemporaryDirectory(dir=out) as scratch:
        receipts = list(receipt_cases(runs, summary, command, Path(scratch)))
    audit("after")
    total = sum(row["cases"] for row in totals) + len(receipts)
    write(out / "negative.json", dict(build=args.pin, summary=args.summary_pin, rejected=total,
          recovered=total, runs=totals, receipts=receipts,
          before=digest(out / "before.log"), after=digest(out / "after.log")))
    print(total, "rejected and recovered", digest(out / "negative.json"))


if __name__ == "__main__":
    main()
