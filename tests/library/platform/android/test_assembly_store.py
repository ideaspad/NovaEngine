"""Offline assembly store regressions for LBSHIP-04. Run with python -B."""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_assembly_store as check


def sha(data):
    return hashlib.sha256(data).hexdigest()


def literal(data, match=0):
    remainder = len(data) - 15
    size = b"" if remainder < 0 else b"\xff" * (remainder // 255) + bytes([remainder % 255])
    return bytes([min(len(data), 15) * 16 + match]) + size + data


def pe(path=b""):
    """Minimal ReadyToRun headers and a CodeView record for the real PE reader."""
    data = bytearray(1024)
    data[:2] = b"MZ"
    struct.pack_into("<I", data, 60, 64)
    struct.pack_into("<4sHH", data, 64, b"PE\0\0", 0xD11D, 1)
    struct.pack_into("<H", data, 84, 240)
    struct.pack_into("<H", data, 88, 0x20B)
    struct.pack_into("<I", data, 88 + 108, 16)
    struct.pack_into("<8s4I", data, 328, b".text", 512, 4096, 512, 512)
    struct.pack_into("<II", data, 88 + 112 + 14 * 8, 4096, 72)
    struct.pack_into("<4I", data, 512, 72, 0, 4096 + 72, 32)
    data[584:588] = b"BSJB"
    if path:
        struct.pack_into("<II", data, 88 + 112 + 6 * 8, 4096 + 128, 28)
        struct.pack_into("<4I", data, 640 + 12, 2, 25 + len(path), 4096 + 256, 768)
        data[768:772] = b"RSDS"
        data[792:792 + len(path)] = path
    return bytes(data)


NAMES = ("System.Private.CoreLib", "Mono.Android.Runtime", "NovaAndroid", "NovaAndroid.r2r")
DESCRIPTORS = 20 + len(NAMES) * 4 * 13


def store(first=None, block=None, names=NAMES):
    names_blob = bytearray()
    for base in names:
        for suffix in (".dll", ".ni.dll"):
            raw = (base + suffix).encode()
            names_blob.extend(struct.pack("<I", len(raw)) + raw)
    count = len(names) * 2
    index = b"".join(struct.pack("<QIB", k, k % count, k % 2) for k in range(2 * count))
    header = struct.pack("<4s4I", b"XABA", check.VERSION, count, count * 2, len(index)) + index
    table = bytearray(count * 28)
    data = bytearray()
    for i in range(len(names)):
        dll = first if i == 0 and first is not None else pe()
        encoded = block if i == 0 and block is not None else literal(dll)
        extent = struct.pack("<4sII", b"XALZ", len(names) - 1 - i, len(dll)) + encoded
        offset = len(header) + len(table) + len(names_blob) + len(data)
        struct.pack_into("<3I", table, i * 56, i, offset, len(extent))
        data.extend(extent)
    return bytes(header + table + names_blob + data)


def elf(payload):
    wrapper = bytearray(320)
    wrapper[:7] = b"\x7fELF\x02\x01\x01"
    struct.pack_into("<HHI", wrapper, 16, 3, 183, 1)
    struct.pack_into("<Q", wrapper, 40, 64)
    struct.pack_into("<HHHH", wrapper, 56, 0, 64, 3, 1)
    strings = b"\0.shstrtab\0payload\0"
    struct.pack_into("<IIQQQQ", wrapper, 128, 1, 3, 0, 0, 256, len(strings))
    struct.pack_into("<IIQQQQ", wrapper, 192, 11, 1, 0, 0, 320, len(payload))
    wrapper[256:256 + len(strings)] = strings
    return bytes(wrapper) + payload


def hidden_path():
    # The middle six bytes are a match, so the raw Android string pass sees
    # neither a drive + directory + filename nor an absolute CodeView path.
    data = bytearray(pe(b"F:/folder/app.pdb"))
    data[700:706] = b"folder"
    block = literal(data[:795], 2) + struct.pack("<H", 95) + literal(data[801:])
    return store(bytes(data), block)


def package(root, payload, *, profile="shipping", language="managed", extra=None):
    app = root / "app"
    app.mkdir(exist_ok=True)
    files = {}
    receipt = {
        "schema": "nova.platform.app.v1", "target": "android", "linked": True,
        "entry": "NovaGame.apk", "language": language, "profile": profile, "backend": "gles3",
        "buildId": "a" * 64, "content": {}, "files": files,
    }
    apk = app / "NovaGame.apk"
    with zipfile.ZipFile(apk, "w") as zf:
        zf.writestr("AndroidManifest.xml", b"manifest")
        zf.writestr("lib/arm64-v8a/libcoreclr.so", elf(b"core"))
        host = elf(b"host") + receipt["buildId"].encode()
        for tag in ("p", "q"):
            for name in ("delivery.json", "catalog.json", "startup.pack", "onDemand.pack"):
                raw = b'{"profile":"shipping"}' if name.endswith(".json") else b"assets"
                files[tag + "/" + name] = sha(raw)
                zf.writestr(f"assets/{tag}/{name}", raw)
            digest = files[tag + "/delivery.json"]
            receipt["content"][tag] = {"delivery": digest}
            host += digest.encode()
        zf.writestr("lib/arm64-v8a/libnova_android_host.so", host)
        if payload is not None:
            zf.writestr(check.STORE, elf(payload))
        if extra:
            zf.writestr(extra, b"forbidden")
    files["NovaGame.apk"] = sha(apk.read_bytes())
    encoded = json.dumps(receipt).encode()
    (root / "receipt.json").write_bytes(encoded)
    return sha(encoded)


class StoreTests(unittest.TestCase):
    def test_expansion_and_pe_identity(self):
        result = check.scan_store(elf(store()))
        self.assertEqual(result["status"], "PASSED")
        self.assertEqual(result["expandedBytes"], 4096)
        self.assertEqual(result["findings"], [])
        for i, base in enumerate(NAMES):
            entry = result["assemblies"][base + ".dll"]
            self.assertEqual(entry["index"], 3 - i)
            self.assertEqual(entry["sha256"], sha(pe()))

    def test_legitimate_overlapping_match_and_extensions(self):
        for count in (12, 19, 274, 536):
            extra = count - 19
            length = b"" if extra < 0 else b"\xff" * (extra // 255) + bytes([extra % 255])
            block = literal(b"x", min(count - 4, 15)) + b"\x01\0" + length + literal(b"12345")
            self.assertEqual(check._lz4(block, count + 6), b"x" * (count + 1) + b"12345")

    def test_bad_lz4_bounds(self):
        cases = [
            (b"", 5), (b"\xf0\xff", 100), (b"\x50a", 5), (literal(b"ABC"), 2),
            (literal(b"12345"), 6), (b"\x10a\0\0\x5012345", 13),
            (b"\x10a\2\0\x5012345", 13), (b"\x1fa\1\0\xff", 300),
            (b"\x1fa\1\0\x00\x5012345", 20), (b"\x14a\1\0\x401234", 13),
            (literal(b"12345") + b"\0", 5), (literal(b"12345", 1), 5),
            (literal(b"A"), check.MAX_DLL + 1),
        ]
        for block, size in cases:
            with self.subTest(block=block, size=size), self.assertRaises(ValueError):
                check._lz4(block, size)

    def test_elf_payload_required_by_name_and_section(self):
        raw = elf(store())
        for offset, patch_bytes in (
            (4, b"\x01"), (5, b"\x02"), (18, b"\x3e"), (40, b"\xff" * 8),
            (60, b"\xff\xff"), (192, bytes(4)), (196, b"\x08"),
            (216, bytes(8)), (224, b"\xff" * 8), (267, b"X"),
        ):
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check.scan_store(raw[:offset] + patch_bytes + raw[offset + len(patch_bytes):])
        with self.assertRaises(ValueError):
            check.scan_store(raw[:-1])

    def test_invalid_store_layout(self):
        raw = store()
        table = DESCRIPTORS
        first = raw.index(b"XALZ")
        bad = [
            (0, 0), (4, check.VERSION + 1), (8, 0), (8, 2 * check.MAX_ASSEMBLIES + 2),
            (12, 0), (16, 0), (28, 90), (33, 0), (table, 33),
            (table + 4, first + 4), (table + 8, 2), (table + 12, 99),
            (table + 28, 1), (table + 56 + 4, first),
            (table + 2 * len(NAMES) * 28, 257), (first, 0),
            (first + 4, 0), (first + 8, 0), (first + 8, check.MAX_DLL + 1),
        ]
        for offset, number in bad:
            with self.subTest(offset=offset, number=number), self.assertRaises(ValueError):
                check.scan_store(elf(raw[:offset] + struct.pack("<I", number) + raw[offset + 4:]))
        for malformed in (raw[:15], raw[:table + 3], raw[:-1], raw + b"extra",
                          store(names=NAMES[:-1]), store(names=NAMES + ("NovaAndroid",)),
                          raw.replace(b".ni.dll", b".xx.dll")):
            with self.assertRaises(ValueError):
                check.scan_store(elf(malformed))

    def test_expansion_caps(self):
        for policy, limit in (("MAX_TOTAL", 4095), ("MAX_ASSEMBLIES", 3),
                              ("MAX_DLL", 1023), ("MAX_BLOB", 350)):
            with self.subTest(policy=policy), patch.object(check, policy, limit), self.assertRaises(ValueError):
                check.scan_store(elf(store()))

    def test_bad_ready_to_run_image(self):
        for offset in (0, 60, 64, 68, 70, 84, 89, 196, 208, 312, 316, 348, 512, 520, 584):
            image = bytearray(pe())
            image[offset:offset + 4] = b"\xff" * 4
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check.scan_store(elf(store(bytes(image))))

    def test_corrupt_codeview_does_not_fall_back_to_printable_strings(self):
        for offset in (248, 252, 652, 656, 660, 664, 768, 801):
            image = bytearray(pe(b"local.pdb"))
            image[offset:offset + 4] = b"\xff" * 4
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                check.scan_store(elf(store(bytes(image))))

    def test_empty_debug_table_requires_a_valid_section_address(self):
        image = bytearray(pe())
        struct.pack_into("<II", image, 248, 4096 + 128, 0)
        self.assertEqual(check.scan_store(elf(store(bytes(image))))["status"], "PASSED")
        struct.pack_into("<I", image, 248, 0xFFFF)
        with self.assertRaises(ValueError):
            check.scan_store(elf(store(bytes(image))))

    def test_existing_rules_include_utf16_and_inspection(self):
        image = bytearray(pe())
        image[800:824] = "sources.json".encode("utf-16-le")
        image[840:851] = b"novaInspect"
        findings = check.scan_store(elf(store(bytes(image))))["findings"]
        self.assertTrue(any(f["category"] == "sources_json" and f["encoding"] == "utf-16-le" for f in findings))
        self.assertTrue(any("novaInspect" in f["match"] for f in findings))


class PackageTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def run_cli(self, pin, expected):
        stdout, stderr = io.StringIO(), io.StringIO()
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            code = check.main(["--package", str(self.root), "--pin", pin])
        self.assertEqual(code, expected, stderr.getvalue())
        if code == 2:
            self.assertEqual(stdout.getvalue(), "")
            self.assertIn("input error", stderr.getvalue())
            return None
        self.assertEqual(stderr.getvalue(), "")
        return json.loads(stdout.getvalue())

    def test_clean_and_read_only(self):
        pin = package(self.root, store())
        before = {p: sha(p.read_bytes()) for p in self.root.rglob("*") if p.is_file()}
        report = self.run_cli(pin, 0)
        self.assertEqual(report["receiptPin"], pin)
        self.assertEqual(report["status"], "PASSED_OFFLINE_ONLY")
        self.assertEqual(report["deviceExecution"], "not_run")
        self.assertEqual(before, {p: sha(p.read_bytes()) for p in self.root.rglob("*") if p.is_file()})

    def test_codeview_revealed_only_by_decompression(self):
        report = self.run_cli(package(self.root, hidden_path()), 1)
        self.assertEqual(report["shippingIsolation"]["findingCount"], 0)
        self.assertEqual(report["assemblyStore"]["findingCount"], 1)
        finding, = report["assemblyStore"]["findings"]
        self.assertEqual(finding["encoding"], "pe-codeview")
        self.assertEqual(finding["match"], "F:/folder/app.pdb")

    def test_report_does_not_add_overlapping_findings(self):
        report = self.run_cli(package(self.root, store(pe(b"/Users/ci/work/example.pdb"))), 1)
        self.assertEqual(report["shippingIsolation"]["findingCount"], 1)
        self.assertEqual(report["assemblyStore"]["findingCount"], 1)
        self.assertNotIn("findingCount", report)

    def test_original_gate_still_blocks(self):
        report = self.run_cli(package(self.root, store(), extra="private.hpp"), 1)
        self.assertEqual(report["shippingIsolation"]["status"], "FAILED")
        self.assertEqual(report["assemblyStore"]["status"], "PASSED")

    def test_wrong_package_format_or_pin_never_passes(self):
        for bad in ({"profile": "development"}, {"language": "native"}, {"extra": "app.dll"},
                    {"extra": "sources.json"},
                    {"extra": "lib/arm64-v8a/libassemblies.other.blob.so"}):
            with self.subTest(bad=bad):
                self.run_cli(package(self.root, store(), **bad), 2)
        for payload in (None, b"corrupt", store()[:-1]):
            self.run_cli(package(self.root, payload), 2)
        pin = package(self.root, store())
        self.run_cli("f" * 64, 2)
        with (self.root / "app/NovaGame.apk").open("ab") as stream:
            stream.write(b"modified")
        self.run_cli(pin, 2)

    def test_receipt_integrity_and_zip_corruption(self):
        for mutate in (
            lambda raw: raw.replace(b'"linked": true', b'"linked": true, "linked": true'),
            lambda raw: raw.replace(b'"buildId": "' + b"a" * 64 + b'"', b'"buildId": ""'),
            lambda raw: raw.replace(b'"delivery": "', b'"delivery": "0'),
        ):
            package(self.root, store())
            path = self.root / "receipt.json"
            raw = mutate(path.read_bytes())
            path.write_bytes(raw)
            self.run_cli(sha(raw), 2)
        package(self.root, store())
        apk = self.root / "app/NovaGame.apk"
        raw = apk.read_bytes().replace(b"XABA", b"YABA", 1)
        apk.write_bytes(raw)
        receipt = json.loads(path.read_bytes())
        receipt["files"]["NovaGame.apk"] = sha(raw)
        path.write_bytes(json.dumps(receipt).encode())
        self.run_cli(sha(path.read_bytes()), 2)


if __name__ == "__main__":
    unittest.main()
