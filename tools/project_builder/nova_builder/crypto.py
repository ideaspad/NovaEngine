"""Pure-Python RFC 8032 Ed25519 + SHA-256 + canonical manifest binary serializer.

Bit-compatible with engine/packaging/crypto_verify.cpp and update_policy.cpp.
Zero third-party dependencies.
"""
from __future__ import annotations

import hashlib
import hmac
import struct
from typing import Sequence

_P = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = (-121665 * pow(121666, _P - 2, _P)) % _P
_I = pow(2, (_P - 1) // 4, _P)


def _recover_x(y: int, sign: int) -> int:
    if y >= _P:
        raise ValueError("y out of field")
    x2 = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P) % _P
    if x2 == 0:
        if sign:
            raise ValueError("invalid sign for x=0")
        return 0
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P != 0:
        x = (x * _I) % _P
    if (x * x - x2) % _P != 0:
        raise ValueError("not a square on curve")
    if (x & 1) != sign:
        x = _P - x
    return x


_BY = (4 * pow(5, _P - 2, _P)) % _P
_BX = _recover_x(_BY, 0)
_BASE = (_BX, _BY, 1, (_BX * _BY) % _P)
_NEUTRAL = (0, 1, 1, 0)


def _point_add(p: tuple[int, int, int, int], q: tuple[int, int, int, int]) -> tuple[int, int, int, int]:
    x1, y1, z1, t1 = p
    x2, y2, z2, t2 = q
    a = ((y1 - x1) * (y2 - x2)) % _P
    b = ((y1 + x1) * (y2 + x2)) % _P
    c = (t1 * 2 * _D * t2) % _P
    d = (z1 * 2 * z2) % _P
    e = (b - a) % _P
    f = (d - c) % _P
    g = (d + c) % _P
    h = (b + a) % _P
    return (e * f) % _P, (g * h) % _P, (f * g) % _P, (e * h) % _P


def _point_mul(scalar: int, point: tuple[int, int, int, int]) -> tuple[int, int, int, int]:
    acc = _NEUTRAL
    addend = point
    s = scalar
    while s > 0:
        if s & 1:
            acc = _point_add(acc, addend)
        addend = _point_add(addend, addend)
        s >>= 1
    return acc


def _point_encode(point: tuple[int, int, int, int]) -> bytes:
    x, y, z, _ = point
    zi = pow(z, _P - 2, _P)
    nx = (x * zi) % _P
    ny = (y * zi) % _P
    encoded = bytearray(ny.to_bytes(32, "little"))
    encoded[31] |= (nx & 1) << 7
    return bytes(encoded)


def _point_decode(data: bytes) -> tuple[int, int, int, int]:
    if len(data) != 32:
        raise ValueError("invalid point length")
    y = int.from_bytes(data, "little") & ((1 << 255) - 1)
    sign = (data[31] >> 7) & 1
    x = _recover_x(y, sign)
    return x, y, 1, (x * y) % _P


def _clamp_scalar(seed: bytes) -> tuple[int, bytes]:
    if len(seed) != 32:
        raise ValueError("Ed25519 seed must be 32 bytes")
    h = bytearray(hashlib.sha512(seed).digest())
    h[0] &= 248
    h[31] &= 127
    h[31] |= 64
    return int.from_bytes(h[:32], "little"), bytes(h[32:])


def ed25519_public_key(seed: bytes) -> bytes:
    """Derive 32-byte RFC 8032 Ed25519 public key from 32-byte secret seed."""
    scalar, _ = _clamp_scalar(seed)
    return _point_encode(_point_mul(scalar, _BASE))


def ed25519_sign(seed: bytes, message: bytes) -> bytes:
    """Sign message using 32-byte secret seed; returns 64-byte RFC 8032 Ed25519 signature."""
    scalar, prefix = _clamp_scalar(seed)
    pub = _point_encode(_point_mul(scalar, _BASE))
    r = int.from_bytes(hashlib.sha512(prefix + message).digest(), "little") % _L
    r_enc = _point_encode(_point_mul(r, _BASE))
    h = int.from_bytes(hashlib.sha512(r_enc + pub + message).digest(), "little") % _L
    s = (r + h * scalar) % _L
    return r_enc + s.to_bytes(32, "little")


def ed25519_verify(public_key: bytes, message: bytes, signature: bytes) -> bool:
    """Verify 64-byte RFC 8032 Ed25519 signature with strict canonical S < L."""
    if len(public_key) != 32 or len(signature) != 64:
        return False
    r_bytes = signature[:32]
    s = int.from_bytes(signature[32:], "little")
    if s >= _L:
        return False
    try:
        a_pt = _point_decode(public_key)
        r_pt = _point_decode(r_bytes)
    except ValueError:
        return False
    h = int.from_bytes(hashlib.sha512(r_bytes + public_key + message).digest(), "little") % _L
    lhs = _point_mul(s, _BASE)
    rhs = _point_add(r_pt, _point_mul(h, a_pt))
    return hmac.compare_digest(_point_encode(lhs), _point_encode(rhs))


def sha256_bytes(data: bytes) -> bytes:
    return hashlib.sha256(data).digest()


def sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def canonicalize_update_manifest(
    *,
    game_id: str,
    channel: str,
    platform_enum: int,
    abi: str,
    engine_abi_version: int,
    min_runtime_version: int,
    schema_hash: int,
    feature_hash: int,
    content_version: int,
    security_version: int,
    min_security_version_floor: int,
    update_kind_enum: int,
    required_representation_bit: int,
    shell_digest: bytes,
    logic_content_digest: bytes,
    derived_digest: bytes,
    items: Sequence[dict],
) -> bytes:
    """Serialize UpdateManifest identically to C++ CanonicalizeManifestForSigning()."""
    parts: list[bytes] = [b"NOVAUPD1"]

    def _str(s: str) -> bytes:
        b = s.encode("utf-8")
        return struct.pack("<I", len(b)) + b

    parts.append(_str(game_id))
    parts.append(_str(channel))
    parts.append(struct.pack("<B", platform_enum))
    parts.append(_str(abi))
    parts.append(struct.pack("<II", engine_abi_version, min_runtime_version))
    parts.append(struct.pack("<QQ", schema_hash, feature_hash))
    parts.append(struct.pack("<III", content_version, security_version, min_security_version_floor))
    parts.append(struct.pack("<BI", update_kind_enum, required_representation_bit))
    parts.append(shell_digest)
    parts.append(logic_content_digest)
    parts.append(derived_digest)
    parts.append(struct.pack("<I", len(items)))
    for item in items:
        parts.append(_str(item["path"]))
        parts.append(struct.pack("<BIQ", item["declaredKind"], item["representationBit"], item["sizeBytes"]))
        parts.append(item["sha256"])
    return b"".join(parts)
