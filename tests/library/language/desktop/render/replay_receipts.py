"""Replay a CPU or D3D capture from disk and check in-memory corruptions. No VM, GPU, window or process."""
import argparse
import json
from pathlib import Path
import re

from exercise import check, digest, inventory, load, parse_json, validate, validate_trace


def same_json(left, right):
    # JSON booleans, integers and floating-point values must remain distinct.
    return json.dumps(left, sort_keys=True, allow_nan=False) == json.dumps(right, sort_keys=True, allow_nan=False)


def verify_trace(trace, runtime, argv):
    lines = trace.read_text("utf-8-sig").splitlines()
    validate_trace(lines, runtime, argv)
    events = ("initialized context for config: ", "loaded library from ", "component main assembly path: ")
    positions = []
    for key, expected in zip(events, (argv[-2], runtime["coreclr"], argv[-1]), strict=True):
        actual = (key + expected).casefold().replace("\\", "/")
        matches = [i for i, line in enumerate(lines) if line.strip().casefold().replace("\\", "/") == actual]
        check(len(matches) == 1, "ambiguous loader event")
        positions.append(matches[0])

    rejected = []

    def reject(label, changed):
        try:
            validate_trace(changed, runtime, argv)
        except RuntimeError:
            rejected.append(label)
        else:
            raise RuntimeError(f"accepted {label} corruption")

    for label, i, key in zip(("config", "runtime", "assembly"), positions, events, strict=True):
        changed = lines.copy()
        changed[i] = key + "X:/wrong/" + lines[i].replace("\\", "/").rsplit("/", 1)[-1]
        changed.append("previous path: " + lines[i])
        reject("trace-" + label, changed)
    reject("trace-duplicate", lines + [lines[positions[1]]])
    changed = lines.copy()
    first, second = positions[:2]
    changed[first], changed[second] = changed[second], changed[first]
    reject("trace-order", changed)
    return rejected


def negative_cases(raw, mode, managed, edited):
    """Replace exactly one field in the original log for each rejection case."""
    def replace(pattern, value):
        changed, count = re.subn(pattern, value, raw, count=1)
        check(count and changed != raw, f"missing mutation site for {pattern!r}")
        return changed

    yield "vm", replace(rb" vm=\d", b" vm=0" if managed else b" vm=1")
    yield "source-frame", replace(rb"VALUE source=1 frame=2", b"VALUE source=1 frame=3")
    yield "opacity", replace(rb" bits=\w+", b" bits=3e800000" if edited else b" bits=3f000000")
    yield "request", replace(rb" serial=\d+", b" serial=0")
    yield "retired", replace(rb" retired=1", b" retired=0")
    yield "submission", replace(rb" submission=2", b" submission=1")
    yield "asset-device", replace(rb" device=0 alpha=", b" device=1 alpha=")
    yield "catalog", replace(rb" revision=\w+", b" revision=changed")
    yield "content", replace(rb" contentBuild=\w+", b" contentBuild=changed")
    yield "source-leak", replace(rb" sources=0", b" sources=1")
    # Overflow the last ticket so a valid increasing order cannot mask a width error.
    yield "serial-overflow", replace(rb"(VALUE source=2 frame=3 serial=)\d+", rb"\g<1>18446744073709551616")
    yield "extra-field", replace(rb"STOP released=", b"STOP failed=1 released=")
    mount = re.search(rb" mount=(\d+)", raw)[1]
    yield "mount-change", replace(rb" mount=\d+", b" mount=2" if mount == b"1" else b" mount=1")
    yield "unfinished", raw[:raw.index(b"FINAL")]
    yield "duplicate", raw + raw
    if mode == "cpu":
        yield "texture", replace(rb" texel=ff0000ff", b" texel=00ff00ff")
        yield "tint", replace(rb" rgba=\w+", b" rgba=ffffff00")
        return
    yield "queue-device", replace(rb"GPU device=\d+", b"GPU device=0")
    yield "first", replace(rb" first=2", b" first=3")
    yield "present", replace(rb" presented=2", b" presented=1")
    yield "adapter", replace(rb" vendor=\w+", b" vendor=1414")
    fence = re.search(rb" fence=(\d+)", raw)[1]
    yield "repeated-fence", replace(rb"(GPU [^\r\n]*?frame=3 [^\r\n]*?fence=)\d+", rb"\g<1>" + fence)
    yield "short-image", replace(rb"pixels=..", b"pixels=")
    yield "foreground", replace(rb"pixels=..", b"pixels=00")
    yield "background", replace(rb"(pixels=[0-9a-f]+)ff(?=\r?\n)", rb"\g<1>00")


def replay(build, work):
    header = load(build / "summary.json")
    report = load(work / "summary.json")
    mode = report["mode"]
    check(mode in ("cpu", "d3d") and report["hardware"] is (mode == "d3d"), "wrong mode")
    check(digest(Path(__file__).with_name("exercise.py")) == report["script"] and
          digest(build / "summary.json") == report["build"], "wrong script or build")
    for name, sha in header["receipts"].items():
        check(digest(build / name) == sha, f"wrong receipt {name}")
    check(inventory(build / "consumer") == load(build / "sources.json"), "consumer source changed")
    content = load(build / "input.json")
    runtime = load(build / "runtime.json")
    artifacts = load(build / "artifacts.json")
    check(content["files"] == inventory(work / "pack") == inventory(build / "pack"), "pack changed")
    for name, sha in artifacts.items():
        check(digest(build / name) == sha, f"wrong artifact {name}")
    source = (build / "projects/baseline/Game.cs").read_bytes()
    before = b"const float TargetOpacity = 0.25f;"
    expected = source.replace(before, b"const float TargetOpacity = 0.50f;")
    check(source == (build / "consumer/Game.cs").read_bytes() and source.count(before) == 1 and
          (build / "projects/edited/Game.cs").read_bytes() == expected,
          "unexpected game edit")
    rows = [parse_json(line) for line in (work / "attempts.jsonl").read_text(encoding="utf-8").splitlines()]
    order = ["native", "baseline", "edited", "recovery"]
    check([item["name"] for item in rows] == list(report["attempts"]) == order, "attempt order")
    fields = {"name", "host", "assembly", "trace", "argv", "exit", "pid", "log"}
    check(all(set(item) == fields for item in rows), "unexpected attempt fields")
    checks = {}
    captures = {}
    # Keep the original launch path in the check even if the archive itself has moved.
    initial = Path(rows[0]["argv"][0]).parent
    check(initial.is_absolute(), "launch path")
    for row in rows:
        name = row.pop("name")
        receipt = report["attempts"][name].copy()
        observed = receipt.pop("observed")
        check(same_json(receipt, row) and type(row["exit"]) is int and row["exit"] == 0 and
              type(row["pid"]) is int and 0 < row["pid"] < 1 << 32, f"invalid attempt {name}")
        managed = name != "native"
        edited = name == "edited"
        variant = "edited" if edited else "baseline"
        host = "managed.exe" if managed else "native.exe"
        check(digest(work / host) == row["host"] == artifacts[f"bin/{mode}_{host}"], "wrong host")
        trace = work / f"{name}.trace"
        check(trace.is_file() == managed and row["trace"] == (digest(trace) if managed else None), "wrong VM trace")
        argv = [str(initial / host), "--d3d12" if mode == "d3d" else "--cpu", *content["row"][-2:]]
        check(row["assembly"] == (artifacts[f"{variant}/Desktop.dll"] if managed else None), "wrong assembly")
        if managed:
            files = {p.split("/", 1)[1]: sha for p, sha in artifacts.items() if p.startswith(variant + "/")}
            check(inventory(work / variant) == files, "game changed")
            argv += [runtime["hostfxr"], str(initial / variant / "Desktop.runtimeconfig.json"),
                     str(initial / variant / "Desktop.dll")]
        rejected = verify_trace(trace, runtime, argv) if managed else []
        check(argv == row["argv"], "launch arguments")
        log = work / f"{name}.log"
        check(digest(log) == row["log"], "log changed")
        raw = log.read_bytes()

        def parse(data):
            return validate(data, row["pid"], mode, managed, edited, header["buildId"], content)

        check(same_json(parse(raw), observed), "receipt differs from log")
        captures[name] = observed
        for label, altered in negative_cases(raw, mode, managed, edited):
            try:
                parse(altered)
            except RuntimeError:
                rejected.append(label)
            else:
                raise RuntimeError(f"accepted {name} corruption {label}")
        check(same_json(parse(raw), observed), "failed to restore original log")
        checks[name] = rejected
    control = captures["native"]
    check(control == captures["baseline"] == captures["recovery"], "control drift")
    check(captures["edited"]["adapters"] == control["adapters"], "adapter changed between processes")
    return {"mode": mode, "summary": digest(work / "summary.json"), "rejected": checks,
            "total": sum(len(items) for items in checks.values())}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--work", type=Path, required=True, help="Existing exercise directory, read only")
    args = parser.parse_args()
    print(json.dumps(replay(args.build.resolve(strict=True), args.work.resolve(strict=True))))
