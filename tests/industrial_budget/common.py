"""Shared input checks for the offline budget diagnostics."""
import math


def number(x):
    if type(x) not in (int, float) or x < 0 or (type(x) is float and not math.isfinite(x)):
        raise ValueError("expected a non-negative finite number")
    return x


def count(x):
    if type(x) is not int or x < 0:
        raise ValueError("expected a non-negative integer")
    return x


def label(x):
    if not isinstance(x, str) or not x.strip():
        raise ValueError("expected a non-empty string")
    return x


def rows(x):
    if not isinstance(x, list) or not x or not all(isinstance(row, dict) for row in x):
        raise ValueError("expected a non-empty array of objects")
    return x


def flag(x):
    if type(x) is not bool:
        raise ValueError("expected a boolean")
    return x


def percentile(values, p):
    """Nearest rank, with p expressed in percentage points."""
    if type(p) is not int or not 1 <= p <= 100 or not values:
        raise ValueError("expected samples and a percentile in [1, 100]")
    return sorted(values)[(len(values) * p - 1) // 100]
