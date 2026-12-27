"""Comprehensive offline unit and negative tests for mobile WebGL2 capability,
context lifecycle, memory-pressure, and iOS Safari audio-unlock verification.
"""
from __future__ import annotations

import copy
import hashlib
import json
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_webgl2_capabilities as wgl
import verify_mobile as vm

_REAL_MATRIX = Path("F:/NovaRuns/SHIP27/desktop-w2-b3/matrix.json")
_REAL_MATRIX_PIN = "7d3c6ee8517a18310e8a46843c12a6c97a6f18ee3d431930c8c1130b2f632ec1"


def _sha(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _write_json(path: Path, obj: dict) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(raw)
    return _sha(raw)


def _make_synthetic_matrix(root: Path) -> tuple[Path, str, dict]:
    builds = {}
    kit = _sha(b"frozen-b3-kit")
    for pkg_key in vm.REQUIRED_PACKAGES:
        _, profile, lang = pkg_key.split("/")
        files = {
            "index.html": _sha(b"<html></html>"),
            "main.js": _sha(b"export {};"),
            "bootstrap.js": _sha(f"boot-{profile}-{lang}".encode()),
            "p/delivery.json": _sha(f"p-del-{profile}".encode()),
            "p/catalog.json": _sha(f"p-cat-{profile}".encode()),
            "p/startup.pack": _sha(b"p-start"),
            "p/onDemand.pack": _sha(b"p-ondemand"),
            "q/delivery.json": _sha(f"q-del-{profile}".encode()),
            "q/catalog.json": _sha(f"q-cat-{profile}".encode()),
            "q/startup.pack": _sha(b"q-start"),
            "q/onDemand.pack": _sha(b"q-ondemand"),
        }
        if profile == "development":
            files["p/sources.json"] = _sha(b"p-src")
            files["q/sources.json"] = _sha(b"q-src")
        if lang == "native":
            files["nova.js"] = _sha(b"nova-js")
            files["nova.wasm"] = _sha(b"nova-wasm")
        else:
            files["_framework/dotnet.js"] = _sha(b"dotnet-js")
            files["_framework/dotnet.native.wasm"] = _sha(b"dotnet-wasm")
        c_build = _sha(f"content-build-{profile}".encode())
        compat = _sha(f"compat-{profile}".encode())
        builds[pkg_key] = {
            "target": "web",
            "profile": profile,
            "language": lang,
            "kit": kit,
            "buildId": _sha(f"app-{pkg_key}".encode()),
            "receipt": _sha(f"receipt-{pkg_key}".encode()),
            "files": files,
            "content": {
                "p": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": files["p/catalog.json"],
                    "delivery": files["p/delivery.json"],
                },
                "q": {
                    "buildId": c_build,
                    "compatibility": compat,
                    "contentRevision": files["q/catalog.json"],
                    "delivery": files["q/delivery.json"],
                },
            },
        }
    matrix_path = root / "matrix.json"
    matrix_pin = _write_json(matrix_path, {"builds": builds})
    return matrix_path, matrix_pin, builds


def _make_valid_report(
    matrix_pin: str,
    pkg_key: str,
    build: dict,
    target: str,
) -> dict:
    _, _, lang = pkg_key.split("/")
    if target == "ios-safari":
        env = {
            "emulated": False,
            "webdriver": False,
            "userAgent": (
                "Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) "
                "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.2 Mobile/15E148 Safari/604.1"
            ),
            "platform": "iPhone",
            "maxTouchPoints": 5,
            "deviceModel": "iPhone 15",
            "deviceId": "00008120-00AABBCCDD",
            "osVersion": "iOS 18.2",
            "browserVersion": "Safari 18.2",
            "webglVendor": "Apple Inc.",
            "webglRenderer": "Apple GPU",
        }
        js_heap: object = "Unavailable"
        audio: dict | None = {
            "api": "AudioContext",
            "initialState": "suspended",
            "gestureEvent": "pointerdown",
            "pointerType": "touch",
            "isTrusted": True,
            "resumeCalledInsideGesture": True,
            "gestureTimestampMs": 120.0,
            "unlockedTimestampMs": 134.5,
            "unlockLatencyMs": 14.5,
            "stateAfterGesture": "running",
            "sampleRate": 48000,
            "baseLatencySec": 0.0053,
            "silentBufferPlayed": True,
            "interruptionRecovery": {
                "tested": True,
                "interruptedStateObserved": "interrupted",
                "recoveredState": "running",
                "recoveryGestureTrusted": True,
            },
            "stateAfterStop": "closed",
        }
        extensions = [
            "WEBGL_lose_context",
            "EXT_color_buffer_float",
            "WEBGL_compressed_texture_astc",
            "OES_texture_float_linear",
        ]
    else:
        env = {
            "emulated": False,
            "webdriver": False,
            "userAgent": (
                "Mozilla/5.0 (Linux; Android 14; 22041216C) "
                "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/151.0.7922.71 Mobile Safari/537.36"
            ),
            "platform": "Linux armv8l",
            "maxTouchPoints": 5,
            "deviceModel": "22041216C",
            "deviceId": "be9device01",
            "osVersion": "Android 14",
            "browserVersion": "Chrome 151.0.7922.71",
            "webglVendor": "ARM",
            "webglRenderer": "Mali-G610 MC6",
        }
        js_heap = {
            "baseline": 8 * 1024 * 1024,
            "peak": 24 * 1024 * 1024,
            "steady": 18 * 1024 * 1024,
            "afterRelease": 10 * 1024 * 1024,
        }
        audio = {
            "api": "AudioContext",
            "initialState": "suspended",
            "gestureEvent": "touchend",
            "isTrusted": True,
            "resumeCalledInsideGesture": True,
            "gestureTimestampMs": 150.0,
            "unlockedTimestampMs": 158.0,
            "unlockLatencyMs": 8.0,
            "stateAfterGesture": "running",
            "sampleRate": 48000,
            "baseLatencySec": 0.01,
            "silentBufferPlayed": False,
            "stateAfterStop": "closed",
        }
        extensions = [
            "WEBGL_lose_context",
            "EXT_color_buffer_float",
            "EXT_disjoint_timer_query_webgl2",
            "WEBGL_compressed_texture_etc",
        ]

    wasm_limit = wgl.MAX_WASM_PEAK_BYTES_MANAGED if lang == "managed" else wgl.MAX_WASM_PEAK_BYTES_NATIVE
    wasm_peak = 48 * 1024 * 1024 if lang == "managed" else 20 * 1024 * 1024

    return {
        "schema": wgl.REPORT_SCHEMA,
        "matrixPin": matrix_pin,
        "browserTarget": target,
        "packageKey": pkg_key,
        "receiptPin": build["receipt"],
        "buildId": build["buildId"],
        "environment": env,
        "capabilities": {
            "contextType": "webgl2",
            "version": "WebGL 2.0 (OpenGL ES 3.0 Chromium)",
            "shadingLanguageVersion": "WebGL GLSL ES 3.00 (OpenGL ES GLSL ES 3.00)",
            "isFallbackSoftware": False,
            "majorPerformanceCaveat": False,
            "shaderCompileOk": True,
            "glErrorCount": 0,
            "limits": {
                "maxTextureSize": 8192,
                "maxCubeMapTextureSize": 8192,
                "maxRenderbufferSize": 8192,
                "maxViewportDims": [8192, 8192],
                "maxCombinedTextureImageUnits": 32,
                "maxTextureImageUnits": 16,
                "maxVertexAttribs": 16,
                "maxVaryingVectors": 16,
                "maxUniformBufferBindings": 36,
                "maxColorAttachments": 4,
                "maxDrawBuffers": 4,
                "maxSamples": 4,
                "max3dTextureSize": 2048,
                "maxArrayTextureLayers": 2048,
            },
            "contextAttributes": {
                "alpha": False,
                "antialias": False,
                "depth": True,
                "stencil": False,
                "preserveDrawingBuffer": False,
                "powerPreference": "high-performance",
                "desynchronized": False,
            },
            "extensions": extensions,
        },
        "contextLifecycle": {
            "triggerMechanism": "WEBGL_lose_context",
            "initialDeviceGeneration": 1,
            "postRestoreDeviceGeneration": 2,
            "targetGenerationBeforeLoss": 2,
            "targetGenerationAfterRestore": 3,
            "lostTimestampMs": 260.0,
            "restoredTimestampMs": 292.5,
            "firstPresentAfterRestoreMs": 310.0,
            "recoveryDurationMs": 32.5,
            "preventDefaultCalled": True,
            "submissionsWhileLost": 0,
            "staleReadbacksDiscarded": True,
            "resourcesRebound": True,
            "postRecoveryInputVerified": True,
            "contextLostDuringTeardown": False,
            "cleanRelease": {
                "status": 0,
                "runtime": 0,
                "display": False,
                "state": False,
                "sourceReferences": 0,
                "glErrorsAfterRestore": 0,
            },
            "events": [
                {"phase": "lost", "nowMs": 260.0, "deviceGeneration": 1},
                {"phase": "suspended", "nowMs": 261.0, "deviceGeneration": 1},
                {"phase": "restored", "nowMs": 292.5, "deviceGeneration": 2},
                {"phase": "rebound", "nowMs": 298.0, "deviceGeneration": 2},
                {"phase": "presented", "nowMs": 310.0, "deviceGeneration": 2},
                {"phase": "input_verified", "nowMs": 350.0, "deviceGeneration": 2},
                {"phase": "released", "nowMs": 410.0, "deviceGeneration": 2},
            ],
        },
        "memoryPressure": {
            "oomEvents": 0,
            "wasmMemoryAllocFailures": 0,
            "glOutOfMemoryCount": 0,
            "wasmHeapBytes": {
                "initial": 16 * 1024 * 1024,
                "peak": wasm_peak,
                "steady": wasm_peak - 2 * 1024 * 1024,
                "afterContextRestore": wasm_peak,
                "afterRelease": 16 * 1024 * 1024,
                "limitBytes": wasm_limit,
            },
            "jsHeapBytes": js_heap,
            "gpuTrackedBytes": {
                "peak": 12 * 1024 * 1024,
                "steady": 8 * 1024 * 1024,
                "afterContextRestore": 8 * 1024 * 1024,
                "afterRelease": 0,
            },
            "pressureSignals": [
                {
                    "level": "moderate",
                    "nowMs": 210.0,
                    "handled": True,
                    "evictedBytes": 1024 * 1024,
                    "survived": True,
                }
            ],
            "textureAllocationGuard": {
                "oversizedAllocRejectedGracefully": True,
                "glErrorClearedAfterGuard": True,
            },
        },
        "audioUnlock": audio,
    }


class MobileWebGL2CapabilityTests(unittest.TestCase):
    def test_valid_ios_safari_and_android_chrome_reports_pass_bound_and_unbound(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)

            for target, pkg in (
                ("ios-safari", "web/shipping/managed"),
                ("android-chrome", "web/development/native"),
            ):
                with self.subTest(target=target, pkg=pkg):
                    rep = _make_valid_report(mpin, pkg, builds[pkg], target)
                    rp = root / f"{target}.json"
                    rpin = _write_json(rp, rep)

                    verdict_bound = wgl.verify_capability_report_file(rp, rpin, matrix_info=matrix_info)
                    self.assertEqual(verdict_bound["status"], "PASSED")
                    self.assertTrue(verdict_bound["matrixBound"])
                    self.assertEqual(verdict_bound["browserTarget"], target)
                    self.assertEqual(verdict_bound["reportPin"], rpin)

                    verdict_unbound = wgl.verify_capability_report_file(rp, rpin)
                    self.assertEqual(verdict_unbound["status"], "PASSED")
                    self.assertFalse(verdict_unbound["matrixBound"])

            # Android Chrome may omit audioUnlock while iOS Safari MUST provide it
            android_no_audio = _make_valid_report(
                mpin, "web/shipping/native", builds["web/shipping/native"], "android-chrome",
            )
            android_no_audio["audioUnlock"] = None
            v = wgl.verify_capability_report_data(android_no_audio, matrix_info=matrix_info)
            self.assertEqual(v["status"], "PASSED")
            self.assertIsNone(v["audioUnlock"])

    def test_strict_json_rejects_duplicate_keys_nan_infinity_and_pin_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bad_payloads = [
                ("duplicate_key", b'{"schema":"a","schema":"b"}\n'),
                ("nan_value", b'{"value": NaN}\n'),
                ("infinity_value", b'{"value": Infinity}\n'),
                ("neg_infinity_value", b'{"value": -Infinity}\n'),
                ("invalid_utf8", b"\xff\xfe\x00"),
                ("non_object_list", b"[1, 2, 3]\n"),
            ]
            for label, raw in bad_payloads:
                with self.subTest(label=label):
                    fp = root / f"{label}.json"
                    fp.write_bytes(raw)
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.load_pinned_json(fp, _sha(raw))

            good = root / "good.json"
            good_raw = b'{"ok": true}\n'
            good.write_bytes(good_raw)
            with self.assertRaises(wgl.WebGL2CapabilityError):
                wgl.load_pinned_json(good, "0" * 64)
            with self.assertRaises(wgl.WebGL2CapabilityError):
                wgl.load_pinned_json(good, "not-a-hex-digest")

    def test_webgl2_capabilities_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            base = _make_valid_report(mpin, pkg, builds[pkg], "ios-safari")

            mutations = [
                ("webgl1_context", lambda r: r["capabilities"].update(contextType="webgl")),
                ("webgl1_version", lambda r: r["capabilities"].update(version="WebGL 1.0")),
                ("glsl_es1", lambda r: r["capabilities"].update(shadingLanguageVersion="WebGL GLSL ES 1.00")),
                ("fallback_software", lambda r: r["capabilities"].update(isFallbackSoftware=True)),
                ("major_perf_caveat", lambda r: r["capabilities"].update(majorPerformanceCaveat=True)),
                ("shader_compile_failed", lambda r: r["capabilities"].update(shaderCompileOk=False)),
                ("gl_error_nonzero", lambda r: r["capabilities"].update(glErrorCount=1)),
                ("gl_error_bool_as_int", lambda r: r["capabilities"].update(glErrorCount=False)),
                ("max_tex_too_small", lambda r: r["capabilities"]["limits"].update(maxTextureSize=2048)),
                ("max_tex_bool", lambda r: r["capabilities"]["limits"].update(maxTextureSize=True)),
                ("max_viewport_too_small", lambda r: r["capabilities"]["limits"].update(maxViewportDims=[2048, 8192])),
                ("max_viewport_bad_len", lambda r: r["capabilities"]["limits"].update(maxViewportDims=[8192])),
                ("max_combined_units_low", lambda r: r["capabilities"]["limits"].update(maxCombinedTextureImageUnits=16)),
                ("max_color_attachments_low", lambda r: r["capabilities"]["limits"].update(maxColorAttachments=2)),
                ("max_samples_low", lambda r: r["capabilities"]["limits"].update(maxSamples=2)),
                ("missing_lose_context_ext", lambda r: r["capabilities"].update(extensions=["EXT_color_buffer_float"])),
                ("duplicate_ext", lambda r: r["capabilities"]["extensions"].append("WEBGL_lose_context")),
                ("bad_power_pref", lambda r: r["capabilities"]["contextAttributes"].update(powerPreference="turbo")),
                ("non_bool_alpha", lambda r: r["capabilities"]["contextAttributes"].update(alpha=0)),
            ]
            for label, mutate in mutations:
                with self.subTest(label=label):
                    bad = copy.deepcopy(base)
                    mutate(bad)
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.verify_capability_report_data(bad, matrix_info=matrix_info)

            # Restored base passes cleanly
            verdict = wgl.verify_capability_report_data(base, matrix_info=matrix_info)
            self.assertEqual(verdict["status"], "PASSED")

    def test_context_lifecycle_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            base = _make_valid_report(mpin, pkg, builds[pkg], "ios-safari")

            mutations = [
                ("manual_trigger", lambda r: r["contextLifecycle"].update(triggerMechanism="manual_app_callback")),
                ("same_device_gen", lambda r: r["contextLifecycle"].update(postRestoreDeviceGeneration=1)),
                ("target_gen_regressed", lambda r: r["contextLifecycle"].update(targetGenerationAfterRestore=1)),
                ("restored_before_lost", lambda r: r["contextLifecycle"].update(restoredTimestampMs=250.0)),
                ("present_before_restored", lambda r: r["contextLifecycle"].update(firstPresentAfterRestoreMs=290.0)),
                ("duration_mismatch", lambda r: r["contextLifecycle"].update(recoveryDurationMs=50.0)),
                ("duration_exceeds_ceiling", lambda r: r["contextLifecycle"].update(restoredTimestampMs=15000.0, firstPresentAfterRestoreMs=15010.0, recoveryDurationMs=14740.0)),
                ("nan_timestamp", lambda r: r["contextLifecycle"].update(lostTimestampMs=float("nan"))),
                ("inf_duration", lambda r: r["contextLifecycle"].update(recoveryDurationMs=float("inf"))),
                ("no_prevent_default", lambda r: r["contextLifecycle"].update(preventDefaultCalled=False)),
                ("submitted_while_lost", lambda r: r["contextLifecycle"].update(submissionsWhileLost=1)),
                ("stale_readbacks_kept", lambda r: r["contextLifecycle"].update(staleReadbacksDiscarded=False)),
                ("resources_not_rebound", lambda r: r["contextLifecycle"].update(resourcesRebound=False)),
                ("post_input_unverified", lambda r: r["contextLifecycle"].update(postRecoveryInputVerified=False)),
                ("lost_during_teardown", lambda r: r["contextLifecycle"].update(contextLostDuringTeardown=True)),
                ("leaked_source_refs", lambda r: r["contextLifecycle"]["cleanRelease"].update(sourceReferences=1)),
                ("leaked_display", lambda r: r["contextLifecycle"]["cleanRelease"].update(display=True)),
                ("gl_errors_after_restore", lambda r: r["contextLifecycle"]["cleanRelease"].update(glErrorsAfterRestore=2)),
                ("bool_as_int_status", lambda r: r["contextLifecycle"]["cleanRelease"].update(status=False)),
                ("events_out_of_order", lambda r: r["contextLifecycle"]["events"].reverse()),
                ("events_non_monotonic_ts", lambda r: r["contextLifecycle"]["events"][3].update(nowMs=200.0)),
                ("events_stale_gen_on_restored", lambda r: r["contextLifecycle"]["events"][2].update(deviceGeneration=1)),
                ("events_missing_phase", lambda r: r["contextLifecycle"]["events"].pop()),
            ]
            for label, mutate in mutations:
                with self.subTest(label=label):
                    bad = copy.deepcopy(base)
                    mutate(bad)
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.verify_capability_report_data(bad, matrix_info=matrix_info)

            self.assertEqual(wgl.verify_capability_report_data(base, matrix_info=matrix_info)["status"], "PASSED")

    def test_memory_pressure_negative_mutations_and_restore(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/native"
            base = _make_valid_report(mpin, pkg, builds[pkg], "android-chrome")

            mutations = [
                ("oom_event_nonzero", lambda r: r["memoryPressure"].update(oomEvents=1)),
                ("wasm_alloc_fail", lambda r: r["memoryPressure"].update(wasmMemoryAllocFailures=1)),
                ("gl_oom_nonzero", lambda r: r["memoryPressure"].update(glOutOfMemoryCount=1)),
                ("native_wasm_ceiling_exceeded", lambda r: r["memoryPressure"]["wasmHeapBytes"].update(limitBytes=200 * 1024 * 1024)),
                ("wasm_peak_over_limit", lambda r: r["memoryPressure"]["wasmHeapBytes"].update(peak=wgl.MAX_WASM_PEAK_BYTES_NATIVE + 1)),
                ("wasm_initial_over_peak", lambda r: r["memoryPressure"]["wasmHeapBytes"].update(initial=30 * 1024 * 1024)),
                ("wasm_restore_growth_leak", lambda r: r["memoryPressure"]["wasmHeapBytes"].update(steady=16 * 1024 * 1024, afterContextRestore=60 * 1024 * 1024, peak=60 * 1024 * 1024)),
                ("js_heap_bad_string", lambda r: r["memoryPressure"].update(jsHeapBytes="Unknown")),
                ("js_heap_peak_overflow", lambda r: r["memoryPressure"]["jsHeapBytes"].update(peak=wgl.MAX_JS_HEAP_PEAK_BYTES + 1)),
                ("gpu_leak_after_release", lambda r: r["memoryPressure"]["gpuTrackedBytes"].update(afterRelease=4096)),
                ("gpu_peak_overflow", lambda r: r["memoryPressure"]["gpuTrackedBytes"].update(peak=wgl.MAX_GPU_TRACKED_PEAK_BYTES + 1)),
                ("pressure_unhandled", lambda r: r["memoryPressure"]["pressureSignals"][0].update(handled=False)),
                ("pressure_not_survived", lambda r: r["memoryPressure"]["pressureSignals"][0].update(survived=False)),
                ("pressure_bad_level", lambda r: r["memoryPressure"]["pressureSignals"][0].update(level="panic")),
                ("tex_guard_failed", lambda r: r["memoryPressure"]["textureAllocationGuard"].update(oversizedAllocRejectedGracefully=False)),
                ("tex_guard_dirty_gl", lambda r: r["memoryPressure"]["textureAllocationGuard"].update(glErrorClearedAfterGuard=False)),
                ("bool_as_int_oom", lambda r: r["memoryPressure"].update(oomEvents=False)),
            ]
            for label, mutate in mutations:
                with self.subTest(label=label):
                    bad = copy.deepcopy(base)
                    mutate(bad)
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.verify_capability_report_data(bad, matrix_info=matrix_info)

            self.assertEqual(wgl.verify_capability_report_data(base, matrix_info=matrix_info)["status"], "PASSED")

    def test_ios_safari_audio_unlock_and_environment_negative_mutations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            matrix_info = vm.load_frozen_web_matrix(mpath, mpin)
            pkg = "web/shipping/managed"
            base = _make_valid_report(mpin, pkg, builds[pkg], "ios-safari")

            mutations = [
                ("missing_audio_on_ios", lambda r: r.update(audioUnlock=None)),
                ("bad_audio_api", lambda r: r["audioUnlock"].update(api="FakeAudioContext")),
                ("initial_running_without_gesture", lambda r: r["audioUnlock"].update(initialState="running")),
                ("autoplay_gesture", lambda r: r["audioUnlock"].update(gestureEvent="autoplay")),
                ("mouse_pointer_gesture", lambda r: r["audioUnlock"].update(pointerType="mouse")),
                ("untrusted_synthetic_gesture", lambda r: r["audioUnlock"].update(isTrusted=False)),
                ("async_resume_outside_gesture", lambda r: r["audioUnlock"].update(resumeCalledInsideGesture=False)),
                ("unlock_before_gesture", lambda r: r["audioUnlock"].update(unlockedTimestampMs=100.0)),
                ("latency_mismatch", lambda r: r["audioUnlock"].update(unlockLatencyMs=99.0)),
                ("latency_too_high", lambda r: r["audioUnlock"].update(unlockedTimestampMs=3000.0, unlockLatencyMs=2880.0)),
                ("stuck_suspended", lambda r: r["audioUnlock"].update(stateAfterGesture="suspended")),
                ("bad_sample_rate", lambda r: r["audioUnlock"].update(sampleRate=1000)),
                ("bool_sample_rate", lambda r: r["audioUnlock"].update(sampleRate=True)),
                ("missing_interruption_on_ios", lambda r: r["audioUnlock"].pop("interruptionRecovery")),
                ("interruption_not_tested", lambda r: r["audioUnlock"]["interruptionRecovery"].update(tested=False)),
                ("interruption_not_recovered", lambda r: r["audioUnlock"]["interruptionRecovery"].update(recoveredState="interrupted")),
                ("interruption_untrusted", lambda r: r["audioUnlock"]["interruptionRecovery"].update(recoveryGestureTrusted=False)),
                ("audio_still_running_after_stop", lambda r: r["audioUnlock"].update(stateAfterStop="running")),
                ("apple_software_renderer", lambda r: r["environment"].update(webglRenderer="Apple Software Renderer")),
                ("paravirtual_renderer", lambda r: r["environment"].update(webglRenderer="Apple Paravirtual device")),
                ("chrome_on_ios", lambda r: r["environment"].update(userAgent="Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) AppleWebKit/605.1.15 CriOS/131.0 Mobile/15E148 Safari/604.1")),
                ("firefox_on_ios", lambda r: r["environment"].update(userAgent="Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) AppleWebKit/605.1.15 FxiOS/133.0 Mobile/15E148 Safari/605.1.15")),
                ("opera_on_ios", lambda r: r["environment"].update(userAgent="Mozilla/5.0 (iPhone; CPU iPhone OS 18_2 like Mac OS X) AppleWebKit/605.1.15 OPiOS/5.3.0 Mobile/15E148 Safari/604.1")),
                ("webdriver_true", lambda r: r["environment"].update(webdriver=True)),
                ("matrix_receipt_mismatch", lambda r: r.update(receiptPin="0" * 64)),
                ("matrix_build_id_mismatch", lambda r: r.update(buildId="1" * 64)),
            ]
            for label, mutate in mutations:
                with self.subTest(label=label):
                    bad = copy.deepcopy(base)
                    mutate(bad)
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.verify_capability_report_data(bad, matrix_info=matrix_info)

            self.assertEqual(wgl.verify_capability_report_data(base, matrix_info=matrix_info)["status"], "PASSED")

    def test_symlink_reparse_pre_resolve_and_windows_drive_relative_path_rejection(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)
            pkg = "web/shipping/managed"
            rep = _make_valid_report(mpin, pkg, builds[pkg], "ios-safari")
            rep_file = root / "reports" / "ios.json"
            rep_pin = _write_json(rep_file, rep)

            # 1. Windows drive-relative paths rejected on CLI & path helpers
            for bad_raw in ("C:report.json", "d:sub/report.json", "C:a\\b.json", "report.json\x00"):
                with self.subTest(bad_raw=bad_raw):
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.reject_drive_relative_path(bad_raw)

            # 2. Manifest member path rejects drive-relative, colon, backslash, traversal, encoded escapes
            bad_members = [
                "C:ios.json",
                "C:/ios.json",
                "reports/C:ios.json",
                "reports\\ios.json",
                "../ios.json",
                "reports/%2e%2e/ios.json",
                "/abs/ios.json",
                "reports//ios.json",
                "",
            ]
            for raw_member in bad_members:
                with self.subTest(raw_member=raw_member):
                    with self.assertRaises(wgl.WebGL2CapabilityError):
                        wgl.resolve_safe_member_path(root, raw_member)

            # 3. Pre-.resolve() symlink/reparse rejection via mocked lstat (works without elevated privileges)
            fake_link_stat = mock.MagicMock()
            fake_link_stat.st_mode = stat.S_IFLNK | 0o777
            fake_link_stat.st_file_attributes = 0

            with mock.patch.object(Path, "lstat", return_value=fake_link_stat):
                with self.assertRaises(wgl.WebGL2CapabilityError):
                    wgl.load_pinned_json(rep_file, rep_pin)
                with self.assertRaises(wgl.WebGL2CapabilityError):
                    wgl.resolve_safe_member_path(root, "reports/ios.json")

            # 4. Real Windows NTFS directory junction test on Windows
            if os.name == "nt":
                junction_dir = root / "junction_reports"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction_dir), str(root / "reports")],
                    capture_output=True, text=True, check=False,
                )
                if mk.returncode == 0:
                    try:
                        # Direct junction as base_dir rejected pre-.resolve()
                        with self.assertRaises(wgl.WebGL2CapabilityError):
                            wgl.resolve_safe_member_path(junction_dir, "ios.json")
                        # Junction as intermediate directory component rejected pre-.resolve()
                        with self.assertRaises(wgl.WebGL2CapabilityError):
                            wgl.resolve_safe_member_path(root, "junction_reports/ios.json")
                    finally:
                        subprocess.run(["cmd", "/c", "rmdir", str(junction_dir)],
                                       capture_output=True, text=True, check=False)

    def test_manifest_verification_and_cli_exit_codes(self):
        script = _HERE / "check_webgl2_capabilities.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            mpath, mpin, builds = _make_synthetic_matrix(root)

            ios_pkg = "web/shipping/managed"
            and_pkg = "web/shipping/managed"
            ios_path = root / "reports" / "ios_sm.json"
            and_path = root / "reports" / "android_sm.json"
            ios_pin = _write_json(ios_path, _make_valid_report(mpin, ios_pkg, builds[ios_pkg], "ios-safari"))
            and_pin = _write_json(and_path, _make_valid_report(mpin, and_pkg, builds[and_pkg], "android-chrome"))

            # Single-target manifest with --require-both-targets -> BLOCKED (exit 2)
            partial_manifest = root / "partial.json"
            partial_pin = _write_json(partial_manifest, {
                "schema": wgl.MANIFEST_SCHEMA,
                "reports": [{"file": "reports/android_sm.json", "sha256": and_pin}],
            })
            r_blocked = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-manifest",
                    "--manifest", str(partial_manifest), "--manifest-pin", partial_pin,
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--require-both-targets",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_blocked.returncode, 2, r_blocked.stderr)
            blocked_json = json.loads(r_blocked.stdout)
            self.assertEqual(blocked_json["verdict"], "BLOCKED")
            self.assertEqual(blocked_json["missingTargets"], ["ios-safari"])

            # Both targets -> PASSED (exit 0) and writes --out cleanly
            full_manifest = root / "full.json"
            full_pin = _write_json(full_manifest, {
                "schema": wgl.MANIFEST_SCHEMA,
                "reports": [
                    {"file": "reports/android_sm.json", "sha256": and_pin, "browserTarget": "android-chrome", "packageKey": and_pkg},
                    {"file": "reports/ios_sm.json", "sha256": ios_pin, "browserTarget": "ios-safari", "packageKey": ios_pkg},
                ],
            })
            out_file = root / "out" / "verdict.json"
            r_pass = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-manifest",
                    "--manifest", str(full_manifest), "--manifest-pin", full_pin,
                    "--matrix", str(mpath), "--matrix-pin", mpin,
                    "--require-both-targets",
                    "--out", str(out_file),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_pass.returncode, 0, r_pass.stderr)
            self.assertTrue(out_file.is_file())
            passed_json = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(passed_json["verdict"], "PASSED")
            self.assertEqual(passed_json["verifiedCount"], 2)

            # Overwriting existing --out refused (exit 1)
            r_overwrite = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-report",
                    "--report", str(ios_path), "--report-pin", ios_pin,
                    "--out", str(out_file),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_overwrite.returncode, 1)

            # CLI rejects Windows drive-relative --report path (exit 1)
            r_drive = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-report",
                    "--report", "C:ios_sm.json", "--report-pin", ios_pin,
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_drive.returncode, 1)

            # CLI rejects --matrix without --matrix-pin (exit 1)
            r_half_mat = subprocess.run(
                [
                    sys.executable, "-B", str(script), "check-report",
                    "--report", str(ios_path), "--report-pin", ios_pin,
                    "--matrix", str(mpath),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_half_mat.returncode, 1)

    def test_real_frozen_b3_matrix_binds_when_present(self):
        if not _REAL_MATRIX.is_file():
            self.skipTest("frozen desktop-w2-b3 matrix not present on this host")
        matrix_info = vm.load_frozen_web_matrix(_REAL_MATRIX, _REAL_MATRIX_PIN)
        pkg = "web/shipping/managed"
        rep = _make_valid_report(_REAL_MATRIX_PIN, pkg, matrix_info["builds"][pkg], "ios-safari")
        verdict = wgl.verify_capability_report_data(rep, matrix_info=matrix_info)
        self.assertEqual(verdict["status"], "PASSED")
        self.assertTrue(verdict["matrixBound"])


if __name__ == "__main__":
    unittest.main()
