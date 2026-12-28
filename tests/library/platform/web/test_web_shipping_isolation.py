"""Web shipping isolation tests integrating check_shipping_isolation.py (SPEC-010 LBSHIP-03 / LBAUDIT-01).

Covers:
  1. Synthetic native & managed Web shipping deployment directories (positive +
     comprehensive contamination/negative/restore tests across dev_inspect,
     nova_trace, sources_json, private_header, local_path, WASM custom sections,
     gzip payloads, and fail-closed structural/symlink checks).
  2. Read-only live verification against frozen F:/NovaRuns/SHIP27/desktop-w2-b3/
     Web shipping packages (and development packages as negative controls),
     gracefully skipping the live test only if the frozen archive is absent on
     another machine.
"""
from __future__ import annotations

import gzip
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

_REPO_ROOT = Path(__file__).resolve().parents[4]
_AUDIT_DIR = _REPO_ROOT / "tests/library/audit"
_BUILDER_DIR = _REPO_ROOT / "tools/project_builder"
if str(_AUDIT_DIR) not in sys.path:
    sys.path.insert(0, str(_AUDIT_DIR))
if str(_BUILDER_DIR) not in sys.path:
    sys.path.insert(0, str(_BUILDER_DIR))

import check_shipping_isolation as csi
from nova_builder import platform_web as web

_FROZEN_B3_DIR = Path("F:/NovaRuns/SHIP27/desktop-w2-b3")
_FROZEN_B3_MATRIX = _FROZEN_B3_DIR / "matrix.json"
_FROZEN_B3_MATRIX_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _uleb128(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _wasm_str(text: str) -> bytes:
    raw = text.encode("utf-8")
    return _uleb128(len(raw)) + raw


def _wasm_section(sec_id: int, body: bytes) -> bytes:
    return bytes([sec_id]) + _uleb128(len(body)) + body


def _make_minimal_wasm(
    *,
    imports: list[tuple[str, str]] = (),
    exports: list[str] = ("NovaWebStart", "NovaWebTick", "NovaWebStop"),
    custom_sections: list[tuple[str, bytes]] = (),
    extra_data: bytes = b"",
) -> bytes:
    """Build a valid WebAssembly v1 binary with configurable imports, exports, and custom sections."""
    out = bytearray(b"\x00asm\x01\x00\x00\x00")
    if imports:
        body = bytearray(_uleb128(len(imports)))
        for mod, field in imports:
            body.extend(_wasm_str(mod))
            body.extend(_wasm_str(field))
            body.append(0x00)  # func import
            body.extend(_uleb128(0))
        out.extend(_wasm_section(2, bytes(body)))
    if exports:
        body = bytearray(_uleb128(len(exports)))
        for idx, name in enumerate(exports):
            body.extend(_wasm_str(name))
            body.append(0x00)  # func export
            body.extend(_uleb128(idx))
        out.extend(_wasm_section(7, bytes(body)))
    for sec_name, payload in custom_sections:
        sec_body = _wasm_str(sec_name) + payload
        out.extend(_wasm_section(0, sec_body))
    if extra_data:
        out.extend(_wasm_section(0, _wasm_str("rodata") + b"\x00" + extra_data + b"\x00"))
    return bytes(out)


def _write_clean_web_package(root: Path, *, managed: bool = False) -> Path:
    """Create a clean synthetic Web shipping deployment directory."""
    app = root / ("web-shipping-managed" if managed else "web-shipping-native")
    (app / "p").mkdir(parents=True)
    (app / "q").mkdir(parents=True)

    (app / "index.html").write_text(
        "<!doctype html><html><body><canvas id='canvas'></canvas>"
        "<script type='module' src='./main.js'></script></body></html>\n",
        encoding="utf-8",
    )
    (app / "main.js").write_text(
        "import { load } from './bootstrap.js';\nexport async function boot(c) { return load(c); }\n",
        encoding="utf-8",
    )
    (app / "bootstrap.js").write_text(
        "export async function load(canvas) { return { language: '"
        + ("managed" if managed else "native")
        + "', profile: 'shipping', canvas }; }\n",
        encoding="utf-8",
    )

    for slot, rev_seed in (("p", b"p-catalog-shipping"), ("q", b"q-catalog-shipping")):
        cat_bytes = json.dumps({"schema": "nova.catalog.v1", "slot": slot}).encode("utf-8")
        startup_bytes = b"NPK1\x02\x03startup-" + rev_seed
        ondemand_bytes = b"NPK1\x02\x03ondemand-" + rev_seed
        (app / slot / "catalog.json").write_bytes(cat_bytes)
        (app / slot / "startup.pack").write_bytes(startup_bytes)
        (app / slot / "onDemand.pack").write_bytes(ondemand_bytes)
        delivery = {
            "target": "web",
            "profile": "shipping",
            "abi": 3,
            "buildId": "a" * 64,
            "compatibility": "b" * 64,
            "contentRevision": _sha256_bytes(cat_bytes),
            "catalog": {"sha256": _sha256_bytes(cat_bytes), "size": len(cat_bytes)},
            "packs": {
                "startup": {"sha256": _sha256_bytes(startup_bytes), "size": len(startup_bytes)},
                "onDemand": {"sha256": _sha256_bytes(ondemand_bytes), "size": len(ondemand_bytes)},
            },
        }
        (app / slot / "delivery.json").write_text(
            json.dumps(delivery, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )

    if managed:
        fw = app / "_framework"
        fw.mkdir()
        (fw / "dotnet.js").write_text("export const dotnet = { version: '10.0.14' };\n", encoding="utf-8")
        runtime_js = b"export function runtimeReady() { return true; }\n"
        (fw / "dotnet.runtime.js").write_bytes(runtime_js)
        (fw / "dotnet.runtime.js.gz").write_bytes(gzip.compress(runtime_js))
        native_wasm = _make_minimal_wasm(
            imports=[("env", "NovaWebOpacity")],
            exports=["NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop"],
        )
        (fw / "dotnet.native.wasm").write_bytes(native_wasm)
        (fw / "dotnet.native.wasm.gz").write_bytes(gzip.compress(native_wasm))
        (fw / "NovaBrowser.wasm").write_bytes(_make_minimal_wasm(exports=["Main"]))
    else:
        (app / "nova.js").write_text(
            "export function createModule() { return { ready: true }; }\n", encoding="utf-8"
        )
        (app / "nova.wasm").write_bytes(
            _make_minimal_wasm(
                imports=[("env", "emscripten_get_now")],
                exports=["NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop"],
            )
        )
    return app


def _unpack_frozen_app(archive_path: Path, expected_archive_sha: str, expected_files: dict[str, str], dest: Path) -> Path:
    """Verify archive + every app/ member SHA-256 and unpack read-only into an isolated temp dir."""
    raw = archive_path.read_bytes()
    if _sha256_bytes(raw) != expected_archive_sha:
        raise AssertionError(f"frozen archive digest mismatch for {archive_path.name}")
    app_dir = dest / "app"
    app_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(archive_path, "r") as zf:
        for rel, expected_digest in sorted(expected_files.items()):
            member = f"app/{rel}"
            data = zf.read(member)
            if _sha256_bytes(data) != expected_digest:
                raise AssertionError(f"member digest mismatch: {archive_path.name}:{member}")
            target = app_dir / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    return app_dir


class SyntheticWebShippingIsolationTests(unittest.TestCase):
    def test_clean_synthetic_native_and_managed_shipping_packages_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for managed in (False, True):
                app = _write_clean_web_package(root, managed=managed)
                report = csi.audit_web_dir(app)
                self.assertEqual(report["schema"], csi.SCHEMA)
                self.assertEqual(report["target"], "web")
                self.assertEqual(report["status"], "PASSED", report["findings"])
                self.assertEqual(report["findingCount"], 0)
                self.assertEqual(report["findings"], [])
                self.assertEqual(csi.detect_target(app), "web")
                auto_report = csi.audit_target(app, "auto")
                self.assertEqual(auto_report["status"], "PASSED")

                # Verify CLI exit code 0 and JSON output
                out_json = root / f"report_{'managed' if managed else 'native'}.json"
                rc = csi.main(["--target", "web", "--input", str(app), "--out", str(out_json), "--quiet"])
                self.assertEqual(rc, 0)
                parsed = json.loads(out_json.read_text(encoding="utf-8"))
                self.assertEqual(parsed["status"], "PASSED")
                if managed:
                    self.assertIn("_framework/dotnet.native.wasm", parsed["formatMetadata"]["wasm"])
                    self.assertIn("_framework/dotnet.native.wasm.gz", parsed["formatMetadata"]["wasm"])
                else:
                    self.assertIn("nova.wasm", parsed["formatMetadata"]["wasm"])

    def test_dev_inspect_and_trace_contamination_rejected_then_restored(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = _write_clean_web_package(root, managed=False)
            orig_js = (app / "nova.js").read_bytes()
            orig_wasm = (app / "nova.wasm").read_bytes()

            # 1. JS novaInspect / NovaWebObserve / NovaLocalBridge leaks
            for marker in ("novaInspect", "NovaWebObserve", "NovaWebEndObservation", "novaWebView", "NovaLocalBridge"):
                with self.subTest(js_marker=marker):
                    (app / "nova.js").write_text(f"globalThis.{marker} = () => null;\n", encoding="utf-8")
                    rep = csi.audit_web_dir(app)
                    self.assertEqual(rep["status"], "FAILED")
                    self.assertIn("dev_inspect", rep["summaryByCategory"])
                    (app / "nova.js").write_bytes(orig_js)
                    self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

            # 2. WASM import & export dev inspection leak
            (app / "nova.wasm").write_bytes(
                _make_minimal_wasm(imports=[("env", "NovaWebObserve")], exports=["NovaWebStart"])
            )
            rep = csi.audit_web_dir(app)
            self.assertEqual(rep["status"], "FAILED")
            self.assertTrue(any(f["location"] == "nova.wasm!import" and f["ruleId"] == "DEV_INSPECT_SYMBOL"
                                for f in rep["findings"]))
            (app / "nova.wasm").write_bytes(orig_wasm)
            self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

            # 3. NovaTrace / Nova::Trace / DrawObserved / NOVA_GRAPHICS_TRACE in WASM rodata
            for trace_token in (b"NovaTrace_Begin", b"Nova::Trace::Session", b"_ZN4nova5trace4EmitEv", b"DrawObserved"):
                with self.subTest(trace_token=trace_token):
                    (app / "nova.wasm").write_bytes(_make_minimal_wasm(extra_data=trace_token))
                    rep = csi.audit_web_dir(app)
                    self.assertEqual(rep["status"], "FAILED")
                    self.assertIn("nova_trace", rep["summaryByCategory"])
                    (app / "nova.wasm").write_bytes(orig_wasm)
                    self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

    def test_source_maps_private_headers_and_local_paths_rejected_in_plain_and_gzip(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = _write_clean_web_package(root, managed=True)

            # 1. Packaged p/sources.json file
            src_map = app / "p/sources.json"
            src_map.write_text('{"sources":[]}\n', encoding="utf-8")
            rep = csi.audit_web_dir(app)
            self.assertEqual(rep["status"], "FAILED")
            self.assertTrue(any(f["ruleId"] == "SOURCES_JSON_FILE" for f in rep["findings"]))
            src_map.unlink()
            self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

            # 2. delivery.json containing sourceMap or development profile
            deliv_path = app / "p/delivery.json"
            orig_deliv = deliv_path.read_bytes()
            deliv_doc = json.loads(orig_deliv.decode("utf-8"))
            deliv_doc["sourceMap"] = "sources.json"
            deliv_doc["profile"] = "development"
            deliv_path.write_text(json.dumps(deliv_doc) + "\n", encoding="utf-8")
            rep = csi.audit_web_dir(app)
            rules = {f["ruleId"] for f in rep["findings"]}
            self.assertIn("DELIVERY_SOURCE_MAP", rules)
            self.assertIn("DELIVERY_NON_SHIPPING_PROFILE", rules)
            deliv_path.write_bytes(orig_deliv)
            self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

            # 3. WASM custom sourceMappingURL & DWARF .debug_info inside .wasm.gz
            gz_wasm = app / "_framework/dotnet.native.wasm.gz"
            orig_gz_wasm = gz_wasm.read_bytes()
            debug_wasm = _make_minimal_wasm(
                custom_sections=[
                    ("sourceMappingURL", _wasm_str("dotnet.native.wasm.map")),
                    (".debug_info", b"\x01\x02\x03\x04"),
                ]
            )
            gz_wasm.write_bytes(gzip.compress(debug_wasm))
            rep = csi.audit_web_dir(app)
            rules = {f["ruleId"] for f in rep["findings"]}
            self.assertIn("WASM_SOURCE_MAPPING_URL", rules)
            self.assertIn("WASM_DWARF_DEBUG_SECTION", rules)
            gz_wasm.write_bytes(orig_gz_wasm)
            self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

            # 4. Private header file & private header string leak
            hdr = app / "webgl2_internal.hpp"
            hdr.write_text("// internal\n", encoding="utf-8")
            rep = csi.audit_web_dir(app)
            self.assertTrue(any(f["ruleId"] == "PRIVATE_HEADER_FILE" for f in rep["findings"]))
            hdr.unlink()

            orig_rt = (app / "_framework/dotnet.runtime.js.gz").read_bytes()
            (app / "_framework/dotnet.runtime.js.gz").write_bytes(
                gzip.compress(b"// leaked F:/NovaEngine/engine/rendering/library/src/webgl2_internal.hpp\n")
            )
            rep = csi.audit_web_dir(app)
            self.assertIn("local_path", rep["summaryByCategory"])
            self.assertIn("private_header", rep["summaryByCategory"])
            (app / "_framework/dotnet.runtime.js.gz").write_bytes(orig_rt)
            self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

            # 5. Caller-specified --extra-path workspace prefix
            orig_main = (app / "main.js").read_bytes()
            (app / "main.js").write_text("// built in /custom/ci/runner/job42/out.js\n", encoding="utf-8")
            rep_extra = csi.audit_web_dir(app, extra_paths=["/custom/ci/runner"])
            self.assertEqual(rep_extra["status"], "FAILED")
            self.assertIn("local_path", rep_extra["summaryByCategory"])
            (app / "main.js").write_bytes(orig_main)
            self.assertEqual(csi.audit_web_dir(app, extra_paths=["/custom/ci/runner"])["status"], "PASSED")

    def test_fail_closed_on_corrupt_json_wasm_gzip_and_junctions(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = _write_clean_web_package(root, managed=True)

            # Duplicate JSON key in delivery.json -> AuditInputError (CLI exit 2)
            deliv = app / "p/delivery.json"
            orig_deliv = deliv.read_bytes()
            deliv.write_text('{"profile":"shipping","profile":"shipping"}\n', encoding="utf-8")
            with self.assertRaises(csi.AuditInputError):
                csi.audit_web_dir(app)
            self.assertEqual(csi.main(["--target", "web", "--input", str(app), "--quiet"]), 2)
            deliv.write_bytes(orig_deliv)

            # Boolean abi in delivery.json -> AuditInputError
            deliv.write_text('{"profile":"shipping","abi":true}\n', encoding="utf-8")
            with self.assertRaises(csi.AuditInputError):
                csi.audit_web_dir(app)
            deliv.write_bytes(orig_deliv)

            # Corrupt .wasm magic -> AuditInputError
            wasm_path = app / "_framework/NovaBrowser.wasm"
            orig_wasm = wasm_path.read_bytes()
            wasm_path.write_bytes(b"NOT_WASM_HEADER")
            with self.assertRaises(csi.AuditInputError):
                csi.audit_web_dir(app)
            wasm_path.write_bytes(orig_wasm)

            # Corrupt .gz -> AuditInputError
            gz_path = app / "_framework/dotnet.runtime.js.gz"
            orig_gz = gz_path.read_bytes()
            gz_path.write_bytes(b"not-a-gzip-stream")
            with self.assertRaises(csi.AuditInputError):
                csi.audit_web_dir(app)
            gz_path.write_bytes(orig_gz)

            # Empty directory rejected
            empty_dir = root / "empty"
            empty_dir.mkdir()
            with self.assertRaises(csi.AuditInputError):
                csi.audit_web_dir(empty_dir)

            # Windows NTFS directory junction rejected inside Web deployment dir
            if os.name == "nt":
                target_dir = root / "outside"
                target_dir.mkdir()
                junction = app / "linked_dir"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction), str(target_dir)],
                    capture_output=True, text=True, check=False,
                )
                if mk.returncode == 0:
                    try:
                        with self.assertRaises(csi.AuditInputError):
                            csi.audit_web_dir(app)
                    finally:
                        subprocess.run(["cmd", "/c", "rmdir", str(junction)],
                                       capture_output=True, text=True, check=False)

            # Restored tree passes cleanly
            self.assertEqual(csi.audit_web_dir(app)["status"], "PASSED")

    def test_platform_web_shipping_strip_eliminates_dotnet_runtime_source_map_findings(self):
        node_str = shutil.which("node")
        if not node_str:
            self.skipTest("node executable required for Brotli round-trip verification")
        node = Path(node_str)

        def brotli_op(mode: str, payload: bytes) -> bytes:
            fn = "brotliCompressSync" if mode == "compress" else "brotliDecompressSync"
            proc = subprocess.run(
                [
                    str(node),
                    "-e",
                    f"const zlib=require('zlib');const chunks=[];"
                    f"process.stdin.on('data',c=>chunks.push(c));"
                    f"process.stdin.on('end',()=>process.stdout.write(zlib.{fn}(Buffer.concat(chunks))));",
                ],
                input=payload,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=30,
            )
            self.assertEqual(proc.returncode, 0, proc.stderr.decode("utf-8", errors="replace"))
            return proc.stdout

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = _write_clean_web_package(root, managed=True)
            fw = app / "_framework"
            (fw / "dotnet.runtime.js").unlink()
            (fw / "dotnet.runtime.js.gz").unlink()

            boot_cfg = {
                "mainAssemblyName": "NovaBrowser",
                "resources": {
                    "hash": "sha256-bundlehash",
                    "jsModuleNative": [{"name": "dotnet.native.3m1syc232s.js"}],
                    "jsModuleRuntime": [{"name": "dotnet.runtime.5nc8i5dl74.js"}],
                    "wasmNative": [{"name": "dotnet.native.wasm", "hash": "sha256-wasmhash"}],
                },
            }
            (fw / "dotnet.js").write_text(
                f"export const boot = /*json-start*/{json.dumps(boot_cfg)}/*json-end*/;\n",
                encoding="utf-8",
            )
            clean_rt = b"export function runtimeReady() { return true; }\n"
            dirty_rt = clean_rt + b"//# sourceMappingURL=dotnet.runtime.js.map\n"
            (fw / "dotnet.runtime.5nc8i5dl74.js").write_bytes(dirty_rt)
            (fw / "dotnet.runtime.5nc8i5dl74.js.gz").write_bytes(gzip.compress(dirty_rt))
            (fw / "dotnet.runtime.5nc8i5dl74.js.br").write_bytes(brotli_op("compress", dirty_rt))

            # Before stripping: exact 2 findings on .js and .js.gz
            before = csi.audit_web_dir(app)
            self.assertEqual(before["status"], "FAILED")
            self.assertEqual(before["findingCount"], 2)
            self.assertEqual(
                {(f["ruleId"], f["location"], f["match"]) for f in before["findings"]},
                {
                    ("DEV_SOURCE_MAP_REF", "_framework/dotnet.runtime.5nc8i5dl74.js", "//# sourceMappingURL="),
                    ("DEV_SOURCE_MAP_REF", "_framework/dotnet.runtime.5nc8i5dl74.js.gz", "//# sourceMappingURL="),
                },
            )

            # Fail closed if a .map file exists in shipping _framework/
            map_file = fw / "dotnet.runtime.js.map"
            map_file.write_text('{"version":3}\n', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "source map file"):
                web._strip_shipping_source_map_directives(fw, node)
            map_file.unlink()

            # Fail closed if dotnet.js declares a hash on jsModuleRuntime
            hashed_cfg = json.loads(json.dumps(boot_cfg))
            hashed_cfg["resources"]["jsModuleRuntime"][0]["hash"] = "sha256-unexpected"
            (fw / "dotnet.js").write_text(
                f"export const boot = /*json-start*/{json.dumps(hashed_cfg)}/*json-end*/;\n",
                encoding="utf-8",
            )
            with self.assertRaisesRegex(ValueError, "integrity hash"):
                web._strip_shipping_source_map_directives(fw, node)
            (fw / "dotnet.js").write_text(
                f"export const boot = /*json-start*/{json.dumps(boot_cfg)}/*json-end*/;\n",
                encoding="utf-8",
            )

            # Strip cleanly and verify plain, .gz, .br round-trip and 0 isolation findings
            stripped = web._strip_shipping_source_map_directives(fw, node)
            self.assertEqual(stripped, ["dotnet.runtime.5nc8i5dl74.js"])
            self.assertEqual((fw / "dotnet.runtime.5nc8i5dl74.js").read_bytes(), clean_rt)
            self.assertEqual(gzip.decompress((fw / "dotnet.runtime.5nc8i5dl74.js.gz").read_bytes()), clean_rt)
            self.assertEqual(brotli_op("decompress", (fw / "dotnet.runtime.5nc8i5dl74.js.br").read_bytes()), clean_rt)

            after = csi.audit_web_dir(app)
            self.assertEqual(after["status"], "PASSED", after["findings"])
            self.assertEqual(after["findingCount"], 0)
            self.assertEqual(after["findings"], [])


class FrozenB3LiveWebShippingIsolationTests(unittest.TestCase):
    """Read-only live audit against frozen F:/NovaRuns/SHIP27/desktop-w2-b3/ Web packages."""

    def _load_frozen_matrix(self) -> dict:
        if not _FROZEN_B3_MATRIX.is_file():
            self.skipTest(f"frozen LBSHIP-03 matrix not present on this host: {_FROZEN_B3_MATRIX}")
        raw = _FROZEN_B3_MATRIX.read_bytes()
        self.assertEqual(_sha256_bytes(raw), _FROZEN_B3_MATRIX_PIN, "frozen desktop-w2-b3 matrix.json pin mismatch")
        return json.loads(raw.decode("utf-8"))

    def test_frozen_web_shipping_native_and_managed_live_isolation_audit(self):
        matrix = self._load_frozen_matrix()
        pkg_dir = _FROZEN_B3_DIR / "packages"

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1. Frozen web/shipping/native
            key_sn = "web/shipping/native"
            build_sn = matrix["builds"][key_sn]
            arch_sn = matrix["archives"][key_sn]
            self.assertEqual((build_sn["profile"], build_sn["language"]), ("shipping", "native"))
            self.assertFalse(any(name.startswith("_framework/") for name in build_sn["files"]))
            self.assertFalse(any(name.endswith("sources.json") for name in build_sn["files"]))
            app_sn = _unpack_frozen_app(pkg_dir / arch_sn["file"], arch_sn["sha256"], build_sn["files"], root / "sn")
            rep_sn = csi.audit_web_dir(app_sn)

            # Zero dev inspection, trace, private header, local path, debug section, or packaged source map leaks
            for forbidden_cat in ("dev_inspect", "nova_trace", "private_header", "local_path", "dev_debug_artifact"):
                self.assertNotIn(forbidden_cat, rep_sn["summaryByCategory"], f"{key_sn} leaked {forbidden_cat}")
            for f in rep_sn["findings"]:
                self.assertNotIn(
                    f["ruleId"],
                    {
                        "SOURCES_JSON_FILE",
                        "DELIVERY_SOURCE_MAP",
                        "DELIVERY_NON_SHIPPING_PROFILE",
                        "WASM_SOURCE_MAPPING_URL",
                        "FORBIDDEN_DEV_FILE",
                    },
                    f"{key_sn} unexpected shipping finding: {f}",
                )
            # Pin exact known residual on frozen b3: engine .rodata literal "sources.json" inside nova.wasm
            sn_residuals = {(f["ruleId"], f["location"], f["match"]) for f in rep_sn["findings"]}
            self.assertEqual(sn_residuals, {("DEV_SOURCE_MAP_REF", "nova.wasm", "sources.json")})

            # 2. Frozen web/shipping/managed
            key_sm = "web/shipping/managed"
            build_sm = matrix["builds"][key_sm]
            arch_sm = matrix["archives"][key_sm]
            self.assertEqual((build_sm["profile"], build_sm["language"]), ("shipping", "managed"))
            self.assertIn("_framework/dotnet.js", build_sm["files"])
            self.assertNotIn("nova.wasm", build_sm["files"])
            self.assertFalse(any(name.endswith("sources.json") for name in build_sm["files"]))
            self.assertFalse(any(name.endswith(".map") for name in build_sm["files"]))
            app_sm = _unpack_frozen_app(pkg_dir / arch_sm["file"], arch_sm["sha256"], build_sm["files"], root / "sm")
            rep_sm = csi.audit_web_dir(app_sm)

            for forbidden_cat in ("dev_inspect", "nova_trace", "private_header", "local_path", "dev_debug_artifact"):
                self.assertNotIn(forbidden_cat, rep_sm["summaryByCategory"], f"{key_sm} leaked {forbidden_cat}")
            for f in rep_sm["findings"]:
                self.assertEqual(f["ruleId"], "DEV_SOURCE_MAP_REF", f"{key_sm} unexpected shipping finding: {f}")
                self.assertIn(
                    f["match"],
                    {"sources.json", "//# sourceMappingURL="},
                    f"{key_sm} unexpected residual match: {f}",
                )
                if f["match"] == "sources.json":
                    self.assertTrue(
                        f["location"].startswith("_framework/dotnet.native.") and ".wasm" in f["location"],
                        f"unexpected sources.json location: {f}",
                    )
                else:
                    self.assertTrue(
                        f["location"].startswith("_framework/dotnet.runtime.") and ".js" in f["location"],
                        f"unexpected sourceMappingURL location: {f}",
                    )
            self.assertEqual(rep_sm["findingCount"], 4)

    def test_frozen_web_development_packages_caught_as_negative_controls(self):
        matrix = self._load_frozen_matrix()
        pkg_dir = _FROZEN_B3_DIR / "packages"

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for key in ("web/development/native", "web/development/managed"):
                build = matrix["builds"][key]
                arch = matrix["archives"][key]
                app = _unpack_frozen_app(
                    pkg_dir / arch["file"],
                    arch["sha256"],
                    build["files"],
                    root / key.replace("/", "_"),
                )
                rep = csi.audit_web_dir(app)
                self.assertEqual(rep["status"], "FAILED")
                self.assertGreater(rep["summaryByCategory"].get("dev_inspect", 0), 0, f"{key} must expose dev_inspect")
                rules = {f["ruleId"] for f in rep["findings"]}
                self.assertTrue(
                    {"DEV_INSPECT_SYMBOL", "SOURCES_JSON_FILE", "DELIVERY_SOURCE_MAP", "DELIVERY_NON_SHIPPING_PROFILE"}
                    .issubset(rules),
                    f"{key} missing expected development markers: {rules}",
                )


if __name__ == "__main__":
    unittest.main()
