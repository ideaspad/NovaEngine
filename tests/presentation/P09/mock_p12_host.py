"""Test-only mock P12 native effect compiler host CLI for P09 isolated hook verification.

Implements the 3-stage manifest protocol (scan / compile / verify) from
docs/architecture/presentation/effect-cook.md §1 and emits the exact 1,088-byte
NEF1 v1 micro-vector from tests/presentation/contracts/fixtures/nef1_micro_vector_v1.json
for testing P09 without duplicating native VFX simulation semantics in baker.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import struct
import sys

REPO_ROOT = Path(__file__).resolve().parents[3]
FIXTURE_PATH = REPO_ROOT / "tests/presentation/contracts/fixtures/nef1_micro_vector_v1.json"
MOCK_BUILD_DIGEST = "p12-mock-host-v1-" + ("a" * 47)


def _build_nef1_from_p00_fixture() -> bytes:
    """Assemble exact 1,088B NEF1 body from P00 frozen fixture (effect-cook.md §4)."""
    fx = json.loads(FIXTURE_PATH.read_text(encoding="utf-8"))
    hdr = fx["header"]
    sec_dir = fx["sectionDirectory"]
    secs = fx["sections"]

    g_bytes = b"".join(
        struct.pack(
            "<IHBBIIII",
            g["minEmitterId"], g["memberMask"], g["semanticPaths"], g["packagedPaths"],
            g["maxLiveSlots"], g["maxHistoryPoints"], g["maxParentEvents"], g["maxCascadeBirths"],
        )
        for g in secs["G"]
    )
    n_bytes = b"".join(
        struct.pack(
            "<IHBBIIQ6f8I",
            n["emitterId"], n["groupRow"], n["space"], n["featureBits"],
            n["maxParticles"], n["dataReqBits"], n["lifetimeNs"],
            n["size"][0], n["size"][1], n["velocity"][0], n["velocity"][1],
            n["angularVelocity"], n["speedLimit"],
            n["burstSpan"][0], n["burstSpan"][1],
            n["edgeSpan"][0], n["edgeSpan"][1],
            n["keySpan"][0], n["keySpan"][1],
            n["outputSpan"][0], n["outputSpan"][1],
        )
        for n in secs["N"]
    )
    b_bytes = b"".join(
        struct.pack("<QII", b["timeNs"], b["count"], b["declIndex"])
        for b in secs["B"]
    )
    e_bytes = b"".join(
        struct.pack("<HHIfI", e["parentRow"], e["childRow"], e["childBirthCount"], e["inheritVelocity"], e["reserved"])
        for e in secs["E"]
    )
    k_bytes = b"".join(struct.pack("<ff", k[0], k[1]) for k in secs["K"])
    o_bytes = b"".join(
        struct.pack(
            "<HBBiHHiIIHHI",
            o["nodeRow"], o["kind"], o["canvas"], o["order"],
            o["materialDepRow"], o["textureDepRow"], o["historyRow"],
            o["variantSpan"][0], o["variantSpan"][1],
            o["sortRule"], o["paramSource"], o["packagedPaths"],
        )
        for o in secs["O"]
    )
    h_bytes = b"".join(
        struct.pack("<IIQff", h["capacity"], h["flags"], h["lifetimeNs"], h["spacing"], h["width"])
        for h in secs["H"]
    )
    d_bytes = b"".join(
        struct.pack("<QIHH", int(d["guidHex"], 16), d["variant"], d["kind"], d["reserved"])
        for d in secs["D"]
    )
    v_bytes = b"".join(
        struct.pack(
            "<HBBI32s",
            v["outputRow"], v["pathBit"], 0, v["layoutId"],
            hashlib.sha256(v["testDigestInput"].encode("ascii")).digest(),
        )
        for v in secs["V"]
    )

    sec_pairs = []
    for key in ("G", "N", "B", "E", "K", "O", "H", "D", "V"):
        sec_pairs.extend(sec_dir[key])

    header = struct.pack(
        "<4sHHIHBBQQIHBB6I18IQ",
        b"NEF1", hdr["bodyVersion"], hdr["headerBytes"], hdr["bodyTotalBytes"],
        hdr["sourceSchema"], hdr["qualityTier"], hdr["clock"],
        int(hdr["guidHex"], 16), hdr["defaultSeed"],
        hdr["variant"], hdr["stepHz"], hdr["mode"], hdr["recovery"],
        hdr["featureBits"], hdr["maxLiveSlots"], hdr["maxHistoryPoints"],
        hdr["maxParentEventsPerStep"], hdr["maxCascadeBirthsPerStep"], hdr["reserved0"],
        *sec_pairs,
        hdr["reservedTailU64"],
    )
    body = header + g_bytes + n_bytes + b_bytes + e_bytes + k_bytes + o_bytes + h_bytes + d_bytes + v_bytes
    assert len(body) == 1088, f"expected 1088, got {len(body)}"
    return body


def _write_resp(path: Path, payload: dict) -> None:
    path.write_text(json.dumps(payload, sort_keys=True) + "\n", encoding="utf-8")


def main() -> int:
    if len(sys.argv) != 3:
        sys.stderr.write("usage: mock_p12_host.py <scan|compile|verify> <request.json>\n")
        return 2
    action, req_arg = sys.argv[1], sys.argv[2]
    req_path = Path(req_arg)
    workdir = req_path.parent
    req = json.loads(req_path.read_text(encoding="utf-8"))
    resp_path = workdir / req["responsePath"]
    build_digest = os.environ.get("MOCK_P12_BUILD_DIGEST", MOCK_BUILD_DIGEST)
    inject = os.environ.get("MOCK_P12_INJECT", "")

    # Optional log file for tests verifying invocation count (e.g., verify called on cache hit).
    log_file = os.environ.get("MOCK_P12_LOG")
    if log_file:
        with open(log_file, "a", encoding="utf-8") as fh:
            fh.write(f"{action}\n")

    if action == "scan":
        src_entry = req["inputs"][0]
        raw = (workdir / src_entry["path"]).read_bytes()
        src_sha = hashlib.sha256(raw).hexdigest()
        text = raw.decode("utf-8")
        try:
            doc = json.loads(text)
        except ValueError as exc:
            _write_resp(resp_path, {
                "protocolVersion": req["protocolVersion"],
                "compilerBuildDigest": build_digest,
                "ok": False,
                "inputSha256": src_sha,
                "diagnostics": [{"stage": "scan", "code": "invalid_json", "reason": str(exc)}],
            })
            return 1

        # Reject invalid parent source (e.g. parent ID 99 per effect-cook.md §5).
        emitter_ids = {em.get("emitterId") for em in doc.get("emitters", [])}
        for idx, em in enumerate(doc.get("emitters", [])):
            od = em.get("onDeath")
            if isinstance(od, dict) and od.get("source") not in emitter_ids:
                field_path = f"/emitters/{idx}/onDeath/source"
                byte_off = raw.find(b'"source"')
                _write_resp(resp_path, {
                    "protocolVersion": req["protocolVersion"],
                    "compilerBuildDigest": build_digest,
                    "ok": False,
                    "inputSha256": src_sha,
                    "diagnostics": [{
                        "stage": "scan",
                        "code": "missing_parent_emitter",
                        "guid": doc.get("assetGuid", ""),
                        "emitterId": em.get("emitterId"),
                        "fieldPath": field_path,
                        "value": od.get("source"),
                        "byteOffset": max(0, byte_off),
                    }],
                })
                return 1

        deps = []
        seen = set()
        for e_idx, em in enumerate(doc.get("emitters", [])):
            for o_idx, out in enumerate(em.get("outputs", [])):
                for role, kind in (("material", 5), ("texture", 1)):
                    g = out.get(role)
                    if g and (g, kind) not in seen:
                        seen.add((g, kind))
                        needle = g.encode("ascii")
                        deps.append({
                            "guid": g,
                            "variant": 0,
                            "kind": kind,
                            "usage": role,
                            "fieldPath": f"/emitters/{e_idx}/outputs/{o_idx}/{role}",
                            "byteOffset": max(0, raw.find(needle)),
                        })

        _write_resp(resp_path, {
            "protocolVersion": req["protocolVersion"],
            "compilerBuildDigest": build_digest,
            "ok": True,
            "inputSha256": src_sha,
            "dependencies": deps,
            "diagnostics": [],
        })
        return 0

    if action == "compile":
        src_entry = req["inputs"][0]
        raw = (workdir / src_entry["path"]).read_bytes()
        src_sha = hashlib.sha256(raw).hexdigest()

        if inject == "path_escape":
            _write_resp(resp_path, {
                "protocolVersion": req["protocolVersion"],
                "compilerBuildDigest": build_digest,
                "ok": True,
                "inputSha256": src_sha,
                "output": {"path": "../escape.nef1", "bytes": 4, "sha256": "0" * 64},
                "diagnostics": [],
            })
            return 0

        body = bytearray(_build_nef1_from_p00_fixture())
        if inject == "corrupt_v_count":
            struct.pack_into("<I", body, 132, 6)
        elif inject == "corrupt_o3_v_span":
            struct.pack_into("<I", body, 752, 5)
        elif inject == "drop_last_dep":
            # Mutate last dependency GUID in D section so compile deps != scan deps.
            d_off = 792 + 5 * 16
            struct.pack_into("<Q", body, d_off, 0xAB00000000000299)

        out_dir = workdir / "outputs"
        out_dir.mkdir(exist_ok=True)
        out_file = out_dir / "effect.nef1"
        out_bytes = bytes(body)
        out_file.write_bytes(out_bytes)
        _write_resp(resp_path, {
            "protocolVersion": req["protocolVersion"],
            "compilerBuildDigest": build_digest,
            "ok": True,
            "inputSha256": src_sha,
            "output": {
                "path": "outputs/effect.nef1",
                "bytes": len(out_bytes),
                "sha256": hashlib.sha256(out_bytes).hexdigest(),
            },
            "excludedCandidates": [
                {"group": 1, "pathBit": 2, "reason": "death_inheritance_excludes_analytic"},
                {"group": 2, "pathBit": 2, "reason": "trail_history_excludes_analytic"},
            ],
            "diagnostics": [],
        })
        return 0

    if action == "verify":
        cat_bytes = (workdir / req["inputs"][0]["path"]).read_bytes()
        pay_bytes = (workdir / req["inputs"][1]["path"]).read_bytes()
        if inject == "verify_fail":
            _write_resp(resp_path, {
                "protocolVersion": req["protocolVersion"],
                "compilerBuildDigest": build_digest,
                "ok": False,
                "catalogSha256": hashlib.sha256(cat_bytes).hexdigest(),
                "payloadSha256": hashlib.sha256(pay_bytes).hexdigest(),
                "diagnostics": [{"stage": "verify", "code": "injected_readback_failure"}],
            })
            return 1
        _write_resp(resp_path, {
            "protocolVersion": req["protocolVersion"],
            "compilerBuildDigest": build_digest,
            "ok": True,
            "catalogSha256": hashlib.sha256(cat_bytes).hexdigest(),
            "payloadSha256": hashlib.sha256(pay_bytes).hexdigest(),
            "diagnostics": [],
        })
        return 0

    sys.stderr.write(f"unknown action: {action}\n")
    return 2


if __name__ == "__main__":
    sys.exit(main())
