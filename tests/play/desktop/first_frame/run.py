"""First two completed frames and the first second after the first Surface return."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PERF = HERE.parent / "performance"
probe = run_path(str(PERF / "summarize.py"))
verify = run_path(str(HERE.parents[1] / "flow/player/verify_player.py"))["verify"]
require = probe["require"]


def pin(path):
    return sha256(path.read_bytes()).hexdigest()


def checked(path, expected):
    raw = path.read_bytes()
    require(sha256(raw).hexdigest() == expected, "changed " + path.name)
    return json.loads(raw)


def continuity(meter):
    """Requires the v2 counter, receipt, lifetime and input checks in review()."""
    rows, hz = meter["rows"], meter["frequency"]
    first, second = rows[:2]
    begin = first["Surface"]
    stop = begin + hz
    require(rows[-1]["Surface"] >= stop, "no Surface covering the full first second")

    def ns(ticks):
        return ticks * 10**9 // hz

    def span(lo, hi):
        return max(0, min(stop, hi) - max(lo, begin))

    work = wait = 0
    gaps = []
    for index, (a, b) in enumerate(zip(rows, rows[1:])):
        if a["Surface"] >= stop:
            break
        after = a["End"] - a["Surface"]
        between = b["Start"] - a["End"]
        before = b["Surface"] - b["Start"]
        gap = b["Surface"] - a["Surface"]
        require(min(after, between, before) >= 0 and gap > 0, "invalid Surface interval")
        work += span(a["Surface"], a["End"]) + span(b["Start"], b["Surface"])
        wait += span(a["End"], b["Start"])
        gaps.append(dict(index=index, completion=a["Completion"], nextCompletion=b["Completion"],
                         intervalNs=ns(gap), inWindowNs=ns(span(a["Surface"], b["Surface"])),
                         afterSurfaceNs=ns(after), betweenFramesNs=ns(between), nextToSurfaceNs=ns(before)))
    require(work + wait == hz, "missing first-second time")
    elapsed = second["ElapsedNs"]
    start_gap = ns(second["Start"] - first["Start"])
    return dict(firstCompletion=first["Completion"], secondCompletion=second["Completion"],
                firstPresentedToEndNs=ns(first["End"]-first["Presented"]),
                firstStartToEndNs=ns(first["End"]-first["Start"]),
                firstEndToSecondStartNs=ns(second["Start"]-first["End"]),
                secondStartToSurfaceNs=ns(second["Surface"]-second["Start"]),
                startIntervalNs=start_gap, surfaceIntervalNs=gaps[0]["intervalNs"],
                secondElapsedNs=elapsed, secondAtCap=elapsed == 500_000_000,
                startGapOverCapNs=max(0, start_gap - 500_000_000),
                firstSecond=dict(surfaceReturns=sum(r["Surface"] < stop for r in rows),
                                 workNs=ns(work), betweenFramesNs=ns(wait),
                                 longest=max(gaps, key=lambda g: g["inWindowNs"]),
                                 surfaceOffsetsNs=[ns(r["Surface"]-begin) for r in rows if r["Surface"] < stop],
                                 nextBoundaryOffsetNs=ns(rows[len(gaps)]["Surface"]-begin)))


def review(folder, capture_pin, meter_pin, inputs=None, version=None):
    trace = checked(folder / "capture.json", capture_pin)
    meter = checked(folder / "tmp/frame-meter.json", meter_pin)
    health = trace["health"]
    game, business = health["application"], health["version"]
    require(game in ("starfall", "starport") and business in ("A", "B"), "wrong scope")
    expected = (business, health["moduleSha256"], health["manifestSha256"])
    if inputs is not None:
        require(game == inputs["application"] and version == business and inputs["profile"] == "pack"
                and trace["exePin"] == inputs["exePin"] and trace["modulePin"] == inputs["A"]["modulePin"]
                and trace["manifestPin"] == inputs["A"]["manifestPin"]
                and health["baselineSha256"] == inputs["baselinePin"]
                and expected == (version, inputs[version]["modulePin"], inputs[version]["manifestPin"])
                and all(o["modulePins"].get("nova.desktop.dll") == inputs["hostPin"]
                        for o in trace["observations"]), "wrong diagnostic application")
    require(verify(folder, expected_business=expected)["pin"] == capture_pin, "different capture")
    detail = probe["evaluate_detailed"](meter, trace)
    return dict(application=game, version=business, pid=trace["pid"], capturePin=capture_pin, meterPin=meter_pin,
                firstPostCounters=detail["firstFrame"]["phases"]["PresentedToEnd"], **continuity(meter))


def paired(folder, pair_pin, app=None):
    pair = checked(folder / "pair.json", pair_pin)
    inputs = pair["inputs"]
    fall = inputs["application"] == "starfall"
    cases = {"a8": "A", "b8": "B"} if fall else {"baseline": "A", "staged": "A", "cold": "B"}
    require(pair["ok"] is True and pair["task"] == "PLROUND-03 diagnostic subset"
            and list(pair["cases"]) == list(cases), "incomplete diagnostic pair")
    if app:
        subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", PERF / "pair.py", "replay",
                        "--probe", app, "--probe-pin", pair["probePin"], "--out", folder,
                        "--report-pin", pair_pin], check=True, stdout=subprocess.DEVNULL)
    root = folder / "captures" if fall else folder
    results = {}
    for name, version in cases.items():
        record = pair["cases"][name]
        value = review(root / name, record["capturePin"], record["meterPin"], inputs, version)
        require((value["pid"], version) == (record["pid"], record["version"]), "wrong case")
        results[name] = value
    return dict(pairPin=pair_pin, probePin=pair["probePin"], replayedOracle=bool(app), cases=results)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_subparsers(dest="kind", required=True)
    for key in ("pair", "single"):
        p = mode.add_parser(key)
        p.add_argument("directory", type=Path)
        p.add_argument("pin")
        if key == "pair":
            p.add_argument("--probe", type=Path, help="also repeat the original visual and gameplay replay")
        else:
            p.add_argument("meter_pin")
        p.add_argument("--check", help="expected canonical summary SHA-256")
    args = parser.parse_args()
    values = (paired(args.directory, args.pin, args.probe) if args.kind == "pair"
              else dict(cases=dict(single=review(args.directory, args.pin, args.meter_pin))))
    report = dict(schema="nova.diagnostic.first-frame.v1", **values)
    encoded = json.dumps(report, sort_keys=True, allow_nan=False).encode()
    digest = sha256(encoded).hexdigest()
    require(args.check is None or args.check == digest, "different continuity summary")
    print(json.dumps(dict(summaryPin=digest, report=report), sort_keys=True))


if __name__ == "__main__":
    main()
