"""RFCORE-03. Validate eight warm CPU sample streams and compare them to the mirror."""

_MODES = ("direct", "native", "mixed", "mirror")
_COUNTS = (3, 128)
_FRAMES = 120
_PHASES = ("frame", "play", "sync", "submit")
_COUNTERS = ("calls", "batches", "copiedBytes")
_RESOURCES = ("entities", "records", "draws", "readers", "cpuBytes")
_MAX_QPC = (1 << 63) - 1
_MAX_COUNTER = (1 << 64) - 1


def _integer(value, label, minimum=0, maximum=_MAX_COUNTER):
    if type(value) is not int or not minimum <= value <= maximum:
        raise ValueError(f"{label}: expected integer in [{minimum}, {maximum}], got {value!r}")


def _check_sample(row, mode, count, frame, first):
    where = f"{mode}/{count} frame {frame}"
    for field in ("frame", "tokenFrame", "state", "threadCycles", *_COUNTERS, *_RESOURCES):
        _integer(row.get(field), f"{where} {field}")
    for phase in _PHASES:
        _integer(row.get(phase + "Ticks"), f"{where} {phase}Ticks", 1 if phase == "frame" else 0, _MAX_QPC)

    entities = {"direct": 0, "native": count, "mixed": count - (count + 1) // 3, "mirror": count}[mode]
    readers = {"direct": 2, "native": count + 1, "mixed": entities + 2, "mirror": 2}[mode]
    # Absolute counters include warm-up. Only simulation advances the game,
    # even though one extra presentation token was spent on recovery.
    expected = {
        "frame": frame, "tokenFrame": frame + 1, "state": frame, "batches": frame, "calls": 2 * frame,
        "copiedBytes": (8 + 2 + 10 * count) * 4 * frame,
        "entities": entities, "records": count, "draws": 1, "readers": readers,
    }
    if mode == "direct":
        expected["syncTicks"] = 0
    for field, value in expected.items():
        if row[field] != value:
            raise ValueError(f"{where} {field}: expected {value}, got {row[field]}")
    if not row["cpuBytes"] or row["cpuBytes"] != first["cpuBytes"]:
        raise ValueError(f"{where}: cpuBytes must stay positive and constant within a run")
    if row["playTicks"] + row["syncTicks"] + row["submitTicks"] > row["frameTicks"]:
        raise ValueError(f"{where}: measured phases exceed frameTicks")


def _ranks(values):
    ordered = sorted(values)
    return {name: ordered[(len(ordered) * percentile - 1) // 100]
            for name, percentile in (("p50", 50), ("p95", 95), ("max", 100))}


def _summary(samples):
    last = samples[-1]
    # Absolute counters were checked on every row. Exclude warm-up and
    # include all 120 measured updates, including the first one.
    per_frame = {key: last[key] // last["frame"] for key in _COUNTERS}
    return {
        "timingTicks": {phase: _ranks(row[phase + "Ticks"] for row in samples) for phase in _PHASES},
        "threadCycles": _ranks(row["threadCycles"] for row in samples),
        "perFrame": per_frame,
        "sampleTotals": {key: value * len(samples) for key, value in per_frame.items()},
        **{key: last[key] for key in _RESOURCES},
    }


def _difference(run, mirror):
    return {key: _difference(value, mirror[key]) if isinstance(value, dict) else value - mirror[key]
            for key, value in run.items()}


def _report(summary, frequency):
    result = summary.copy()
    result["timingUs"] = {
        phase: {rank: ticks * 1_000_000 / frequency for rank, ticks in ranks.items()}
        for phase, ranks in result.pop("timingTicks").items()
    }
    return result


def analyze(rows: list[dict], frequency: int) -> dict:
    """Raise ValueError on missing, reordered or incomparable frame samples."""
    _integer(frequency, "QPC frequency", 1, _MAX_QPC)
    groups = {(count, mode): [] for count in _COUNTS for mode in _MODES}
    if type(rows) is not list or len(rows) != len(groups) * _FRAMES:
        raise ValueError(f"expected {len(groups)} runs of {_FRAMES} frames")
    if not all(type(row) is dict for row in rows):
        raise ValueError("each sample must be a dictionary")
    first = rows[0].get("frame")
    _integer(first, "first frame", 1)
    for index, row in enumerate(rows):
        mode, count = row.get("mode"), row.get("count")
        if type(mode) is not str or type(count) is not int or (count, mode) not in groups:
            raise ValueError(f"row {index}: unknown mode/count {mode!r}/{count!r}")
        group = groups[count, mode]
        _check_sample(row, mode, count, first + len(group), group[0] if group else row)
        group.append(row)
    runs = {}
    for count in _COUNTS:
        summaries = {}
        for mode in _MODES:
            group = groups[count, mode]
            if len(group) != _FRAMES:
                raise ValueError(f"{mode}/{count}: expected {_FRAMES} frames, got {len(group)}")
            summaries[mode] = _summary(group)
        runs[str(count)] = {}
        for mode, summary in summaries.items():
            # Subtract independent ranks in ticks before converting to us.
            delta = _difference(summary, summaries["mirror"])
            runs[str(count)][mode] = {**_report(summary, frequency), "deltaVsMirror": _report(delta, frequency)}
    return {
        "frequency": frequency, "framesPerRun": _FRAMES, "firstFrame": first, "lastFrame": first + _FRAMES - 1,
        "scope": "Warm CPU samples using QPC. No GPU duration or steady-state frame rate inferred.",
        "percentiles": "Nearest rank. Deltas subtract mirror statistics at the same count.",
        "runs": runs,
    }
