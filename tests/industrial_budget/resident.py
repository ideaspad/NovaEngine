"""BUD-02 host resident deltas in bytes, sampled on a millisecond timeline."""

from fractions import Fraction
import math
import sys

from common import count, number, rows

sys.dont_write_bytecode = True

_TOP_KEYS = frozenset(("baseline_bytes", "samples"))
_SAMPLE_KEYS = frozenset(("t_ms", "phase", "resident_bytes"))
_PHASES = frozenset(("empty", "game"))
_MAX_U64 = (1 << 64) - 1
_F64_U64_LIMIT = float(1 << 64)
_EMPTY_WINDOW_MS = 30_000
_EMPTY_LIMIT_BYTES = 40_000_000
_GAME_LIMIT_BYTES = 220_000_000


def _u64(value, field: str) -> int:
    parsed = count(value)
    if parsed > _MAX_U64:
        raise ValueError(f"{field} exceeds uint64 range")
    return parsed


def _timestamp(value, field: str):
    parsed = number(value)
    if type(parsed) is float:
        if math.copysign(1.0, parsed) < 0.0 or parsed >= _F64_U64_LIMIT:
            raise ValueError(f"{field} must be a non-negative finite uint64-bounded timestamp")
    elif parsed > _MAX_U64:
        raise ValueError(f"{field} exceeds uint64 range")
    return parsed


def analyze(data: dict) -> dict:
    if type(data) is not dict or set(data) != _TOP_KEYS:
        raise ValueError("expected a JSON object containing only 'baseline_bytes' and 'samples'")
    baseline = _u64(data["baseline_bytes"], "baseline_bytes")
    raw_samples = data["samples"]
    if type(raw_samples) is not list:
        raise ValueError("samples must be a non-empty list")

    peaks = {}
    previous = None
    empty_start = None
    observed_empty = False
    for index, sample in enumerate(rows(raw_samples)):
        if type(sample) is not dict or set(sample) != _SAMPLE_KEYS:
            raise ValueError(f"samples[{index}] must contain exact resident sample schema keys")
        t = _timestamp(sample["t_ms"], f"samples[{index}].t_ms")
        if previous is not None and t <= previous:
            raise ValueError(f"samples[{index}].t_ms must increase strictly")
        previous = t

        phase = sample["phase"]
        if type(phase) is not str or phase not in _PHASES:
            raise ValueError(f"samples[{index}].phase must be empty or game")
        if phase == "empty":
            t_exact = Fraction(str(t))
            if empty_start is None:
                empty_start = t_exact
            # Decimal input times such as 2768.02 and 32768.02 span exactly 30 s.
            if not observed_empty and t_exact - empty_start >= _EMPTY_WINDOW_MS:
                observed_empty = True
        else:
            empty_start = None

        # Keep the earliest peak even if every sample is below the baseline.
        delta = _u64(sample["resident_bytes"], f"samples[{index}].resident_bytes") - baseline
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
        "passed": empty < _EMPTY_LIMIT_BYTES and game < _GAME_LIMIT_BYTES,
    }
