"""BUD-03 input, submission and actual presentation latencies in milliseconds."""

from fractions import Fraction
import math

from common import percentile

_MAX_INT64 = (1 << 63) - 1
_STAGES = ("input", "submit", "present")
_TOP_KEYS = frozenset({"events"})
_EVENT_KEYS = frozenset({"session", "frame", "stage", "t_ms"})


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


def _strict_count(value, name: str) -> int:
    if type(value) is not int or value < 0 or value > _MAX_INT64:
        raise ValueError(f"{name}: expected integer in [0, {_MAX_INT64}]")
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
            raise ValueError("latency exceeds maximum int64 range")
        return result
    if value < 0 or value > _MAX_INT64:
        raise ValueError("latency exceeds maximum int64 range")
    try:
        result = float(value)
    except OverflowError as exc:
        raise ValueError("latency exceeds finite float range") from exc
    if not math.isfinite(result) or result < 0:
        raise ValueError("latency is not a non-negative finite number")
    return result


def analyze(data: dict) -> dict:
    _strict_dict(data, _TOP_KEYS, "latency input")
    events = data["events"]
    if type(events) is not list or not events:
        raise ValueError("events must be a non-empty list")

    # Insertion order is input order even when later frames present first.
    frames = {}
    for index, raw_event in enumerate(events):
        event = _strict_dict(raw_event, _EVENT_KEYS, f"events[{index}]")
        key = (
            _strict_label(event["session"], f"events[{index}].session"),
            _strict_count(event["frame"], f"events[{index}].frame"),
        )
        stage = _strict_label(event["stage"], f"events[{index}].stage")
        timestamp = _milliseconds(event["t_ms"], f"events[{index}].t_ms")
        times = frames.setdefault(key, [])
        if len(times) == len(_STAGES) or stage != _STAGES[len(times)]:
            raise ValueError(f"events[{index}] unexpected {stage!r} for {key!r}")
        if times and timestamp < times[-1]:
            raise ValueError(f"events[{index}] time moved backwards for {key!r}")
        times.append(timestamp)

    totals = []
    to_submit = []
    to_present = []
    for key, times in frames.items():
        if len(times) != len(_STAGES):
            raise ValueError(f"missing {_STAGES[len(times)]} for {key!r}")
        start, submit, present = times
        totals.append(present - start)
        to_submit.append(submit - start)
        to_present.append(present - submit)

    return {
        "times_ms": [_to_number(value) for value in totals],
        "input_to_submit_ms": [_to_number(value) for value in to_submit],
        "submit_to_present_ms": [_to_number(value) for value in to_present],
        "p95_ms": _to_number(percentile(totals, 95)),
        "max_ms": _to_number(max(totals)),
        "passed": True,
    }
