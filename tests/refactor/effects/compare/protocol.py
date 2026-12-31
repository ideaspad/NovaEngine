"""Frozen TEST-011-09 comparison. Importing the protocol never starts a run.

Schedules are regenerated for verification, not read from the measured session.
Each call returns fresh records so a caller cannot change a later replay.
"""

# A is the original native CPU system. B is the installed Effects service.
PAIRS = ("AB", "BA", "AB")
ADAPTER = (0x10DE, 0x24C9)
SIZE = (960, 540)
STEP_US = 125_000
# The event takes effect at the end of the first step.
AGES_US = (0, 125_000, 250_000, 375_000, 500_000)
REQUESTED = (12, 0, 0, 0, 0)
LIVE = (12, 12, 12, 12, 0)
DUPLICATE = (False, True, False, False, False)


def quality_runs():
    """Separate readback, deliberate regression, recovery, controls and the rounding probe."""
    return [
        dict(name=name, mode=mode, side=side, target=target)
        for name, mode, side, target in (
            ("base", "quality", "A", "timed"),
            ("candidate", "quality", "B", "timed"),
            ("bad", "bad", "B", "timed"),
            ("restored", "quality", "A", "timed"),
            ("plain-A", "quality", "A", "plain"),
            ("plain-B", "quality", "B", "plain"),
            ("fine-A", "fine", "A", "timed"),
            ("fine-B", "fine", "B", "timed"),
        )
    ]


def require_quality(report):
    """Admit only the matched 125 ms workload, never select a production default."""
    if not isinstance(report, dict):
        raise ValueError("expected a verified quality report")
    for key in ("equivalent", "badRejected", "restored", "plainEquivalent"):
        if report.get(key) is not True:
            raise ValueError(f"cost comparison blocked: {key}")
    # Record the separate 1 ms probe. It never contributes a cost sample.
    if type(report.get("fineDifference")) is not bool:
        raise ValueError("missing fine-step comparison")
    return True


def schedule(profile):
    """Wall-time minima, in seconds. Each measured run begins with fresh players."""
    if profile == "full":
        warmup, regular, steady = 30, 120, 1800
    elif profile == "smoke":
        warmup, regular, steady = 1, 2, 2
    else:
        raise ValueError("expected smoke or full profile")

    runs = []
    for pair, order in enumerate(PAIRS, 1):
        for side in order:
            runs.append(dict(name=f"pair{pair}-{side}", kind="pair", side=side, target="timed",
                             pair=pair, warmup=warmup, seconds=regular))
    for kind, target, seconds in (("control", "plain", regular), ("steady", "timed", steady)):
        for side in ("A", "B"):
            runs.append(dict(name=f"{kind}-{side}", kind=kind, side=side, target=target,
                             pair=0, warmup=warmup, seconds=seconds))
    return runs
