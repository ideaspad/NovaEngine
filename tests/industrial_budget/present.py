"""BUD-03 actual presentation times in milliseconds, with nearest-rank intervals."""

from fractions import Fraction
import math

from common import percentile

_MAX_INT64 = (1 << 63) - 1
_TOP_KEYS = frozenset({"source", "timestamps_ms"})
_SHORT_CUTOFF = Fraction(1667, 100)
_LONG_CUTOFF = Fraction(3333, 100)


def _strict_dict(value, expected_keys: frozenset[str], context: str) -> dict:
    if type(value) is not dict:
        raise ValueError(f"{context} must be a JSON object")
    keys = set(value.keys())
    if keys != expected_keys:
        missing = sorted(expected_keys - keys)
        extra = sorted(repr(key) for key in keys - expected_keys)
        parts = []
        if missing:
            parts.append(f"missing keys {missing}")
        if extra:
            parts.append(f"unexpected keys {extra}")
        raise ValueError(f"{context}: {'; '.join(parts)}")
    return value


def _milliseconds(value, name: str) -> Fraction:
    if type(value) is int:
        if value < 0 or value > _MAX_INT64:
            raise ValueError(f"{name}: expected value in [0, {_MAX_INT64}]")
        return Fraction(value)
    if type(value) is float:
        if not math.isfinite(value) or value < 0 or math.copysign(1.0, value) < 0:
            raise ValueError(f"{name}: expected a non-negative finite number")
        if value > _MAX_INT64:
            raise ValueError(f"{name}: exceeds maximum int64 range")
        exact = Fraction(str(value))
        if exact < 0 or exact > _MAX_INT64:
            raise ValueError(f"{name}: exceeds maximum int64 range")
        return exact
    raise ValueError(f"{name}: expected a non-negative finite number")


def _to_number(value: Fraction, *, positive: bool = False) -> int | float:
    if value.denominator == 1:
        result = value.numerator
        if result < 0 or result > _MAX_INT64 or (positive and result <= 0):
            raise ValueError("metric exceeds valid int64 range")
        return result
    if value < 0 or value > _MAX_INT64:
        raise ValueError("metric exceeds valid int64 range")
    try:
        result = float(value)
    except OverflowError as exc:
        raise ValueError("metric exceeds finite float range") from exc
    if not math.isfinite(result) or result < 0 or (positive and result <= 0):
        raise ValueError("metric is not a valid finite number")
    return result


def analyze(data: dict) -> dict:
    _strict_dict(data, _TOP_KEYS, "present input")
    source = data["source"]
    if type(source) is not str or source != "present":
        raise ValueError("present requires actual presentation timestamps")
    samples = data["timestamps_ms"]
    if type(samples) is not list or len(samples) < 2:
        raise ValueError("timestamps_ms requires at least two timestamps")

    # Use exact rational arithmetic so boundary cutoffs and the 60 fps gate never round.
    times = [_milliseconds(value, f"timestamps_ms[{index}]") for index, value in enumerate(samples)]
    intervals = [end - start for start, end in zip(times, times[1:])]
    if any(dt <= 0 for dt in intervals):
        raise ValueError("presentation timestamps must strictly increase")

    n = len(intervals)
    span = times[-1] - times[0]
    fps_exact = Fraction(1000 * n) / span
    fps = _to_number(fps_exact, positive=True)
    over_16 = sum(dt > _SHORT_CUTOFF for dt in intervals)
    over_33 = sum(dt > _LONG_CUTOFF for dt in intervals)
    return {
        "fps": fps,
        "p50_ms": _to_number(percentile(intervals, 50), positive=True),
        "p95_ms": _to_number(percentile(intervals, 95), positive=True),
        "p99_ms": _to_number(percentile(intervals, 99), positive=True),
        "over_16_ratio": over_16 / n,
        "over_33_ratio": over_33 / n,
        # Roadmap §4.1.1 candidate ratios are independent of the average fps gate.
        "over_16_candidate_passed": over_16 * 20 <= n,
        "over_33_candidate_passed": over_33 * 1000 <= n,
        "passed": 1000 * n >= 60 * span,
    }
