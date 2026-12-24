"""BUD-04. Lower values are better. Tolerance and ratio are fractions, not percentages."""

from fractions import Fraction
import math
import sys

sys.dont_write_bytecode = True

from common import (
    canonical_fraction,
    canonical_sha256,
    exact_fraction,
    extract_provenance,
    label,
    reject_dishonest_fields,
)

_IDENTITY_FIELDS = ("device", "tier", "workload", "unit", "metric")


def analyze_values(identity: dict, before: Fraction, after: Fraction,
                   limit: Fraction, tolerance: Fraction, *,
                   provenance: dict | None = None) -> dict:
    """Compare exact non-negative rational values with a deterministic digest."""
    if type(identity) is not dict:
        raise ValueError("identity must be an object")
    clean_identity = {field: label(identity.get(field)) for field in _IDENTITY_FIELDS}
    for name, value in (("baseline", before), ("current", after),
                        ("limit", limit), ("tolerance", tolerance)):
        if not isinstance(value, Fraction) or value < 0:
            raise ValueError(f"{name} must be a non-negative Fraction")

    absolute = after <= limit
    relative = after <= before * (1 + tolerance)
    ratio = None
    if before:
        try:
            ratio = float((after - before) / before)
        except OverflowError as exc:
            raise ValueError("relative change exceeds finite float range") from exc
        if not math.isfinite(ratio):
            raise ValueError("relative change exceeds finite float range")

    passed = absolute and relative
    digest_payload = {
        "identity": clean_identity,
        "baseline_value": canonical_fraction(before),
        "current_value": canonical_fraction(after),
        "limit": canonical_fraction(limit),
        "tolerance": canonical_fraction(tolerance),
        "absolute_passed": absolute,
        "relative_passed": relative,
        "passed": passed,
    }
    if provenance:
        digest_payload["provenance"] = dict(sorted(provenance.items()))
    return {
        "absolute_passed": absolute,
        "relative_passed": relative,
        "ratio": ratio,
        "comparison_sha256": canonical_sha256(digest_payload),
        "passed": passed,
    }


def analyze(data: dict) -> dict:
    if type(data) is not dict:
        raise ValueError("expected a JSON object")
    reject_dishonest_fields(data, context="compare")
    if "direction" in data and data["direction"] != "lower_is_better":
        raise ValueError("compare supports lower_is_better only")

    baseline = data.get("baseline")
    current = data.get("current")
    if type(baseline) is not dict or type(current) is not dict:
        raise ValueError("baseline and current must be objects")
    reject_dishonest_fields(baseline, context="baseline")
    reject_dishonest_fields(current, context="current")
    for side_name, side in (("baseline", baseline), ("current", current)):
        if "direction" in side and side["direction"] != "lower_is_better":
            raise ValueError(f"{side_name} supports lower_is_better only")

    base_prov = extract_provenance(baseline, context="baseline")
    curr_prov = extract_provenance(current, context="current")
    if base_prov != curr_prov:
        raise ValueError("baseline and current differ in provenance")

    identity = {}
    for field in _IDENTITY_FIELDS:
        before_label = label(baseline.get(field))
        after_label = label(current.get(field))
        if before_label != after_label:
            raise ValueError(f"baseline and current differ in {field}")
        identity[field] = before_label

    # Compare decimal sample values exactly, even at an inclusive budget boundary.
    before = exact_fraction(baseline.get("value"))
    after = exact_fraction(current.get("value"))
    limit = exact_fraction(data.get("limit"))
    tolerance = exact_fraction(data.get("tolerance"))
    return analyze_values(identity, before, after, limit, tolerance,
                          provenance=base_prov or None)
