"""BUD-03 single-thread CPU time from input to final submit, in milliseconds."""

from fractions import Fraction
import math

from common import percentile

_MAX_INT64 = (1 << 63) - 1
_LIMIT_MS = Fraction(8)
_TOP_KEYS = frozenset({"frames"})
_FRAME_KEYS = frozenset({"input_ms", "submit_ms", "waits"})
_WAIT_KEYS = frozenset({"start_ms", "end_ms"})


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


def _to_number(value: Fraction) -> int | float:
    if value.denominator == 1:
        result = value.numerator
        if result < 0 or result > _MAX_INT64:
            raise ValueError("CPU duration exceeds maximum int64 range")
        return result
    if value < 0 or value > _MAX_INT64:
        raise ValueError("CPU duration exceeds maximum int64 range")
    try:
        result = float(value)
    except OverflowError as exc:
        raise ValueError("CPU duration exceeds finite float range") from exc
    if not math.isfinite(result) or result < 0:
        raise ValueError("CPU duration is not a non-negative finite number")
    return result


def _frame_time(raw_frame: dict, index: int) -> Fraction:
    frame = _strict_dict(raw_frame, _FRAME_KEYS, f"frame {index}")
    start = _milliseconds(frame["input_ms"], f"frame {index}.input_ms")
    submit = _milliseconds(frame["submit_ms"], f"frame {index}.submit_ms")
    if submit < start:
        raise ValueError("submit_ms precedes input_ms")

    waits = frame["waits"]
    if type(waits) is not list:
        raise ValueError("waits must be a list")
    intervals = []
    for wait_index, raw_wait in enumerate(waits):
        wait = _strict_dict(raw_wait, _WAIT_KEYS, f"frame {index}.waits[{wait_index}]")
        left = _milliseconds(wait["start_ms"], f"frame {index}.waits[{wait_index}].start_ms")
        right = _milliseconds(wait["end_ms"], f"frame {index}.waits[{wait_index}].end_ms")
        if not start <= left <= right <= submit:
            raise ValueError("wait interval reversed or outside frame")
        intervals.append((left, right))

    # Sum uncovered gaps so nested and overlapping waits are excluded once.
    cursor = start
    active = Fraction(0)
    for left, right in sorted(intervals):
        if left > cursor:
            active += left - cursor
        if right > cursor:
            cursor = right
    return active + (submit - cursor)


def analyze(data: dict) -> dict:
    _strict_dict(data, _TOP_KEYS, "cpu input")
    frames = data["frames"]
    if type(frames) is not list or not frames:
        raise ValueError("frames must be a non-empty list")

    durations = []
    over_limit = []
    for index, frame in enumerate(frames):
        duration = _frame_time(frame, index)
        if duration >= _LIMIT_MS:
            over_limit.append(index)
        durations.append(duration)
    return {
        "times_ms": [_to_number(duration) for duration in durations],
        "max_ms": _to_number(max(durations)),
        "p95_ms": _to_number(percentile(durations, 95)),
        "over_limit_indices": over_limit,
        "passed": not over_limit,
    }
