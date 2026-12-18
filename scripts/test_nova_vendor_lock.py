"""Local daScript lock regressions without a compiler or external dependencies."""
import hashlib
import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
VENDOR = runpy.run_path(str(ROOT / "scripts/nova_vendor_lock.py"))
DAS = runpy.run_path(str(ROOT / "engine/modules/dascript/verify.py"))


class VendorLockTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.cache = Path(temp.name)
        self.wasm = self.cache / "wasm"
        self.restore = self.cache / "other restore root"
        self.lock = self.cache / "frozen.json"
        self.files = {
            "daslangHostSha256": self.cache / "native/nova_daslang_host.exe",
            "libNanoWasmSha256": self.wasm / "libnova_das_nano.a",
            "libFullWasmSha256": self.restore / "libnova_das_full.a",
            "libIsolatedOzWasmSha256": self.restore / "libnova_das_isolated_oz.a",
            "libUriparserWasmSha256": self.restore / "libnova_das_uriparser.a",
        }
        self.pins = {}
        for key, path in self.files.items():
            path.parent.mkdir(exist_ok=True)
            payload = key.encode()
            path.write_bytes(payload)
            self.pins[key] = hashlib.sha256(payload).hexdigest()
            if path.parent == self.restore:
                (self.wasm / path.name).write_bytes(payload)
        self.lock.write_text(json.dumps(self.pins), encoding="utf-8")
        self.enterContext(patch.dict(os.environ, {
            "NOVA_VENDOR_LOCK": str(self.lock), "NOVA_RESTORE_CACHE_DIR": str(self.restore),
            "NOVA_ALLOW_CUSTOM_DAS_ARCHIVES": "",
        }))

    def test_uppercase_and_split_cache(self):
        self.lock.write_text(json.dumps({k: v.upper() for k, v in self.pins.items()}), encoding="utf-8")
        self.assertEqual(VENDOR["verify_vendor_lock"](self.lock, self.cache, self.restore), self.pins)
        self.assertEqual(DAS["check_archives"](self.wasm, "wasm"),
                         [self.wasm / "libnova_das_full.a", self.wasm / "libnova_das_uriparser.a"])

    def test_schema_requires_exact_keys_and_sha256(self):
        for content in ("{", "[]", "null", '""', json.dumps(dict(self.pins, extra="0"*64)),
                        json.dumps(dict(list(self.pins.items())[1:])),
                        '{"daslangHostSha256":"' + "f"*64 + '",' + json.dumps(self.pins)[1:],
                        *(json.dumps(dict(self.pins, libFullWasmSha256=bad))
                          for bad in (None, 7, True, "f"*63, "0"*65, "g"*64, "0"*64 + "\n"))):
            with self.subTest(content=content):
                self.lock.write_text(content, encoding="utf-8")
                with self.assertRaises(ValueError):
                    VENDOR["load_vendor_lock"](self.lock)

    def test_missing_or_empty_lock_does_not_fall_back(self):
        self.lock.unlink()
        for value in (str(self.lock), ""):
            with self.subTest(value=value), patch.dict(os.environ, {"NOVA_VENDOR_LOCK": value}):
                with self.assertRaisesRegex(RuntimeError, "NOVA_VENDOR_LOCK"):
                    DAS["check_archives"](self.wasm, "wasm", allow_custom=True)

    def test_all_five_covered_even_with_custom_archives(self):
        for name, path in self.files.items():
            with self.subTest(name=name):
                original = path.read_bytes()
                path.write_bytes(b"other batch")
                with self.assertRaisesRegex(RuntimeError, name):
                    DAS["check_archives"](self.wasm, "wasm", allow_custom=True)
                path.unlink()
                with self.assertRaisesRegex(ValueError, path.name):
                    VENDOR["verify_vendor_lock"](self.lock, self.cache, self.restore)
                path.write_bytes(original)

    def test_local_copy_cannot_substitute_for_frozen_artifact(self):
        full = self.wasm / "libnova_das_full.a"
        full.write_bytes(b"other batch")
        override = {full.name: hashlib.sha256(full.read_bytes()).hexdigest()}
        (self.wasm / "checksums.json").write_text(json.dumps(override), encoding="utf-8")
        with patch.dict(os.environ, {"NOVA_ALLOW_CUSTOM_DAS_ARCHIVES": "1"}):
            with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch vs NOVA_VENDOR_LOCK"):
                DAS["check_archives"](self.wasm, "wasm")

    def test_no_lock_preserves_original_pins(self):
        del os.environ["NOVA_VENDOR_LOCK"]
        with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch"):
            DAS["check_archives"](self.wasm, "wasm")
        legacy = (self.pins["libFullWasmSha256"], self.pins["libUriparserWasmSha256"])
        with patch.dict(DAS["HASHES"], {"wasm": legacy}):
            self.assertEqual(len(DAS["check_archives"](self.wasm, "wasm")), 2)
