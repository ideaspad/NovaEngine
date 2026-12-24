"""BUD-03: one nonempty pass per frame, with uploads in bytes and allocations in calls."""

_MAX_INT64 = (1 << 63) - 1
_TOP_KEYS = frozenset({"frames"})
_FRAME_KEYS = frozenset({
    "expected", "drawn", "steps_due", "steps_done",
    "draw_calls", "breaks", "upload_bytes", "allocations",
})


def _strict_dict(value, expected_keys: frozenset[str], context: str) -> dict:
    if type(value) is not dict:
        raise ValueError(f"{context} must be a JSON object")
    keys = set(value.keys())
    if keys != expected_keys:
        missing = sorted(expected_keys - keys)
        extra = sorted(repr(key) for key in keys - expected_keys)
        parts = []
        if missing:
            parts.append(f"missing keys {missing}")
        if extra:
            parts.append(f"unexpected keys {extra}")
        raise ValueError(f"{context}: {'; '.join(parts)}")
    return value


def _strict_count(value, name: str) -> int:
    if type(value) is not int or value < 0 or value > _MAX_INT64:
        raise ValueError(f"{name}: expected integer in [0, {_MAX_INT64}]")
    return value


def _add_checked(total: int, delta: int, name: str) -> int:
    updated = total + delta
    if updated > _MAX_INT64:
        raise ValueError(f"{name}: exceeds maximum int64 range")
    return updated


def _strict_label(value, name: str) -> str:
    if (type(value) is not str or not value or value != value.strip()
            or any(ord(ch) < 32 or ord(ch) == 127 for ch in value)):
        raise ValueError(f"{name}: expected a clean non-empty string")
    return value


def analyze(data: dict) -> dict:
    _strict_dict(data, _TOP_KEYS, "batches input")
    frames = data["frames"]
    if type(frames) is not list or not frames:
        raise ValueError("frames must be a non-empty list")

    total_draw_calls = upload_bytes = allocations = 0
    breaks = {}
    passed = True
    for index, raw_frame in enumerate(frames):
        frame = _strict_dict(raw_frame, _FRAME_KEYS, f"frame {index}")
        expected = _strict_count(frame["expected"], f"frame {index}.expected")
        drawn = _strict_count(frame["drawn"], f"frame {index}.drawn")
        due = _strict_count(frame["steps_due"], f"frame {index}.steps_due")
        done = _strict_count(frame["steps_done"], f"frame {index}.steps_done")
        calls = _strict_count(frame["draw_calls"], f"frame {index}.draw_calls")
        if not expected or not calls:
            raise ValueError(f"frame {index}: expected and draw_calls must be positive")

        reasons = frame["breaks"]
        if type(reasons) is not dict:
            raise ValueError(f"frame {index}: breaks must be a mapping")
        transitions = 0
        for key, value in reasons.items():
            reason = _strict_label(key, f"frame {index}.breaks key")
            occurrences = _strict_count(value, f"frame {index}.breaks[{reason!r}]")
            if not occurrences:
                raise ValueError(f"frame {index}: break counts must be positive")
            transitions = _add_checked(transitions, occurrences, f"frame {index}.breaks")
            breaks[reason] = _add_checked(
                breaks.get(reason, 0), occurrences, f"breaks[{reason!r}]"
            )
        # Only transitions between adjacent draws in the same pass count as breaks.
        if transitions != calls - 1:
            raise ValueError(f"frame {index}: break counts must sum to draw_calls - 1")

        total_draw_calls = _add_checked(total_draw_calls, calls, "total_draw_calls")
        upload_bytes = _add_checked(
            upload_bytes,
            _strict_count(frame["upload_bytes"], f"frame {index}.upload_bytes"),
            "upload_bytes",
        )
        allocations = _add_checked(
            allocations,
            _strict_count(frame["allocations"], f"frame {index}.allocations"),
            "allocations",
        )
        if drawn != expected or done != due:
            passed = False

    return {
        "total_draw_calls": total_draw_calls,
        "breaks": dict(sorted(breaks.items())),
        "upload_bytes": upload_bytes,
        "allocations": allocations,
        "passed": passed,
    }
