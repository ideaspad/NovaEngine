"""Presentation Asset Catalog v1 (NPAC), NBL1 envelope, and closure digests.

Binary layouts strictly follow docs/architecture/presentation/asset-catalog.md.
All integers are little-endian with explicit field-by-field packing and checked
64-bit arithmetic. SHA-256 digests are stored as raw 32 bytes.
"""
from __future__ import annotations

from dataclasses import dataclass
import hashlib
import heapq
import struct
from typing import Iterable, Sequence

from .registry import CookError, guid

NPAC_MAGIC = b"NPAC"
NPAC_MAJOR = 1
NPAC_MINOR = 0
NBL1_MAGIC = b"NBL1"
CLOSURE_DOMAIN = b"NPAC-closure-v1"

# Catalog safety ceilings aligned with docs/architecture/presentation/asset-catalog.md §2.
MAX_CATALOG_RECORDS = 16_384
MAX_CATALOG_EDGES = 1_048_576
MAX_RECORD_EDGES = 4_096
MAX_CATALOG_BYTES = 32 * 1024 * 1024
MAX_PAYLOAD_BYTES = 128 * 1024 * 1024
MAX_TOTAL_PAYLOAD_BYTES = 1024 * 1024 * 1024

HEADER_STRUCT = struct.Struct("<4sHH6I")  # 32 bytes
RECORD_STRUCT = struct.Struct("<QIHHQQIIII32s")  # 80 bytes
RECORD_PREFIX_STRUCT = struct.Struct("<QIHHQ")  # first 24 bytes of record (through contentVersion)
U32_STRUCT = struct.Struct("<I")

# Catalog kind enum (asset-catalog.md §2 "类型分派").
KIND_TEXTURE = 1      # NRG1 (raw, bodyVersion=1)
KIND_ATLAS = 2        # NAT2 (raw, bodyVersion=2)
KIND_SPRITE_MAP = 3   # NSM1 (NBL1-wrapped, bodyVersion=1)
KIND_PREFAB_TREE = 4  # NPTR (NBL1-wrapped, bodyVersion=1)
KIND_MATERIAL = 5     # NMT1 (NBL1-wrapped, bodyVersion=1)
KIND_EFFECT = 6       # NEF1 (NBL1-wrapped, bodyVersion=1)
KIND_MESH = 7         # NMSH (NBL1-wrapped, bodyVersion=1)
KIND_SPINE = 8        # SPN1 (NBL1-wrapped, bodyVersion=1)

VALID_KINDS = frozenset({
    KIND_TEXTURE,
    KIND_ATLAS,
    KIND_SPRITE_MAP,
    KIND_PREFAB_TREE,
    KIND_MATERIAL,
    KIND_EFFECT,
    KIND_MESH,
    KIND_SPINE,
})

NBL1_KINDS = frozenset({
    KIND_SPRITE_MAP,
    KIND_PREFAB_TREE,
    KIND_MATERIAL,
    KIND_EFFECT,
    KIND_MESH,
    KIND_SPINE,
})

NAME_TO_CATALOG_KIND = {
    "Texture": KIND_TEXTURE,
    "Atlas": KIND_ATLAS,
    "SpriteMap": KIND_SPRITE_MAP,
    "PrefabTree": KIND_PREFAB_TREE,
    "Material": KIND_MATERIAL,
    "Effect": KIND_EFFECT,
    "Mesh": KIND_MESH,
    "Spine": KIND_SPINE,
}

CATALOG_KIND_TO_NAME = {v: k for k, v in NAME_TO_CATALOG_KIND.items()}

DEFAULT_BODY_VERSION = {
    KIND_TEXTURE: 1,
    KIND_ATLAS: 2,
    KIND_SPRITE_MAP: 1,
    KIND_PREFAB_TREE: 1,
    KIND_MATERIAL: 1,
    KIND_EFFECT: 1,
    KIND_MESH: 1,
    KIND_SPINE: 1,
}


def parse_guid_u64(value: int | str) -> int:
    """Validate and parse a non-zero 64-bit AssetGUID."""
    if isinstance(value, bool):
        raise CookError("invalid_guid", value=value)
    if isinstance(value, int):
        if not 1 <= value <= 0xFFFFFFFFFFFFFFFF:
            raise CookError("invalid_guid", value=value)
        return value
    return int(guid(value), 16)


def format_guid(value: int | str) -> str:
    """Format a validated non-zero 64-bit AssetGUID as 16 lowercase hex chars."""
    return f"{parse_guid_u64(value):016x}"


def split_guid_hi_lo(value: int | str) -> tuple[int, int]:
    """Split a 64-bit AssetGUID into (high_u32, low_u32) for JS-safe transport."""
    num = parse_guid_u64(value)
    return (num >> 32) & 0xFFFFFFFF, num & 0xFFFFFFFF


def join_guid_hi_lo(high: int, low: int) -> int:
    """Reassemble a non-zero 64-bit AssetGUID from (high_u32, low_u32)."""
    if (isinstance(high, bool) or isinstance(low, bool)
            or not isinstance(high, int) or not isinstance(low, int)
            or not (0 <= high <= 0xFFFFFFFF and 0 <= low <= 0xFFFFFFFF)):
        raise CookError("invalid_guid", high=high, low=low)
    num = (high << 32) | low
    if num == 0:
        raise CookError("invalid_guid", high=high, low=low)
    return num


def wrap_nbl1(body: bytes) -> bytes:
    """Wrap a non-empty module payload body with the 4-byte NBL1 envelope."""
    if not isinstance(body, (bytes, bytearray)) or not body:
        raise CookError("empty_nbl1_body")
    return NBL1_MAGIC + bytes(body)


def unwrap_nbl1(payload: bytes, *, guid_hex: str = "") -> bytes:
    """Strip and validate a single NBL1 prefix, requiring non-empty body."""
    if not isinstance(payload, (bytes, bytearray, memoryview)) or len(payload) <= 4 or bytes(payload[:4]) != NBL1_MAGIC:
        raise CookError("invalid_nbl1_envelope", guid=guid_hex,
                        size=len(payload) if isinstance(payload, (bytes, bytearray, memoryview)) else -1)
    return bytes(payload[4:])


@dataclass(frozen=True)
class CatalogInput:
    """Single asset entry submitted to the NPAC v1 encoder."""
    guid: int
    variant: int
    kind: int
    body_version: int
    content_version: int
    payload: bytes  # Already NBL1-wrapped for kinds 3..8; raw NRG1/NAT2 for kinds 1..2
    dependencies: tuple[tuple[int, int], ...] = ()

    @property
    def key(self) -> tuple[int, int]:
        return (self.guid, self.variant)


@dataclass(frozen=True)
class CatalogRecord:
    """Decoded NPAC v1 record row."""
    index: int
    guid: int
    variant: int
    kind: int
    body_version: int
    content_version: int
    payload_offset: int
    payload_bytes: int
    edge_start: int
    edge_count: int
    sha256: bytes
    dependencies: tuple[int, ...]  # Target record indices

    @property
    def key(self) -> tuple[int, int]:
        return (self.guid, self.variant)

    @property
    def guid_hex(self) -> str:
        return f"{self.guid:016x}"


@dataclass(frozen=True)
class DecodedCatalog:
    """Validated NPAC v1 catalog with decoded records, roots, topo order, and closure digests."""
    major: int
    minor: int
    feature_bits: int
    records: tuple[CatalogRecord, ...]
    roots: tuple[int, ...]
    topo_order: tuple[int, ...]
    closure_digests: dict[tuple[int, int], bytes]
    by_key: dict[tuple[int, int], CatalogRecord]

    def payload_for(self, record: CatalogRecord, payload_blob: bytes) -> bytes:
        return payload_blob[record.payload_offset:record.payload_offset + record.payload_bytes]

    def body_for(self, record: CatalogRecord, payload_blob: bytes) -> bytes:
        raw = self.payload_for(record, payload_blob)
        if record.kind in NBL1_KINDS:
            return unwrap_nbl1(raw, guid_hex=record.guid_hex)
        return raw


def _validate_u32(value: int, field: str, **ctx) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFF:
        raise CookError("invalid_u32", field=field, value=value, **ctx)
    return value


def _validate_u16(value: int, field: str, **ctx) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFF:
        raise CookError("invalid_u16", field=field, value=value, **ctx)
    return value


def _validate_u64(value: int, field: str, **ctx) -> int:
    if isinstance(value, bool) or not isinstance(value, int) or not 0 <= value <= 0xFFFFFFFFFFFFFFFF:
        raise CookError("invalid_u64", field=field, value=value, **ctx)
    return value


def _topo_sort_records(n: int, edges_by_index: list[list[int]], keys_by_index: list[tuple[int, int]]) -> list[int]:
    """Kahn topological sort: dependency first, tie-breaking by smallest (guid, variant).

    Raises CookError('dependency_cycle', ...) with an exact GUID cycle chain if a cycle exists.
    """
    remaining = [len(deps) for deps in edges_by_index]
    dependents: list[list[int]] = [[] for _ in range(n)]
    for src, deps in enumerate(edges_by_index):
        for dst in deps:
            dependents[dst].append(src)

    heap: list[tuple[tuple[int, int], int]] = []
    for idx in range(n):
        if remaining[idx] == 0:
            heapq.heappush(heap, (keys_by_index[idx], idx))

    topo: list[int] = []
    while heap:
        _, idx = heapq.heappop(heap)
        topo.append(idx)
        for user in dependents[idx]:
            remaining[user] -= 1
            if remaining[user] == 0:
                heapq.heappush(heap, (keys_by_index[user], user))

    if len(topo) != n:
        # Extract an actual deterministic cycle from the remaining subgraph.
        unresolved = {i for i in range(n) if remaining[i] > 0}
        state: dict[int, int] = {}
        stack: list[int] = []
        pos: dict[int, int] = {}
        for start in sorted(unresolved, key=lambda i: keys_by_index[i]):
            if start in state:
                continue
            dfs = [(start, iter(sorted((d for d in edges_by_index[start] if d in unresolved),
                                       key=lambda i: keys_by_index[i])))]
            state[start] = 1
            pos[start] = len(stack)
            stack.append(start)
            while dfs:
                node, it = dfs[-1]
                nxt = next(it, None)
                if nxt is None:
                    dfs.pop()
                    stack.pop()
                    del pos[node]
                    state[node] = 2
                    continue
                if state.get(nxt) == 1:
                    cycle_indices = stack[pos[nxt]:] + [nxt]
                    cycle_guids = [f"{keys_by_index[i][0]:016x}" for i in cycle_indices]
                    raise CookError(
                        "dependency_cycle",
                        indices=cycle_indices,
                        guids=cycle_guids,
                        chain=" -> ".join(cycle_guids),
                    )
                if nxt not in state:
                    state[nxt] = 1
                    pos[nxt] = len(stack)
                    stack.append(nxt)
                    dfs.append((nxt, iter(sorted((d for d in edges_by_index[nxt] if d in unresolved),
                                                 key=lambda i: keys_by_index[i]))))
        raise CookError("dependency_cycle", unresolved=sorted(unresolved))

    return topo


def compute_closure_digests(
    records: Sequence[CatalogRecord],
    topo_order: Sequence[int],
) -> dict[tuple[int, int], bytes]:
    """Compute NPAC-closure-v1 SHA-256 digests per asset-catalog.md §3.4."""
    digests_by_idx: list[bytes | None] = [None] * len(records)
    for idx in topo_order:
        rec = records[idx]
        h = hashlib.sha256()
        h.update(CLOSURE_DOMAIN)
        h.update(RECORD_PREFIX_STRUCT.pack(
            rec.guid, rec.variant, rec.kind, rec.body_version, rec.content_version
        ))
        h.update(rec.sha256)
        h.update(U32_STRUCT.pack(len(rec.dependencies)))
        for dep_idx in rec.dependencies:
            dep_digest = digests_by_idx[dep_idx]
            if dep_digest is None:
                raise CookError("invalid_topo_order", index=idx, dependency=dep_idx)
            h.update(dep_digest)
        digests_by_idx[idx] = h.digest()
    return {records[i].key: digests_by_idx[i] for i in range(len(records)) if digests_by_idx[i] is not None}


def encode_catalog(
    entries: Sequence[CatalogInput],
    root_keys: Iterable[tuple[int, int]],
    *,
    allow_empty: bool = False,
) -> tuple[bytes, bytes, dict[tuple[int, int], bytes]]:
    """Encode NPAC v1 catalog bytes, contiguous payload blob, and closure digests.

    Returns (catalog_bytes, payload_blob, closure_digests_by_key).
    """
    if not entries:
        if not allow_empty:
            raise CookError("empty_catalog")
        if list(root_keys):
            raise CookError("invalid_roots", reason="empty catalog cannot declare roots")
        return HEADER_STRUCT.pack(NPAC_MAGIC, NPAC_MAJOR, NPAC_MINOR, 0, 0, 0, 0, 0, 0), b"", {}

    if len(entries) > MAX_CATALOG_RECORDS:
        raise CookError("catalog_record_limit", count=len(entries), limit=MAX_CATALOG_RECORDS)

    validated: list[CatalogInput] = []
    seen_keys: set[tuple[int, int]] = set()
    for entry in entries:
        g = parse_guid_u64(entry.guid)
        v = _validate_u32(entry.variant, "variant", guid=f"{g:016x}")
        k = _validate_u16(entry.kind, "kind", guid=f"{g:016x}")
        bv = _validate_u16(entry.body_version, "bodyVersion", guid=f"{g:016x}")
        cv = _validate_u64(entry.content_version, "contentVersion", guid=f"{g:016x}")
        if k not in VALID_KINDS:
            raise CookError("unknown_catalog_kind", guid=f"{g:016x}", kind=k)
        if bv == 0:
            raise CookError("invalid_body_version", guid=f"{g:016x}", bodyVersion=bv)
        if cv == 0:
            raise CookError("invalid_content_version", guid=f"{g:016x}", contentVersion=cv)
        key = (g, v)
        if key in seen_keys:
            raise CookError("duplicate_catalog_key", guid=f"{g:016x}", variant=v)
        seen_keys.add(key)
        if not isinstance(entry.payload, (bytes, bytearray, memoryview)):
            raise CookError("invalid_payload", guid=f"{g:016x}")
        payload = bytes(entry.payload)
        if not 1 <= len(payload) <= MAX_PAYLOAD_BYTES:
            raise CookError("payload_size", guid=f"{g:016x}", size=len(payload), limit=MAX_PAYLOAD_BYTES)
        if k in NBL1_KINDS:
            unwrap_nbl1(payload, guid_hex=f"{g:016x}")
        parsed_deps: list[tuple[int, int]] = []
        for dep in entry.dependencies:
            if not isinstance(dep, (tuple, list)) or len(dep) != 2:
                raise CookError("invalid_dependency", guid=f"{g:016x}")
            parsed_deps.append((parse_guid_u64(dep[0]), _validate_u32(dep[1], "depVariant")))
        deps = tuple(parsed_deps)
        validated.append(CatalogInput(g, v, k, bv, cv, payload, deps))

    # Strict ascending order by (guid, variant).
    validated.sort(key=lambda e: e.key)
    key_to_idx = {e.key: idx for idx, e in enumerate(validated)}
    n = len(validated)

    edges_by_index: list[list[int]] = []
    total_edges = 0
    for idx, entry in enumerate(validated):
        dep_indices: list[int] = []
        seen_deps: set[int] = set()
        for dep_key in entry.dependencies:
            if dep_key not in key_to_idx:
                raise CookError(
                    "missing_dependency",
                    guid=f"{entry.guid:016x}",
                    variant=entry.variant,
                    dependencyGuid=f"{dep_key[0]:016x}",
                    dependencyVariant=dep_key[1],
                )
            dep_idx = key_to_idx[dep_key]
            if dep_idx == idx:
                raise CookError("self_dependency", guid=f"{entry.guid:016x}", variant=entry.variant)
            if dep_idx in seen_deps:
                raise CookError(
                    "duplicate_dependency",
                    guid=f"{entry.guid:016x}",
                    dependencyGuid=f"{dep_key[0]:016x}",
                )
            seen_deps.add(dep_idx)
            dep_indices.append(dep_idx)
        dep_indices.sort()
        if len(dep_indices) > MAX_RECORD_EDGES:
            raise CookError("record_edge_limit", guid=f"{entry.guid:016x}", count=len(dep_indices),
                            limit=MAX_RECORD_EDGES)
        total_edges += len(dep_indices)
        if total_edges > MAX_CATALOG_EDGES:
            raise CookError("catalog_edge_limit", count=total_edges, limit=MAX_CATALOG_EDGES)
        edges_by_index.append(dep_indices)

    # Roots: strictly ascending unique indices, all records reachable from roots.
    root_set: set[int] = set()
    for rk in root_keys:
        if not isinstance(rk, (tuple, list)) or len(rk) != 2:
            raise CookError("invalid_roots", reason="root key must be a (guid, variant) pair")
        rk_norm = (parse_guid_u64(rk[0]), _validate_u32(rk[1], "rootVariant"))
        if rk_norm not in key_to_idx:
            raise CookError("unknown_root", guid=f"{rk_norm[0]:016x}", variant=rk_norm[1])
        root_set.add(key_to_idx[rk_norm])
    roots = sorted(root_set)
    if not 1 <= len(roots) <= n:
        raise CookError("invalid_root_count", count=len(roots), recordCount=n)

    # Verify DAG acyclicity.
    topo_order = _topo_sort_records(n, edges_by_index, [e.key for e in validated])

    # Verify all records are reachable from roots.
    reachable: set[int] = set(roots)
    work = list(roots)
    while work:
        cur = work.pop()
        for dep_idx in edges_by_index[cur]:
            if dep_idx not in reachable:
                reachable.add(dep_idx)
                work.append(dep_idx)
    if len(reachable) != n:
        unreachable = [f"{validated[i].guid:016x}" for i in range(n) if i not in reachable]
        raise CookError("unreachable_records", guids=unreachable)

    catalog_size = 32 + 80 * n + 4 * total_edges + 4 * len(roots)
    if catalog_size > MAX_CATALOG_BYTES:
        raise CookError("catalog_size_limit", size=catalog_size, limit=MAX_CATALOG_BYTES)

    total_payload_bytes = sum(len(e.payload) for e in validated)
    if total_payload_bytes > MAX_TOTAL_PAYLOAD_BYTES:
        raise CookError("total_payload_limit", size=total_payload_bytes, limit=MAX_TOTAL_PAYLOAD_BYTES)

    out_catalog = bytearray(catalog_size)
    HEADER_STRUCT.pack_into(
        out_catalog, 0, NPAC_MAGIC, NPAC_MAJOR, NPAC_MINOR, 0, n, total_edges, len(roots), 0, 0
    )

    payload_blob = bytearray(total_payload_bytes)
    record_offset = 32
    edge_table_base = 32 + 80 * n
    edge_cursor = 0
    payload_cursor = 0
    decoded_records: list[CatalogRecord] = []

    for idx, entry in enumerate(validated):
        p_len = len(entry.payload)
        payload_blob[payload_cursor:payload_cursor + p_len] = entry.payload
        p_sha = hashlib.sha256(entry.payload).digest()
        deps = tuple(edges_by_index[idx])
        RECORD_STRUCT.pack_into(
            out_catalog,
            record_offset,
            entry.guid,
            entry.variant,
            entry.kind,
            entry.body_version,
            entry.content_version,
            payload_cursor,
            p_len,
            edge_cursor,
            len(deps),
            0,
            p_sha,
        )
        record_offset += 80
        for dep_idx in deps:
            U32_STRUCT.pack_into(out_catalog, edge_table_base + edge_cursor * 4, dep_idx)
            edge_cursor += 1
        decoded_records.append(CatalogRecord(
            index=idx,
            guid=entry.guid,
            variant=entry.variant,
            kind=entry.kind,
            body_version=entry.body_version,
            content_version=entry.content_version,
            payload_offset=payload_cursor,
            payload_bytes=p_len,
            edge_start=edge_cursor - len(deps),
            edge_count=len(deps),
            sha256=p_sha,
            dependencies=deps,
        ))
        payload_cursor += p_len

    root_table_base = edge_table_base + total_edges * 4
    for i, root_idx in enumerate(roots):
        U32_STRUCT.pack_into(out_catalog, root_table_base + i * 4, root_idx)

    closure_digests = compute_closure_digests(decoded_records, topo_order)
    return bytes(out_catalog), bytes(payload_blob), closure_digests


def decode_and_validate_catalog(
    catalog_bytes: bytes,
    payload_blob: bytes,
    *,
    allow_empty: bool = False,
) -> DecodedCatalog:
    """Validate and decode NPAC v1 catalog + payload blob in strict spec order.

    Order: header length -> version/flags -> counts -> total length -> records ->
    cross-table indices -> DAG & reachability -> payload hashes & NBL1 envelope -> closure digests.
    """
    if not isinstance(catalog_bytes, (bytes, bytearray, memoryview)) or not isinstance(payload_blob, (bytes, bytearray, memoryview)):
        raise CookError("invalid_catalog_buffer")
    if len(catalog_bytes) < HEADER_STRUCT.size:
        raise CookError("catalog_truncated_header", size=len(catalog_bytes))
    if len(catalog_bytes) > MAX_CATALOG_BYTES:
        raise CookError("catalog_size_limit", size=len(catalog_bytes), limit=MAX_CATALOG_BYTES)
    if len(payload_blob) > MAX_TOTAL_PAYLOAD_BYTES:
        raise CookError("total_payload_limit", size=len(payload_blob), limit=MAX_TOTAL_PAYLOAD_BYTES)

    magic, major, minor, features, n, e, r, res0, res1 = HEADER_STRUCT.unpack_from(catalog_bytes, 0)
    if magic != NPAC_MAGIC:
        raise CookError("catalog_bad_magic", magic=magic.hex())
    if (major, minor) != (NPAC_MAJOR, NPAC_MINOR):
        raise CookError("catalog_unsupported_version", major=major, minor=minor)
    if features != 0 or res0 != 0 or res1 != 0:
        raise CookError("catalog_nonzero_reserved", features=features, reserved=[res0, res1])

    if n == 0:
        if not allow_empty or e != 0 or r != 0 or len(catalog_bytes) != 32 or len(payload_blob) != 0:
            raise CookError("catalog_invalid_empty", n=n, e=e, r=r, size=len(catalog_bytes),
                            payloadBytes=len(payload_blob))
        return DecodedCatalog(major, minor, features, (), (), (), {}, {})

    if not 1 <= n <= MAX_CATALOG_RECORDS:
        raise CookError("catalog_record_limit", count=n, limit=MAX_CATALOG_RECORDS)
    if e > MAX_CATALOG_EDGES:
        raise CookError("catalog_edge_limit", count=e, limit=MAX_CATALOG_EDGES)
    if not 1 <= r <= n:
        raise CookError("invalid_root_count", count=r, recordCount=n)

    expected_len = 32 + 80 * n + 4 * e + 4 * r
    if expected_len != len(catalog_bytes):
        raise CookError("catalog_length_mismatch", expected=expected_len, actual=len(catalog_bytes))

    edge_base = 32 + 80 * n
    root_base = edge_base + 4 * e
    total_payload = len(payload_blob)

    raw_rows: list[tuple] = []
    prev_key: tuple[int, int] | None = None
    expected_payload_offset = 0
    expected_edge_start = 0

    for idx in range(n):
        row_off = 32 + idx * 80
        (rec_guid, variant, kind, body_ver, content_ver,
         p_off, p_bytes, edge_start, edge_count, reserved, sha) = RECORD_STRUCT.unpack_from(catalog_bytes, row_off)
        if rec_guid == 0:
            raise CookError("catalog_zero_guid", index=idx, offset=row_off)
        if kind not in VALID_KINDS:
            raise CookError("unknown_catalog_kind", index=idx, guid=f"{rec_guid:016x}", kind=kind)
        if body_ver == 0:
            raise CookError("invalid_body_version", index=idx, guid=f"{rec_guid:016x}")
        if content_ver == 0:
            raise CookError("invalid_content_version", index=idx, guid=f"{rec_guid:016x}")
        if reserved != 0:
            raise CookError("catalog_record_reserved", index=idx, guid=f"{rec_guid:016x}", reserved=reserved)
        key = (rec_guid, variant)
        if prev_key is not None and key <= prev_key:
            code = "duplicate_catalog_key" if key == prev_key else "catalog_unsorted_records"
            raise CookError(code, index=idx, guid=f"{rec_guid:016x}", variant=variant)
        prev_key = key

        if not 1 <= p_bytes <= MAX_PAYLOAD_BYTES:
            raise CookError("payload_size", index=idx, guid=f"{rec_guid:016x}", size=p_bytes, limit=MAX_PAYLOAD_BYTES)
        # Checked contiguous span without overflow (asset-catalog.md §2).
        if p_off != expected_payload_offset or p_off > total_payload or p_bytes > total_payload - p_off:
            raise CookError(
                "payload_range_conflict",
                index=idx,
                guid=f"{rec_guid:016x}",
                offset=p_off,
                expectedOffset=expected_payload_offset,
                bytes=p_bytes,
                totalPayload=total_payload,
            )
        expected_payload_offset = p_off + p_bytes

        if edge_count > MAX_RECORD_EDGES:
            raise CookError("record_edge_limit", index=idx, guid=f"{rec_guid:016x}", count=edge_count)
        if edge_start != expected_edge_start or edge_start > e or edge_count > e - edge_start:
            raise CookError(
                "edge_span_invalid",
                index=idx,
                guid=f"{rec_guid:016x}",
                edgeStart=edge_start,
                expectedEdgeStart=expected_edge_start,
                edgeCount=edge_count,
                totalEdges=e,
            )
        expected_edge_start = edge_start + edge_count
        raw_rows.append((rec_guid, variant, kind, body_ver, content_ver, p_off, p_bytes, edge_start, edge_count, sha))

    if expected_payload_offset != total_payload:
        raise CookError("payload_trailing_bytes", consumed=expected_payload_offset, total=total_payload)
    if expected_edge_start != e:
        raise CookError("edge_table_unconsumed", consumed=expected_edge_start, total=e)

    # Cross-table edge indices.
    edges_by_index: list[list[int]] = []
    records: list[CatalogRecord] = []
    for idx, row in enumerate(raw_rows):
        rec_guid, variant, kind, body_ver, content_ver, p_off, p_bytes, edge_start, edge_count, sha = row
        deps: list[int] = []
        prev_dep = -1
        for k_i in range(edge_count):
            (dep_idx,) = U32_STRUCT.unpack_from(catalog_bytes, edge_base + (edge_start + k_i) * 4)
            if dep_idx >= n:
                raise CookError("edge_target_oob", index=idx, guid=f"{rec_guid:016x}", target=dep_idx, count=n)
            if dep_idx == idx:
                raise CookError("self_dependency", index=idx, guid=f"{rec_guid:016x}")
            if dep_idx <= prev_dep:
                raise CookError("edge_not_strictly_ascending", index=idx, guid=f"{rec_guid:016x}", target=dep_idx)
            prev_dep = dep_idx
            deps.append(dep_idx)
        edges_by_index.append(deps)
        records.append(CatalogRecord(
            index=idx,
            guid=rec_guid,
            variant=variant,
            kind=kind,
            body_version=body_ver,
            content_version=content_ver,
            payload_offset=p_off,
            payload_bytes=p_bytes,
            edge_start=edge_start,
            edge_count=edge_count,
            sha256=sha,
            dependencies=tuple(deps),
        ))

    # Roots.
    roots: list[int] = []
    prev_root = -1
    for i in range(r):
        (root_idx,) = U32_STRUCT.unpack_from(catalog_bytes, root_base + i * 4)
        if root_idx >= n:
            raise CookError("root_index_oob", rootPosition=i, target=root_idx, count=n)
        if root_idx <= prev_root:
            raise CookError("roots_not_strictly_ascending", rootPosition=i, target=root_idx)
        prev_root = root_idx
        roots.append(root_idx)

    # DAG check & reachability.
    topo_order = _topo_sort_records(n, edges_by_index, [rec.key for rec in records])
    reachable: set[int] = set(roots)
    stack = list(roots)
    while stack:
        cur = stack.pop()
        for dep in edges_by_index[cur]:
            if dep not in reachable:
                reachable.add(dep)
                stack.append(dep)
    if len(reachable) != n:
        unreachable = [records[i].guid_hex for i in range(n) if i not in reachable]
        raise CookError("unreachable_records", guids=unreachable)

    # Verify payload SHA-256 and NBL1 envelopes.
    for rec in records:
        chunk = payload_blob[rec.payload_offset:rec.payload_offset + rec.payload_bytes]
        actual_sha = hashlib.sha256(chunk).digest()
        if actual_sha != rec.sha256:
            raise CookError(
                "payload_sha256_mismatch",
                index=rec.index,
                guid=rec.guid_hex,
                variant=rec.variant,
                expected=rec.sha256.hex(),
                actual=actual_sha.hex(),
            )
        if rec.kind in NBL1_KINDS:
            unwrap_nbl1(chunk, guid_hex=rec.guid_hex)

    closure = compute_closure_digests(records, topo_order)
    by_key = {rec.key: rec for rec in records}
    return DecodedCatalog(
        major=major,
        minor=minor,
        feature_bits=features,
        records=tuple(records),
        roots=tuple(roots),
        topo_order=tuple(topo_order),
        closure_digests=closure,
        by_key=by_key,
    )
