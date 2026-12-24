"""BUD-04 checks one build and workload. Each metric keeps its declared unit."""

import re
import sys

sys.dont_write_bytecode = True

from common import (
    canonical_fraction,
    canonical_sha256,
    exact_fraction,
    extract_provenance,
    label,
    reject_dishonest_fields,
    rows,
)

_HEX64_RE = re.compile(r"\A[0-9a-fA-F]{64}\Z", re.ASCII)
_FROZEN_FIELDS = ("device", "tier", "build", "workload")


def analyze(data: dict) -> dict:
    if type(data) is not dict:
        raise ValueError("expected a JSON object")
    reject_dishonest_fields(data, context="identity")

    identity = None
    identity_obj = None
    sessions = set()
    units = {}
    seen = set()
    normalized_records = []
    for index, record in enumerate(rows(data.get("records"))):
        ctx = f"records[{index}]"
        reject_dishonest_fields(record, context=ctx)
        provenance = extract_provenance(record, context=ctx)
        digest = label(record.get("artifact_sha256"))
        if not _HEX64_RE.fullmatch(digest):
            raise ValueError(f"{ctx} has an invalid artifact_sha256")
        digest_lower = digest.lower()
        context_map = {key: label(record.get(key)) for key in _FROZEN_FIELDS}
        prov_tuple = tuple(sorted(provenance.items()))
        current = (tuple(context_map[key] for key in _FROZEN_FIELDS), digest_lower, prov_tuple)
        if identity is None:
            identity = current
            identity_obj = {**context_map, "artifact_sha256": digest_lower}
            if provenance:
                identity_obj["provenance"] = dict(prov_tuple)
        elif current != identity:
            raise ValueError(f"{ctx} differs from the first environment or artifact")

        session = label(record.get("session"))
        metric = label(record.get("metric"))
        unit = label(record.get("unit"))
        value_frac = exact_fraction(record.get("value"))
        if (session, metric) in seen:
            raise ValueError(f"{ctx} repeats a session and metric")
        if units.setdefault(metric, unit) != unit:
            raise ValueError(f"{ctx} changes the unit of {metric!r}")
        seen.add((session, metric))
        sessions.add(session)
        normalized_records.append((session, metric, unit, canonical_fraction(value_frac)))

    normalized_records.sort()
    identity_sha256 = canonical_sha256(identity_obj)
    records_sha256 = canonical_sha256({
        "identity": identity_obj,
        "records": [
            {"session": s, "metric": m, "unit": u, "value": v}
            for s, m, u, v in normalized_records
        ],
    })
    return {
        "sessions": len(sessions),
        "metrics": len(units),
        "identity_sha256": identity_sha256,
        "records_sha256": records_sha256,
        "passed": True,
    }
