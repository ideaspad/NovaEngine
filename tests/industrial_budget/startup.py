"""BUD-01 local startup latency in milliseconds, measured through visible feedback."""

from common import flag, label, number, rows


def _summary(samples):
    # max keeps the first run in case of a tie.
    worst_id, worst_ms, _ = max(samples, key=lambda item: item[1])
    return {
        "times_ms": [elapsed for _, elapsed, _ in samples],
        "worst_ms": worst_ms,
        "worst_id": worst_id,
        "passed": all(correct and elapsed < 1500 for _, elapsed, correct in samples),
    }


def analyze(data: dict) -> dict:
    runs = rows(data.get("runs"))
    if len(runs) != 20:
        raise ValueError("startup requires exactly 20 independent runs")

    seen = set()
    samples = []
    groups = {}
    host_to_input = []
    input_to_visible = []
    for run in runs:
        run_id = label(run.get("id"))
        if run_id in seen:
            raise ValueError(f"duplicate startup id {run_id!r}")
        seen.add(run_id)
        cache = label(run.get("cache"))
        if cache not in ("cold", "warm"):
            raise ValueError(f"{run_id}: expected cold or warm cache")
        if not flag(run.get("local")) or not flag(run.get("fresh")):
            raise ValueError(f"{run_id}: requires local assets and a fresh instance")

        host = number(run.get("host_ms"))
        first_input = number(run.get("input_ms"))
        visible = number(run.get("visible_ms"))
        if not host <= first_input <= visible:
            raise ValueError(f"{run_id}: expected host_ms <= input_ms <= visible_ms")
        host_to_input.append(first_input - host)
        input_to_visible.append(visible - first_input)
        sample = (run_id, visible - host, flag(run.get("correct")))
        samples.append(sample)
        groups.setdefault(cache, []).append(sample)

    return {
        **_summary(samples),
        "host_to_input_ms": host_to_input,
        "input_to_visible_ms": input_to_visible,
        "by_cache": {
            cache: {"count": len(group), **_summary(group)}
            for cache, group in groups.items()
        },
    }
