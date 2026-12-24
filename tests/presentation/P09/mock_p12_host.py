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
import tempfile

sys.dont_write_bytecode = True

REPO_ROOT = Path(__file__).resolve().parents[3]
FIXTURE_PATH = REPO_ROOT / "tests/presentation/contracts/fixtures/nef1_micro_vector_v1.json"
MOCK_BUILD_DIGEST = "p12-mock-host-v1-" + ("a" * 47)
_MAX_IO_BYTES = 16 * 1024 * 1024
_SUPPORTED_PROTOCOL_VERSION = 1


def _has_forbidden_chars(text: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F or 0xD800 <= ord(ch) <= 0xDFFF for ch in text)


def _safe_workdir_path(workdir: Path, rel: object, *, must_exist: bool) -> Path:
    """Resolve a relative path strictly inside workdir without symlinks, traversal, or drive prefixes."""
    if not isinstance(rel, str) or not rel or _has_forbidden_chars(rel):
        raise ValueError(f"invalid relative path: {rel!r}")
    if rel.startswith(("/", "\\")) or ":" in rel:
        raise ValueError(f"non-relative path forbidden: {rel!r}")
    parts = Path(rel).parts
    if not parts or any(p in ("", ".", "..") for p in parts):
        raise ValueError(f"path traversal forbidden: {rel!r}")
    base = workdir.resolve()
    cur = base
    for part in parts:
        cur = cur / part
        if cur.is_symlink():
            raise ValueError(f"symlink component forbidden: {rel!r}")
    resolved = cur.resolve()
    if not resolved.is_relative_to(base) or resolved == base:
        raise ValueError(f"path escapes workdir: {rel!r}")
    if must_exist and not resolved.is_file():
        raise ValueError(f"missing regular file: {rel!r}")
    return resolved


def _read_bounded_file(path: Path, max_bytes: int = _MAX_IO_BYTES) -> bytes:
    if path.is_symlink() or not path.is_file():
        raise ValueError(f"not a regular non-symlink file: {path.name}")
    if path.stat().st_size > max_bytes:
        raise ValueError(f"file exceeds {max_bytes} byte limit: {path.name}")
    with path.open("rb") as fh:
        raw = fh.read(max_bytes + 1)
    if len(raw) > max_bytes:
        raise ValueError(f"file exceeds {max_bytes} byte limit: {path.name}")
    return raw


def _reject_non_finite_constant(token: str) -> None:
    raise ValueError(f"non-finite JSON constant rejected: {token}")


def _no_duplicate_keys(pairs: list[tuple[str, object]]) -> dict:
    out: dict[str, object] = {}
    for k, v in pairs:
        if k in out:
            raise ValueError(f"duplicate JSON key rejected: {k!r}")
        out[k] = v
    return out


def _load_strict_json_object(raw: bytes, label: str) -> dict:
    try:
        text = raw.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{label}: invalid UTF-8: {exc}") from exc
    doc = json.loads(
        text,
        parse_constant=_reject_non_finite_constant,
        object_pairs_hook=_no_duplicate_keys,
    )
    if not isinstance(doc, dict):
        raise ValueError(f"{label}: root must be a JSON object")
    return doc


def _read_and_verify_input(workdir: Path, entry: object) -> tuple[bytes, str]:
    if not isinstance(entry, dict):
        raise ValueError("input entry must be an object")
    in_path = _safe_workdir_path(workdir, entry.get("path"), must_exist=True)
    raw = _read_bounded_file(in_path)
    actual_sha = hashlib.sha256(raw).hexdigest()
    declared_bytes = entry.get("bytes")
    if declared_bytes is not None:
        if type(declared_bytes) is not int or declared_bytes != len(raw):
            raise ValueError(f"input byte length mismatch for {entry.get('path')!r}")
    declared_sha = entry.get("sha256")
    if declared_sha is not None:
        if not isinstance(declared_sha, str) or declared_sha != actual_sha:
            raise ValueError(f"input sha256 mismatch for {entry.get('path')!r}")
    return raw, actual_sha


def _write_bytes_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(tmp_fd, "wb") as fh:
            fh.write(data)
        os.replace(tmp_path, path)
    except BaseException:
        try:
            tmp_path.unlink(missing_ok=True)
        except OSError:
            pass
        raise


def _build_nef1_from_p00_fixture() -> bytes:
    """Assemble exact 1,088B NEF1 body from P00 frozen fixture (effect-cook.md §4)."""
    fx = _load_strict_json_object(_read_bounded_file(FIXTURE_PATH), "nef1_micro_vector_v1.json")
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
    if len(body) != 1088:
        raise ValueError(f"expected 1088B NEF1 body, got {len(body)}")
    return body


def _write_resp(path: Path, payload: dict) -> None:
    encoded = (json.dumps(payload, sort_keys=True, allow_nan=False) + "\n").encode("utf-8")
    _write_bytes_atomic(path, encoded)


def run_host_action(action: str, req_path: Path) -> int:
    if action not in ("scan", "compile", "verify"):
        sys.stderr.write(f"unknown action: {action}\n")
        return 2
    if req_path.is_symlink() or not req_path.is_file():
        sys.stderr.write("request path must be an existing non-symlink regular file\n")
        return 2
    workdir = req_path.parent.resolve()
    try:
        req = _load_strict_json_object(_read_bounded_file(req_path), "request.json")
        proto = req.get("protocolVersion")
        if type(proto) is not int or proto != _SUPPORTED_PROTOCOL_VERSION:
            raise ValueError(f"unsupported protocolVersion: {proto!r}")
        req_action = req.get("action")
        if req_action is not None and req_action != action:
            raise ValueError(f"request action {req_action!r} disagrees with CLI action {action!r}")
        resp_path = _safe_workdir_path(workdir, req.get("responsePath"), must_exist=False)
        inputs = req.get("inputs")
        if not isinstance(inputs, list) or not inputs:
            raise ValueError("request inputs must be a non-empty array")
    except (OSError, ValueError) as exc:
        sys.stderr.write(f"invalid request: {exc}\n")
        return 2

    build_digest = os.environ.get("MOCK_P12_BUILD_DIGEST", MOCK_BUILD_DIGEST)
    inject = os.environ.get("MOCK_P12_INJECT", "")

    # Optional log file for tests verifying invocation count (e.g., verify called on cache hit).
    log_file = os.environ.get("MOCK_P12_LOG")
    if log_file and not _has_forbidden_chars(log_file):
        with open(log_file, "a", encoding="utf-8") as fh:
            fh.write(f"{action}\n")

    if action == "scan":
        try:
            raw, src_sha = _read_and_verify_input(workdir, inputs[0])
        except (OSError, ValueError) as exc:
            sys.stderr.write(f"invalid scan input: {exc}\n")
            return 2
        try:
            doc = _load_strict_json_object(raw, "source.effect.json")
        except ValueError as exc:
            _write_resp(resp_path, {
                "protocolVersion": proto,
                "compilerBuildDigest": build_digest,
                "ok": False,
                "inputSha256": src_sha,
                "diagnostics": [{"stage": "scan", "code": "invalid_json", "reason": str(exc)}],
            })
            return 1

        emitters = doc.get("emitters", [])
        if not isinstance(emitters, list) or any(not isinstance(em, dict) for em in emitters):
            _write_resp(resp_path, {
                "protocolVersion": proto,
                "compilerBuildDigest": build_digest,
                "ok": False,
                "inputSha256": src_sha,
                "diagnostics": [{"stage": "scan", "code": "invalid_emitters", "fieldPath": "/emitters"}],
            })
            return 1

        # Reject invalid parent source (e.g. parent ID 99 per effect-cook.md §5).
        emitter_ids = {em.get("emitterId") for em in emitters}
        for idx, em in enumerate(emitters):
            od = em.get("onDeath")
            if isinstance(od, dict) and od.get("source") not in emitter_ids:
                field_path = f"/emitters/{idx}/onDeath/source"
                byte_off = raw.find(b'"source"')
                _write_resp(resp_path, {
                    "protocolVersion": proto,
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
        for e_idx, em in enumerate(emitters):
            outputs = em.get("outputs", [])
            if not isinstance(outputs, list):
                continue
            for o_idx, out in enumerate(outputs):
                if not isinstance(out, dict):
                    continue
                for role, kind in (("material", 5), ("texture", 1)):
                    g = out.get(role)
                    if isinstance(g, str) and g and (g, kind) not in seen:
                        seen.add((g, kind))
                        needle = g.encode("ascii", errors="ignore")
                        deps.append({
                            "guid": g,
                            "variant": 0,
                            "kind": kind,
                            "usage": role,
                            "fieldPath": f"/emitters/{e_idx}/outputs/{o_idx}/{role}",
                            "byteOffset": max(0, raw.find(needle)),
                        })

        _write_resp(resp_path, {
            "protocolVersion": proto,
            "compilerBuildDigest": build_digest,
            "ok": True,
            "inputSha256": src_sha,
            "dependencies": deps,
            "diagnostics": [],
        })
        return 0

    if action == "compile":
        try:
            for inp in inputs:
                _read_and_verify_input(workdir, inp)
            _raw, src_sha = _read_and_verify_input(workdir, inputs[0])
        except (OSError, ValueError) as exc:
            sys.stderr.write(f"invalid compile input: {exc}\n")
            return 2

        if inject == "path_escape":
            _write_resp(resp_path, {
                "protocolVersion": proto,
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

        out_file = _safe_workdir_path(workdir, "outputs/effect.nef1", must_exist=False)
        out_bytes = bytes(body)
        _write_bytes_atomic(out_file, out_bytes)
        _write_resp(resp_path, {
            "protocolVersion": proto,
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

    # action == "verify"
    if len(inputs) < 2:
        sys.stderr.write("verify requires at least catalog and payload inputs\n")
        return 2
    try:
        for inp in inputs:
            _read_and_verify_input(workdir, inp)
        _cat_bytes, cat_sha = _read_and_verify_input(workdir, inputs[0])
        _pay_bytes, pay_sha = _read_and_verify_input(workdir, inputs[1])
    except (OSError, ValueError) as exc:
        sys.stderr.write(f"invalid verify input: {exc}\n")
        return 2
    if inject == "verify_fail":
        _write_resp(resp_path, {
            "protocolVersion": proto,
            "compilerBuildDigest": build_digest,
            "ok": False,
            "catalogSha256": cat_sha,
            "payloadSha256": pay_sha,
            "diagnostics": [{"stage": "verify", "code": "injected_readback_failure"}],
        })
        return 1
    _write_resp(resp_path, {
        "protocolVersion": proto,
        "compilerBuildDigest": build_digest,
        "ok": True,
        "catalogSha256": cat_sha,
        "payloadSha256": pay_sha,
        "diagnostics": [],
    })
    return 0


def _run_self_test() -> int:
    """Out-of-tree pure-stdlib self-test for mock_p12_host hardening & protocol contracts."""
    body = _build_nef1_from_p00_fixture()
    assert len(body) == 1088
    nbl1 = b"NBL1" + body
    assert hashlib.sha256(nbl1).hexdigest() == "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb"

    with tempfile.TemporaryDirectory(prefix="nova-mock-p12-selftest-") as tmp:
        wd = Path(tmp)
        in_dir = wd / "inputs"
        in_dir.mkdir()

        def write_req(payload: dict) -> Path:
            rp = wd / "request.json"
            rp.write_text(json.dumps(payload, sort_keys=True), encoding="utf-8")
            return rp

        # 1. Valid scan + NaN/duplicate-key/non-UTF-8/missing-parent rejections
        good_src = json.dumps({
            "assetGuid": "ab00000000000001",
            "emitters": [{
                "emitterId": 10,
                "outputs": [{"material": "ab00000000000101", "texture": "ab00000000000201"}],
            }],
        }).encode("utf-8")
        (in_dir / "good.json").write_bytes(good_src)
        req_ok = write_req({
            "protocolVersion": 1,
            "action": "scan",
            "responsePath": "response.json",
            "inputs": [{"role": "source", "path": "inputs/good.json", "bytes": len(good_src),
                        "sha256": hashlib.sha256(good_src).hexdigest()}],
        })
        assert run_host_action("scan", req_ok) == 0
        resp_ok = json.loads((wd / "response.json").read_text(encoding="utf-8"))
        assert resp_ok["ok"] is True and len(resp_ok["dependencies"]) == 2

        for label, bad_raw in (
            ("nan.json", b'{"emitters": [], "x": NaN}'),
            ("dup.json", b'{"emitters": [], "emitters": []}'),
            ("utf8.json", b"\xff\xfe"),
        ):
            (in_dir / label).write_bytes(bad_raw)
            rp = write_req({
                "protocolVersion": 1, "action": "scan", "responsePath": "response.json",
                "inputs": [{"role": "source", "path": f"inputs/{label}", "bytes": len(bad_raw),
                            "sha256": hashlib.sha256(bad_raw).hexdigest()}],
            })
            assert run_host_action("scan", rp) == 1
            rdoc = json.loads((wd / "response.json").read_text(encoding="utf-8"))
            assert rdoc["ok"] is False and rdoc["diagnostics"][0]["code"] == "invalid_json"

        # 2. Protocol / path-escape / input-SHA-tamper / action-mismatch fail closed with exit 2
        for bad_req in (
            {"protocolVersion": 2, "action": "scan", "responsePath": "response.json",
             "inputs": [{"path": "inputs/good.json"}]},
            {"protocolVersion": True, "action": "scan", "responsePath": "response.json",
             "inputs": [{"path": "inputs/good.json"}]},
            {"protocolVersion": 1, "action": "compile", "responsePath": "response.json",
             "inputs": [{"path": "inputs/good.json"}]},
            {"protocolVersion": 1, "action": "scan", "responsePath": "../escape.json",
             "inputs": [{"path": "inputs/good.json"}]},
            {"protocolVersion": 1, "action": "scan", "responsePath": "response.json",
             "inputs": [{"path": "../outside.json"}]},
            {"protocolVersion": 1, "action": "scan", "responsePath": "response.json",
             "inputs": [{"path": "inputs/good.json", "bytes": len(good_src), "sha256": "0" * 64}]},
        ):
            assert run_host_action("scan", write_req(bad_req)) == 2

        # 3. Compile positive + all 4 inject modes + verify positive & verify_fail
        comp_req = write_req({
            "protocolVersion": 1, "action": "compile", "responsePath": "response.json",
            "inputs": [{"role": "source", "path": "inputs/good.json", "bytes": len(good_src),
                        "sha256": hashlib.sha256(good_src).hexdigest()}],
        })
        assert run_host_action("compile", comp_req) == 0
        assert len((wd / "outputs" / "effect.nef1").read_bytes()) == 1088

        saved_inject = os.environ.get("MOCK_P12_INJECT")
        try:
            for mode in ("path_escape", "corrupt_v_count", "corrupt_o3_v_span", "drop_last_dep"):
                os.environ["MOCK_P12_INJECT"] = mode
                assert run_host_action("compile", comp_req) == 0
            (in_dir / "cat.npac").write_bytes(b"NPAC")
            (in_dir / "pay.nbl").write_bytes(b"NBL1")
            ver_req = write_req({
                "protocolVersion": 1, "action": "verify", "responsePath": "response.json",
                "inputs": [
                    {"path": "inputs/cat.npac", "bytes": 4, "sha256": hashlib.sha256(b"NPAC").hexdigest()},
                    {"path": "inputs/pay.nbl", "bytes": 4, "sha256": hashlib.sha256(b"NBL1").hexdigest()},
                ],
            })
            os.environ.pop("MOCK_P12_INJECT", None)
            assert run_host_action("verify", ver_req) == 0
            os.environ["MOCK_P12_INJECT"] = "verify_fail"
            assert run_host_action("verify", ver_req) == 1
        finally:
            if saved_inject is None:
                os.environ.pop("MOCK_P12_INJECT", None)
            else:
                os.environ["MOCK_P12_INJECT"] = saved_inject

    print("PASS mock_p12_host --self-test (1088B NEF1 golden, strict JSON, path/SHA guards, 5 inject modes)")
    return 0


def main() -> int:
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        return _run_self_test()
    if len(sys.argv) != 3:
        sys.stderr.write("usage: mock_p12_host.py <scan|compile|verify> <request.json> | --self-test\n")
        return 2
    return run_host_action(sys.argv[1], Path(sys.argv[2]))


if __name__ == "__main__":
    sys.exit(main())
