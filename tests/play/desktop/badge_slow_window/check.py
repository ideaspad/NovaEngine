"""Replay the unmodified a8/b8 pixel oracle, then bind each observed slow write to its own frames."""
from argparse import ArgumentParser
from hashlib import sha256
import json
from pathlib import Path
import re
from runpy import run_path
from subprocess import run
import sys

HERE = Path(__file__).resolve().parent
PERF = HERE.parent / "performance"
SUMMARY = run_path(str(PERF / "summarize.py"))
require = SUMMARY["require"]
TIMES = ("armed", "blocked", "resumed", "flushed", "prepared", "claim", "adopted", "moved", "published")


def pinned(path, expected):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == expected, "changed file: " + str(path))
    return json.loads(raw)


def encode(obj):
    return json.dumps(obj, sort_keys=True, indent=2, allow_nan=False).encode()


def analyze(delay, meter, trace, case, version):
    """The caller has already validated capture, pixels, account history and the v2 clock."""
    freq = meter["frequency"]
    require(delay["schema"] == "nova.starfall.badge-delay.v1" and
            delay["pid"] == meter["pid"] == trace["pid"] == case["pid"] and
            delay["startUtc"] == meter["startUtc"] and delay["frequency"] == freq,
            "wrong process or clock")
    outcome = case["outcome"]
    require(version in ("A", "B") and version == case["version"] and case["before"] == []
            and len(case["after"]) == 1 and outcome["won"] and outcome["gems"] == 8
            and outcome["before"] == "CLAIM" and outcome["after"] == "OWNED"
            and 0 < outcome["ownedAfterSeconds"] <= .75, "wrong route or late grant")
    ticket = case["after"][0]
    require(delay["request"] == delay["claimed"] == delay["committed"] == ticket["requestId"]
            and ticket["crystals"] == 8 and ticket["state"] == "claimed"
            and delay["minimum"] == ticket["minimum"] == (6 if version == "A" else 8)
            and re.fullmatch(r"credential\.json\.[0-9a-f]{32}\.tmp", delay["name"])
            and [delay[k] for k in ("arms", "delays", "moves")] == [1, 1, 5], "wrong draft or publication")
    ticks = [delay[k] for k in TIMES]
    require(all(type(t) is int and t > 0 for t in ticks) and ticks == sorted(ticks), "wrong event order")
    lo, hi = delay["blocked"], delay["resumed"]
    length = hi - lo
    require(length * 10 >= freq * 38, "blocked less than 3800 ms")
    steps = {i["name"]: i for i in trace["steps"]}
    owned = next(o for o in outcome["feedback"] if o["button"] == "OWNED")
    up = steps["claim-up"]
    require(steps["launch-up"]["time"] < delay["armed"] / freq
            and delay["prepared"] / freq < up["start"] <= delay["claim"] / freq
            and delay["published"] / freq <= steps[owned["name"]]["time"], "event outside claim")
    frames = meter["rows"]
    selected = [i for i, r in enumerate(frames) if lo <= r["Start"] and r["End"] <= hi]
    require(selected and selected[0] > 0 and selected[-1] < len(frames) - 1, "missing surrounding frames")
    rows = frames[selected[0]:selected[-1] + 1]
    quarters = [sum(i * length <= (r["Start"] - lo) * 4 < (i + 1) * length for r in rows) for i in range(4)]
    require(min(quarters) > 0 and rows[-1]["Completion"] > rows[0]["Completion"], "no frame progression")
    spans = SUMMARY["intervals"](rows, freq, frames[selected[0] - 1])
    return dict(request=delay["request"], pid=delay["pid"], delayNs=length * 10**9 // freq,
                actualFlushNs=(delay["flushed"] - hi) * 10**9 // freq,
                ticks={k: delay[k] for k in TIMES}, frequency=freq,
                preparedBeforeReleaseNs=round((up["start"] - delay["prepared"] / freq) * 1e9),
                publishedAfterReleaseNs=round((delay["published"] / freq - up["time"]) * 1e9),
                ownedAfterSeconds=outcome["ownedAfterSeconds"], framesPerQuarter=quarters,
                completeFrames=spans, firstFrameAfterBlockNs=(rows[0]["Start"] - lo) * 10**9 // freq,
                finalFrameBeforeResumeNs=(hi - rows[-1]["End"]) * 10**9 // freq)


def review(args):
    probe = pinned(args.probe / "diagnostic.json", args.probe_pin)
    require(probe["schema"] == "nova.starfall.slow-window.build.v1" and probe["diagnosticOnly"] is True
            and probe["delayMs"] == 3800 and probe["crystals"] == 8
            and all(probe["before"][k] != probe["after"][k] for k in ("A", "B")), "wrong diagnostic")
    for name in ("pair.py", "summarize.py"):
        require(sha256((PERF / name).read_bytes()).hexdigest() == probe["tools"][name], "different driver")
    run([sys.executable, "-I", "-B", "-S", "-X", "utf8", PERF / "pair.py", "replay",
         "--probe", args.probe, "--probe-pin", args.probe_pin, "--out", args.out, "--oracle", args.oracle,
         "--report-pin", args.report_pin], check=True)
    pair = pinned(args.out / "pair.json", args.report_pin)
    observations = {}
    report = SUMMARY["generate"](args.out, args.report_pin, args.probe_pin, observations)
    require(report["schema"] == "nova.frameprobe.summary.v2" and pair["inputs"] == probe["inputs"]
            and pair["inputs"]["application"] == "starfall" and list(pair["cases"]) == ["a8", "b8"],
            "different inputs")
    cases = {}
    for key, version in (("a8", "A"), ("b8", "B")):
        case = pair["cases"][key]
        folder = args.out / "captures" / key
        trace = pinned(folder / "capture.json", case["capturePin"])
        meter = pinned(folder / "tmp/frame-meter.json", case["meterPin"])
        log = (folder / "tmp/badge-delay.json").read_bytes()
        result = analyze(json.loads(log), meter, trace, case, version)
        cases[key] = dict(**result, delayPin=sha256(log).hexdigest(), meterPin=case["meterPin"],
                          capturePin=case["capturePin"], modulePin=probe["inputs"][version]["modulePin"],
                          overlap300ms=observations[key], matched=report["cases"][key]["matched"])
    require(cases["a8"]["request"] != cases["b8"]["request"], "unexpected shared request")
    return dict(schema="nova.starfall.slow-window.summary.v1", diagnosticOnly=True,
                probePin=args.probe_pin, pairPin=args.report_pin, frameSummaryPin=sha256(encode(report)).hexdigest(),
                readerPin=sha256(Path(__file__).read_bytes()).hexdigest(), cases=cases)


def main():
    parser = ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("probe", "out", "oracle"):
        parser.add_argument("--" + key, type=Path, required=True)
    for key in ("probe-pin", "report-pin"):
        parser.add_argument("--" + key, required=True)
    parser.add_argument("--summary", type=Path, required=True)
    parser.add_argument("--verify")
    args = parser.parse_args()
    result = review(args)
    raw = encode(result)
    pin = sha256(raw).hexdigest()
    dest = args.summary.resolve()
    require(not any(dest.is_relative_to(p.resolve()) for p in (HERE.parents[3], args.out, args.probe, args.oracle)),
            "choose a separate external report")
    if args.verify:
        require(pin == args.verify and dest.read_bytes() == raw, "summary or sources changed")
    else:
        with dest.open("xb") as stream:
            stream.write(raw)
    keys = ("delayNs", "framesPerQuarter", "ownedAfterSeconds", "delayPin")
    print(json.dumps(dict(ok=True, pin=pin, diagnosticOnly=True, cases={
        name: {k: case[k] for k in keys} for name, case in result["cases"].items()})))


if __name__ == "__main__":
    main()
