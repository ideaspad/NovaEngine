"""BUD-03 input, submission and actual presentation latencies in milliseconds."""

from common import count, label, number, percentile, rows


def analyze(data: dict) -> dict:
    stages = ("input", "submit", "present")
    # Insertion order is input order even when later frames present first.
    frames = {}
    for index, event in enumerate(rows(data.get("events"))):
        key = (label(event.get("session")), count(event.get("frame")))
        stage = label(event.get("stage"))
        timestamp = number(event.get("t_ms"))
        times = frames.setdefault(key, [])
        if len(times) == len(stages) or stage != stages[len(times)]:
            raise ValueError(f"events[{index}] unexpected {stage!r} for {key!r}")
        if times and timestamp < times[-1]:
            raise ValueError(f"events[{index}] time moved backwards for {key!r}")
        times.append(timestamp)

    totals = []
    to_submit = []
    to_present = []
    for key, times in frames.items():
        if len(times) != len(stages):
            raise ValueError(f"missing {stages[len(times)]} for {key!r}")
        start, submit, present = times
        totals.append(present - start)
        to_submit.append(submit - start)
        to_present.append(present - submit)

    return {
        "times_ms": totals,
        "input_to_submit_ms": to_submit,
        "submit_to_present_ms": to_present,
        "p95_ms": percentile(totals, 95),
        "max_ms": max(totals),
        "passed": True,
    }
