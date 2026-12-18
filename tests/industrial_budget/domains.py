"""BUD-02 memory attribution on a single timeline in milliseconds and bytes."""

from common import count, number, rows


_DOMAINS = ("cpu_bytes", "gpu_bytes", "third_party_bytes", "staging_bytes")


def analyze(data: dict) -> dict:
    previous_ms = None
    peak_bytes = -1
    domain_peaks = dict.fromkeys(_DOMAINS, 0)
    for index, sample in enumerate(rows(data.get("samples"))):
        time_ms = number(sample.get("t_ms"))
        if previous_ms is not None and time_ms <= previous_ms:
            raise ValueError(f"samples[{index}].t_ms must increase strictly")
        previous_ms = time_ms

        total = count(sample.get("total_bytes"))
        attributed = 0
        for field in _DOMAINS:
            value = count(sample.get(field))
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
