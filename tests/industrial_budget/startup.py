"""BUD-01 local startup latency in milliseconds, measured through visible feedback."""

from fractions import Fraction
import math

from common import flag

_MAX_INT64 = (1 << 63) - 1
_LIMIT_MS = Fraction(1500)
_REQUIRED_RUNS = 20
_TOP_KEYS = frozenset({"runs"})
_RUN_KEYS = frozenset({
    "id", "cache", "local", "fresh", "host_ms", "input_ms", "visible_ms", "correct",
})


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


def _strict_label(value, name: str) -> str:
    if (type(value) is not str or not value or value != value.strip()
            or any(ord(ch) < 32 or ord(ch) == 127 for ch in value)):
        raise ValueError(f"{name}: expected a clean non-empty string")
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


def _to_number(value: Fraction) -> int | float:
    if value.denominator == 1:
        result = value.numerator
        if result < 0 or result > _MAX_INT64:
            raise ValueError("startup latency exceeds maximum int64 range")
        return result
    if value < 0 or value > _MAX_INT64:
        raise ValueError("startup latency exceeds maximum int64 range")
    try:
        result = float(value)
    except OverflowError as exc:
        raise ValueError("startup latency exceeds finite float range") from exc
    if not math.isfinite(result) or result < 0:
        raise ValueError("startup latency is not a non-negative finite number")
    return result


def _summary(samples):
    # max keeps the first run in case of a tie, compared with exact rational elapsed times.
    worst_id, worst_ms, _ = max(samples, key=lambda item: item[1])
    return {
        "times_ms": [_to_number(elapsed) for _, elapsed, _ in samples],
        "worst_ms": _to_number(worst_ms),
        "worst_id": worst_id,
        "passed": all(correct and elapsed < _LIMIT_MS for _, elapsed, correct in samples),
    }


def analyze(data: dict) -> dict:
    _strict_dict(data, _TOP_KEYS, "startup input")
    runs = data["runs"]
    if type(runs) is not list or len(runs) != _REQUIRED_RUNS:
        raise ValueError("startup requires exactly 20 independent runs")

    seen = set()
    samples = []
    groups = {}
    host_to_input = []
    input_to_visible = []
    for index, raw_run in enumerate(runs):
        run = _strict_dict(raw_run, _RUN_KEYS, f"runs[{index}]")
        run_id = _strict_label(run["id"], f"runs[{index}].id")
        if run_id in seen:
            raise ValueError(f"duplicate startup id {run_id!r}")
        seen.add(run_id)
        cache = _strict_label(run["cache"], f"runs[{index}].cache")
        if cache not in ("cold", "warm"):
            raise ValueError(f"{run_id}: expected cold or warm cache")
        if not flag(run["local"]) or not flag(run["fresh"]):
            raise ValueError(f"{run_id}: requires local assets and a fresh instance")

        host = _milliseconds(run["host_ms"], f"{run_id}.host_ms")
        first_input = _milliseconds(run["input_ms"], f"{run_id}.input_ms")
        visible = _milliseconds(run["visible_ms"], f"{run_id}.visible_ms")
        if not host <= first_input <= visible:
            raise ValueError(f"{run_id}: expected host_ms <= input_ms <= visible_ms")
        host_to_input.append(_to_number(first_input - host))
        input_to_visible.append(_to_number(visible - first_input))
        sample = (run_id, visible - host, flag(run["correct"]))
        samples.append(sample)
        groups.setdefault(cache, []).append(sample)

    return {
        **_summary(samples),
        "host_to_input_ms": host_to_input,
        "input_to_visible_ms": input_to_visible,
        "by_cache": {
            cache: {"count": len(groups[cache]), **_summary(groups[cache])}
            for cache in sorted(groups)
        },
    }
