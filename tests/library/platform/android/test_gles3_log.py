"""Comprehensive positive, negative, and restore unit tests for verify_gles3_log.py."""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_gles3_log as vgl


def _sha(tag: str) -> str:
    return hashlib.sha256(tag.encode("utf-8")).hexdigest()


APP_BUILD_ID = _sha("android-gles3-app-build")
CONTENT_BUILD_ID = _sha("android-gles3-content-build")
REV_P = _sha("gles3-content-revision-p")
REV_Q = _sha("gles3-content-revision-q")


def _and_line(obj: dict, prefix: str = "12-27 22:25:01.100  5100  5120 I NovaAndroid: ") -> str:
    return f"{prefix}NOVA_ANDROID {json.dumps(obj, separators=(',', ':'))}"


def _vk_line(*, ready: bool = False, stage: int = 4, policy: str = "none") -> str:
    obj = {
        "ready": ready,
        "stage": stage,
        "loaderApi": "0x401000",
        "instanceApi": "0x401000",
        "deviceApi": "0x401000" if ready else "0x0",
        "enabledApi": "0x401000" if ready else "0x0",
        "policy": policy,
        "vendor": "0x5143" if ready else "0x0",
        "device": "0x6050001" if ready else "0x0",
        "driver": "0x80000100" if ready else "0x0",
    }
    return f"12-27 22:25:01.050  5100  5120 E NovaGraphics: NOVA_VULKAN {json.dumps(obj, separators=(',', ':'))}"


def _state_obj(
    *,
    backend: str = "gles3",
    frame: int,
    flags: int,
    active: bool,
    suspended: bool,
    focused: bool,
    generation: int,
    pressed: int = 0,
    captured: int = 0,
    width: int = 1080,
    height: int = 2400,
    device: int = 1,
    target_gen: int = 1,
    gpu_state: int = 1,
    vendor: str = "0x0",
    adapter: str = "0x0",
) -> dict:
    return {
        "event": "state",
        "backend": backend,
        "frame": frame,
        "flags": flags,
        "active": active,
        "suspended": suspended,
        "focused": focused,
        "generation": generation,
        "pressed": pressed,
        "captured": captured,
        "width": width,
        "height": height,
        "device": device,
        "targetGeneration": target_gen,
        "gpuState": gpu_state,
        "vendor": vendor,
        "adapter": adapter,
    }


def _present_obj(
    *,
    backend: str = "gles3",
    frame: int,
    width: int,
    height: int,
    device: int,
    target_gen: int,
    present_idx: int,
    outfit: int,
    desired: int | None = None,
    mount: int = 1,
    managed: bool = False,
    elapsed_ns: int = 16666666,
) -> dict:
    if desired is None:
        desired = outfit
    rgba = (255, 0, 0, 255) if outfit == 0 else (0, 255, 0, 255)
    return {
        "event": "present",
        "backend": backend,
        "frame": frame,
        "width": width,
        "height": height,
        "elapsedNs": elapsed_ns,
        "mount": mount,
        "build": CONTENT_BUILD_ID,
        "revision": REV_P if outfit == 0 else REV_Q,
        "device": device,
        "targetGeneration": target_gen,
        "submission": frame,
        "present": present_idx,
        "outfit": outfit,
        "desired": desired,
        "r": rgba[0],
        "g": rgba[1],
        "b": rgba[2],
        "a": rgba[3],
        "managed": managed,
        "sdkCalls": frame * 8,
        "batched": frame * 3,
        "copiedBytes": frame * 24,
        "managedBytes": 2048 * frame if managed else 0,
        "gc0": 1 if (managed and frame >= 4) else 0,
        "gc1": 0,
        "gc2": 0,
        "callbacks": max(0, frame - 1),
        "settled": frame,
    }


def _build_valid_gles3_lines(
    *,
    backend: str = "gles3",
    managed: bool = False,
    development: bool = True,
    vendor: str = "0x0",
    adapter: str = "0x0",
    include_cancel: bool = True,
    include_rotation: bool = True,
    include_surface_loss: bool = True,
    recovery_device_gen: int = 2,
    include_post_recovery_touch: bool = True,
    source_references: int = 0,
) -> list[str]:
    abi = 1 if development else 3
    lines = [
        "12-27 22:25:01.001  1000  1001 I ActivityTaskManager: START u0 {cmp=org.novaengine.library/.MainActivity}",
        _and_line({
            "event": "application",
            "backend": backend,
            "appBuildId": APP_BUILD_ID,
            "runtime": 1,
            "generation": 1,
            "abi": abi,
            "managed": managed,
            "development": development,
            "status": 0,
        }),
        _and_line(_state_obj(
            backend=backend, frame=0, flags=11, active=True, suspended=False, focused=True,
            generation=1, width=1080, height=2400, device=1, target_gen=1, vendor=vendor, adapter=adapter,
        )),
        _and_line(_present_obj(
            backend=backend, frame=1, width=1080, height=2400, device=1, target_gen=1,
            present_idx=1, outfit=0, mount=1, managed=managed, elapsed_ns=0,
        )),
        # Touch capture -> outfit toggles 0 (red) -> 1 (green)
        _and_line({"event": "input", "frame": 1, "serial": 1, "kind": 2, "code": 1, "x": 540, "y": 1200, "generation": 1}),
        _and_line({"event": "receipt", "frame": 2, "serial": 1, "result": 2, "deliveredFrame": 2}),
        _and_line(_present_obj(
            backend=backend, frame=2, width=1080, height=2400, device=1, target_gen=1,
            present_idx=2, outfit=1, mount=2, managed=managed,
        )),
        _and_line({"event": "input", "frame": 2, "serial": 2, "kind": 3, "code": 1, "x": 540, "y": 1200, "generation": 1}),
        _and_line({"event": "receipt", "frame": 3, "serial": 2, "result": 2, "deliveredFrame": 3}),
    ]

    cur_gen = 1
    if include_cancel:
        lines.append(_and_line({"event": "input", "frame": 3, "serial": 3, "kind": 2, "code": 1, "x": 400, "y": 900, "generation": cur_gen}))
        lines.append(_and_line({"event": "receipt", "frame": 3, "serial": 3, "result": 0, "deliveredFrame": 0}))
        cur_gen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=3, flags=27, active=True, suspended=False, focused=True,
            generation=cur_gen, pressed=0, captured=0, width=1080, height=2400, device=1, target_gen=1,
            vendor=vendor, adapter=adapter,
        )))

    cur_w, cur_h = 1080, 2400
    cur_tgen = 1
    cur_frame = 3
    cur_present = 2
    if include_rotation:
        cur_w, cur_h = 2400, 1080
        cur_tgen += 1
        cur_gen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=cur_frame, flags=11, active=True, suspended=False, focused=True,
            generation=cur_gen, width=cur_w, height=cur_h, device=1, target_gen=cur_tgen,
            vendor=vendor, adapter=adapter,
        )))
        cur_frame += 1
        cur_present += 1
        lines.append(_and_line(_present_obj(
            backend=backend, frame=cur_frame, width=cur_w, height=cur_h, device=1, target_gen=cur_tgen,
            present_idx=cur_present, outfit=1, mount=2, managed=managed,
        )))

    cur_device = 1
    if include_surface_loss:
        cur_gen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=cur_frame, flags=20, active=False, suspended=True, focused=False,
            generation=cur_gen, width=cur_w, height=cur_h, device=cur_device, target_gen=cur_tgen,
            gpu_state=2, vendor=vendor, adapter=adapter,
        )))
        cur_device = recovery_device_gen
        cur_tgen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=cur_frame, flags=11, active=True, suspended=False, focused=True,
            generation=cur_gen, width=cur_w, height=cur_h, device=cur_device, target_gen=cur_tgen,
            gpu_state=1, vendor=vendor, adapter=adapter,
        )))
        cur_frame += 1
        cur_present += 1
        lines.append(_and_line(_present_obj(
            backend=backend, frame=cur_frame, width=cur_w, height=cur_h, device=cur_device, target_gen=cur_tgen,
            present_idx=cur_present, outfit=1, mount=2, managed=managed, elapsed_ns=0,
        )))

    if include_post_recovery_touch:
        serial_cap = 4 if include_cancel else 3
        lines.append(_and_line({
            "event": "input", "frame": cur_frame, "serial": serial_cap, "kind": 2, "code": 1,
            "x": cur_w // 2, "y": cur_h // 2, "generation": cur_gen,
        }))
        cur_frame += 1
        lines.append(_and_line({
            "event": "receipt", "frame": cur_frame, "serial": serial_cap, "result": 2, "deliveredFrame": cur_frame,
        }))
        cur_present += 1
        lines.append(_and_line(_present_obj(
            backend=backend, frame=cur_frame, width=cur_w, height=cur_h, device=cur_device, target_gen=cur_tgen,
            present_idx=cur_present, outfit=0, mount=3, managed=managed,
        )))
        lines.append(_and_line({
            "event": "input", "frame": cur_frame, "serial": serial_cap + 1, "kind": 3, "code": 1,
            "x": cur_w // 2, "y": cur_h // 2, "generation": cur_gen,
        }))
        cur_frame += 1
        lines.append(_and_line({
            "event": "receipt", "frame": cur_frame, "serial": serial_cap + 1, "result": 2, "deliveredFrame": cur_frame,
        }))

    lines.append(_and_line({
        "event": "release",
        "backend": backend,
        "frame": cur_frame,
        "status": 0,
        "runtime": 0,
        "display": False,
        "state": False,
        "gameFrames": cur_frame,
        "callbacks": cur_frame - 1,
        "settled": cur_frame,
        "cancelled": 1,
        "sourceReferences": source_references,
    }))
    return lines


def _context(generation=1, width=1080, height=2400, **changes):
    return dict({
        "backend": "gles3", "targetGeneration": generation, "width": width, "height": height,
        "realEgl": True, "pbuffer": False, "vendorHex": b"Test Vendor".hex(),
        "rendererHex": b'Test "GPU"'.hex(), "versionHex": b"OpenGL ES 3.2 Test".hex(),
    }, **changes)


class Gles3LogVerifierTests(unittest.TestCase):
    # --- Positive tests ---

    def test_01_valid_gles3_native_development_full_lifecycle(self):
        text = "\n".join(_build_valid_gles3_lines(development=True, managed=False))
        res = vgl.verify_gles3_log(
            text,
            expected_profile="development",
            expected_language="native",
            expected_build_id=APP_BUILD_ID,
            expected_revisions=(REV_P, REV_Q),
        )
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["backend"], "gles3")
        self.assertEqual(res["gles3"]["vulkanRecords"], 0)
        self.assertEqual(res["gles3"]["vendor"], "0x0")
        self.assertEqual(res["gles3"]["adapter"], "0x0")
        self.assertEqual(res["application"]["abi"], 1)
        self.assertEqual(res["lifecycle"]["deviceBeforeLoss"], 1)
        self.assertEqual(res["lifecycle"]["deviceAfterRecovery"], 2)
        self.assertEqual(res["lifecycle"]["initialDimensions"], [1080, 2400])
        self.assertEqual(res["lifecycle"]["rotatedDimensions"], [2400, 1080])
        self.assertEqual(res["lifecycle"]["sourceReferences"], 0)

    def test_02_valid_gles3_managed_shipping_full_lifecycle(self):
        text = "\n".join(_build_valid_gles3_lines(development=False, managed=True))
        res = vgl.verify_gles3_log(
            text,
            expected_profile="shipping",
            expected_language="managed",
        )
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["application"]["abi"], 3)
        self.assertEqual(res["application"]["language"], "managed")
        self.assertEqual(res["application"]["profile"], "shipping")

    def test_03_valid_gles3_with_nonzero_hardware_adapter_ids(self):
        text = "\n".join(_build_valid_gles3_lines(vendor="0x5143", adapter="0x6050001"))
        res = vgl.verify_gles3_log(text)
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["gles3"]["vendor"], "0x5143")
        self.assertEqual(res["gles3"]["adapter"], "0x6050001")

    def test_context_binds_initial_and_recovered_surface_without_inventing_ids(self):
        legacy = _build_valid_gles3_lines(vendor="0x5143", adapter="0x6050001")
        self.assertNotIn("context", vgl.verify_gles3_log("\n".join(legacy))["gles3"])
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "missing NOVA_GLES3"):
            vgl.verify_gles3_log("\n".join(legacy), require_context=True)
        prefix = "12-27 22:25:01.100  5100  5120 I NovaGraphics: NOVA_GLES3 "

        def log(start=True, recover=True, duplicate=False, wrong_thread=False, **changes):
            lines = legacy.copy()
            state = next(i for i, line in enumerate(lines) if '"event":"state"' in line and '"device":2' in line)
            if recover:
                header = prefix.replace("5120", "5121") if wrong_thread else prefix
                lines.insert(state, header + json.dumps(_context(3, 2400, 1080, **changes)))
            if start:
                lines.insert(1, prefix + json.dumps(_context()))
            if duplicate:
                lines.insert(1, lines[1])
            return "\n".join(lines)

        for change in (
            {"start": False}, {"recover": False}, {"wrong_thread": True}, {"duplicate": True},
            {"realEgl": 1}, {"pbuffer": True}, {"targetGeneration": 2}, {"targetGeneration": True},
            {"vendorHex": "00"}, {"vendorHex": "ff"}, {"rendererHex": "abc"},
            {"rendererHex": b"SwiftShader".hex()}, {"rendererHex": b"llvmpipe".hex()},
            {"versionHex": b"OpenGL ES 2.0".hex()}, {"vendorHex": b"other".hex()}, {"extra": 1},
        ):
            with self.subTest(change=change), self.assertRaises(vgl.Gles3LogVerifyError):
                vgl.verify_gles3_log(log(**change))
        result = vgl.verify_gles3_log(log(), require_context=True)["gles3"]
        self.assertEqual((result["vendor"], result["adapter"]), ("0x5143", "0x6050001"))
        self.assertEqual(result["context"], {"vendor": "Test Vendor", "renderer": 'Test "GPU"',
                                             "version": "OpenGL ES 3.2 Test"})

    def test_04_valid_gles3_explicit_startup_rejection(self):
        log = "\n".join([
            _and_line({
                "event": "application",
                "backend": "gles3",
                "appBuildId": APP_BUILD_ID,
                "runtime": 0,
                "generation": 0,
                "abi": 1,
                "managed": False,
                "development": True,
                "status": 2,
            }),
        ])
        res = vgl.verify_gles3_rejection(log, expected_status=2)
        self.assertEqual(res["status"], "PASSED_EXPLICIT_REJECTION")
        self.assertEqual(res["backend"], "gles3")
        self.assertEqual(res["vulkanRecords"], 0)
        self.assertEqual(res["rejection"]["applicationStatus"], 2)

    # --- Backend isolation & ADR-0028 negative tests ---

    def test_05_reject_failed_vulkan_silent_fallback_to_gles3(self):
        lines = [_vk_line(ready=False, stage=4, policy="none")] + _build_valid_gles3_lines()
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "must not silently fall back to GLES3"):
            vgl.verify_gles3_log("\n".join(lines))

    def test_06_reject_ready_vulkan_record_in_gles3_stream(self):
        lines = [_vk_line(ready=True, stage=8, policy="classic")] + _build_valid_gles3_lines()
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "unexpected NOVA_VULKAN record"):
            vgl.verify_gles3_log("\n".join(lines))

    def test_07_reject_vulkan_backend_field_in_gles3_stream(self):
        lines = _build_valid_gles3_lines(backend="vulkan")
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "unexpected backend='vulkan'"):
            vgl.verify_gles3_log("\n".join(lines))

    def test_08_reject_software_adapter_when_nonzero(self):
        text = "\n".join(_build_valid_gles3_lines(vendor="0x1ae0", adapter="0xc0de"))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "software adapter rejected"):
            vgl.verify_gles3_log(text)
        res = vgl.verify_gles3_log(text, reject_software_adapter=False)
        self.assertEqual(res["status"], "PASSED")

    # --- Strict JSON duplicate-key & bool-as-int rejection tests ---

    def test_09_reject_duplicate_json_keys(self):
        lines = _build_valid_gles3_lines()
        lines[-1] = lines[-1].replace('"sourceReferences":0}', '"sourceReferences":1,"sourceReferences":0}')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "duplicate JSON key 'sourceReferences'"):
            vgl.verify_gles3_log("\n".join(lines))

        lines2 = _build_valid_gles3_lines()
        lines2[1] = lines2[1].replace('"backend":"gles3"', '"backend":"vulkan","backend":"gles3"')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "duplicate JSON key 'backend'"):
            vgl.verify_gles3_log("\n".join(lines2))

    def test_10_reject_bool_as_int_int_as_bool_and_float_as_int(self):
        # sourceReferences: false == 0 in Python
        lines = _build_valid_gles3_lines()
        lines[-1] = lines[-1].replace('"sourceReferences":0', '"sourceReferences":false')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "'sourceReferences' must be a JSON integer"):
            vgl.verify_gles3_log("\n".join(lines))

        # device: true == 1 in Python
        lines2 = _build_valid_gles3_lines()
        lines2[2] = lines2[2].replace('"device":1', '"device":true')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "'device' must be a JSON integer"):
            vgl.verify_gles3_log("\n".join(lines2))

        # active: 1 instead of true
        lines3 = _build_valid_gles3_lines()
        lines3[2] = lines3[2].replace('"active":true', '"active":1')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "'active' must be a JSON boolean"):
            vgl.verify_gles3_log("\n".join(lines3))

        # frame: 1.0 instead of integer 1
        lines4 = _build_valid_gles3_lines()
        lines4[3] = lines4[3].replace('"frame":1', '"frame":1.0')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "'frame' must be a JSON integer"):
            vgl.verify_gles3_log("\n".join(lines4))

    def test_11_reject_malformed_json_nan_and_schema_drift(self):
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "non-standard JSON constant"):
            vgl.parse_log_stream('NOVA_ANDROID {"event":"receipt","frame":NaN,"serial":1,"result":2,"deliveredFrame":1}')

        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "invalid JSON"):
            vgl.parse_log_stream('NOVA_ANDROID {"event":"application", broken')

        # Extra unexpected key
        lines = _build_valid_gles3_lines()
        lines[1] = lines[1].replace('"status":0}', '"status":0,"extra":1}')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "schema key mismatch"):
            vgl.verify_gles3_log("\n".join(lines))

    # --- Lifecycle negative tests ---

    def test_12_reject_missing_touch_cancel_or_stale_input_generation(self):
        no_cancel = "\n".join(_build_valid_gles3_lines(include_cancel=False))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "touch cancel recovery"):
            vgl.verify_gles3_log(no_cancel)

        lines = _build_valid_gles3_lines()
        lines = [line.replace('"flags":27,"active":true,"suspended":false,"focused":true,"generation":2,"pressed":0,"captured":0',
                              '"flags":27,"active":true,"suspended":false,"focused":true,"generation":2,"pressed":1,"captured":0')
                 for line in lines]
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "must clear pressed/captured masks"):
            vgl.verify_gles3_log("\n".join(lines))

        lines_stale = _build_valid_gles3_lines()
        idx = next(i for i, l in enumerate(lines_stale) if '"serial":4' in l)
        lines_stale[idx] = lines_stale[idx].replace('"generation":4', '"generation":1')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "stale input generation"):
            vgl.verify_gles3_log("\n".join(lines_stale))

    def test_13_reject_missing_rotation_or_stale_target_generation(self):
        no_rot = "\n".join(_build_valid_gles3_lines(include_rotation=False))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "orientation rotation"):
            vgl.verify_gles3_log(no_rot)

        lines = _build_valid_gles3_lines()
        rot_idx = next(i for i, l in enumerate(lines) if '"width":2400,"height":1080' in l and '"event":"state"' in l)
        lines[rot_idx] = lines[rot_idx].replace('"targetGeneration":2', '"targetGeneration":1')
        lines[rot_idx + 1] = lines[rot_idx + 1].replace('"targetGeneration":2', '"targetGeneration":1')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "must advance targetGeneration"):
            vgl.verify_gles3_log("\n".join(lines))

    def test_14_reject_surface_loss_without_device_advance_or_present_while_lost(self):
        no_adv = "\n".join(_build_valid_gles3_lines(recovery_device_gen=1))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "must advance device generation"):
            vgl.verify_gles3_log(no_adv)

        lines = _build_valid_gles3_lines()
        lost_idx = next(i for i, l in enumerate(lines) if '"flags":20' in l)
        lines.insert(lost_idx + 1, _and_line(_present_obj(
            frame=5, width=2400, height=1080, device=1, target_gen=2, present_idx=4, outfit=1, mount=2,
        )))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "present emitted while surface is lost"):
            vgl.verify_gles3_log("\n".join(lines))

    def test_15_reject_leaked_release_and_trailing_events(self):
        leaked = "\n".join(_build_valid_gles3_lines(source_references=1))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "leaked sourceReferences=1"):
            vgl.verify_gles3_log(leaked)

        lines = _build_valid_gles3_lines()
        lines[-1] = lines[-1].replace('"runtime":0', '"runtime":1')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "leaked runtime token"):
            vgl.verify_gles3_log("\n".join(lines))

        lines_no_rel = _build_valid_gles3_lines()[:-1]
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "missing clean release event"):
            vgl.verify_gles3_log("\n".join(lines_no_rel))

        lines_tail = _build_valid_gles3_lines()
        lines_tail.append(_and_line(_present_obj(
            frame=99, width=2400, height=1080, device=2, target_gen=3, present_idx=99, outfit=0, mount=3,
        )))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "emitted after release"):
            vgl.verify_gles3_log("\n".join(lines_tail))

    def test_16_reject_adapter_drift_wrong_pixel_orphan_receipt_and_bad_abi(self):
        # Adapter changes mid-run
        lines = _build_valid_gles3_lines(vendor="0x5143", adapter="0x6050001")
        rot_idx = next(i for i, l in enumerate(lines) if '"width":2400,"height":1080' in l and '"event":"state"' in l)
        lines[rot_idx] = lines[rot_idx].replace('"vendor":"0x5143"', '"vendor":"0x13b5"')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "state vendor/adapter .* changed"):
            vgl.verify_gles3_log("\n".join(lines))

        # Wrong RGBA for outfit=0
        lines2 = _build_valid_gles3_lines()
        lines2[3] = lines2[3].replace('"r":255,"g":0', '"r":0,"g":255')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "expected center pixel RGBA"):
            vgl.verify_gles3_log("\n".join(lines2))

        # Orphan receipt
        lines3 = _build_valid_gles3_lines()
        lines3.insert(5, _and_line({"event": "receipt", "frame": 2, "serial": 77, "result": 2, "deliveredFrame": 2}))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "unknown input serial 77"):
            vgl.verify_gles3_log("\n".join(lines3))

        # Shipping with dev abi=1
        lines4 = _build_valid_gles3_lines(development=False)
        lines4[1] = lines4[1].replace('"abi":3', '"abi":1')
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "disagrees with development=False"):
            vgl.verify_gles3_log("\n".join(lines4))

    def test_17_reject_inactive_unsuspended_state_and_non_regular_path(self):
        lines = _build_valid_gles3_lines()
        lines.insert(4, _and_line(_state_obj(
            frame=1, flags=8, active=False, suspended=False, focused=False,
            generation=1, width=1080, height=2400, device=1, target_gen=1,
        )))
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "active=false requires suspended=true"):
            vgl.verify_gles3_log("\n".join(lines))

        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "expected regular file"):
                vgl._check_plain(Path(tmp))

    def test_18_reject_rejection_mode_with_present_or_vulkan_fallback(self):
        bad_rej = "\n".join([
            _vk_line(ready=False, stage=0, policy="none"),
            _and_line({
                "event": "application", "backend": "gles3", "appBuildId": APP_BUILD_ID,
                "runtime": 0, "generation": 0, "abi": 1, "managed": False, "development": True, "status": 2,
            }),
        ])
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "must not silently fall back to GLES3"):
            vgl.verify_gles3_rejection(bad_rej)

        bad_rej2 = "\n".join([
            _and_line({
                "event": "application", "backend": "gles3", "appBuildId": APP_BUILD_ID,
                "runtime": 0, "generation": 0, "abi": 1, "managed": False, "development": True, "status": 2,
            }),
            _and_line(_present_obj(
                frame=1, width=1080, height=2400, device=1, target_gen=1, present_idx=1, outfit=0,
            )),
        ])
        with self.assertRaisesRegex(vgl.Gles3LogVerifyError, "must emit zero present events"):
            vgl.verify_gles3_rejection(bad_rej2)

    def test_19_negative_mutations_and_clean_restore(self):
        clean_text = "\n".join(_build_valid_gles3_lines(development=False, managed=True))
        self.assertEqual(
            vgl.verify_gles3_log(clean_text, expected_profile="shipping", expected_language="managed")["status"],
            "PASSED",
        )
        mutations = [
            _vk_line(ready=False, stage=4, policy="none") + "\n" + clean_text,
            clean_text.replace('"backend":"gles3"', '"backend":"vulkan"', 1),
            clean_text.replace('"sourceReferences":0', '"sourceReferences":false'),
            clean_text.replace('"sourceReferences":0', '"sourceReferences":3'),
            clean_text.replace('"abi":3', '"abi":3,"abi":3', 1),
        ]
        for idx, broken in enumerate(mutations, 1):
            with self.subTest(mutation=idx):
                with self.assertRaises(vgl.Gles3LogVerifyError):
                    vgl.verify_gles3_log(broken)

        restored = vgl.verify_gles3_log(clean_text, expected_profile="shipping", expected_language="managed")
        self.assertEqual(restored["status"], "PASSED")
        self.assertEqual(restored["lifecycle"]["sourceReferences"], 0)

    def test_20_cli_run_rejection_and_no_overwrite(self):
        script = _HERE / "verify_gles3_log.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            run_log = root / "gles3_run.log"
            run_log.write_text("\n".join(_build_valid_gles3_lines()) + "\n", encoding="utf-8")
            verdict_out = root / "gles3_verdict.json"

            ok = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(run_log),
                 "--expected-profile", "development", "--expected-language", "native",
                 "--out", str(verdict_out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            parsed = json.loads(ok.stdout)
            self.assertEqual(parsed["status"], "PASSED")
            self.assertEqual(json.loads(verdict_out.read_text(encoding="utf-8")), parsed)

            # Refuse overwrite
            overwrite = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(run_log), "--out", str(verdict_out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(overwrite.returncode, 1)
            self.assertIn("refusing to overwrite", overwrite.stderr)

            # Rejection mode
            rej_log = root / "gles3_reject.log"
            rej_log.write_text(_and_line({
                "event": "application", "backend": "gles3", "appBuildId": APP_BUILD_ID,
                "runtime": 0, "generation": 0, "abi": 3, "managed": True, "development": False, "status": 2,
            }) + "\n", encoding="utf-8")
            rej_ok = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(rej_log),
                 "--mode", "rejection", "--expected-status", "2"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(rej_ok.returncode, 0, rej_ok.stderr)
            self.assertEqual(json.loads(rej_ok.stdout)["status"], "PASSED_EXPLICIT_REJECTION")

            # Wrong profile fails with exit 1
            bad_prof = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(run_log), "--expected-profile", "shipping"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(bad_prof.returncode, 1)


if __name__ == "__main__":
    unittest.main()
