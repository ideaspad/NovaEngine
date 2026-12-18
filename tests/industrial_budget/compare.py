"""BUD-04. Lower values are better. Tolerance and ratio are fractions, not percentages."""

from fractions import Fraction

from common import label, number


def analyze(data: dict) -> dict:
    baseline = data.get("baseline")
    current = data.get("current")
    if not isinstance(baseline, dict) or not isinstance(current, dict):
        raise ValueError("baseline and current must be objects")
    for field in ("device", "tier", "workload", "unit", "metric"):
        if label(baseline.get(field)) != label(current.get(field)):
            raise ValueError(f"baseline and current differ in {field}")

    # Compare decimal sample values exactly, even at an inclusive budget boundary.
    before = Fraction(str(number(baseline.get("value"))))
    after = Fraction(str(number(current.get("value"))))
    limit = Fraction(str(number(data.get("limit"))))
    tolerance = Fraction(str(number(data.get("tolerance"))))
    absolute = after <= limit
    relative = after <= before * (1 + tolerance)
    ratio = None
    if before:
        try:
            ratio = float((after - before) / before)
        except OverflowError as exc:
            raise ValueError("relative change exceeds finite float range") from exc
    return {
        "absolute_passed": absolute,
        "relative_passed": relative,
        "ratio": ratio,
        "passed": absolute and relative,
    }
