"""Isolated negative controls for the eight-report preflight. No device assertions."""
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import prepare_release_targets as prepare
import test_shipping_isolation as binary


def sha(value):
    return hashlib.sha256(value).hexdigest()


class TargetPreparationTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_archive_inventory_and_contents_are_bound_to_the_matrix(self):
        key = "windows/shipping/native"
        path = self.root / "windows-shipping-native.zip"
        entries = {"receipt.json": b"{}", "app/NovaGame.exe": b"app"}
        row = {"receipt": sha(b"{}"), "files": {"NovaGame.exe": sha(b"app")}}

        def check(files):
            with zipfile.ZipFile(path, "w") as archive:
                for name, data in files.items():
                    archive.writestr(zipfile.ZipInfo(name), data)
            meta = {"file": path.name, "size": path.stat().st_size, "sha256": sha(path.read_bytes())}
            prepare.verify_zip(self.root, key, meta, row)
            return meta

        meta = check(entries)
        for field, value in (("size", 0), ("sha256", "0" * 64), ("file", "../escape.zip")):
            with self.subTest(field=field), self.assertRaises(ValueError):
                prepare.verify_zip(self.root, key, {**meta, field: value}, row)
        for change in ({"receipt.json": b"wrong"}, {"app/NovaGame.exe": b"bad"}, {"app/sources.json": b"x"}):
            with self.subTest(change=change), self.assertRaisesRegex(ValueError, "archive"):
                check({**entries, **change})
        self.assertEqual(check(entries), meta)

    def test_verify_package_checks_both_cooked_blocks_and_the_whole_kit(self):
        folder = self.root / "shipping-native"
        kit = self.root / "kit"
        (folder / "src").mkdir(parents=True)
        (folder / "work").mkdir()
        (folder / "src/main.cpp").write_bytes(b"test")
        (folder / "work/entry.map").write_bytes(b"map")
        kit.mkdir()
        header = kit / "unused.hpp"
        header.write_bytes(b"header")
        kit_pin = prepare.write_new(kit / "kit.json", {
            "schema": "nova.platform.kit.v1", "target": "web", "languageBuildId": "build",
            "sdkSha256": sha(b"sdk"), "files": prepare.builder._files(kit)})
        row = dict(target="web", profile="shipping", language="native", files={}, content={}, buildId="app")
        inputs = dict(project="demo", kit=kit_pin, tools="tools", sources=prepare.builder._files(folder / "src"),
                      sdkSha256=sha(b"sdk"))
        receipt = dict(row, inputs=inputs, sdkBuildId="build", archives={}, map="entry.map", mapSha256=sha(b"map"))
        row.update(receipt=prepare.write_new(folder / "receipt.json", receipt), tools="tools", kit=kit_pin, assets={})
        for name in ("p", "q"):
            slot = folder / "app" / name
            slot.mkdir(parents=True)
            data = b"NBL1" + name.encode()
            (slot / "startup.pack").write_bytes(data)
            (slot / "onDemand.pack").touch()
            item = dict(key=name, typeGuid="kind", pack="startup", offset=0, size=len(data), sha256=sha(data))
            prepare.write_new(slot / "catalog.json", {"graph": {"startup": ["id"], "onDemand": []},
                                                     "assets": {"id": item}})
            row["assets"][name] = {"id": [name, "kind", sha(data)]}
        key = "web/shipping/native"
        args = (self.root, folder, {"builds": {key: row}, "project": "demo"}, key)
        # The independent deployment scanner has its own tests. Use real
        # files for package identity, catalog blocks, kit, map and sources.
        with patch.object(prepare.builder, "_deployment"):
            self.assertEqual(prepare.verify_package(*args), receipt)
            for slot in ("p", "q"):
                old = row["assets"][slot]
                row["assets"][slot] = {}
                with self.subTest(slot=slot), self.assertRaisesRegex(ValueError, "asset blocks"):
                    prepare.verify_package(*args)
                row["assets"][slot] = old
            header.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "unused.hpp"):
                prepare.verify_package(*args)
            header.write_bytes(b"header")
            self.assertEqual(prepare.verify_package(*args), receipt)

    def test_pinned_input_rejects_missing_digest_duplicate_keys_and_overwrite(self):
        path = self.root / "receipt.json"
        pin = prepare.write_new(path, {"ok": True})
        self.assertEqual(prepare.pinned(path, pin), {"ok": True})
        for bad in (None, "", "0" * 64):
            with self.assertRaises(ValueError):
                prepare.pinned(path, bad)
        with self.assertRaises(FileExistsError):
            prepare.write_new(path, {})
        path.write_bytes(b'{"ok": true, "ok": false}')
        with self.assertRaisesRegex(ValueError, "duplicate"):
            prepare.pinned(path, sha(path.read_bytes()))

    def test_elf_only_visible_dynamic_definitions_are_exports(self):
        elf = bytearray(binary.build_elf64_aarch64(symbols=["start", "external", "hidden", "local"]))
        start, = struct.unpack_from("<Q", elf, 40)
        table = start + 64 * 2
        offset, = struct.unpack_from("<Q", elf, table + 24)
        struct.pack_into("<H", elf, offset + 24 * 2 + 6, 0)
        elf[offset + 24 * 3 + 5] = 2
        elf[offset + 24 * 4 + 4] = 2
        self.assertEqual(prepare.android_symbols(bytes(elf)), (["external"], ["start"]))
        for location, value in ((table + 4, 2), (table + 40, 255), (18, 0)):
            broken = elf.copy()
            broken[location] = value
            with self.assertRaises(ValueError):
                prepare.android_symbols(bytes(broken))

    def test_windows_surface_uses_real_imports_and_saved_isolation_is_recomputed(self):
        app = self.root / "app"
        app.mkdir()
        entry = app / "NovaGame.exe"
        required = list(prepare.bundle.PLATFORM_SPEC["windows"]["allowedAltSymbols"])
        entry.write_bytes(binary.build_pe64(imports={"d3d12.dll": required}))
        symbols, libs = prepare.binary_surface(self.root, {"entry": entry.name, "target": "windows"}, {}, {})
        self.assertEqual(symbols["importedSymbols"], sorted(required))
        self.assertEqual(symbols["exportedSymbols"], [])
        self.assertEqual(libs, ["d3d12.dll"])
        path = self.root / "saved.json"
        checked = prepare.isolation.audit_target(app, "windows")
        pin = prepare.write_new(path, checked)
        self.assertEqual(prepare.replay_isolation(path, app, "windows", None), (checked, pin))
        path.write_text(json.dumps({**checked, "sha256": "0" * 64}))
        with self.assertRaisesRegex(ValueError, "isolation replay mismatch"):
            prepare.replay_isolation(path, app, "windows", None)
        entry.write_bytes(binary.build_pe64(exports=["NovaTrace"]))
        failed = prepare.isolation.audit_target(app, "windows")
        self.assertTrue(prepare.leakage_markers(failed)["traceLinked"])
        path.write_text(json.dumps(failed))
        with self.assertRaisesRegex(ValueError, "shipping isolation failed"):
            prepare.replay_isolation(path, app, "windows", None)

    def test_internal_web_symbols_do_not_satisfy_an_export_check(self):
        required = prepare.bundle.PLATFORM_SPEC["web"]["requiredSymbols"]
        for exports in (list(required[:3]), []):
            proof = {"modules": {"main.wasm": {"imports": ["env.callback"], "exports": exports}},
                     "linkMap": {"symbols": dict.fromkeys(required)}}
            symbols, libs = prepare.binary_surface(self.root, {"entry": "index.html", "target": "web"}, {}, proof)
            self.assertEqual(symbols, {"importedSymbols": ["env.callback"], "exportedSymbols": sorted(exports)})
            self.assertEqual(libs, [])
            result = prepare.bundle.validate_target_report(
                "web",
                {"target": "web", "symbolIsolation": symbols, "sourceEvidence": {"webLinkEvidence": proof}},
            )
            self.assertIn("MISSING_REQUIRED_SHIPPING_SYMBOLS", {f["ruleId"] for f in result["findings"]})


if __name__ == "__main__":
    unittest.main()
