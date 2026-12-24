"""BUD-02 memory attribution on a single timeline in milliseconds and bytes."""

import math
import sys

from common import count, number, rows

sys.dont_write_bytecode = True

_DOMAINS = ("cpu_bytes", "gpu_bytes", "third_party_bytes", "staging_bytes")
_TOP_KEYS = frozenset(("samples",))
_SAMPLE_KEYS = frozenset(("t_ms", "total_bytes", *_DOMAINS))
_MAX_U64 = (1 << 64) - 1
_F64_U64_LIMIT = float(1 << 64)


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
        raise ValueError("expected a JSON object containing only 'samples'")
    raw_samples = data["samples"]
    if type(raw_samples) is not list:
        raise ValueError("samples must be a non-empty list")

    previous_ms = None
    peak_bytes = -1
    domain_peaks = dict.fromkeys(_DOMAINS, 0)
    for index, sample in enumerate(rows(raw_samples)):
        if type(sample) is not dict or set(sample) != _SAMPLE_KEYS:
            raise ValueError(f"samples[{index}] must contain exact memory domain schema keys")
        time_ms = _timestamp(sample["t_ms"], f"samples[{index}].t_ms")
        if previous_ms is not None and time_ms <= previous_ms:
            raise ValueError(f"samples[{index}].t_ms must increase strictly")
        previous_ms = time_ms

        total = _u64(sample["total_bytes"], f"samples[{index}].total_bytes")
        attributed = 0
        for field in _DOMAINS:
            value = _u64(sample[field], f"samples[{index}].{field}")
            attributed += value
            domain_peaks[field] = max(domain_peaks[field], value)
        if attributed > total:
            raise ValueError(f"samples[{index}] domain sum exceeds total_bytes")

        # Only simultaneous measurements can explain the first total peak.
        if total > peak_bytes:
            peak_bytes = total
            peak_time_ms = time_ms
            unattributed_bytes = total - attributed

    return {
        "peak_bytes": peak_bytes,
        "peak_time_ms": peak_time_ms,
        "unattributed_bytes": unattributed_bytes,
        "domain_peaks_bytes": domain_peaks,
        "passed": True,
    }
