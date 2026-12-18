"""BUD-03 single-thread CPU time from input to final submit, in milliseconds."""

from decimal import Decimal

from common import number, percentile, rows


def _milliseconds(value):
    # Preserve decimal timestamps at the strict 8 ms boundary.
    return Decimal(str(number(value)))


def _frame_time(frame: dict) -> Decimal:
    start = _milliseconds(frame.get("input_ms"))
    submit = _milliseconds(frame.get("submit_ms"))
    if submit < start:
        raise ValueError("submit_ms precedes input_ms")

    waits = frame.get("waits")
    if not isinstance(waits, list):
        raise ValueError("waits must be a list")
    intervals = []
    for wait in waits:
        if not isinstance(wait, dict):
            raise ValueError("invalid wait interval")
        left = _milliseconds(wait.get("start_ms"))
        right = _milliseconds(wait.get("end_ms"))
        if not start <= left <= right <= submit:
            raise ValueError("wait interval reversed or outside frame")
        intervals.append((left, right))

    # Sum uncovered gaps so nested and overlapping waits are excluded once.
    cursor = start
    active = Decimal(0)
    for left, right in sorted(intervals):
        if left > cursor:
            active += left - cursor
        cursor = max(cursor, right)
    return active + (submit - cursor)


def analyze(data: dict) -> dict:
    times = []
    over_limit = []
    for index, frame in enumerate(rows(data.get("frames"))):
        duration = _frame_time(frame)
        if duration >= 8:
            over_limit.append(index)
        times.append(int(duration) if duration == duration.to_integral_value() else number(float(duration)))
    return {
        "times_ms": times,
        "max_ms": max(times),
        "p95_ms": percentile(times, 95),
        "over_limit_indices": over_limit,
        "passed": not over_limit,
    }
