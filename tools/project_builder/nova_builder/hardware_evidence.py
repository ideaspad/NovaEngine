"""Read an independently pinned P24 capture of a signed native game.

The digest is an external review input, never inferred from the game or archive.
This verifier checks evidence consistency, not hardware provenance or approval.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import zipfile

from .crypto import ed25519_verify
from .manifest import canonical_json_bytes


def _require(ok, message):
    if not ok:
        raise ValueError(message)


def _unique(pairs):
    result = {}
    for name, value in pairs:
        _require(name not in result, f"Duplicate evidence field {name}")
        result[name] = value
    return result


def _document(path, expected):
    data = path.read_bytes()
    _require(hashlib.sha256(data).hexdigest() == expected, f"Digest mismatch: {path.name}")
    obj = json.loads(data.decode("utf-8"), object_pairs_hook=_unique)
    _require(isinstance(obj, dict), f"Malformed document: {path.name}")
    return obj


def _check_file(path, expected):
    _require(path.is_file() and path.stat().st_size > 0, f"Missing or empty {path.name}")
    with path.open("rb") as stream:
        _require(hashlib.file_digest(stream, "sha256").hexdigest() == expected, f"Digest mismatch: {path.name}")


def _positive(n):
    return type(n) is int and n > 0


def _verify_android(root, receipt, native):
    audit = _document(root / "audit.json", receipt["androidAuditSha256"])
    for name in ("backend", "buildId", "manifestSha256", "toolchainLockSha256", "nativeBuildSha256"):
        _require(receipt[name] == audit[name], f"Mixed Android package: {name}")
    _require(audit["binarySha256"] == native["binarySha256"]
             and audit["shellSha256"] == receipt["binarySha256"], "Android strip inputs differ")
    name = receipt["apk"]
    _require(name in ("game.apk", "universal.apk") and audit["archives"][name] == receipt["apkSha256"],
             "Unknown Android APK")
    _check_file(root / name, receipt["apkSha256"])
    try:
        with zipfile.ZipFile(root / name) as apk:
            so = "lib/arm64-v8a/libnova_android_shell.so"
            _require(apk.namelist().count(so) == 1, "Missing or duplicate Android library")
            with apk.open(so) as stream:
                _require(hashlib.file_digest(stream, "sha256").hexdigest() == receipt["binarySha256"],
                         "APK library differs from reviewed binary")
    except zipfile.BadZipFile as exc:
        raise ValueError("Malformed APK") from exc


def verify_hardware_archive(archive: Path, reviewed_sha256: str, evidence_path: Path,
                            game_manifest: Path, validate_v01):
    """Bind N04, native receipts, V01, actual readbacks and the reviewed frame."""
    _require(isinstance(reviewed_sha256, str) and re.fullmatch("[0-9a-f]{64}", reviewed_sha256),
             "External reviewed capture digest required")
    receipt = _document(archive, reviewed_sha256)
    root = archive.parent
    _require(type(receipt.get("schemaVersion")) is int and receipt["schemaVersion"] == 1
             and receipt.get("scope") == "runtime-2d-game",
             "Only a game capture can verify the live game")
    n04 = _document(root / "n04.json", receipt["n04Sha256"])
    native = _document(root / "native_build.json", receipt["nativeBuildSha256"])
    manifest = _document(game_manifest, receipt["manifestSha256"])
    evidence = _document(evidence_path, receipt["hardwareCaptureSha256"])
    trace = _document(root / "frame.json", receipt["frameSha256"])
    _check_file(root / "game.bin", receipt["binarySha256"])
    _check_file(root / "state.bin", receipt["stateSha256"])
    _check_file(root / "pixels.rgba", receipt["pixelsSha256"])
    backend = receipt["backend"]
    _require((receipt["target"], backend) in (("android", "Vulkan"), ("windows", "D3D12"), ("ios", "Metal")),
             "Unsupported target/backend for Compute")
    source = n04["targets"][backend]
    signing = dict(manifest["signing"])
    public = bytes.fromhex(signing["publicKeyHex"])
    signature = bytes.fromhex(signing.pop("signatureHex"))
    _require(signing["signed"] is True and signing["algorithm"] == "Ed25519"
             and hashlib.sha256(public).hexdigest() == source["trustedKeySha256"]
             and ed25519_verify(public, canonical_json_bytes(dict(manifest, signing=signing)), signature),
             "Signed game manifest does not match reviewed N04 key")
    _require(n04.get("packageInputsMatch") is True and source.get("signatureVerified") is True
             and native.get("nativeInputsVerified") is True, "Missing verified package or compilation inputs")
    for name in ("revision", "batch_id", "device", "driver", "worldPlayDeviceGeneration", "resourceId",
                 "buildId", "gameId"):
        _require(isinstance(receipt.get(name), str) and receipt[name].strip(), f"Missing {name}")
    for name in ("frame", "submitId"):
        _require(_positive(receipt.get(name)), f"Missing positive {name}")
    for name in ("manifestSha256", "toolchainLockSha256", "binarySha256", "revision"):
        _require(re.fullmatch("[0-9a-f]{64}", receipt[name]), f"Invalid {name}")
    for name in ("revision", "batch_id", "device", "driver", "worldPlayDeviceGeneration", "resourceId",
                 "buildId", "manifestSha256", "binarySha256", "target", "backend",
                 "frame", "submitId", "stateSha256", "pixelsSha256"):
        _require(all(row[name] == receipt[name] and type(row[name]) is type(receipt[name])
                     for row in (evidence, trace)), f"Mixed capture identity: {name}")
    for name in ("buildId", "manifestSha256", "toolchainLockSha256"):
        _require(source[name] == native[name] == receipt[name], f"Mixed package identity: {name}")
    for name in ("gameId", "target", "buildId", "toolchainLockSha256"):
        _require(manifest[name] == receipt[name], f"Manifest mismatch: {name}")
    _require(n04["gameId"] == manifest["gameId"] and manifest["capabilityTable"]["gpuBackend"] == backend
             and native["target"] == receipt["target"] and native["backend"] == backend
             and native["sourceSha256"] == receipt["revision"], "Mixed source, game or backend")
    if receipt["target"] == "android":
        _verify_android(root, receipt, native)
    else:
        _require(native["binarySha256"] == receipt["binarySha256"], "Mixed native binary")
    profile = manifest["presentationProfile"]
    compute = profile["compute"]
    _require(profile["profileTier"] == "enhanced" and compute["enabled"] is True
             and compute["requestedMode"] in ("Auto", "ForceGpu")
             and compute["liveComputeHardwareVerified"] is False, "Expected an unverified Compute-enabled export")
    mode = {"DirectInstanced": "ComputeDirect", "IndirectIndexed": "ComputeIndirect"}[compute["drawMode"]]
    _require(evidence["actualBackend"] == evidence["declaredBackend"] == backend
             and evidence["selectedPath"] == evidence["claimedPath"] == mode
             and evidence["case"] == "V01" and evidence["status"] == "PASS"
             and evidence["stateAndPixels"]["missingFile"] is False
             and evidence["stateAndPixels"]["pixelDiffExceeded"] is False
             and validate_v01(evidence)["ok"] is True,
             "V01 path or validation mismatch")
    cap = evidence["capture"]
    events = trace["events"]
    _require(isinstance(events, list) and _positive(cap["computeDispatchCount"]), "Invalid dispatch count")
    # The reviewed frame slice contains commands for the selected resource only.
    ops = []
    for event in events:
        _require(event["resourceId"] == receipt["resourceId"], "Different compute and draw resource")
        ops.append(event["op"])
    first_barrier = ops.index("storageBarrier")
    draw = "drawIndexedIndirect" if mode == "ComputeIndirect" else "drawInstanced"
    _require(first_barrier == cap["computeDispatchCount"] and all(op == "dispatch" for op in ops[:first_barrier])
             and ops[first_barrier + 1:] and all(op == draw for op in ops[first_barrier + 1:]),
             "Frame lacks dispatch -> storage barrier -> matching draw")
    if mode == "ComputeIndirect":
        _require(_positive(cap["indirectDrawCount"]) and cap["indirectDrawCount"] == ops.count(draw),
                 "Indirect draw count mismatch")
    _require(_positive(trace["width"]) and _positive(trace["height"])
             and (root / "pixels.rgba").stat().st_size == trace["width"] * trace["height"] * 4,
             "Incomplete RGBA readback")
    return {**{name: receipt[name] for name in ("revision", "batch_id", "buildId", "manifestSha256",
                                              "binarySha256", "toolchainLockSha256", "target", "backend",
                                              "device", "driver", "frame", "submitId", "resourceId")},
            "hardwareArchiveSha256": reviewed_sha256, "scope": "reviewed frame only",
            "releaseAccepted": False, "n04Accepted": False, "ok": True}
