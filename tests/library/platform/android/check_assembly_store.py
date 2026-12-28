"""Offline LBSHIP-04 companion to shipping isolation for Android CoreCLR.

The .NET 10 ARM64 SDK wraps compressed ReadyToRun assemblies in an ELF
payload. The APK-level auditor still examines the original file. Here its
PE and string rules run again on each expanded assembly. The two sets of
observations can overlap, so their counts must never be summed.

Run with --package PACKAGE_DIRECTORY --pin RECEIPT_SHA256. Exit 0 means the
offline checks passed, 1 means findings, 2 means invalid or unsupported input.
No APK contents are executed or extracted to disk.
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path
import re
import struct
import sys
import zipfile
import zlib

_HERE = Path(__file__).resolve().parent
for _path in (_HERE, _HERE.parents[1] / "audit"):
    if str(_path) not in sys.path:
        sys.path.insert(0, str(_path))

import check_shipping_isolation as isolation
import verify_apk

STORE = "lib/arm64-v8a/libassemblies.arm64-v8a.blob.so"
VERSION = 0x80010003
MAX_APK = 128 << 20
MAX_BLOB = 64 << 20
MAX_ASSEMBLIES = 128
MAX_DLL = 32 << 20
MAX_TOTAL = 96 << 20


def _require(ok: bool, reason: str) -> None:
    if not ok:
        raise ValueError(reason)


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _payload(elf: bytes) -> bytes:
    """Locate the SDK's named ELF64 section. Magic bytes elsewhere are irrelevant."""
    _require(64 <= len(elf) <= MAX_BLOB and elf[:7] == b"\x7fELF\x02\x01\x01"
             and struct.unpack_from("<HHI", elf, 16) == (3, 183, 1), "expected AArch64 ELF64 DSO")
    table, = struct.unpack_from("<Q", elf, 40)
    stride, count, names = struct.unpack_from("<HHH", elf, 58)
    _require(stride == 64 and 0 < names < count <= 128 and 64 <= table <= len(elf) - count * stride,
             "invalid ELF section table")
    sections = [struct.unpack_from("<IIQQQQ", elf, table + i * stride) for i in range(count)]
    _, kind, _, _, start, size = sections[names]
    _require(kind == 3 and 0 < size <= 65536 and 64 <= start <= len(elf) - size,
             "invalid ELF section names")
    strings = elf[start:start + size]
    payloads = []
    ranges = [(0, 64), (table, table + count * stride)]
    for name, kind, _, _, offset, size in sections:
        end = strings.find(b"\0", name)
        _require(end >= name, "invalid ELF section name offset")
        if kind == 8:  # SHT_NOBITS has no file bytes.
            _require(strings[name:end] != b"payload", "empty ELF payload")
            continue
        _require(offset + size <= len(elf), "truncated ELF section")
        if strings[name:end] == b"payload":
            _require(kind == 1 and size >= 20, "invalid ELF payload")
            payloads.append((offset, offset + size))
        elif size:
            ranges.append((offset, offset + size))
    _require(len(payloads) == 1, "expected one ELF payload section")
    first, last = payloads[0]
    _require(all(last <= a or first >= b for a, b in ranges), "overlapping ELF payload")
    return elf[first:last]


def _lz4(block: bytes, expected: int) -> bytes:
    """Decode one raw XALZ LZ4 block within its descriptor and declared output size."""
    _require(0 < expected <= MAX_DLL, "invalid XALZ size")
    pos = 0
    output = bytearray()

    def length(value: int) -> int:
        nonlocal pos
        if value == 15:
            while True:
                _require(pos < len(block), "truncated LZ4 length")
                extra = block[pos]
                pos += 1
                value += extra
                if extra < 255:
                    break
        return value

    while pos < len(block):
        token = block[pos]
        pos += 1
        literal = length(token >> 4)
        _require(pos + literal <= len(block) and len(output) + literal <= expected,
                 "invalid LZ4 literal run")
        output.extend(block[pos:pos + literal])
        pos += literal
        if pos == len(block):
            _require(token & 15 == 0 and len(output) == expected and literal >= min(5, expected),
                     "invalid LZ4 final literals")
            return bytes(output)
        _require(pos + 2 <= len(block) and len(output) + 12 <= expected, "invalid LZ4 match position")
        distance, = struct.unpack_from("<H", block, pos)
        pos += 2
        size = length(token & 15) + 4
        _require(0 < distance <= len(output) and len(output) + size <= expected - 5, "invalid LZ4 match")
        # Overlapping matches repeat the dictionary suffix, including distance 1.
        source = len(output) - distance
        pattern = output[source:source + min(size, distance)]
        repeats, tail = divmod(size, len(pattern))
        output.extend(pattern * repeats)
        output.extend(pattern[:tail])
    raise ValueError("missing LZ4 final literals")


def _assemblies(payload: bytes):
    """Accept only the SDK's ARM64 v3 layout with paired .dll/.ni.dll descriptors."""
    _require(20 <= len(payload) <= MAX_BLOB, "invalid assembly store size")
    magic, version, count, indices, index_size = struct.unpack_from("<4s4I", payload)
    _require(magic == b"XABA" and version == VERSION, "unsupported XABA header or version")
    _require(0 < count <= 2 * MAX_ASSEMBLIES and count % 2 == 0
             and indices == 2 * count and index_size == indices * 13, "invalid XABA counts")
    start = 20 + index_size
    cursor = start + count * 28
    _require(cursor <= len(payload), "truncated XABA tables")

    # Each descriptor has two sorted lookup keys. The .ni.dll slots are ignored.
    refs = [0] * count
    previous = -1
    for i in range(indices):
        key, entry, ignored = struct.unpack_from("<QIB", payload, 20 + 13 * i)
        _require(key > previous and entry < count and ignored == entry % 2, "invalid XABA index")
        refs[entry] += 1
        previous = key
    _require(all(n == 2 for n in refs), "incomplete XABA index")
    names = []
    for i in range(count):
        _require(cursor + 4 <= len(payload), "missing XABA name")
        size, = struct.unpack_from("<I", payload, cursor)
        cursor += 4
        _require(0 < size <= 256 and cursor + size <= len(payload), "invalid XABA name length")
        name = payload[cursor:cursor + size].decode("ascii")
        _require(re.fullmatch(r"\w[\w.-]*\.dll", name) is not None, "invalid XABA assembly name")
        if i % 2:
            _require(name == names[-1][:-4] + ".ni.dll", "invalid XABA placeholder name")
        names.append(name)
        cursor += size
    _require(len(set(n.lower() for n in names)) == count, "duplicate XABA assembly name")

    total = 0
    seen = set()
    for i in range(0, count, 2):
        mapping, offset, size, *unused = struct.unpack_from("<14I", payload, start + i * 28)
        _require(mapping == i // 2 and not any(unused), "unexpected XABA descriptor or side data")
        _require(offset == cursor and 12 < size <= len(payload) - cursor, "invalid XABA data extent")
        cursor += size
        marker, index, expected = struct.unpack_from("<4sII", payload, offset)
        _require(marker == b"XALZ" and index < count // 2 and index not in seen, "invalid XALZ header")
        seen.add(index)
        total += expected
        _require(total <= MAX_TOTAL, "XALZ expansion budget exceeded")
        yield names[i], index, _lz4(payload[offset + 12:cursor], expected)
    _require(cursor == len(payload), "unclaimed bytes in XABA payload")


def _check_ready_to_run(data: bytes) -> None:
    """Constrain the general PE reader to this SDK's managed ARM64 images."""
    _require(len(data) >= 64 and data[:2] == b"MZ", "missing managed PE header")
    pe, = struct.unpack_from("<I", data, 60)
    opt = pe + 24
    sections = opt + 240
    _require(pe >= 64 and sections <= len(data) and data[pe:pe + 4] == b"PE\0\0", "invalid managed PE")
    machine, count = struct.unpack_from("<HH", data, pe + 4)
    # The CoreCLR ReadyToRun machine field differs from native ARM64 (0xaa64).
    _require(machine == 0xD11D and 0 < count <= 16 and sections + count * 40 <= len(data)
             and struct.unpack_from("<H", data, pe + 20)[0] == 240
             and struct.unpack_from("<H", data, opt)[0] == 0x20B
             and struct.unpack_from("<I", data, opt + 108)[0] == 16
             and struct.unpack_from("<II", data, opt + 120) == (0, 0), "unsupported ReadyToRun PE")
    regions = []
    for i in range(count):
        rva, size, offset = struct.unpack_from("<III", data, sections + i * 40 + 12)
        _require(offset + size <= len(data), "truncated managed PE section")
        regions.append((rva, size, offset))

    def resolve(address: int, length: int) -> int:
        for start, size, offset in regions:
            if start <= address and address + length <= start + size:
                return offset + address - start
        raise ValueError("managed PE directory outside sections")

    rva, length = struct.unpack_from("<II", data, opt + 112 + 14 * 8)
    _require(length == 72, "invalid CLR header size")
    cli = resolve(rva, length)
    size, _, meta, length = struct.unpack_from("<4I", data, cli)
    _require(size == 72 and length >= 4, "invalid CLR metadata size")
    address = resolve(meta, length)
    _require(data[address:address + 4] == b"BSJB", "invalid CLR metadata")

    # The generic PE scanner skips malformed debug rows. This SDK emits
    # CodeView, checksum and reproducibility entries. Reject unreadable paths.
    rva, length = struct.unpack_from("<II", data, opt + 112 + 6 * 8)
    if rva or length:
        # The SDK's Resource.Designer assembly retains an in-section RVA
        # for an empty debug directory. Resolve the address even for size 0.
        _require(rva != 0 and length <= 64 * 28 and length % 28 == 0, "invalid PE debug directory size")
        debug = resolve(rva, length)
        for entry in range(debug, debug + length, 28):
            kind, size, address, offset = struct.unpack_from("<4I", data, entry + 12)
            if kind == 16:
                _require(size == 0, "invalid reproducible build record")
                continue
            _require(kind in (2, 19) and size > 0 and offset == resolve(address, size),
                     "unsupported PE debug entry")
            if kind == 2:
                record = data[offset:offset + size]
                _require(25 < size <= 4120 and record[:4] == b"RSDS"
                         and record.find(b"\0", 24) == size - 1, "invalid CodeView path")


def scan_store(
    blob: bytes,
    *,
    runtime_provenance: tuple[str | Path, str] | isolation.RuntimeProvenanceManifest | None = None,
) -> dict:
    provenance = (
        runtime_provenance
        if isinstance(runtime_provenance, isolation.RuntimeProvenanceManifest)
        else isolation._load_runtime_provenance(
            runtime_provenance, expected_target="android", extra_prefixes=()
        )
        if runtime_provenance is not None
        else None
    )
    assemblies = {}
    findings: list[isolation.Finding] = []
    file_digests: dict[str, str] = {}
    for name, index, data in _assemblies(_payload(blob)):
        _check_ready_to_run(data)
        digest = _sha(data)
        location = f"{STORE}!{name}"
        file_digests[location] = digest
        collector = isolation._FindingCollector()
        metadata = isolation._scan_pe_bytes(data, location, collector)
        assemblies[name] = {"index": index, "bytes": len(data), "sha256": digest,
                            "pdbPaths": metadata["pdbPaths"]}
        # CodeView and a printable run can expose exactly the same path.
        # Keep the more specific PE location (visited first) once per DLL.
        seen = set()
        for finding in collector.findings:
            key = (finding.ruleId, finding.match)
            if key not in seen:
                seen.add(key)
                findings.append(finding)
    _require({"NovaAndroid.dll", "NovaAndroid.r2r.dll", "Mono.Android.Runtime.dll",
              "System.Private.CoreLib.dll"} <= assemblies.keys(), "missing required Android assemblies")
    provenance_report: dict[str, object] | None = None
    if provenance is not None:
        findings, provenance_report = isolation._apply_runtime_provenance(
            findings,
            file_digests=file_digests,
            provenance=provenance,
        )
    serialized = [finding.to_dict() for finding in findings]
    result = {
        "member": STORE,
        "sha256": _sha(blob),
        "version": VERSION,
        "assemblies": assemblies,
        "expandedBytes": sum(d["bytes"] for d in assemblies.values()),
        "status": "FAILED" if serialized else "PASSED",
        "findingCount": len(serialized),
        "findings": serialized,
    }
    if provenance_report is not None:
        result["runtimeProvenance"] = provenance_report
    return result


def audit_package(
    package: Path,
    pin: str,
    *,
    runtime_provenance: tuple[str | Path, str] | None = None,
) -> dict:
    provenance = (
        isolation._load_runtime_provenance(
            runtime_provenance, expected_target="android", extra_prefixes=()
        )
        if runtime_provenance is not None
        else None
    )
    apk = package / "app/NovaGame.apk"
    receipt_path = package / "receipt.json"
    for path in (package, receipt_path, apk.parent, apk):
        isolation._reject_symlink(path)
    _require(receipt_path.is_file() and receipt_path.stat().st_size <= 1 << 20, "invalid receipt size")
    _require(apk.is_file() and 0 < apk.stat().st_size <= MAX_APK, "invalid APK size")
    receipt = verify_apk._load_receipt(package, pin)
    _require(receipt["language"] == "managed" and receipt["profile"] == "shipping",
             "expected a managed shipping package")
    _require(re.fullmatch(r"[a-f0-9]{64}", receipt["buildId"]) is not None, "invalid build ID")
    for tag in ("p", "q"):
        delivery = receipt["content"][tag]["delivery"]
        _require(re.fullmatch(r"[a-f0-9]{64}", delivery) is not None
                 and receipt["files"][tag + "/delivery.json"] == delivery, "invalid delivery digest")
    raw = apk.read_bytes()
    digest = _sha(raw)
    _require(digest == receipt["files"]["NovaGame.apk"], "APK digest mismatch")
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        entries = isolation._validate_zip_entries(archive, apk.name)
        _require(len(entries) <= 512 and sum(e.file_size for e in entries) <= 256 << 20,
                 "APK expansion budget exceeded")
        stores = [e for e in entries if Path(e.filename).name.lower().startswith("libassemblies")]
        _require(len(stores) == 1 and stores[0].filename == STORE and stores[0].file_size <= MAX_BLOB,
                 "expected one ARM64 assembly store")
        _require(not any(e.filename.lower().endswith(".dll") for e in entries), "unexpected loose DLL")
        blob = archive.read(stores[0])
    del raw
    apk_info = verify_apk.inspect_apk_contents(apk, receipt)
    expanded = scan_store(blob, runtime_provenance=provenance)
    original = isolation.audit_android_apk(apk, runtime_provenance=runtime_provenance)
    _require(original["sha256"] == apk_info["apkSha256"] == digest,
             "APK changed during audit")
    passed = original["status"] == expanded["status"] == "PASSED"
    shipping_isolation = {
        key: original[key] for key in ("schema", "status", "findingCount", "summaryByCategory")
    }
    if "runtimeProvenance" in original:
        shipping_isolation["runtimeProvenance"] = original["runtimeProvenance"]
    return {
        "schema": "nova.platform.android.assembly_store.v1",
        "status": "PASSED_OFFLINE_ONLY" if passed else "FAILED",
        "deviceExecution": "not_run", "receiptPin": pin, "apkSha256": original["sha256"],
        "backend": receipt["backend"], "language": receipt["language"], "profile": receipt["profile"],
        "shippingIsolation": shipping_isolation,
        "assemblyStore": expanded,
    }


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--pin", required=True, help="pinned receipt.json SHA-256")
    parser.add_argument(
        "--runtime-provenance",
        nargs=2,
        metavar=("MANIFEST", "SHA256"),
        default=None,
        help="opt-in SHA-256 pinned third-party runtime provenance manifest",
    )
    args = parser.parse_args(argv)
    provenance_arg = tuple(args.runtime_provenance) if args.runtime_provenance is not None else None
    try:
        report = audit_package(args.package, args.pin, runtime_provenance=provenance_arg)
    except (ValueError, OSError, KeyError, TypeError, AttributeError, struct.error,
            zipfile.BadZipFile, zlib.error, RuntimeError) as exc:
        print(f"Android assembly store input error: {exc}", file=sys.stderr)
        return 2
    print(json.dumps(report, indent=2, sort_keys=True))
    return 0 if report["status"] == "PASSED_OFFLINE_ONLY" else 1


if __name__ == "__main__":
    raise SystemExit(main())
