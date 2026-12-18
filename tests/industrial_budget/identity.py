"""BUD-04 checks one build and workload. Each metric keeps its declared unit."""

import re

from common import label, number, rows


def analyze(data: dict) -> dict:
    identity = None
    sessions = set()
    units = {}
    seen = set()
    for index, record in enumerate(rows(data.get("records"))):
        digest = label(record.get("artifact_sha256"))
        if not re.fullmatch(r"[0-9a-fA-F]{64}", digest):
            raise ValueError(f"records[{index}] has an invalid artifact_sha256")
        context = tuple(label(record.get(key)) for key in ("device", "tier", "build", "workload"))
        current = (context, digest.lower())
        if identity is None:
            identity = current
        elif current != identity:
            raise ValueError(f"records[{index}] differs from the first environment or artifact")

        session = label(record.get("session"))
        metric = label(record.get("metric"))
        unit = label(record.get("unit"))
        number(record.get("value"))
        if (session, metric) in seen:
            raise ValueError(f"records[{index}] repeats a session and metric")
        if units.setdefault(metric, unit) != unit:
            raise ValueError(f"records[{index}] changes the unit of {metric!r}")
        seen.add((session, metric))
        sessions.add(session)

    return {"sessions": len(sessions), "metrics": len(units), "passed": True}
