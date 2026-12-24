"""Contract regressions for the Web delivery verifier. No compiler or browser needed."""
import copy
import hashlib
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True

verify = runpy.run_path(str(Path(__file__).with_name("verify.py")))
check = verify["require_delivery_fields"]
payload = verify["require_payload"]
STATIC = verify["STATIC"]
SOURCE = verify["SOURCE"]
RUNTIME_EXPORTS = verify["RUNTIME_EXPORTS"]
RETIRED_EXPORTS = verify["RETIRED_EXPORTS"]
RETIRED_HOST_TOKENS = verify["RETIRED_HOST_TOKENS"]


def _leb128(value: int) -> bytes:
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _wasm_section(section_id: int, body: bytes) -> bytes:
    return bytes([section_id]) + _leb128(len(body)) + body


def make_valid_wasm(export_names) -> bytes:
    """Build a minimal spec-valid WebAssembly module exporting () -> () functions."""
    names = [name.encode("utf-8") for name in export_names]
    count = len(names)
    type_sec = _wasm_section(1, b"\x01\x60\x00\x00")
    func_sec = _wasm_section(3, _leb128(count) + (b"\x00" * count))
    export_entries = b"".join(
        _leb128(len(name)) + name + b"\x00" + _leb128(idx)
        for idx, name in enumerate(names)
    )
    export_sec = _wasm_section(7, _leb128(count) + export_entries)
    code_sec = _wasm_section(10, _leb128(count) + (b"\x02\x00\x0b" * count))
    return b"\x00asm\x01\x00\x00\x00" + type_sec + func_sec + export_sec + code_sec


def write_artifacts(root: Path, manifest: dict, files: dict[str, bytes]) -> None:
    manifest["artifacts"] = []
    for name, raw in files.items():
        (root / name).write_bytes(raw)
        manifest["artifacts"].append({
            "path": name,
            "sizeBytes": len(raw),
            "sha256": hashlib.sha256(raw).hexdigest(),
        })


def sample(compiled, profile=STATIC):
    manifest = {
        "buildId": "nova-test", "target": "web", "profile": profile, "projectName": "WebHostProbe",
        "runtimeMode": "runtime-2d", "gameId": "web_host_probe",
        "webScriptProfile": "nano-aot" if profile == STATIC else "interpreter",
        "capabilityTableScope": "profile_policy", "capabilityTable": {"gpuBackend": "WebGL2"},
        "delivery": {
            "kind": "web_wasm" if compiled else "template",
            "compiled": compiled,
            "entryPoint": "webhostprobe.wasm" if compiled else None,
            "templatePayload": None,
            "gameplay": "runtime_2d_generic" if compiled else None,
            "runtimeMode": "runtime-2d", "simulationMode": "script-driven",
            "webScriptProfile": "nano-aot" if profile == STATIC else "interpreter",
            "scriptBackend": "dascript_nano_aot" if profile == STATIC else "dascript",
            "dynamicScriptSupported": False, "browserExecuted": False, "physicalDeviceExecuted": False,
            "renderBackend": "WebGL2" if compiled else None,
            "execution": "node_wasm" if compiled else "not_run",
        },
        "smokeResult": {
            "status": "passed_node_wasm" if compiled else "not_run",
            "physicalDeviceExecuted": False,
            "detail": "NOVA_WEB_RUNTIME2D_OK abi=1 game_id=web_host_probe" if compiled else "not run",
        },
    }
    return manifest, dict(copy.deepcopy(manifest), ok=True, stagesCompleted=9)


class WebDelivery(unittest.TestCase):
    def test_profiles_and_modes(self):
        for compiled, profile in [(True, STATIC), (False, STATIC), (False, SOURCE)]:
            manifest, result = sample(compiled, profile)
            check(manifest, profile, compiled, result)
            with self.assertRaises(RuntimeError):
                check(manifest, profile, not compiled, result)
        with self.assertRaises(RuntimeError):
            check(sample(True, SOURCE)[0], SOURCE, True)

    def test_top_level_policy_and_missing_sections_are_rejected(self):
        for key, value in [
            ("target", "android"),
            ("profile", SOURCE),
            ("projectName", "OtherProject"),
            ("gameId", "other_game"),
            ("runtimeMode", "static"),
            ("webScriptProfile", "interpreter"),
            ("capabilityTableScope", "runtime_actual"),
            ("capabilityTable", {"gpuBackend": "Canvas2D"}),
        ]:
            with self.subTest(key=key, value=value):
                manifest = sample(True)[0]
                manifest[key] = value
                with self.assertRaisesRegex(RuntimeError, "platform policy"):
                    check(manifest, STATIC, True)

        for bad_delivery in (None, [], "web_wasm"):
            manifest = sample(True)[0]
            manifest["delivery"] = bad_delivery
            with self.assertRaisesRegex(RuntimeError, "Missing Web delivery"):
                check(manifest, STATIC, True)

    def test_false_claims_are_rejected_even_without_cli(self):
        for key, value in [
            ("entryPoint", "index.html"), ("entryPoint", None), ("renderBackend", "Canvas2D"),
            ("simulationMode", "default-sandbox"), ("webScriptProfile", "interpreter"),
            ("scriptBackend", "none"), ("runtimeMode", None),
            ("execution", "browser"), ("browserExecuted", True), ("physicalDeviceExecuted", 0),
            ("dynamicScriptSupported", True), ("templatePayload", "wasm_metadata"),
            ("gameplay", None), ("compiled", 1), ("kind", "template"),
        ]:
            with self.subTest(key=key, value=value):
                manifest = sample(True)[0]
                manifest["delivery"][key] = value
                with self.assertRaisesRegex(RuntimeError, "delivery." + key):
                    check(manifest, STATIC, True)
        template = sample(False)[0]
        del template["delivery"]["entryPoint"]
        with self.assertRaisesRegex(RuntimeError, "entryPoint"):
            check(template, STATIC, False)

    def test_smoke_failures_and_disagreeing_cli(self):
        for compiled in [True, False]:
            manifest, result = sample(compiled)
            manifest["smokeResult"]["status"] = "failed" if compiled else "passed_node_wasm"
            with self.assertRaisesRegex(RuntimeError, "smoke result"):
                check(manifest, STATIC, compiled)
            for smoke_patch in (
                {"physicalDeviceExecuted": True},
                {"physicalDeviceExecuted": 0},
                *(({"detail": "NOVA_WEB_RUNTIME2D_OK abi=1 game_id=wrong"},) if compiled else ()),
            ):
                manifest = sample(compiled)[0]
                manifest["smokeResult"].update(smoke_patch)
                with self.assertRaisesRegex(RuntimeError, "smoke result"):
                    check(manifest, STATIC, compiled)
            manifest = sample(compiled)[0]
            manifest["smokeResult"] = None
            with self.assertRaisesRegex(RuntimeError, "smoke result"):
                check(manifest, STATIC, compiled)
            for key, value in [("ok", False), ("ok", 1), ("stagesCompleted", 8), ("delivery", {}),
                               ("buildId", "unrelated"), ("smokeResult", {})]:
                manifest, result = sample(compiled)
                result[key] = value
                with self.assertRaises(RuntimeError):
                    check(manifest, STATIC, compiled, result)
            # JSON comparison must distinguish False from 0 in CLI result vs manifest.
            manifest, result = sample(compiled)
            result["smokeResult"]["physicalDeviceExecuted"] = 0
            with self.assertRaisesRegex(RuntimeError, "disagree on smokeResult"):
                check(manifest, STATIC, compiled, result)

    def test_valid_metadata_with_matching_hashes_is_not_game_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(False)[0]
            write_artifacts(root, manifest, {"index.html": b"test", "nova_web_host.js": b"test"})
            payload(root, manifest, False)
            section = b"\x09nova_metaWebHostProbe:" + STATIC.encode()
            wasm = b"\0asm\x01\0\0\0\0" + bytes([len(section)]) + section
            (root / "webhostprobe.wasm").write_bytes(wasm)
            manifest["artifacts"].append({
                "path": "webhostprobe.wasm", "sizeBytes": len(wasm), "sha256": hashlib.sha256(wasm).hexdigest(),
            })
            with self.assertRaisesRegex(RuntimeError, "unexpectedly ships stub wasm"):
                payload(root, manifest, False)
            (root / "nova_web_runtime2d.js").write_bytes(b"test")
            manifest["artifacts"].append({
                "path": "nova_web_runtime2d.js", "sizeBytes": 4, "sha256": hashlib.sha256(b"test").hexdigest(),
            })
            with self.assertRaisesRegex(RuntimeError, "missing gameplay exports"):
                payload(root, manifest, True)
            with self.assertRaisesRegex(RuntimeError, "unexpectedly ships executable glue"):
                payload(root, manifest, False)
            (root / "webhostprobe.wasm").write_bytes(wasm[:-1])
            with self.assertRaisesRegex(RuntimeError, "artifact mismatch"):
                payload(root, manifest, True)

    def test_compiled_wasm_exports_minified_glue_and_retired_export_rejection(self):
        sorted_exports = sorted(RUNTIME_EXPORTS)
        # 1. Direct export names pass.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(True)[0]
            wasm = make_valid_wasm(sorted_exports)
            write_artifacts(root, manifest, {
                "index.html": b"<!doctype html>",
                "nova_web_host.js": b"console.log('clean');",
                "webhostprobe.wasm": wasm,
                "nova_web_runtime2d.js": b"// direct exports",
            })
            payload(root, manifest, True)

        # 2. MinSizeRel/-Oz shortened WASM exports bound in glue (both wasmExports and Module["asm"]) pass.
        for table_expr in ('wasmExports', 'Module["asm"]'):
            with self.subTest(table_expr=table_expr):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    manifest = sample(True)[0]
                    short_names = [f"f{i}" for i in range(len(sorted_exports))]
                    glue = ";".join(
                        f'Module["_{pub}"]={table_expr}["{short}"]'
                        for pub, short in zip(sorted_exports, short_names)
                    ).encode("utf-8")
                    write_artifacts(root, manifest, {
                        "index.html": b"<!doctype html>",
                        "nova_web_host.js": b"console.log('clean');",
                        "webhostprobe.wasm": make_valid_wasm(short_names),
                        "nova_web_runtime2d.js": glue,
                    })
                    payload(root, manifest, True)

        # 3. Dropping a single required runtime export fails with the missing export name.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(True)[0]
            missing_one = sorted_exports[:-1]
            dropped = sorted_exports[-1]
            write_artifacts(root, manifest, {
                "index.html": b"<!doctype html>",
                "nova_web_host.js": b"console.log('clean');",
                "webhostprobe.wasm": make_valid_wasm(missing_one),
                "nova_web_runtime2d.js": b"// missing one",
            })
            with self.assertRaisesRegex(RuntimeError, dropped):
                payload(root, manifest, True)

        # 4. Retired exports leaked in WASM or glue bindings must be rejected.
        for retired in sorted(RETIRED_EXPORTS):
            with self.subTest(retired=retired, source="wasm"):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    manifest = sample(True)[0]
                    write_artifacts(root, manifest, {
                        "index.html": b"<!doctype html>",
                        "nova_web_host.js": b"console.log('clean');",
                        "webhostprobe.wasm": make_valid_wasm(sorted_exports + [retired]),
                        "nova_web_runtime2d.js": b"// direct",
                    })
                    with self.assertRaisesRegex(RuntimeError, "leaked retired exports"):
                        payload(root, manifest, True)

            with self.subTest(retired=retired, source="glue"):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    manifest = sample(True)[0]
                    glue = f'Module["_{retired}"]=wasmExports["z"];'.encode("utf-8")
                    write_artifacts(root, manifest, {
                        "index.html": b"<!doctype html>",
                        "nova_web_host.js": b"console.log('clean');",
                        "webhostprobe.wasm": make_valid_wasm(sorted_exports),
                        "nova_web_runtime2d.js": glue,
                    })
                    with self.assertRaisesRegex(RuntimeError, "leaked retired exports"):
                        payload(root, manifest, True)

        # 5. Corrupt WASM binary fails inspection via node.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(True)[0]
            write_artifacts(root, manifest, {
                "index.html": b"<!doctype html>",
                "nova_web_host.js": b"console.log('clean');",
                "webhostprobe.wasm": b"not-a-wasm-binary",
                "nova_web_runtime2d.js": b"// glue",
            })
            with self.assertRaises(subprocess.CalledProcessError):
                payload(root, manifest, True)

    def test_artifact_integrity_duplicates_empty_files_and_template_records(self):
        # Empty file must be rejected even if manifest records sizeBytes=0 and matching sha256.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(False)[0]
            write_artifacts(root, manifest, {"index.html": b"", "nova_web_host.js": b"test"})
            with self.assertRaisesRegex(RuntimeError, "artifact mismatch: index.html"):
                payload(root, manifest, False)

        # Duplicate artifact record must be rejected.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(False)[0]
            write_artifacts(root, manifest, {"index.html": b"test", "nova_web_host.js": b"test"})
            manifest["artifacts"].append(dict(manifest["artifacts"][0]))
            with self.assertRaisesRegex(RuntimeError, "artifact mismatch: index.html"):
                payload(root, manifest, False)

        # Same-size tampered content with stale SHA-256 must be rejected.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(False)[0]
            write_artifacts(root, manifest, {"index.html": b"test", "nova_web_host.js": b"test"})
            (root / "index.html").write_bytes(b"TSET")
            with self.assertRaisesRegex(RuntimeError, "artifact mismatch: index.html"):
                payload(root, manifest, False)

        # Template manifest referencing glue/wasm even without files on disk must be rejected.
        for forbidden, err in (
            ("nova_web_runtime2d.js", "unexpectedly ships executable glue"),
            ("webhostprobe.wasm", "unexpectedly ships stub wasm"),
        ):
            with self.subTest(forbidden=forbidden):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    manifest = sample(False)[0]
                    write_artifacts(root, manifest, {"index.html": b"test", "nova_web_host.js": b"test"})
                    manifest["artifacts"].append({"path": forbidden, "sizeBytes": 1, "sha256": "0" * 64})
                    with self.assertRaisesRegex(RuntimeError, err):
                        payload(root, manifest, False)

    def test_retired_click_button_and_host_helpers_are_rejected(self):
        for token in RETIRED_HOST_TOKENS:
            with self.subTest(token=token):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    manifest = sample(False)[0]
                    bad_host = f"// leaked {token}\n".encode("utf-8")
                    write_artifacts(root, manifest, {"index.html": b"test", "nova_web_host.js": bad_host})
                    with self.assertRaisesRegex(RuntimeError, "retired button helpers"):
                        payload(root, manifest, False)


if __name__ == "__main__":
    unittest.main()
