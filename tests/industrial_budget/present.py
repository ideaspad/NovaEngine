"""BUD-03 actual presentation times in milliseconds, with nearest-rank intervals."""

from decimal import Decimal

from common import number, percentile


def analyze(data: dict) -> dict:
    if data.get("source") != "present":
        raise ValueError("present requires actual presentation timestamps")
    samples = data.get("timestamps_ms")
    if not isinstance(samples, list) or len(samples) < 2:
        raise ValueError("timestamps_ms requires at least two timestamps")

    # Subtract decimal timestamps before comparing strict millisecond cutoffs.
    # A binary float subtraction such as 116.67 - 100 can otherwise count as late.
    times = [Decimal(str(number(value))) for value in samples]
    intervals = [end - start for start, end in zip(times, times[1:])]
    if any(dt <= 0 for dt in intervals):
        raise ValueError("presentation timestamps must strictly increase")

    n = len(intervals)
    fps = number(float(1000 * n / (times[-1] - times[0])))
    short_cutoff, long_cutoff = Decimal("16.67"), Decimal("33.33")
    over_16 = sum(dt > short_cutoff for dt in intervals)
    over_33 = sum(dt > long_cutoff for dt in intervals)
    durations_ms = [number(float(dt)) for dt in intervals]
    return {
        "fps": fps,
        "p50_ms": percentile(durations_ms, 50),
        "p95_ms": percentile(durations_ms, 95),
        "p99_ms": percentile(durations_ms, 99),
        "over_16_ratio": over_16 / n,
        "over_33_ratio": over_33 / n,
        # Roadmap §4.1.1 candidate ratios are independent of the average fps gate.
        "over_16_candidate_passed": over_16 * 20 <= n,
        "over_33_candidate_passed": over_33 * 1000 <= n,
        "passed": fps >= 60,
    }
