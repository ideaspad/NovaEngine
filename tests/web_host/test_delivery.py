"""Contract regressions for the Web delivery verifier. No compiler or browser needed."""
import copy
import hashlib
from pathlib import Path
import runpy
import tempfile
import unittest

verify = runpy.run_path(str(Path(__file__).with_name("verify.py")))
check = verify["require_delivery_fields"]
payload = verify["require_payload"]
STATIC = verify["STATIC"]
SOURCE = verify["SOURCE"]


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

    def test_false_claims_are_rejected_even_without_cli(self):
        for key, value in [
            ("entryPoint", "index.html"), ("entryPoint", None), ("renderBackend", "Canvas2D"),
            ("simulationMode", "default-sandbox"), ("webScriptProfile", "interpreter"),
            ("scriptBackend", "none"), ("runtimeMode", None),
            ("execution", "browser"), ("browserExecuted", True), ("physicalDeviceExecuted", 0),
            ("dynamicScriptSupported", True), ("templatePayload", "wasm_metadata"),
            ("gameplay", None), ("compiled", 1),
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
            for key, value in [("ok", False), ("stagesCompleted", 8), ("delivery", {}),
                               ("buildId", "unrelated"), ("smokeResult", {})]:
                manifest, result = sample(compiled)
                result[key] = value
                with self.assertRaises(RuntimeError):
                    check(manifest, STATIC, compiled, result)

    def test_valid_metadata_with_matching_hashes_is_not_game_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = sample(False)[0]
            manifest["artifacts"] = []
            for name, raw in [("index.html", b"test"), ("nova_web_host.js", b"test")]:
                (root / name).write_bytes(raw)
                manifest["artifacts"].append({
                    "path": name, "sizeBytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest(),
                })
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

    def test_retired_click_button_and_host_helpers_are_rejected(self):
        for bad_host in (
            b"function clickButton() {}\nfunction hudTarget() {}\n",
            b"function attachFboTracker(gl) { gl.__novaFboTracker = {}; }\n",
            b"function blitToCanvasGpuOnly() {}\n",
            b"mod._nova_r2d_probe_wasm_ready();\n",
        ):
            with tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                manifest = sample(False)[0]
                manifest["artifacts"] = []
                for name, raw in [("index.html", b"test"), ("nova_web_host.js", bad_host)]:
                    (root / name).write_bytes(raw)
                    manifest["artifacts"].append({
                        "path": name, "sizeBytes": len(raw), "sha256": hashlib.sha256(raw).hexdigest(),
                    })
                with self.assertRaisesRegex(RuntimeError, "retired button helpers"):
                    payload(root, manifest, False)


if __name__ == "__main__":
    unittest.main()
