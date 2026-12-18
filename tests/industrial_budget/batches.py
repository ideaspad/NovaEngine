"""BUD-03: one nonempty pass per frame, with uploads in bytes and allocations in calls."""

from common import count, label, rows


def analyze(data: dict) -> dict:
    total_draw_calls = upload_bytes = allocations = 0
    breaks = {}
    passed = True
    for index, frame in enumerate(rows(data.get("frames"))):
        expected = count(frame.get("expected"))
        drawn = count(frame.get("drawn"))
        due = count(frame.get("steps_due"))
        done = count(frame.get("steps_done"))
        calls = count(frame.get("draw_calls"))
        if not expected or not calls:
            raise ValueError(f"frame {index}: expected and draw_calls must be positive")

        reasons = frame.get("breaks")
        if not isinstance(reasons, dict):
            raise ValueError(f"frame {index}: breaks must be a mapping")
        transitions = 0
        for key, value in reasons.items():
            reason = label(key)
            occurrences = count(value)
            if not occurrences:
                raise ValueError(f"frame {index}: break counts must be positive")
            transitions += occurrences
            breaks[reason] = breaks.get(reason, 0) + occurrences
        # Only transitions between adjacent draws in the same pass count as breaks.
        if transitions != calls - 1:
            raise ValueError(f"frame {index}: break counts must sum to draw_calls - 1")

        total_draw_calls += calls
        upload_bytes += count(frame.get("upload_bytes"))
        allocations += count(frame.get("allocations"))
        if drawn != expected or done != due:
            passed = False

    return {
        "total_draw_calls": total_draw_calls,
        "breaks": breaks,
        "upload_bytes": upload_bytes,
        "allocations": allocations,
        "passed": passed,
    }
