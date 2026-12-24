#!/usr/bin/env python3
"""Deterministic P00.a / P00.b contract fixture validator and SHA-256 manifest generator.

Validates all frozen fixtures and specs under tests/presentation/contracts/,
independently reconstructs canonical binary vectors (NPAC, NEF1, SPN1) and
verifies their cryptographic SHA-256 digests, runs reference numerical
simulations for V00-V17 & VFX_ACCEPTANCE, verifies negative-control rejections,
and writes an out-of-tree verification report.
"""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

import argparse
from decimal import Decimal
import hashlib
import json
import math
import os
from pathlib import Path
import struct
from typing import Any


CONTRACTS_DIR = Path(__file__).resolve().parent
REPO_ROOT = CONTRACTS_DIR.parents[2]

EXPECTED_CONTRACT_JSON_FILES = (
    "fixtures/catalog_effect_7entry_v1.json",
    "fixtures/catalog_empty.json",
    "fixtures/catalog_two_textures_v1.json",
    "fixtures/effect_four_node_v2.json",
    "fixtures/effect_group_20_30_v2.json",
    "fixtures/effect_node_40_trail_v2.json",
    "fixtures/effect_single_node_v2.json",
    "fixtures/malformed_inputs.json",
    "fixtures/nef1_micro_vector_v1.json",
    "fixtures/retired_animation_fields.json",
    "fixtures/shader_layouts_and_mismatch.json",
    "fixtures/spine_gate_v1.json",
    "specs/capacities_and_budgets.json",
    "specs/coordinates_and_colorspace.json",
    "specs/tolerances_and_acceptance.json",
    "specs/vfx_reference_trajectory.json",
)


def require(condition: bool, label: str) -> None:
    if not condition:
        raise AssertionError(f"contract check failed: {label}")


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def canonical_json_bytes(obj: Any) -> bytes:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode("utf-8")


def load_strict_json_text(text: str, label: str) -> Any:
    def _reject_dup(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        out: dict[str, Any] = {}
        for k, v in pairs:
            if k in out:
                raise ValueError(f"{label}: duplicate JSON key '{k}'")
            out[k] = v
        return out

    def _reject_non_finite(token: str) -> Any:
        raise ValueError(f"{label}: non-finite numeric constant '{token}'")

    return json.loads(text, object_pairs_hook=_reject_dup, parse_constant=_reject_non_finite)


def load_strict_json(path: Path) -> Any:
    raw = path.read_bytes()
    if raw.startswith(b"\xef\xbb\xbf"):
        raise ValueError(f"{path}: UTF-8 BOM is forbidden")
    return load_strict_json_text(raw.decode("utf-8"), str(path.relative_to(CONTRACTS_DIR)))


def assert_close(actual: float, expected: float, tol: float, label: str) -> None:
    if not (math.isfinite(actual) and math.isfinite(expected)):
        raise AssertionError(f"{label}: non-finite value actual={actual}, expected={expected}")
    if abs(actual - expected) > tol:
        raise AssertionError(f"{label}: actual={actual} != expected={expected} (tol={tol})")


def assert_eq(actual: Any, expected: Any, label: str) -> None:
    if actual != expected:
        raise AssertionError(f"{label}: actual={actual!r} != expected={expected!r}")


# ---------------------------------------------------------------------------
# Binary vector builders (NPAC v1, NEF1 v1, SPN1 v1)
# ---------------------------------------------------------------------------


def build_npac_v1(
    records: list[dict[str, Any]],
    edges: list[int],
    roots: list[int],
    feature_flags: int = 0,
) -> bytes:
    header = struct.pack(
        "<4sHH6I",
        b"NPAC",
        1,
        0,
        feature_flags,
        len(records),
        len(edges),
        len(roots),
        0,
        0,
    )
    require(len(header) == 32, "npac.header_len_32")
    chunks = [header]
    for rec in records:
        guid_u64 = int(rec["guidHex"], 16)
        payload_sha = bytes.fromhex(rec["payloadSha256"])
        require(len(payload_sha) == 32, "npac.payload_sha_len_32")
        row = struct.pack(
            "<QIHHQQIIII32s",
            guid_u64,
            rec["variant"],
            rec["kind"],
            rec["bodyVersion"],
            rec["contentVersion"],
            rec["payloadOffset"],
            rec["payloadBytes"],
            rec["edgeStart"],
            rec["edgeCount"],
            rec.get("reserved", 0),
            payload_sha,
        )
        require(len(row) == 80, "npac.row_len_80")
        chunks.append(row)
    for edge in edges:
        chunks.append(struct.pack("<I", edge))
    for root in roots:
        chunks.append(struct.pack("<I", root))
    return b"".join(chunks)


def validate_npac_v1(raw: bytes, total_payload_bytes: int | None = None) -> tuple[bool, str]:
    if len(raw) < 32:
        return False, "truncated_header"
    magic, major, minor, flags, n_rec, n_edge, n_root, res0, res1 = struct.unpack("<4sHH6I", raw[:32])
    if magic != b"NPAC":
        return False, "invalid_magic"
    if (major, minor) != (1, 0):
        return False, "unsupported_version"
    if flags != 0 or res0 != 0 or res1 != 0:
        return False, "non_zero_reserved"
    expected_len = 32 + 80 * n_rec + 4 * n_edge + 4 * n_root
    if len(raw) != expected_len:
        return False, "size_mismatch"
    if n_rec == 0:
        return (n_edge == 0 and n_root == 0), ("ok_empty" if (n_edge == 0 and n_root == 0) else "empty_nonzero_tables")
    prev_key: tuple[int, int] | None = None
    expected_edge_cursor = 0
    expected_payload_cursor = 0
    recs = []
    for i in range(n_rec):
        off = 32 + i * 80
        guid, variant, kind, body_ver, content_ver, p_off, p_bytes, e_start, e_count, r_res, digest = struct.unpack(
            "<QIHHQQIIII32s", raw[off : off + 80]
        )
        if guid == 0 or body_ver == 0 or content_ver == 0 or r_res != 0:
            return False, f"invalid_record_fields_{i}"
        key = (guid, variant)
        if prev_key is not None and key <= prev_key:
            return False, "duplicate_or_unsorted_key"
        prev_key = key
        if e_start != expected_edge_cursor:
            return False, "edge_span_non_contiguous"
        expected_edge_cursor += e_count
        if p_off != expected_payload_cursor:
            return False, "payload_range_conflict"
        if p_bytes == 0:
            return False, "zero_payload_bytes"
        expected_payload_cursor += p_bytes
        recs.append((guid, e_start, e_count))
    if expected_edge_cursor != n_edge:
        return False, "edge_count_mismatch"
    if total_payload_bytes is not None and expected_payload_cursor != total_payload_bytes:
        return False, "payload_total_mismatch"
    edge_off = 32 + 80 * n_rec
    edges = [struct.unpack("<I", raw[edge_off + 4 * i : edge_off + 4 * (i + 1)])[0] for i in range(n_edge)]
    # Check acyclicity via Kahn's algorithm
    in_deg = [0] * n_rec
    adj: list[list[int]] = [[] for _ in range(n_rec)]
    for i, (_guid, e_start, e_count) in enumerate(recs):
        prev_dst = -1
        for dst in edges[e_start : e_start + e_count]:
            if dst >= n_rec or dst == i or dst <= prev_dst:
                return False, "invalid_edge_target"
            prev_dst = dst
            adj[dst].append(i)
            in_deg[i] += 1
    queue = [i for i in range(n_rec) if in_deg[i] == 0]
    visited = 0
    while queue:
        u = queue.pop(0)
        visited += 1
        for v in adj[u]:
            in_deg[v] -= 1
            if in_deg[v] == 0:
                queue.append(v)
    if visited != n_rec:
        return False, "dependency_cycle_with_both_guids"
    return True, "ok"


def build_nef1_v1(spec: dict[str, Any]) -> bytes:
    h = spec["header"]
    sd = spec["sectionDirectory"]
    sec = spec["sections"]
    order = ["G", "N", "B", "E", "K", "O", "H", "D", "V"]

    header = bytearray()
    header += struct.pack(
        "<4sHHIHBBQQIHBB6I",
        b"NEF1",
        h["bodyVersion"],
        h["headerBytes"],
        h["bodyTotalBytes"],
        h["sourceSchema"],
        h["qualityTier"],
        h["clock"],
        int(h["guidHex"], 16),
        h["defaultSeed"],
        h["variant"],
        h["stepHz"],
        h["mode"],
        h["recovery"],
        h["featureBits"],
        h["maxLiveSlots"],
        h["maxHistoryPoints"],
        h["maxParentEventsPerStep"],
        h["maxCascadeBirthsPerStep"],
        h["reserved0"],
    )
    for key in order:
        off, cnt = sd[key]
        header += struct.pack("<II", off, cnt)
    header += struct.pack("<Q", h["reservedTailU64"])
    require(len(header) == 144, "nef1.header_len_144")

    body = bytearray(header)
    require(len(body) == sd["G"][0], "nef1.offset_G")
    for g in sec["G"]:
        body += struct.pack(
            "<IHBB4I",
            g["minEmitterId"],
            g["memberMask"],
            g["semanticPaths"],
            g["packagedPaths"],
            g["maxLiveSlots"],
            g["maxHistoryPoints"],
            g["maxParentEvents"],
            g["maxCascadeBirths"],
        )
    require(len(body) == sd["N"][0], "nef1.offset_N")
    for n in sec["N"]:
        body += struct.pack(
            "<IHBBIIQ6f8I",
            n["emitterId"],
            n["groupRow"],
            n["space"],
            n["featureBits"],
            n["maxParticles"],
            n["dataReqBits"],
            n["lifetimeNs"],
            n["size"][0],
            n["size"][1],
            n["velocity"][0],
            n["velocity"][1],
            n["angularVelocity"],
            n["speedLimit"],
            n["burstSpan"][0],
            n["burstSpan"][1],
            n["edgeSpan"][0],
            n["edgeSpan"][1],
            n["keySpan"][0],
            n["keySpan"][1],
            n["outputSpan"][0],
            n["outputSpan"][1],
        )
    require(len(body) == sd["B"][0], "nef1.offset_B")
    for b in sec["B"]:
        body += struct.pack("<QII", b["timeNs"], b["count"], b["declIndex"])
    require(len(body) == sd["E"][0], "nef1.offset_E")
    for e in sec["E"]:
        row = struct.pack(
            "<HHI fI".replace(" ", ""),
            e["parentRow"],
            e["childRow"],
            e["childBirthCount"],
            e["inheritVelocity"],
            e["reserved"],
        )
        if "expectedRowHex" in e:
            assert_eq(row.hex(), e["expectedRowHex"], "NEF1.E[0].hex")
        body += row
    require(len(body) == sd["K"][0], "nef1.offset_K")
    for u, scale in sec["K"]:
        body += struct.pack("<ff", u, scale)
    require(len(body) == sd["O"][0], "nef1.offset_O")
    for o in sec["O"]:
        body += struct.pack(
            "<HBBiHHiIIHHI",
            o["nodeRow"],
            o["kind"],
            o["canvas"],
            o["order"],
            o["materialDepRow"],
            o["textureDepRow"],
            o["historyRow"],
            o["variantSpan"][0],
            o["variantSpan"][1],
            o["sortRule"],
            o["paramSource"],
            o["packagedPaths"],
        )
    require(len(body) == sd["H"][0], "nef1.offset_H")
    for hist in sec["H"]:
        body += struct.pack(
            "<IIQff",
            hist["capacity"],
            hist["flags"],
            hist["lifetimeNs"],
            hist["spacing"],
            hist["width"],
        )
    require(len(body) == sd["D"][0], "nef1.offset_D")
    for d in sec["D"]:
        body += struct.pack("<QIHH", int(d["guidHex"], 16), d["variant"], d["kind"], d["reserved"])
    require(len(body) == sd["V"][0], "nef1.offset_V")
    for v in sec["V"]:
        digest = hashlib.sha256(v["testDigestInput"].encode("ascii")).digest()
        body += struct.pack("<HBBI32s", v["outputRow"], v["pathBit"], 0, v["layoutId"], digest)

    require(len(body) == h["bodyTotalBytes"], "nef1.body_total_bytes")
    return b"NBL1" + bytes(body)


def validate_nef1_v1(nbl_payload: bytes, expected_outer_sha256: str) -> tuple[bool, str]:
    if sha256_bytes(nbl_payload) != expected_outer_sha256:
        return False, "P07_outer_sha256"
    if len(nbl_payload) < 4 + 144 or nbl_payload[:4] != b"NBL1":
        return False, "P07_bad_envelope"
    body = nbl_payload[4:]
    magic, body_ver, header_bytes, body_total = struct.unpack("<4sHHI", body[:12])
    if magic != b"NEF1" or body_ver != 1 or header_bytes != 144 or body_total != len(body):
        return False, "P07_bad_header"
    row_sizes = [24, 80, 16, 16, 8, 32, 24, 16, 40]
    dirs = [struct.unpack("<II", body[64 + 8 * i : 64 + 8 * (i + 1)]) for i in range(9)]
    cursor = 144
    for (off, cnt), rsz in zip(dirs, row_sizes):
        if off != cursor:
            return False, "P07_section_non_contiguous"
        remaining = len(body) - off
        if cnt > remaining // rsz:
            return False, "P07_remaining_bytes_bounds"
        cursor += cnt * rsz
    if cursor != len(body):
        return False, "P07_trailing_bytes"

    # Check output variant spans against V count
    o_off, o_cnt = dirs[5]
    v_cnt = dirs[8][1]
    v_cursor = 0
    for i in range(o_cnt):
        ro = o_off + i * 32
        v_start, v_len = struct.unpack("<II", body[ro + 16 : ro + 24])
        if v_start != v_cursor or v_start > v_cnt or v_len > v_cnt - v_start:
            return False, "P07_span_bounds"
        v_cursor += v_len
    if v_cursor != v_cnt:
        return False, "P07_unconsumed_variants"

    # Semantic check: groups with parent death events (maxParentEvents > 0) or history (maxHistoryPoints > 0)
    # must NOT have analytic path bit (2) set in semanticPaths.
    g_off, g_cnt = dirs[0]
    for i in range(g_cnt):
        rg = g_off + i * 24
        _min_id, _mask, sem_paths, _pkg_paths, _live, hist_pts, parent_ev, _casc = struct.unpack(
            "<IHBB4I", body[rg : rg + 24]
        )
        if (parent_ev > 0 or hist_pts > 0) and (sem_paths & 2):
            return False, "P12_semantic_validation"
    return True, "ok"


def build_spn1_v1(spec: dict[str, Any]) -> bytes:
    h = spec["header"]
    sec = h["sections"]
    body = bytearray()
    body += struct.pack(
        "<4sHBBIfHHHHII",
        b"SPN1",
        h["version"],
        h["format"],
        h["reserved0"],
        h["bodyTotalBytes"],
        h["scale"],
        h["exportMajor"],
        h["exportMinor"],
        h["exportPatch"],
        h["reserved1"],
        h["requiredCapabilityBits"],
        h["reserved2"],
    )
    for key in ("skeleton", "atlas", "pageTable", "capacityTable"):
        body += struct.pack("<II", sec[key][0], sec[key][1])
    require(len(body) == 64, "spn1.header_len_64")
    # Deterministic placeholder skeleton & atlas payloads for pure structural framing test
    body += bytes([0x53]) * sec["skeleton"][1]
    body += bytes([0x41]) * sec["atlas"][1]
    for p in spec["pages"]:
        body += struct.pack(
            "<QII5B3B",
            int(p["textureGuidHex"], 16),
            p["width"],
            p["height"],
            p["sourceEncoding"],
            p["uploadEncoding"],
            p["filter"],
            p["wrapU"],
            p["wrapV"],
            0,
            0,
            0,
        )
    cap = spec["capacityTable"]
    body += struct.pack(
        "<8I",
        cap["bones"],
        cap["slots"],
        cap["maxAttachmentVertices"],
        cap["maxAttachmentIndices"],
        cap["maxClipContourPoints"],
        cap["maxPoseVertices"],
        cap["maxPoseIndices"],
        cap["maxMarkersPerLoop"],
    )
    require(len(body) == h["bodyTotalBytes"], "spn1.body_total_bytes")
    return b"NBL1" + bytes(body)


def validate_spn1_v1(nbl_payload: bytes) -> tuple[bool, str]:
    if len(nbl_payload) < 4 + 64 or nbl_payload[:4] != b"NBL1":
        return False, "P07_spn1_bad_envelope"
    body = nbl_payload[4:]
    magic, ver, fmt, r0, total_len, scale, maj, mn, _patch, r1, cap_bits, r2 = struct.unpack(
        "<4sHBBIfHHHHII", body[:32]
    )
    if magic != b"SPN1" or ver != 1 or fmt not in (1, 2) or r0 or r1 or r2:
        return False, "P07_spn1_bad_header"
    if not (math.isfinite(scale) and scale > 0.0) or (cap_bits & ~0xF) != 0:
        return False, "P07_spn1_bad_flags"
    if total_len != len(body):
        return False, "P07_spn1_length_mismatch"
    spans = [struct.unpack("<II", body[32 + 8 * i : 32 + 8 * (i + 1)]) for i in range(4)]
    cursor = 64
    for off, length in spans:
        if off != cursor or length > len(body) - off:
            return False, "P07_spn1_structure_validation"
        cursor += length
    if cursor != len(body):
        return False, "P07_spn1_structure_validation"
    if spans[2][1] % 24 != 0 or spans[3][1] != 32:
        return False, "P07_spn1_structure_validation"
    return True, "ok"


# ---------------------------------------------------------------------------
# Reference simulators (VFX 4-node, channel RNG, rate+distance, analytic wrap)
# ---------------------------------------------------------------------------


def vfx_channel_rng(words: list[int]) -> tuple[int, float]:
    x = 0x811C9DC5
    for w in words:
        x = ((x ^ (w & 0xFFFFFFFF)) * 0x01000193) & 0xFFFFFFFF
    x = ((x ^ (x >> 16)) * 0x7FEB352D) & 0xFFFFFFFF
    x = ((x ^ (x >> 15)) * 0x846CA68B) & 0xFFFFFFFF
    x = (x ^ (x >> 16)) & 0xFFFFFFFF
    xi = (x >> 8) / 16777216.0
    return x, xi


def eval_piecewise_linear(keys: list[list[float]], u: float) -> float:
    if u <= keys[0][0]:
        return keys[0][1]
    if u >= keys[-1][0]:
        return keys[-1][1]
    for i in range(len(keys) - 1):
        u0, v0 = keys[i]
        u1, v1 = keys[i + 1]
        if u0 <= u <= u1:
            t = (u - u0) / (u1 - u0)
            return v0 + (v1 - v0) * t
    return keys[-1][1]


def divmod_ns_step(time_ns: int, step_hz: int) -> tuple[int, int]:
    return divmod(time_ns * step_hz, 1_000_000_000)


class FourNodeReferenceSim:
    """Deterministic integer-step CPU reference simulator for ab00000000000001."""

    def __init__(self, effect_json: dict[str, Any]) -> None:
        self.step_hz = int(effect_json["stepHz"])
        self.h = 1.0 / self.step_hz
        self.emitters = {e["emitterId"]: e for e in effect_json["emitters"]}
        # Precompute integer lifetimes & burst schedules
        self.life_steps: dict[int, int] = {}
        self.burst_events: dict[int, list[tuple[int, float, int]]] = {}
        for eid, e in self.emitters.items():
            life_ns = int(Decimal(str(e["lifetime"])) * Decimal(1_000_000_000))
            q, r = divmod_ns_step(life_ns, self.step_hz)
            self.life_steps[eid] = q + (1 if r else 0)
            ev_list: list[tuple[int, float, int]] = []
            for b in e.get("bursts", []):
                t_ns = int(Decimal(str(b["time"])) * Decimal(1_000_000_000))
                if t_ns == 0:
                    ev_list.append((0, 0.0, int(b["count"])))
                else:
                    bq, br = divmod_ns_step(t_ns, self.step_hz)
                    step = bq + (1 if br else 0)
                    frac = (br / 1_000_000_000.0) if br else 1.0
                    ev_list.append((step, frac, int(b["count"])))
            self.burst_events[eid] = ev_list

        hist = self.emitters[40]["outputs"][0]["history"]
        h_ns = int(Decimal(str(hist["lifetime"])) * Decimal(1_000_000_000))
        hq, hr = divmod_ns_step(h_ns, self.step_hz)
        self.trail_life_steps = hq + (1 if hr else 0)
        self.trail_cap = int(hist["capacity"])

        self.step_num = -1
        self.alive: dict[int, list[dict[str, Any]]] = {eid: [] for eid in self.emitters}
        self.accepted: dict[int, int] = {eid: 0 for eid in self.emitters}
        self.dropped: dict[int, int] = {eid: 0 for eid in self.emitters}
        self.trail_points: list[dict[str, Any]] = []
        self.drain_latched = False
        self.drain_step: int | None = None
        self.last_parent20_deaths: list[dict[str, Any]] = []

    def anchor_at(self, t_sec: float) -> tuple[float, float]:
        return (120.0 * t_sec, 0.0)

    def advance_one_step(self) -> None:
        self.step_num += 1
        k = self.step_num
        self.last_parent20_deaths = []

        # 1. Age existing particles, freeze death snapshots, recycle expired slots
        for eid in (10, 20, 30, 40):
            life = self.life_steps[eid]
            surviving = []
            for p in self.alive[eid]:
                age = k - p["birthStep"]
                if age >= life:
                    if eid == 20:
                        self.last_parent20_deaths.append(
                            {"birthSeq": p["birthSeq"], "pos": list(p["pos"]), "vel": list(p["vel"])}
                        )
                    continue
                if eid == 10:
                    p["angle"] = self.emitters[10]["angularVelocity"] * (age * self.h)
                    u = min(1.0, max(0.0, age / life))
                    p["alpha"] = eval_piecewise_linear(self.emitters[10]["alpha"], u)
                    p["worldPos"] = list(self.anchor_at(k * self.h))
                else:
                    p["pos"][0] += p["vel"][0] * self.h
                    p["pos"][1] += p["vel"][1] * self.h
                p["ageSteps"] = age
                surviving.append(p)
            self.alive[eid] = surviving

        # Age trail points (remove born_step where now - born >= life)
        self.trail_points = [pt for pt in self.trail_points if (k - pt["bornStep"]) < self.trail_life_steps]

        # 2. Ordinary burst spawns
        for eid in (10, 20, 40):
            cap = int(self.emitters[eid]["maxParticles"])
            vel = self.emitters[eid].get("velocity", [0.0, 0.0])
            for b_step, frac, count in self.burst_events[eid]:
                if b_step != k:
                    continue
                t_spawn = 0.0 if k == 0 else ((k - 1) + frac) * self.h
                ax, ay = self.anchor_at(t_spawn)
                for _ in range(count):
                    if len(self.alive[eid]) >= cap:
                        self.dropped[eid] += 1
                        continue
                    seq = self.accepted[eid]
                    self.accepted[eid] += 1
                    rec: dict[str, Any] = {
                        "birthSeq": seq,
                        "birthStep": k,
                        "ageSteps": 0,
                        "pos": [0.0, 0.0] if eid == 10 else [ax, ay],
                        "vel": [float(vel[0]), float(vel[1])],
                    }
                    if eid == 10:
                        rec["angle"] = 0.0
                        rec["alpha"] = eval_piecewise_linear(self.emitters[10]["alpha"], 0.0)
                        rec["worldPos"] = list(self.anchor_at(k * self.h))
                    self.alive[eid].append(rec)

        # 3. Cascade death spawns (20 -> 30) using frozen parent last-alive pose
        if self.last_parent20_deaths:
            e30 = self.emitters[30]
            cap30 = int(e30["maxParticles"])
            on_death = e30["onDeath"]
            inherit = float(on_death["inheritVelocity"])
            base_v = e30["velocity"]
            for parent in self.last_parent20_deaths:
                for _ in range(int(on_death["count"])):
                    if len(self.alive[30]) >= cap30:
                        self.dropped[30] += 1
                        continue
                    seq = self.accepted[30]
                    self.accepted[30] += 1
                    self.alive[30].append(
                        {
                            "birthSeq": seq,
                            "birthStep": k,
                            "ageSteps": 0,
                            "pos": list(parent["pos"]),
                            "vel": [
                                float(base_v[0]) + inherit * parent["vel"][0],
                                float(base_v[1]) + inherit * parent["vel"][1],
                            ],
                        }
                    )

        # 4. Append trail sample for alive node 40 particle (spacing = 1, moves 1/step)
        if self.alive[40]:
            pos40 = self.alive[40][0]["pos"]
            if not self.trail_points:
                self.trail_points.append({"pos": list(pos40), "bornStep": k})
            else:
                dx = pos40[0] - self.trail_points[-1]["pos"][0]
                dy = pos40[1] - self.trail_points[-1]["pos"][1]
                if math.hypot(dx, dy) >= 1.0 - 1e-9:
                    self.trail_points.append({"pos": list(pos40), "bornStep": k})
                    if len(self.trail_points) > self.trail_cap:
                        self.trail_points = self.trail_points[-self.trail_cap :]

        # 5. Check drain latch
        future_bursts = any(b_step > k for evs in self.burst_events.values() for (b_step, _, _) in evs)
        total_alive = sum(len(v) for v in self.alive.values())
        if not self.drain_latched and not future_bursts and total_alive == 0 and len(self.trail_points) == 0:
            self.drain_latched = True
            self.drain_step = k

    def advance_steps(self, count: int) -> None:
        for _ in range(count):
            self.advance_one_step()

    def snapshot(self) -> dict[str, Any]:
        return {
            "step": self.step_num,
            "aliveCounts": {str(eid): len(self.alive[eid]) for eid in (10, 20, 30, 40)},
            "birthSeqs": {str(eid): [p["birthSeq"] for p in self.alive[eid]] for eid in (10, 20, 30, 40)},
            "positions": {
                str(eid): [list(p.get("worldPos", p["pos"])) for p in self.alive[eid]] for eid in (10, 20, 30, 40)
            },
            "accepted": {str(eid): self.accepted[eid] for eid in (10, 20, 30, 40)},
            "dropped": {str(eid): self.dropped[eid] for eid in (10, 20, 30, 40)},
            "trailPoints": len(self.trail_points),
            "drainLatched": self.drain_latched,
            "drainStep": self.drain_step,
        }


# ---------------------------------------------------------------------------
# Verification phases
# ---------------------------------------------------------------------------


def verify_catalog_fixtures(out_bins: Path) -> dict[str, str]:
    digests: dict[str, str] = {}

    # 1. Empty catalog
    empty_cfg = load_strict_json(CONTRACTS_DIR / "fixtures/catalog_empty.json")
    empty_bin = build_npac_v1([], [], [])
    assert_eq(len(empty_bin), empty_cfg["emptyBinaryCatalog"]["byteLength"], "catalog_empty.len")
    assert_eq(empty_bin.hex(), empty_cfg["emptyBinaryCatalog"]["hex"], "catalog_empty.hex")
    empty_sha = sha256_bytes(empty_bin)
    assert_eq(empty_sha, empty_cfg["emptyBinaryCatalog"]["expectedSha256"], "catalog_empty.sha256")
    ok, reason = validate_npac_v1(empty_bin)
    assert_eq((ok, reason), (True, "ok_empty"), "catalog_empty.validate")
    (out_bins / "catalog_empty.npac").write_bytes(empty_bin)
    digests["generated/catalog_empty.npac"] = empty_sha

    # 2. Two-texture NPAC v1 canonical 200B vector (asset-catalog.md §5)
    two_cfg = load_strict_json(CONTRACTS_DIR / "fixtures/catalog_two_textures_v1.json")
    recs_for_pack = []
    for rec in two_cfg["records"]:
        raw_payload = bytes.fromhex(rec["payloadHex"])
        assert_eq(len(raw_payload), rec["payloadBytes"], f"two_tex.{rec['label']}.bytes")
        psha = sha256_bytes(raw_payload)
        assert_eq(psha, rec["expectedPayloadSha256"], f"two_tex.{rec['label']}.sha256")
        guid_u64 = int(rec["guidHex"], 16)
        assert_eq(guid_u64, rec["guidU64"], f"two_tex.{rec['label']}.u64")
        assert_eq([guid_u64 >> 32, guid_u64 & 0xFFFFFFFF], rec["jsWords"], f"two_tex.{rec['label']}.jsWords")
        recs_for_pack.append({**rec, "payloadSha256": psha})
    assert_eq(float(two_cfg["records"][0]["guidU64"]) == float(two_cfg["records"][1]["guidU64"]), True, "double_collision")
    two_bin = build_npac_v1(recs_for_pack, two_cfg["edges"], two_cfg["roots"])
    assert_eq(len(two_bin), two_cfg["expectedCatalogByteLength"], "two_tex.catalog_len")
    assert_eq(two_bin[:32].hex(), two_cfg["header"]["headerHex"], "two_tex.header_hex")
    two_sha = sha256_bytes(two_bin)
    assert_eq(two_sha, two_cfg["expectedCatalogSha256"], "two_tex.catalog_sha256")
    ok, reason = validate_npac_v1(two_bin, total_payload_bytes=24)
    assert_eq((ok, reason), (True, "ok"), "two_tex.validate")
    (out_bins / "catalog_two_textures_v1.npac").write_bytes(two_bin)
    digests["generated/catalog_two_textures_v1.npac"] = two_sha

    # 3. 7-entry effect catalog (620 bytes) + closure digest mutation check
    cat7 = load_strict_json(CONTRACTS_DIR / "fixtures/catalog_effect_7entry_v1.json")
    n7 = len(cat7["records"])
    e7 = len(cat7["edges"])
    r7 = len(cat7["roots"])
    assert_eq(32 + 80 * n7 + 4 * e7 + 4 * r7, cat7["expectedCatalogByteLength"], "cat7.byte_len")

    def _compute_closures(payload_tag: str) -> list[str]:
        closures = [""] * n7
        for idx in cat7["topologicalOrder"]:
            rec = cat7["records"][idx]
            guid_u64 = int(rec["guidHex"], 16)
            rec_prefix24 = struct.pack("<QIHHQ", guid_u64, rec["variant"], rec["kind"], rec["bodyVersion"], rec["contentVersion"])
            tag = payload_tag if idx == 4 else "base"
            rec_sha = hashlib.sha256(f"{rec['guidHex']}:{tag}".encode("ascii")).digest()
            h = hashlib.sha256()
            h.update(b"NPAC-closure-v1")
            h.update(rec_prefix24)
            h.update(rec_sha)
            es, ec = rec["edgeStart"], rec["edgeCount"]
            h.update(struct.pack("<I", ec))
            for dst in cat7["edges"][es : es + ec]:
                h.update(bytes.fromhex(closures[dst]))
            closures[idx] = h.hexdigest()
        return closures

    c_base = _compute_closures("base")
    c_mut = _compute_closures("mutated_0202")
    changed = [i for i in range(n7) if c_base[i] != c_mut[i]]
    unchanged = [i for i in range(n7) if c_base[i] == c_mut[i]]
    assert_eq(changed, cat7["closureMutationCheck"]["expectedChangedClosureIndices"], "cat7.closure_changed")
    assert_eq(unchanged, cat7["closureMutationCheck"]["expectedUnchangedClosureIndices"], "cat7.closure_unchanged")
    return digests


def verify_nef1_and_spn1_vectors(out_bins: Path) -> dict[str, str]:
    digests: dict[str, str] = {}

    # 1. NEF1 1,092-byte micro-vector (effect-cook.md §4)
    nef_spec = load_strict_json(CONTRACTS_DIR / "fixtures/nef1_micro_vector_v1.json")
    nef_bytes = build_nef1_v1(nef_spec)
    assert_eq(len(nef_bytes), nef_spec["expectedTotalBytes"], "nef1.total_bytes")
    nef_sha = sha256_bytes(nef_bytes)
    assert_eq(nef_sha, nef_spec["expectedNbl1PlusNef1Sha256"], "nef1.sha256")
    ok, reason = validate_nef1_v1(nef_bytes, nef_sha)
    assert_eq((ok, reason), (True, "ok"), "nef1.validate_clean")
    (out_bins / "nef1_micro_vector_v1.nbl1").write_bytes(nef_bytes)
    digests["generated/nef1_micro_vector_v1.nbl1"] = nef_sha

    # Verify all 4 targeted corruption vectors from effect-cook.md §5 (fail-closed: non-empty)
    corrupt_vecs = nef_spec["targetedCorruptionVectors"]
    require(isinstance(corrupt_vecs, list) and len(corrupt_vecs) >= 4, "nef1.corrupt_vectors_nonempty")
    for vec in corrupt_vecs:
        mut = bytearray(nef_bytes)
        b_off = 4 + int(vec["bodyOffset"])
        if vec["id"] == "outer_digest_mismatch":
            mut[b_off] ^= 0x01
            ok_m, r_m = validate_nef1_v1(bytes(mut), nef_sha)
        elif "corruptU32" in vec:
            struct.pack_into("<I", mut, b_off, int(vec["corruptU32"]))
            ok_m, r_m = validate_nef1_v1(bytes(mut), sha256_bytes(bytes(mut)))
        elif "corruptU8" in vec:
            mut[b_off] = int(vec["corruptU8"])
            ok_m, r_m = validate_nef1_v1(bytes(mut), sha256_bytes(bytes(mut)))
        else:
            raise AssertionError(f"unknown NEF1 corruption vector {vec['id']}")
        assert_eq(ok_m, False, f"nef1.corrupt.{vec['id']}.rejected")
        assert_eq(r_m, vec["expectedRejectionLayer"], f"nef1.corrupt.{vec['id']}.layer")

    # 2. SPN1 328-byte structural vector (spine.md §2.3)
    spn_spec = load_strict_json(CONTRACTS_DIR / "fixtures/spine_gate_v1.json")["spn1StructuralVectorV1"]
    spn_bytes = build_spn1_v1(spn_spec)
    assert_eq(len(spn_bytes), spn_spec["expectedTotalBytes"], "spn1.total_bytes")
    ok_s, r_s = validate_spn1_v1(spn_bytes)
    assert_eq((ok_s, r_s), (True, "ok"), "spn1.validate_clean")
    spn_sha = sha256_bytes(spn_bytes)
    (out_bins / "spn1_structural_v1.nbl1").write_bytes(spn_bytes)
    digests["generated/spn1_structural_v1.nbl1"] = spn_sha

    # Corrupt page table length 48 -> 47 (body offset 32 + 16 + 4 = 52)
    spn_bad = bytearray(spn_bytes)
    struct.pack_into("<I", spn_bad, 4 + 52, 47)
    ok_sb, r_sb = validate_spn1_v1(bytes(spn_bad))
    assert_eq((ok_sb, r_sb), (False, "P07_spn1_structure_validation"), "spn1.corrupt_47b")

    return digests


def verify_shader_layouts_and_mismatch() -> None:
    cfg = load_strict_json(CONTRACTS_DIR / "fixtures/shader_layouts_and_mismatch.json")

    # Canonical shader mapping SHA-256 vectors (SHADER_PACKAGE.md §6)
    dual = cfg["canonicalShaderMappingVectors"]["dualSamplerSingleTexture"]
    dual_sha = sha256_bytes(canonical_json_bytes(dual["canonicalMapping"]))
    assert_eq(dual_sha, dual["expectedMappingSha256"], "shader_mapping.dual_sampler_sha256")
    swapped_sha = sha256_bytes(
        canonical_json_bytes({"blocks": [], "metalBindings": [], "pairs": dual["swappedUnitNegative"]["pairs"]})
    )
    require(swapped_sha != dual_sha, "swapped unit mapping must produce distinct SHA-256")

    empty = cfg["canonicalShaderMappingVectors"]["emptyMapping"]
    empty_sha = sha256_bytes(canonical_json_bytes(empty["canonicalMapping"]))
    assert_eq(empty_sha, empty["expectedMappingSha256"], "shader_mapping.empty_sha256")

    # Material property block packing (material.md §2.3)
    def _pack_hero_word(flash: float, dissolve: float, opacity: float, style: int) -> int:
        f8 = int(math.floor(flash * 255.0 + 0.5))
        d8 = int(math.floor(dissolve * 255.0 + 0.5))
        o8 = int(math.floor(opacity * 255.0 + 0.5))
        return f8 | (d8 << 8) | (o8 << 16) | (style << 24)

    pb = cfg["validLayouts"]["hero_fx_pma_inline_48b_plus_4b"]["propertyBlockPackingVectors"]
    assert_eq(f"0x{_pack_hero_word(0.0, 0.0, 1.0, 0):08x}", pb["defaultWordHex"], "mat.default")
    assert_eq(f"0x{_pack_hero_word(0.5, 0.0, 0.5, 0):08x}", pb["rendererFlashHalfOpacityHalfHex"], "mat.renderer_block")
    assert_eq(f"0x{_pack_hero_word(0.0, 0.25, 1.0, 0):08x}", pb["materialIndex0DissolveQuarterHex"], "mat.index0_block")

    # V02 100-instance upload math (material.md §4.2)
    v02 = cfg["validLayouts"]["hero_fx_pma_page_32b_row"]["v02HandCalc100Instances"]
    assert_eq(100 * 48 + 100 * 4 + 100 * 32, v02["effectiveUploadBytesPaged"], "v02.paged_upload")
    assert_eq(100 * 48 + 100 * 4, v02["effectiveUploadBytesInline"], "v02.inline_upload")
    assert_eq(49 * 32, v02["instanceOffsetsBytes"]["49"], "v02.offset_49")
    assert_eq(99 * 32, v02["instanceOffsetsBytes"]["99"], "v02.offset_99")
    assert_eq(100 * 32, v02["lastReadEndOffsetBytes"], "v02.end_offset")

    # Compute compaction vector (P19.a: alive 1010, cap 4, +3 -> 0,2,4,5, drop 1)
    comp = cfg["validLayouts"]["compute_stateful_particle_base"]["compactionVector"]
    survivors = [idx for idx, bit in enumerate(comp["aliveBits"]) if bit == 1]
    next_seq = len(comp["aliveBits"])
    dropped = 0
    for _ in range(comp["newSpawnCount"]):
        if len(survivors) < comp["capacity"]:
            survivors.append(next_seq)
            next_seq += 1
        else:
            dropped += 1
    assert_eq(survivors, comp["expectedBirthSequence"], "compute.compaction_seq")
    assert_eq(dropped, comp["expectedDroppedCount"], "compute.compaction_drop")


def verify_malformed_and_retired_fixtures() -> None:
    # Malformed inputs
    mf = load_strict_json(CONTRACTS_DIR / "fixtures/malformed_inputs.json")
    try:
        load_strict_json_text(mf["malformedJsonSyntaxRaw"], "malformed_syntax")
        raise AssertionError("malformedJsonSyntaxRaw should have failed JSON parsing")
    except json.JSONDecodeError:
        pass
    try:
        load_strict_json_text(mf["duplicateJsonKeyRaw"], "duplicate_key")
        raise AssertionError("duplicateJsonKeyRaw should have failed duplicate-key check")
    except ValueError as exc:
        require("duplicate JSON key" in str(exc), "duplicate_key.error_message")

    # Validate semantic rejections in effectRejections (fail-closed: every entry must be verified)
    def _validate_effect(doc: dict[str, Any]) -> tuple[bool, str]:
        if int(doc["assetGuid"], 16) == 0:
            return False, "/assetGuid"
        id_to_idx = {}
        for idx, em in enumerate(doc["emitters"]):
            if em["maxParticles"] <= 0:
                return False, f"/emitters/{idx}/maxParticles"
            id_to_idx[em["emitterId"]] = idx
        # Check parent references & cycles
        parent_map: dict[int, int] = {}
        for idx, em in enumerate(doc["emitters"]):
            if "onDeath" in em:
                src = em["onDeath"]["source"]
                if src not in id_to_idx:
                    return False, f"/emitters/{idx}/onDeath/source"
                parent_map[em["emitterId"]] = src
        for eid in parent_map:
            seen = {eid}
            cur = eid
            while cur in parent_map:
                cur = parent_map[cur]
                if cur in seen:
                    return False, "cycle"
                seen.add(cur)
        return True, "ok"

    cat7_guids = {
        rec["guidHex"].lower()
        for rec in load_strict_json(CONTRACTS_DIR / "fixtures/catalog_effect_7entry_v1.json")["records"]
    }
    effect_rejections = mf["effectRejections"]
    require(isinstance(effect_rejections, list) and len(effect_rejections) > 0, "malformed.effectRejections_nonempty")
    seen_effect_ids: set[str] = set()
    for case in effect_rejections:
        cid = case["id"]
        require(cid not in seen_effect_ids, f"malformed.effectRejections.duplicate_id.{cid}")
        seen_effect_ids.add(cid)
        if "rawJsonSnippet" in case:
            try:
                load_strict_json_text(case["rawJsonSnippet"], cid)
                raise AssertionError(f"{cid} should have rejected non-finite token")
            except ValueError:
                continue
        if "payload" in case:
            ok, loc = _validate_effect(case["payload"])
            assert_eq(ok, False, f"malformed_effect.{cid}.rejected")
            if "expectedFieldPath" in case:
                assert_eq(loc, case["expectedFieldPath"], f"malformed_effect.{cid}.field")
            continue
        if cid == "unregistered_final_texture_guid":
            offending = str(case["offendingGuid"]).lower()
            require(len(offending) == 16 and offending not in cat7_guids, f"malformed_effect.{cid}.unregistered")
            assert_eq(case["expectedFieldPath"], "/emitters/3/outputs/0/texture", f"malformed_effect.{cid}.path")
            assert_eq(case["mustPreserveActiveCatalogAndNextFrame"], True, f"malformed_effect.{cid}.preserve")
            continue
        raise AssertionError(f"unhandled effectRejection fixture case: {cid}")

    # Malformed NPAC catalog vectors (fail-closed: every vector must be verified)
    two_cfg = load_strict_json(CONTRACTS_DIR / "fixtures/catalog_two_textures_v1.json")
    base_recs = [{**r, "payloadSha256": r["expectedPayloadSha256"]} for r in two_cfg["records"]]
    malformed_cat = mf["malformedCatalogVectors"]
    require(isinstance(malformed_cat, list) and len(malformed_cat) > 0, "malformed.catalogVectors_nonempty")
    seen_cat_ids: set[str] = set()
    for vec in malformed_cat:
        vid = vec["id"]
        require(vid not in seen_cat_ids, f"malformed.catalogVectors.duplicate_id.{vid}")
        seen_cat_ids.add(vid)
        if "headerHex" in vec:
            ok, reason = validate_npac_v1(bytes.fromhex(vec["headerHex"]))
            assert_eq((ok, reason), (False, vec["expectedRejection"]), f"malformed_cat.{vid}")
        elif vid == "payload_range_overlap_offset_11":
            recs = [dict(r) for r in base_recs]
            recs[1]["payloadOffset"] = 11
            ok, reason = validate_npac_v1(build_npac_v1(recs, [], [0, 1]), total_payload_bytes=24)
            assert_eq((ok, reason), (False, "payload_range_conflict"), "malformed_cat.overlap_11")
        elif vid == "duplicate_record_guid":
            recs = [dict(r) for r in base_recs]
            recs[1]["guidHex"] = recs[0]["guidHex"]
            ok, reason = validate_npac_v1(build_npac_v1(recs, [], [0, 1]), total_payload_bytes=24)
            assert_eq((ok, reason), (False, "duplicate_or_unsorted_key"), "malformed_cat.dup_guid")
        elif vid == "two_record_dependency_cycle":
            recs = [dict(r) for r in base_recs]
            recs[0]["edgeStart"], recs[0]["edgeCount"] = 0, 1
            recs[1]["edgeStart"], recs[1]["edgeCount"] = 1, 1
            ok, reason = validate_npac_v1(build_npac_v1(recs, [1, 0], [0]), total_payload_bytes=24)
            assert_eq((ok, reason), (False, "dependency_cycle_with_both_guids"), "malformed_cat.cycle")
        elif vid == "truncated_nbl1_body_1_byte":
            trunc_bytes = bytes.fromhex(vec["payloadHex"])
            assert_eq(trunc_bytes[:4], b"NBL1", f"malformed_cat.{vid}.envelope")
            assert_eq(len(trunc_bytes), 5, f"malformed_cat.{vid}.len")
            ok_nef, _ = validate_nef1_v1(trunc_bytes, sha256_bytes(trunc_bytes))
            ok_spn, _ = validate_spn1_v1(trunc_bytes)
            assert_eq(ok_nef, False, f"malformed_cat.{vid}.nef1_rejected")
            assert_eq(ok_spn, False, f"malformed_cat.{vid}.spn1_rejected")
        elif vid == "missing_catalog_file":
            assert_eq(vec["expectedRejection"], "missing_catalog_at_startup", f"malformed_cat.{vid}.contract")
        else:
            raise AssertionError(f"unhandled malformedCatalogVector fixture: {vid}")

    # Protocol rejection vectors structural verification
    proto_vecs = mf.get("protocolRejectionVectors")
    require(isinstance(proto_vecs, list) and len(proto_vecs) >= 4, "malformed.protocolRejectionVectors_nonempty")
    seen_proto_ids: set[str] = set()
    for pvec in proto_vecs:
        pid = pvec["id"]
        require(pid not in seen_proto_ids, f"malformed.protocolRejectionVectors.duplicate_id.{pid}")
        seen_proto_ids.add(pid)
        require(
            bool(pvec.get("expectedError") or pvec.get("expectedFirstError")),
            f"malformed.protocolRejectionVectors.{pid}.missing_expected_error",
        )

    # Retired ADR-0020 animation fields
    ret = load_strict_json(CONTRACTS_DIR / "fixtures/retired_animation_fields.json")
    retired_cases = ret["retiredProjectConfigCases"]
    require(isinstance(retired_cases, list) and len(retired_cases) > 0, "retired.cases_nonempty")
    retired_names = ("animJson", "animClip", "animation")
    for case in retired_cases:
        cfg = case["projectConfig"]
        r2d = cfg.get("runtime2d") if isinstance(cfg.get("runtime2d"), dict) else {}
        found = None
        for prefix, container in (("", cfg), ("runtime2d.", r2d)):
            for f in retired_names:
                if f in container and container[f] is not None:
                    found = f"{prefix}{f}"
                    break
            if found:
                break
        assert_eq(found, case["qualifiedField"], f"retired_anim.{case['id']}")


def verify_vfx_reference_trajectory() -> None:
    eff4 = load_strict_json(CONTRACTS_DIR / "fixtures/effect_four_node_v2.json")
    eff1 = load_strict_json(CONTRACTS_DIR / "fixtures/effect_single_node_v2.json")
    eff23 = load_strict_json(CONTRACTS_DIR / "fixtures/effect_group_20_30_v2.json")
    eff40 = load_strict_json(CONTRACTS_DIR / "fixtures/effect_node_40_trail_v2.json")
    assert_eq(len(eff1["emitters"]), 1, "single_node.emitter_count")
    assert_eq(len(eff4["emitters"]), 4, "four_node.emitter_count")
    assert_eq([e["emitterId"] for e in eff23["emitters"]], [20, 30], "group_20_30.ids")
    assert_eq([e["emitterId"] for e in eff40["emitters"]], [40], "node_40.ids")

    traj = load_strict_json(CONTRACTS_DIR / "specs/vfx_reference_trajectory.json")

    # 1. Channel RNG vector (vfx.md §4.2)
    rng = traj["channelRngVector"]
    h_val, xi_val = vfx_channel_rng(rng["inputWordsU32"])
    assert_eq(h_val, rng["expectedHashU32"], "vfx_rng.hash_u32")
    assert_eq(f"0x{h_val:08x}", rng["expectedHashHex"], "vfx_rng.hash_hex")
    assert_close(xi_val, rng["expectedXiNumerator"] / rng["expectedXiDenominator"], 1e-12, "vfx_rng.xi")

    # 2. Full step-by-step simulation 0..92 (fail-closed: unique & all checkpoints visited)
    sim = FourNodeReferenceSim(eff4)
    cp_by_step: dict[int, dict[str, Any]] = {}
    for cp in traj["checkpoints"]:
        step_k = int(cp["step"])
        require(step_k not in cp_by_step, f"vfx_traj.duplicate_checkpoint_step_{step_k}")
        cp_by_step[step_k] = cp
    require(len(cp_by_step) > 0, "vfx_traj.checkpoints_nonempty")
    visited_steps: set[int] = set()
    snap_at_33_single: dict[str, Any] | None = None
    snap_at_32_before_redraw: dict[str, Any] | None = None

    for k in range(93):
        sim.advance_one_step()
        if k == 32:
            snap_at_32_before_redraw = sim.snapshot()
            sim.advance_steps(0)  # 0-substep redraw
            assert_eq(sim.snapshot(), snap_at_32_before_redraw, "vfx.zero_substep_redraw_at_32")
        if k == 33:
            snap_at_33_single = sim.snapshot()
        if k not in cp_by_step:
            continue
        visited_steps.add(k)
        cp = cp_by_step[k]
        # Node 10 checks
        n10_exp = cp["node10"]
        assert_eq(len(sim.alive[10]), n10_exp["alive"], f"step{k}.n10.alive")
        assert_eq([p["birthSeq"] for p in sim.alive[10]], n10_exp["birthSeqs"], f"step{k}.n10.seqs")
        if n10_exp["alive"]:
            p10 = sim.alive[10][0]
            if "angleRad" in n10_exp:
                assert_close(p10["angle"], n10_exp["angleRad"], 1e-9, f"step{k}.n10.angle")
            if "alpha" in n10_exp:
                assert_close(p10["alpha"], n10_exp["alpha"], 1e-9, f"step{k}.n10.alpha")
            assert_close(p10["worldPos"][0], n10_exp["worldPos"][0], 1e-9, f"step{k}.n10.x")
        # Node 20 checks
        n20_exp = cp["node20"]
        assert_eq(len(sim.alive[20]), n20_exp["alive"], f"step{k}.n20.alive")
        assert_eq([p["birthSeq"] for p in sim.alive[20]], n20_exp["birthSeqs"], f"step{k}.n20.seqs")
        assert_eq(sim.accepted[20], n20_exp["acceptedTotal"], f"step{k}.n20.accepted")
        assert_eq(sim.dropped[20], n20_exp["droppedTotal"], f"step{k}.n20.dropped")
        if "positions" in n20_exp:
            for idx, pos in enumerate(n20_exp["positions"]):
                assert_close(sim.alive[20][idx]["pos"][0], pos[0], 1e-9, f"step{k}.n20[{idx}].x")
                assert_close(sim.alive[20][idx]["pos"][1], pos[1], 1e-9, f"step{k}.n20[{idx}].y")
        # Frozen parent 20 snapshot check
        if "frozenParent20DeathSnapshot" in cp:
            fp = cp["frozenParent20DeathSnapshot"]
            assert_eq(len(sim.last_parent20_deaths), 1, f"step{k}.parent20_deaths")
            assert_eq(sim.last_parent20_deaths[0]["birthSeq"], fp["birthSeq"], f"step{k}.parent20_seq")
            assert_close(sim.last_parent20_deaths[0]["pos"][0], fp["pos"][0], 1e-9, f"step{k}.parent20.x")
            assert_close(sim.last_parent20_deaths[0]["pos"][1], fp["pos"][1], 1e-9, f"step{k}.parent20.y")
        # Node 30 checks
        n30_exp = cp["node30"]
        assert_eq(len(sim.alive[30]), n30_exp["alive"], f"step{k}.n30.alive")
        assert_eq([p["birthSeq"] for p in sim.alive[30]], n30_exp["birthSeqs"], f"step{k}.n30.seqs")
        assert_eq(sim.accepted[30], n30_exp["acceptedTotal"], f"step{k}.n30.accepted")
        if "positions" in n30_exp:
            for idx, pos in enumerate(n30_exp["positions"]):
                assert_close(sim.alive[30][idx]["pos"][0], pos[0], 1e-9, f"step{k}.n30[{idx}].x")
                assert_close(sim.alive[30][idx]["pos"][1], pos[1], 1e-9, f"step{k}.n30[{idx}].y")
        if "velocities" in n30_exp:
            for idx, vel in enumerate(n30_exp["velocities"]):
                assert_close(sim.alive[30][idx]["vel"][0], vel[0], 1e-9, f"step{k}.n30[{idx}].vx")
                assert_close(sim.alive[30][idx]["vel"][1], vel[1], 1e-9, f"step{k}.n30[{idx}].vy")
        # Node 40 checks
        n40_exp = cp["node40"]
        assert_eq(len(sim.alive[40]), n40_exp["alive"], f"step{k}.n40.alive")
        assert_eq(len(sim.trail_points), n40_exp["trailPoints"], f"step{k}.n40.trailPoints")
        assert_eq(sim.drain_latched, cp["drainLatched"], f"step{k}.drainLatched")
        if "drainStep" in cp:
            assert_eq(sim.drain_step, cp["drainStep"], f"step{k}.drainStep")
        if "finalAcceptedByNode" in cp:
            assert_eq({str(e): sim.accepted[e] for e in (10, 20, 30, 40)}, cp["finalAcceptedByNode"], "step92.accepted")
            assert_eq({str(e): sim.dropped[e] for e in (10, 20, 30, 40)}, cp["finalDroppedByNode"], "step92.dropped")

    assert_eq(visited_steps, set(cp_by_step.keys()), "vfx_traj.all_checkpoints_visited")

    # 3. 4-substep batch equivalence (29 -> 33) and drain cross (89 -> 93)
    sim_batch = FourNodeReferenceSim(eff4)
    sim_batch.advance_steps(30)  # step 0..29 (30 steps => step_num == 29)
    assert_eq(sim_batch.step_num, 29, "batch_sim.at_29")
    sim_batch.advance_steps(4)  # 4 substeps in one frame -> step 33
    assert_eq(sim_batch.snapshot(), snap_at_33_single, "vfx.4substep_29_to_33_parity")
    sim_batch.advance_steps(56)  # step 34..89
    assert_eq(sim_batch.step_num, 89, "batch_sim.at_89")
    sim_batch.advance_steps(4)  # 89 -> 93 crosses drain step 92
    assert_eq(sim_batch.drain_latched, True, "batch_sim.drain_latched")
    assert_eq(sim_batch.drain_step, 92, "batch_sim.drain_step_still_92")

    # 4. Analytic wraparound vector (particle-analytic.md §6.1)
    aw = traj["analyticWraparoundVector"]
    birth_low = int(aw["birthStepLowHex"], 16)
    h_aw = aw["stepSeconds"]
    life_aw = aw["lifetimeSeconds"]
    x0, y0 = aw["initialCenter"]
    vx0, vy0 = aw["initialVelocity"]
    ax, ay = aw["acceleration"]
    for s in aw["samples"]:
        cur_low = int(s["currentLowHex"], 16)
        delta = (cur_low - birth_low) & 0xFFFFFFFF
        assert_eq(delta, s["stepDelta"], f"analytic_wrap.delta_{s['stepDelta']}")
        t = delta * h_aw
        assert_close(t, s["ageSec"], 1e-12, f"analytic_wrap.age_{delta}")
        if not s["alive"]:
            require(t >= life_aw, f"analytic_wrap.expired_{delta}")
            continue
        u = min(1.0, max(0.0, t / life_aw))
        # Velocity offset X: V(u) = 4*u => J(u) = 2*u^2 => L*J(u) = 4*u^2 = t^2
        j_u = 2.0 * u * u
        cx = x0 + vx0 * t + 0.5 * ax * t * t + life_aw * j_u
        cy = y0 + vy0 * t + 0.5 * ay * t * t
        alpha = 1.0 if u >= 0.5 else 0.25
        assert_close(cx, s["expectedCenter"][0], 1e-9, f"analytic_wrap.x_{delta}")
        assert_close(cy, s["expectedCenter"][1], 1e-9, f"analytic_wrap.y_{delta}")
        assert_close(alpha, s["alpha"], 1e-9, f"analytic_wrap.alpha_{delta}")
        if "diagRgba8CenterTimes16" in s:
            ix = int(round(cx * 16))
            iy = int(round(cy * 16))
            rgba = [ix & 0xFF, (ix >> 8) & 0xFF, iy & 0xFF, (iy >> 8) & 0xFF]
            assert_eq(rgba, s["diagRgba8CenterTimes16"], "analytic_wrap.diag_rgba8")
            # Linear-integral bug check at u=0.5: linear lerp of J(0)=0, J(1)=2 gives 1.0 -> L*1.0 = 2.0 -> X=15.0
            wrong_x = x0 + vx0 * t + life_aw * (0.5 * 2.0)
            assert_close(wrong_x, s["wrongLinearIntegralX"], 1e-9, "analytic_wrap.wrong_linear_x")

    # 5. Rate + distance numeric vector (vfx.md §3.2)
    rd = traj["rateAndDistanceNumericVector"]
    alive_rd: list[tuple[int, float, float]] = []  # (seq, born_t, x)
    seq_rd = 0
    dropped_rd = 0
    time_rem = 0.0
    dist_rem = 0.0
    prev_x = 0.0
    for idx, exp in enumerate(rd["steps"]):
        t = exp["t"]
        cur_x = min(rd["anchorStopX"], rd["anchorSpeedX"] * t)
        if idx == 0:
            # Start burst
            alive_rd.append((seq_rd, 0.0, 0.0))
            seq_rd += 1
        else:
            # Expire first
            alive_rd = [p for p in alive_rd if (t - p[1]) < rd["lifetimeSeconds"] - 1e-12]
            # Compute requests in source order: time, distance, burst
            time_inc = rd["ratePerSec"] * rd["stepSeconds"]
            n_time = int(math.floor(time_rem + time_inc + 1e-12))
            time_rem = time_rem + time_inc - n_time
            dx = cur_x - prev_x
            dist_inc = rd["ratePerUnit"] * dx
            n_dist = int(math.floor(dist_rem + dist_inc + 1e-12))
            dist_rem = dist_rem + dist_inc - n_dist
            n_burst = sum(b["count"] for b in rd["bursts"] if abs(b["time"] - t) < 1e-9 and idx > 0)
            for _ in range(n_time + n_dist + n_burst):
                if len(alive_rd) < rd["capacity"]:
                    alive_rd.append((seq_rd, t, cur_x))
                    seq_rd += 1
                else:
                    dropped_rd += 1
        prev_x = cur_x
        got_alive = [[p[0], round(t - p[1], 6), round(p[2], 6)] for p in alive_rd]
        assert_eq(got_alive, exp["alive"], f"rate_dist.step_{idx}.alive")
        assert_close(dist_rem, exp["distRem"], 1e-9, f"rate_dist.step_{idx}.distRem")
        assert_eq(dropped_rd, exp["dropped"], f"rate_dist.step_{idx}.dropped")


def verify_coordinates_colorspace_and_acceptance() -> None:
    cc = load_strict_json(CONTRACTS_DIR / "specs/coordinates_and_colorspace.json")
    ta = load_strict_json(CONTRACTS_DIR / "specs/tolerances_and_acceptance.json")
    cb = load_strict_json(CONTRACTS_DIR / "specs/capacities_and_budgets.json")

    # 1. Group premultiplied alpha: 0.375 vs 0.4375
    ga = cc["colorspace"]["groupPremultipliedAlphaCheck"]
    a = ga["primitiveAlphaEach"]
    p_alpha = ga["parentGroupAlpha"]
    inner_a = a + a * (1.0 - a)
    correct_a = inner_a * p_alpha
    buggy_item_a = a * p_alpha
    buggy_a = buggy_item_a + buggy_item_a * (1.0 - buggy_item_a)
    assert_close(inner_a, ga["groupInnerCompositeAlpha"], 1e-12, "group_alpha.inner")
    assert_close(correct_a, ga["expectedCorrectGroupAlpha"], 1e-12, "group_alpha.correct_0.375")
    assert_close(buggy_a, ga["buggyPerItemAlpha"], 1e-12, "group_alpha.buggy_0.4375")
    assert_close(buggy_a - correct_a, ga["alphaDelta"], 1e-12, "group_alpha.delta")
    assert_eq(round(buggy_a * 255) - round(correct_a * 255), ga["approx8BitDeltaLevels"], "group_alpha.8bit_delta")

    # Colored red under blue group check
    rb = ga["coloredRedUnderBlueExample"]
    bot_p = [c * rb["bottomStraightRgba"][3] for c in rb["bottomStraightRgba"][:3]] + [rb["bottomStraightRgba"][3]]
    top_p = [c * rb["topStraightRgba"][3] for c in rb["topStraightRgba"][:3]] + [rb["topStraightRgba"][3]]
    comp = [top_p[i] + bot_p[i] * (1.0 - top_p[3]) for i in range(4)]
    scaled = [c * p_alpha for c in comp]
    for i in range(4):
        assert_close(comp[i], rb["groupInnerPremulRgba"][i], 1e-12, f"red_blue.inner[{i}]")
        assert_close(scaled[i], rb["expectedGroupPremulRgbaAtParentHalf"][i], 1e-12, f"red_blue.scaled[{i}]")

    # 2. Material blend modes (material.md §5)
    mb = cc["colorspace"]["materialBlendReferenceVectors"]
    C, a_m, P, D, b_m = mb["inputs"]["C"], mb["inputs"]["a"], mb["inputs"]["P"], mb["inputs"]["D"], mb["inputs"]["b"]
    assert_close(C * a_m, P, 1e-12, "mat_blend.P")
    blend_calc = {
        "Premul": (P + D * (1 - a_m), a_m + b_m * (1 - a_m)),
        "StraightAdditive": (C * a_m + D, a_m + b_m),
        "SpinePmaAdditive": (P + D, b_m),
        "Multiply": (P * D + D * (1 - a_m), a_m + b_m * (1 - a_m)),
        "Screen": (P + D * (1 - P), a_m + b_m * (1 - a_m)),
    }
    for mode, (rgb_v, a_v) in blend_calc.items():
        exp_rgb, exp_a = mb["expectedOutputs"][mode]
        assert_close(rgb_v, exp_rgb, 1e-12, f"mat_blend.{mode}.rgb")
        assert_close(a_v, exp_a, 1e-12, f"mat_blend.{mode}.a")

    # 3. Spine two-color tint (spine.md §6)
    st = cc["colorspace"]["spineTwoColorTintReferenceVectors"]
    inp = st["inputs"]
    P_st = [inp["O"] * (inp["t"][i] * inp["L"][i] + (inp["a"] - inp["t"][i]) * inp["D"][i]) for i in range(3)]
    A_st = inp["O"] * inp["a"]
    for i in range(3):
        assert_close(P_st[i], st["expectedPreBlend"]["P"][i], 1e-12, f"spine_tint.P[{i}]")
    assert_close(A_st, st["expectedPreBlend"]["A"], 1e-12, "spine_tint.A")
    B_st, b_st = inp["B"], inp["b"]
    spine_calc = {
        "Normal": ([P_st[i] + B_st[i] * (1 - A_st) for i in range(3)], A_st + b_st * (1 - A_st)),
        "Additive": ([P_st[i] + B_st[i] for i in range(3)], b_st),
        "Multiply": ([P_st[i] * B_st[i] + B_st[i] * (1 - A_st) for i in range(3)], A_st + b_st * (1 - A_st)),
        "Screen": ([P_st[i] + B_st[i] * (1 - P_st[i]) for i in range(3)], A_st + b_st * (1 - A_st)),
    }
    for mode, (rgb_v, a_v) in spine_calc.items():
        exp = st["expectedComposite"][mode]
        for i in range(3):
            assert_close(rgb_v[i], exp["rgb"][i], 1e-12, f"spine_tint.{mode}.rgb[{i}]")
        assert_close(a_v, exp["a"], 1e-12, f"spine_tint.{mode}.a")

    # 4. Camera dual-matrix & projection (camera-target.md §2.4)
    cam = cc["coordinates"]["cameraDualMatrixVector"]
    W, H = cam["designSize"]
    z = cam["zoom"]
    sf = cam["scaleFactor"]
    fbr = cam["framebufferToLogicalRatio"]
    vx0, vy0 = cam["viewportLogicalRectHalfOpen"]["x0"], cam["viewportLogicalRectHalfOpen"]["y0"]
    wx, wy = cam["worldPoint"]
    for tag, center_key, exp_key in (
        ("fixed", "fixedCenter", "expectedFixed"),
        ("visual", "visualCenter", "expectedVisual"),
    ):
        cx, cy = cam[center_key]
        canv = [(wx - cx) * z + W / 2.0, (wy - cy) * z + H / 2.0]
        scr = [vx0 + sf * canv[0], vy0 + sf * canv[1]]
        fb = [fbr * scr[0], fbr * scr[1]]
        for i in range(2):
            assert_close(canv[i], cam[exp_key]["canvas"][i], 1e-9, f"cam.{tag}.canvas[{i}]")
            assert_close(scr[i], cam[exp_key]["screenLogical"][i], 1e-9, f"cam.{tag}.screen[{i}]")
            assert_close(fb[i], cam[exp_key]["framebufferContinuous"][i], 1e-9, f"cam.{tag}.fb[{i}]")

    # 5. V05 Sprite crop/pivot/flip/rotated atlas (sprite.md §4.1)
    sp = cc["coordinates"]["spriteV05MappingVector"]
    sw, sh = sp["sourceSize"]
    px, py = sp["pivot"]
    tw, th = sp["targetSize"]
    crop = sp["cropRect"]
    arect = sp["halfResClockwiseAtlasRect"]
    for c in sp["corners"]:
        qx, qy = c["source"]
        lx = (qx / sw - px) * tw
        ly = (qy / sh - py) * th
        assert_close(lx, c["local"][0], 1e-9, f"v05.local_x.{c['source']}")
        assert_close(ly, c["local"][1], 1e-9, f"v05.local_y.{c['source']}")
        assert_close(-lx, c["flippedX"][0], 1e-9, f"v05.flip_x.{c['source']}")
        assert_close(ly, c["flippedX"][1], 1e-9, f"v05.flip_y.{c['source']}")
        s_norm = (qx - crop["x"]) / crop["w"]
        t_norm = (qy - crop["y"]) / crop["h"]
        rot_s, rot_t = 1.0 - t_norm, s_norm
        tx = arect["x"] + rot_s * arect["w"]
        ty = arect["y"] + rot_t * arect["h"]
        assert_close(tx, c["atlasTexel"][0], 1e-9, f"v05.atlas_u.{c['source']}")
        assert_close(ty, c["atlasTexel"][1], 1e-9, f"v05.atlas_v.{c['source']}")
    # Rotate cropped center (-10, -24) by +90 deg in Y-down: (x, y) -> (-y, x) = (24, -10)
    ccx, ccy = sp["croppedCenter"]
    assert_close(-ccy, sp["rotatedPlus90AroundLogicalPivot"][0], 1e-9, "v05.rot90_x")
    assert_close(ccx, sp["rotatedPlus90AroundLogicalPivot"][1], 1e-9, "v05.rot90_y")

    # 6. RmlUi preview hit-test (frame-walkthrough.md §4)
    rml = cc["coordinates"]["rmluiPreviewHitTestVector"]
    box = rml["contentBoxLogical"]
    lx_click, ly_click = rml["logicalClick"]
    assert_close(rml["dpr2HostPointer"][0] / 2.0, lx_click, 1e-9, "rml.dpr2_x")
    assert_close(rml["dpr2HostPointer"][1] / 2.0, ly_click, 1e-9, "rml.dpr2_y")
    u_hit = (lx_click - box["x"]) / box["w"]
    v_hit = (ly_click - box["y"]) / box["h"]
    assert_close(u_hit, rml["expectedUv"][0], 1e-9, "rml.u")
    assert_close(v_hit, rml["expectedUv"][1], 1e-9, "rml.v")
    assert_close(u_hit * rml["targetSize"][0], rml["expectedTargetLogicalPixel"][0], 1e-9, "rml.tx")
    assert_close(v_hit * rml["targetSize"][1], rml["expectedTargetLogicalPixel"][1], 1e-9, "rml.ty")
    assert_eq(box["x"] + box["w"], rml["rightOpenBoundaryOutsideX"], "rml.right_open_boundary")

    # 7. V14 5-point concave polygon area (geometry.md §5.3)
    poly = cc["coordinates"]["dynamicDrawingV14ConcaveVector"]
    pts = poly["vertices"]

    def _tri_area(a_i: int, b_i: int, c_i: int) -> float:
        x1, y1 = pts[a_i]
        x2, y2 = pts[b_i]
        x3, y3 = pts[c_i]
        return 0.5 * abs((x2 - x1) * (y3 - y1) - (x3 - x1) * (y2 - y1))

    areas = [_tri_area(*tri) for tri in poly["expectedTriangles"]]
    assert_eq(len(areas), poly["expectedTriangleCount"], "v14.tri_count")
    for idx, ar in enumerate(areas):
        assert_close(ar, poly["expectedTriangleAreas"][idx], 1e-9, f"v14.area[{idx}]")
    assert_close(sum(areas), poly["expectedTotalArea"], 1e-9, "v14.total_area")

    # 8. V12 9-window adaptive quality hysteresis (quality.md §3.1)
    hyst = ta["v12AdaptiveQualityHysteresisVector"]
    down_streak = 0
    up_streak = 0
    cooldown = 0
    switches: list[tuple[int, str]] = []
    for idx1, ratio in enumerate(hyst["inputRatios9Windows"], start=1):
        if cooldown > 0:
            cooldown -= 1
            down_streak = 0
            up_streak = 0
            continue
        if ratio > hyst["downgradeThresholdExclusive"]:
            down_streak += 1
            up_streak = 0
            if down_streak >= hyst["downgradeConsecutiveWindows"]:
                switches.append((idx1, "downgrade"))
                down_streak = 0
                cooldown = hyst["cooldownWindowsAfterSwitch"]
        elif ratio < hyst["upgradeThresholdExclusive"]:
            up_streak += 1
            down_streak = 0
            if up_streak >= hyst["upgradeConsecutiveWindows"]:
                switches.append((idx1, "upgrade"))
                up_streak = 0
                cooldown = hyst["cooldownWindowsAfterSwitch"]
        else:
            down_streak = 0
            up_streak = 0
    assert_eq([s[0] for s in switches], hyst["expectedSwitchWindowIndices1Based"], "v12.hysteresis_windows")
    assert_eq([s[1] for s in switches], hyst["expectedSwitchDirections"], "v12.hysteresis_dirs")

    # 9. V12 quality tier override vector
    ov = ta["v12QualityTierScalingVector"]["overrideNegativeVector"]
    cap_eff = max(1, min(ov["overrideCapacity"], ov["loadCap"]))
    burst_eff = max(1, int(math.floor(9 * ov["burstScale"])))
    assert_eq(cap_eff, ov["expected"]["capacity"], "v12.override_cap")
    assert_eq(burst_eff, ov["expected"]["burstCount"], "v12.override_burst")

    # 10. Memory accounting arithmetic checks
    mem = cb["memoryAccountingArithmetic"]
    assert_eq(512 * 512 * 4, mem["rt512x512Rgba8ColorBytes"], "mem.rt512")
    assert_eq(1024 * 1024 * 4, mem["rt1024x1024Rgba8ColorBytes"], "mem.rt1024")
    assert_eq(mem["rt512x512Rgba8ColorBytes"] + mem["rt1024x1024Rgba8ColorBytes"], mem["rtResizeOverlapMinBytes"], "mem.rt_resize")
    assert_eq(257 * 4, mem["rt257x129Rgba8RowBytes"], "mem.rt257_row")
    assert_eq(257 * 129 * 4, mem["rt257x129Rgba8TotalBytes"], "mem.rt257_total")
    assert_eq(1280 * 129, mem["rt257x129Aligned256StagingBytes"], "mem.rt257_staging")
    assert_eq(514 * 258 * 4, mem["rt514x258Rgba8TotalBytes"], "mem.rt514_total")
    assert_eq(132612 + 165120 + 530448, mem["rtResizePlusStagingCombinedBytes"], "mem.rt257_combined")
    assert_eq(8192 * 44, mem["cpuVfx8192Particles44BBytes"], "mem.cpu_vfx_8192")
    assert_eq(2048 * 44, mem["cpuVfxLow2048Particles44BBytes"], "mem.cpu_vfx_2048")
    assert_eq(8192 * 48, mem["instanceUpload8192x48BBytes"], "mem.inst_8192")
    assert_eq(65538 * 20 + 196602 * 2, mem["openStrip32768SectionsU16PayloadBytes"], "mem.strip_32768")

    # 11. V00-V17 completeness check
    ids = [row["id"] for row in ta["acceptanceMatrixV00ToV17"]]
    assert_eq(ids, [f"V{i:02d}" for i in range(18)], "acceptance.v00_v17_complete")


def validate_out_of_tree(out_dir: Path) -> None:
    root_norm = os.path.normcase(str(REPO_ROOT.resolve()))
    out_norm = os.path.normcase(str(out_dir.resolve()))
    try:
        common = os.path.commonpath([root_norm, out_norm])
    except ValueError:
        return
    if common == root_norm:
        raise ValueError(f"--output must be out-of-tree (outside {REPO_ROOT}), got {out_dir}")


def verify_expected_contract_files_present() -> None:
    missing = [rel for rel in EXPECTED_CONTRACT_JSON_FILES if not (CONTRACTS_DIR / rel).is_file()]
    if missing:
        raise AssertionError(f"missing frozen contract files: {', '.join(missing)}")


def collect_contract_file_digests() -> dict[str, str]:
    digests: dict[str, str] = {}
    bytecode_leaks: list[str] = []
    for p in sorted(CONTRACTS_DIR.rglob("*")):
        if "__pycache__" in p.parts or p.suffix in (".pyc", ".pyo"):
            bytecode_leaks.append(p.relative_to(CONTRACTS_DIR).as_posix())
            continue
        if not p.is_file():
            continue
        rel = p.relative_to(CONTRACTS_DIR).as_posix()
        digests[rel] = sha256_bytes(p.read_bytes())
    if bytecode_leaks:
        raise AssertionError(f"in-tree Python bytecode pollution under contracts dir: {', '.join(bytecode_leaks)}")
    require(len(digests) >= len(EXPECTED_CONTRACT_JSON_FILES), "contracts.file_count_nonempty")
    return digests


def main() -> int:
    parser = argparse.ArgumentParser(description="P00 presentation contract fixtures self-check")
    parser.add_argument("--output", required=True, help="Out-of-tree output directory for report and generated binary vectors")
    args = parser.parse_args()

    out_dir = Path(args.output).resolve()
    try:
        validate_out_of_tree(out_dir)
    except ValueError as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 2

    out_bins = out_dir / "generated_bins"
    out_bins.mkdir(parents=True, exist_ok=True)
    report_path = out_dir / "p00_contracts_report.json"
    if report_path.exists():
        report_path.unlink()

    try:
        verify_expected_contract_files_present()
        gen_digests: dict[str, str] = {}
        gen_digests.update(verify_catalog_fixtures(out_bins))
        gen_digests.update(verify_nef1_and_spn1_vectors(out_bins))
        verify_shader_layouts_and_mismatch()
        verify_malformed_and_retired_fixtures()
        verify_vfx_reference_trajectory()
        verify_coordinates_colorspace_and_acceptance()

        file_digests = collect_contract_file_digests()
        bundle_digest = sha256_bytes(canonical_json_bytes(file_digests))

        report = {
            "schemaVersion": 1,
            "status": "PASS",
            "contractsRoot": "tests/presentation/contracts",
            "fileCount": len(file_digests),
            "contractBundleSha256": bundle_digest,
            "fileSha256": file_digests,
            "generatedBinaryVectorSha256": dict(sorted(gen_digests.items())),
        }
        report_path.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n")

        print("P00 Presentation Contracts Self-Check: PASS")
        print(f"Contract Bundle SHA-256: {bundle_digest}")
        print("\nFrozen Contract Files (tests/presentation/contracts/):")
        for rel, digest in file_digests.items():
            print(f"  {digest}  tests/presentation/contracts/{rel}")
        print("\nVerified Canonical Binary Vectors (out-of-tree generated_bins):")
        for rel, digest in sorted(gen_digests.items()):
            print(f"  {digest}  {rel}")
        print(f"\nReport written to: {report_path}")
        return 0
    except Exception as exc:
        print(f"FAIL: P00 Presentation Contracts Self-Check failed: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
