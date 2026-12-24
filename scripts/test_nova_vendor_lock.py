"""Local daScript lock regressions without a compiler or external dependencies."""
import hashlib
import hmac
import json
import os
from pathlib import Path
import runpy
import stat
import subprocess
import sys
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

    def test_corrupt_lockfiles_rejected(self):
        bad_raw_payloads = [
            b"",
            b"\xff\xfeinvalid-utf8",
            b"\xef\xbb\xbf" + json.dumps(self.pins).encode("utf-8"),
            json.dumps(self.pins).encode("utf-8") + b"\x00",
            b" " * (70 * 1024) + json.dumps(self.pins).encode("utf-8"),
            ('{"daslangHostSha256":NaN,"libFullWasmSha256":"' + "0" * 64 + '",'
             '"libIsolatedOzWasmSha256":"' + "0" * 64 + '","libNanoWasmSha256":"' + "0" * 64 + '",'
             '"libUriparserWasmSha256":"' + "0" * 64 + '"}').encode("utf-8"),
            json.dumps(dict(self.pins, daslangHostSha256="\u0660" * 64)).encode("utf-8"),
            json.dumps(dict(self.pins, daslangHostSha256=" " + "0" * 64)).encode("utf-8"),
        ]
        for raw in bad_raw_payloads:
            with self.subTest(size=len(raw), head=raw[:24]):
                self.lock.write_bytes(raw)
                with self.assertRaises(ValueError):
                    VENDOR["load_vendor_lock"](self.lock)

    def test_path_traversal_and_whitespace_paths_rejected(self):
        sub = self.cache / "sub"
        sub.mkdir()
        trav_lock = sub / ".." / "frozen.json"
        with self.assertRaises(ValueError):
            VENDOR["load_vendor_lock"](trav_lock)
        with self.assertRaises(ValueError):
            VENDOR["verify_vendor_lock"](self.lock, sub / "..", self.restore)
        with self.assertRaises(ValueError):
            VENDOR["verify_vendor_lock"](self.lock, self.cache, sub / ".." / self.restore.name)
        for bad_env in (
            {"NOVA_VENDOR_LOCK": str(trav_lock)},
            {"NOVA_VENDOR_LOCK": "   "},
            {"NOVA_RESTORE_CACHE_DIR": str(sub / ".." / self.restore.name)},
            {"NOVA_RESTORE_CACHE_DIR": "   "},
        ):
            with self.subTest(bad_env=bad_env), patch.dict(os.environ, bad_env):
                with self.assertRaisesRegex(RuntimeError, "NOVA_VENDOR_LOCK"):
                    VENDOR["configured_vendor_lock"](self.cache)

    def test_symlink_and_junction_guards(self):
        # Simulated symlink on lockfile must be rejected.
        real_lstat = os.lstat

        def fake_lstat_target(target_name):
            def _wrapped(path, *args, **kwargs):
                st = real_lstat(path, *args, **kwargs)
                if Path(path).name == target_name:
                    return os.stat_result((stat.S_IFLNK | 0o777, *st[1:]))
                return st
            return _wrapped

        with patch.object(VENDOR["os"], "lstat", side_effect=fake_lstat_target(self.lock.name)):
            with self.assertRaisesRegex(ValueError, "symlink"):
                VENDOR["load_vendor_lock"](self.lock)

        with patch.object(VENDOR["os"], "lstat", side_effect=fake_lstat_target("libnova_das_nano.a")):
            with self.assertRaisesRegex(ValueError, "symlink"):
                VENDOR["verify_vendor_lock"](self.lock, self.cache, self.restore)

        # Real Windows NTFS directory junctions replacing restore/wasm cache must be rejected.
        if sys.platform == "win32":
            junc = self.cache / "junc_restore"
            subprocess.run(["cmd", "/c", "mklink", "/J", str(junc), str(self.restore)],
                           check=True, capture_output=True)
            self.addCleanup(lambda: junc.rmdir() if junc.exists() else None)
            with self.assertRaisesRegex(ValueError, "symlink|junction"):
                VENDOR["verify_vendor_lock"](self.lock, self.cache, junc)

            # Default restore directory as a junction must fail closed via configured_vendor_lock.
            default_junc = self.cache / "restore"
            subprocess.run(["cmd", "/c", "mklink", "/J", str(default_junc), str(self.restore)],
                           check=True, capture_output=True)
            self.addCleanup(lambda: default_junc.rmdir() if default_junc.exists() else None)
            with patch.dict(os.environ, {"NOVA_RESTORE_CACHE_DIR": ""}):
                with self.assertRaisesRegex(RuntimeError, "NOVA_VENDOR_LOCK: .*(symlink|junction)"):
                    VENDOR["configured_vendor_lock"](self.cache)

            # Intermediate wasm directory as a junction must also be rejected.
            real_wasm = self.cache / "wasm_real"
            self.wasm.rename(real_wasm)
            self.addCleanup(lambda: (self.wasm.rmdir() if self.wasm.exists() else None,
                                     real_wasm.rename(self.wasm) if real_wasm.exists() else None))
            subprocess.run(["cmd", "/c", "mklink", "/J", str(self.wasm), str(real_wasm)],
                           check=True, capture_output=True)
            with self.assertRaisesRegex(ValueError, "symlink|junction"):
                VENDOR["verify_vendor_lock"](self.lock, self.cache, self.restore)

    def test_constant_time_digest_compare_used(self):
        calls = []
        real_compare = hmac.compare_digest

        def spy(a, b):
            calls.append((a, b))
            return real_compare(a, b)

        with patch.object(VENDOR["hmac"], "compare_digest", side_effect=spy):
            self.assertEqual(VENDOR["verify_vendor_lock"](self.lock, self.cache, self.restore), self.pins)
        self.assertEqual(len(calls), 5)

    def test_empty_zero_byte_artifact_rejected_even_with_matching_hash(self):
        nano = self.files["libNanoWasmSha256"]
        nano.write_bytes(b"")
        pins = dict(self.pins, libNanoWasmSha256=hashlib.sha256(b"").hexdigest())
        self.lock.write_text(json.dumps(pins), encoding="utf-8")
        with self.assertRaises(ValueError):
            VENDOR["verify_vendor_lock"](self.lock, self.cache, self.restore)
