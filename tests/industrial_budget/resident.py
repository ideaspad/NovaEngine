"""BUD-02 host resident deltas in bytes, sampled on a millisecond timeline."""

from fractions import Fraction

from common import count, label, number, rows


def analyze(data: dict) -> dict:
    baseline = count(data.get("baseline_bytes"))
    peaks = {}
    previous = None
    empty_start = None
    observed_empty = False
    for index, sample in enumerate(rows(data.get("samples"))):
        t = number(sample.get("t_ms"))
        if previous is not None and t <= previous:
            raise ValueError(f"samples[{index}].t_ms must increase strictly")
        previous = t

        phase = label(sample.get("phase"))
        if phase == "empty":
            if empty_start is None:
                empty_start = Fraction(str(t))
            # Decimal input times such as 2768.02 and 32768.02 span exactly 30 s.
            if not observed_empty and Fraction(str(t)) - empty_start >= 30_000:
                observed_empty = True
        elif phase == "game":
            empty_start = None
        else:
            raise ValueError(f"samples[{index}].phase must be empty or game")

        # Keep the earliest peak even if every sample is below the baseline.
        delta = count(sample.get("resident_bytes")) - baseline
        if phase not in peaks or delta > peaks[phase][0]:
            peaks[phase] = (delta, t)

    if not observed_empty or "game" not in peaks:
        raise ValueError("need 30 continuous seconds of empty samples and a game sample")
    empty, empty_time = peaks["empty"]
    game, game_time = peaks["game"]
    return {
        "empty_peak_bytes": empty,
        "empty_peak_time_ms": empty_time,
        "game_peak_bytes": game,
        "game_peak_time_ms": game_time,
        "passed": empty < 40_000_000 and game < 220_000_000,
    }
