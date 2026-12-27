"""Comprehensive positive, negative, and restore unit tests for verify_vulkan_log.py."""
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

import verify_vulkan_log as vvl


def _sha(tag: str) -> str:
    return hashlib.sha256(tag.encode("utf-8")).hexdigest()


APP_BUILD_ID = _sha("android-vulkan-app-build")
CONTENT_BUILD_ID = _sha("android-vulkan-content-build")
REV_P = _sha("content-revision-p")
REV_Q = _sha("content-revision-q")


def _vk_line(
    *,
    ready: bool = True,
    stage: int = 8,
    loader_api: str = "0x403000",
    instance_api: str = "0x403000",
    device_api: str = "0x403000",
    enabled_api: str = "0x403000",
    policy: str = "enhanced",
    vendor: str = "0x5143",
    device: str = "0x6050001",
    driver: str = "0x80000100",
    prefix: str = "12-27 21:55:13.100  4321  4355 I NovaGraphics: ",
) -> str:
    obj = {
        "ready": ready,
        "stage": stage,
        "loaderApi": loader_api,
        "instanceApi": instance_api,
        "deviceApi": device_api,
        "enabledApi": enabled_api,
        "policy": policy,
        "vendor": vendor,
        "device": device,
        "driver": driver,
    }
    return f"{prefix}NOVA_VULKAN {json.dumps(obj, separators=(',', ':'))}"


def _and_line(obj: dict, prefix: str = "12-27 21:55:13.200  4321  4355 I NovaAndroid: ") -> str:
    return f"{prefix}NOVA_ANDROID {json.dumps(obj, separators=(',', ':'))}"


def _present_obj(
    *,
    backend: str = "vulkan",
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
        "managedBytes": 1024 * frame if managed else 0,
        "gc0": 1 if (managed and frame >= 4) else 0,
        "gc1": 0,
        "gc2": 0,
        "callbacks": max(0, frame - 1),
        "settled": frame,
    }


def _state_obj(
    *,
    backend: str = "vulkan",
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
    vendor: str = "0x5143",
    adapter: str = "0x6050001",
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


def _build_valid_run_lines(
    *,
    loader_api: str = "0x403000",
    instance_api: str = "0x403000",
    device_api: str = "0x403000",
    enabled_api: str = "0x403000",
    policy: str = "enhanced",
    vendor: str = "0x5143",
    device_id: str = "0x6050001",
    driver: str = "0x80000100",
    managed: bool = False,
    development: bool = True,
    backend: str = "vulkan",
    include_cancel: bool = True,
    include_rotation: bool = True,
    include_surface_loss: bool = True,
    include_recovery_vk: bool = True,
    recovery_device_gen: int = 2,
    include_post_recovery_touch: bool = True,
    source_references: int = 0,
) -> list[str]:
    abi = 1 if development else 3
    lines = [
        "12-27 21:55:13.001  1000  1001 I ActivityTaskManager: START u0 {cmp=org.novaengine.library/.MainActivity}",
        _vk_line(
            loader_api=loader_api,
            instance_api=instance_api,
            device_api=device_api,
            enabled_api=enabled_api,
            policy=policy,
            vendor=vendor,
            device=device_id,
            driver=driver,
        ),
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
        # Initial portrait active surface (1080x2400)
        _and_line(_state_obj(
            backend=backend, frame=0, flags=11, active=True, suspended=False, focused=True,
            generation=1, width=1080, height=2400, device=1, target_gen=1, vendor=vendor, adapter=device_id,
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
        # Touch uncapture
        _and_line({"event": "input", "frame": 2, "serial": 2, "kind": 3, "code": 1, "x": 540, "y": 1200, "generation": 1}),
        _and_line({"event": "receipt", "frame": 3, "serial": 2, "result": 2, "deliveredFrame": 3}),
    ]

    cur_gen = 1
    if include_cancel:
        # Touch down followed by ACTION_CANCEL -> flags = FLAG_ACTIVE | FLAG_CANCEL = 27
        lines.append(_and_line({"event": "input", "frame": 3, "serial": 3, "kind": 2, "code": 1, "x": 500, "y": 1000, "generation": cur_gen}))
        lines.append(_and_line({"event": "receipt", "frame": 3, "serial": 3, "result": 0, "deliveredFrame": 0}))
        cur_gen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=3, flags=27, active=True, suspended=False, focused=True,
            generation=cur_gen, pressed=0, captured=0, width=1080, height=2400, device=1, target_gen=1,
            vendor=vendor, adapter=device_id,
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
            vendor=vendor, adapter=device_id,
        )))
        cur_frame += 1
        cur_present += 1
        lines.append(_and_line(_present_obj(
            backend=backend, frame=cur_frame, width=cur_w, height=cur_h, device=1, target_gen=cur_tgen,
            present_idx=cur_present, outfit=1, mount=2, managed=managed,
        )))

    cur_device = 1
    if include_surface_loss:
        # Surface destroyed: FLAG_LOST | FLAG_CANCEL = 20
        cur_gen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=cur_frame, flags=20, active=False, suspended=True, focused=False,
            generation=cur_gen, width=cur_w, height=cur_h, device=cur_device, target_gen=cur_tgen,
            gpu_state=2, vendor=vendor, adapter=device_id,
        )))
        if include_recovery_vk:
            lines.append(_vk_line(
                loader_api=loader_api,
                instance_api=instance_api,
                device_api=device_api,
                enabled_api=enabled_api,
                policy=policy,
                vendor=vendor,
                device=device_id,
                driver=driver,
            ))
        cur_device = recovery_device_gen
        cur_tgen += 1
        lines.append(_and_line(_state_obj(
            backend=backend, frame=cur_frame, flags=11, active=True, suspended=False, focused=True,
            generation=cur_gen, width=cur_w, height=cur_h, device=cur_device, target_gen=cur_tgen,
            gpu_state=1, vendor=vendor, adapter=device_id,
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

    # Clean release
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


class VulkanLogVerifierTests(unittest.TestCase):
    # --- Positive negotiation & lifecycle tests ---

    def test_01_valid_vulkan_1_1_classic_full_lifecycle(self):
        text = "\n".join(_build_valid_run_lines(
            loader_api="0x401000",
            instance_api="0x401000",
            device_api="0x401079",  # 1.1.121 (e.g. Redmi K20 Pro Adreno 640)
            enabled_api="0x401000",
            policy="classic",
            development=True,
            managed=False,
        ))
        res = vvl.verify_vulkan_log(
            text,
            expected_policy="classic",
            expected_profile="development",
            expected_language="native",
            expected_build_id=APP_BUILD_ID,
            expected_revisions=(REV_P, REV_Q),
        )
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["vulkan"]["policy"], "classic")
        self.assertEqual(res["vulkan"]["enabledVersion"], "1.1.0")
        self.assertEqual(res["vulkan"]["negotiationCount"], 2)
        self.assertEqual(res["lifecycle"]["deviceBeforeLoss"], 1)
        self.assertEqual(res["lifecycle"]["deviceAfterRecovery"], 2)
        self.assertEqual(res["lifecycle"]["initialDimensions"], [1080, 2400])
        self.assertEqual(res["lifecycle"]["rotatedDimensions"], [2400, 1080])
        self.assertEqual(res["lifecycle"]["sourceReferences"], 0)

    def test_02_valid_vulkan_1_2_negotiates_classic_path(self):
        # ADR-0028: 1.2 loader/device uses classic 1.1 path
        text = "\n".join(_build_valid_run_lines(
            loader_api="0x402000",
            instance_api="0x401000",
            device_api="0x40209e",
            enabled_api="0x401000",
            policy="classic",
        ))
        res = vvl.verify_vulkan_log(text, expected_policy="classic")
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["vulkan"]["loaderVersion"], "1.2.0")
        self.assertEqual(res["vulkan"]["enabledVersion"], "1.1.0")

    def test_03_valid_vulkan_1_3_enhanced_managed_shipping(self):
        text = "\n".join(_build_valid_run_lines(
            loader_api="0x403000",
            instance_api="0x403000",
            device_api="0x40310f",  # 1.3.271
            enabled_api="0x403000",
            policy="enhanced",
            development=False,
            managed=True,
        ))
        res = vvl.verify_vulkan_log(
            text,
            expected_policy="enhanced",
            expected_profile="shipping",
            expected_language="managed",
        )
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["vulkan"]["policy"], "enhanced")
        self.assertEqual(res["vulkan"]["enabledVersion"], "1.3.0")
        self.assertEqual(res["application"]["abi"], 3)
        self.assertEqual(res["application"]["language"], "managed")

    def test_04_valid_vulkan_1_3_modern_path_and_1_4_clamped(self):
        # RFC-0017: 1.4 loader/device clamped to verified 1.3 instance/enabled API with modern path
        text = "\n".join(_build_valid_run_lines(
            loader_api="0x404000",
            instance_api="0x403000",
            device_api="0x404005",
            enabled_api="0x403000",
            policy="modern",
        ))
        res = vvl.verify_vulkan_log(text, expected_policy="modern")
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["vulkan"]["policy"], "modern")
        self.assertEqual(res["vulkan"]["loaderVersion"], "1.4.0")
        self.assertEqual(res["vulkan"]["instanceVersion"], "1.3.0")
        self.assertEqual(res["vulkan"]["enabledVersion"], "1.3.0")

    def test_05_valid_vulkan_1_3_hardware_negotiating_classic(self):
        # 1.3 loader/device missing modern features lawfully falls back to classic 1.1 path (still Vulkan)
        text = "\n".join(_build_valid_run_lines(
            loader_api="0x403000",
            instance_api="0x403000",
            device_api="0x403000",
            enabled_api="0x401000",
            policy="classic",
        ))
        res = vvl.verify_vulkan_log(text, expected_policy="classic")
        self.assertEqual(res["status"], "PASSED")
        self.assertEqual(res["vulkan"]["instanceVersion"], "1.3.0")
        self.assertEqual(res["vulkan"]["enabledVersion"], "1.1.0")

    def test_06_valid_explicit_rejection_loader_below_1_1(self):
        log = "\n".join([
            _vk_line(
                ready=False, stage=0, loader_api="0x400000", instance_api="0x0",
                device_api="0x0", enabled_api="0x0", policy="none",
                vendor="0x0", device="0x0", driver="0x0",
                prefix="12-27 21:55:13.100  4321  4355 E NovaGraphics: ",
            ),
            _and_line({
                "event": "application",
                "backend": "vulkan",
                "appBuildId": APP_BUILD_ID,
                "runtime": 0,
                "generation": 0,
                "abi": 1,
                "managed": False,
                "development": True,
                "status": 2,  # Status::Unsupported
            }),
        ])
        res = vvl.verify_vulkan_rejection(log, expected_stage=0, expected_status=2)
        self.assertEqual(res["status"], "PASSED_EXPLICIT_REJECTION")
        self.assertFalse(res["fallbackDetected"])
        self.assertEqual(res["rejection"]["stageName"], "Loader")

    def test_07_valid_explicit_rejection_missing_adapter_requirements(self):
        log = "\n".join([
            _vk_line(
                ready=False, stage=4, loader_api="0x401000", instance_api="0x401000",
                device_api="0x0", enabled_api="0x0", policy="none",
                vendor="0x0", device="0x0", driver="0x0",
                prefix="E/NovaGraphics(4321): ",
            ),
            _and_line({
                "event": "application",
                "backend": "vulkan",
                "appBuildId": APP_BUILD_ID,
                "runtime": 0,
                "generation": 0,
                "abi": 3,
                "managed": True,
                "development": False,
                "status": 2,
            }, prefix="I/NovaAndroid(4321): "),
        ])
        res = vvl.verify_vulkan_rejection(log, expected_stage=4, expected_status=2)
        self.assertEqual(res["status"], "PASSED_EXPLICIT_REJECTION")
        self.assertEqual(res["rejection"]["stageName"], "Adapters")

    # --- Negative ADR-0028 silent fallback & negotiation tests ---

    def test_08_reject_missing_baseline_silent_fallback_to_gles3(self):
        # Missing Vulkan baseline (ready=false) followed by GLES3 application/present MUST be rejected in BOTH modes
        lines = [
            _vk_line(
                ready=False, stage=4, loader_api="0x401000", instance_api="0x401000",
                device_api="0x0", enabled_api="0x0", policy="none",
                vendor="0x0", device="0x0", driver="0x0",
            ),
            _and_line({
                "event": "application",
                "backend": "gles3",
                "appBuildId": APP_BUILD_ID,
                "runtime": 1,
                "generation": 1,
                "abi": 1,
                "managed": False,
                "development": True,
                "status": 0,
            }),
        ]
        text = "\n".join(lines)
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "silently fell back to GLES3"):
            vvl.verify_vulkan_log(text)
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "silently fell back to GLES3"):
            vvl.verify_vulkan_rejection(text)

    def test_09_reject_gles3_backend_in_vulkan_stream(self):
        lines = _build_valid_run_lines(backend="gles3")
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "unexpected GLES3 backend"):
            vvl.verify_vulkan_log("\n".join(lines))

    def test_10_reject_1_1_or_1_2_claiming_enhanced_or_1_3_enabled(self):
        # 1.1 device claiming enhanced
        bad_11 = "\n".join(_build_valid_run_lines(
            loader_api="0x403000", instance_api="0x403000", device_api="0x401000",
            enabled_api="0x403000", policy="enhanced",
        ))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "deviceApi >= 1.3"):
            vvl.verify_vulkan_log(bad_11)

        # 1.2 device claiming modern
        bad_12 = "\n".join(_build_valid_run_lines(
            loader_api="0x403000", instance_api="0x403000", device_api="0x402000",
            enabled_api="0x403000", policy="modern",
        ))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "deviceApi >= 1.3"):
            vvl.verify_vulkan_log(bad_12)

        # classic claiming enabledApi=1.3
        bad_classic = "\n".join(_build_valid_run_lines(
            loader_api="0x403000", instance_api="0x403000", device_api="0x403000",
            enabled_api="0x403000", policy="classic",
        ))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "classic policy must enable Vulkan 1.1"):
            vvl.verify_vulkan_log(bad_classic)

        # loader 1.1 claiming instanceApi=1.3
        bad_inst = "\n".join(_build_valid_run_lines(
            loader_api="0x401000", instance_api="0x403000", device_api="0x403000",
            enabled_api="0x401000", policy="classic",
        ))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "exceeds min"):
            vvl.verify_vulkan_log(bad_inst)

    def test_11_reject_nonzero_vulkan_variant_and_below_1_1_ready(self):
        # Variant 1 bit (1 << 29 = 0x20000000) is NOT a valid newer Android Vulkan version
        bad_variant = "\n".join(_build_valid_run_lines(
            loader_api="0x20403000", instance_api="0x403000", device_api="0x403000",
            enabled_api="0x403000", policy="enhanced",
        ))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "variant-0 loaderApi"):
            vvl.verify_vulkan_log(bad_variant)

        # Vulkan 1.0 device claiming ready
        bad_10 = "\n".join(_build_valid_run_lines(
            loader_api="0x401000", instance_api="0x401000", device_api="0x400000",
            enabled_api="0x401000", policy="classic",
        ))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "deviceApi >= 1.1"):
            vvl.verify_vulkan_log(bad_10)

    def test_12_reject_stage_policy_mismatch_and_software_icd(self):
        # ready=true with stage=7
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "requires stage=8"):
            vvl.validate_vulkan_event({
                "ready": True, "stage": 7, "loaderApi": "0x401000", "instanceApi": "0x401000",
                "deviceApi": "0x401000", "enabledApi": "0x401000", "policy": "classic",
                "vendor": "0x5143", "device": "0x6050001", "driver": "0x1",
            })

        # ready=false with policy="classic"
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "policy='none'"):
            vvl.validate_vulkan_event({
                "ready": False, "stage": 4, "loaderApi": "0x401000", "instanceApi": "0x401000",
                "deviceApi": "0x0", "enabledApi": "0x0", "policy": "classic",
                "vendor": "0x0", "device": "0x0", "driver": "0x0",
            })

        # Software SwiftShader ICD rejected by default
        sw_log = "\n".join(_build_valid_run_lines(vendor="0x1ae0", device_id="0xc0de"))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "software Vulkan ICD rejected"):
            vvl.verify_vulkan_log(sw_log)
        # Allowed only when explicitly opted out
        res = vvl.verify_vulkan_log(sw_log, reject_software_icd=False)
        self.assertEqual(res["status"], "PASSED")

    # --- Strict JSON duplicate-key & bool-as-int rejection tests ---

    def test_13_reject_duplicate_json_keys(self):
        # Duplicate key in NOVA_VULKAN
        dup_vk = (
            'NOVA_VULKAN {"ready":true,"stage":8,"loaderApi":"0x401000","instanceApi":"0x401000",'
            '"deviceApi":"0x401000","enabledApi":"0x401000","policy":"classic","policy":"enhanced",'
            '"vendor":"0x5143","device":"0x6050001","driver":"0x1"}'
        )
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "duplicate JSON key 'policy'"):
            vvl.parse_log_stream(dup_vk)

        # Duplicate key in NOVA_ANDROID release
        lines = _build_valid_run_lines()
        lines[-1] = lines[-1].replace('"sourceReferences":0}', '"sourceReferences":1,"sourceReferences":0}')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "duplicate JSON key 'sourceReferences'"):
            vvl.verify_vulkan_log("\n".join(lines))

    def test_14_reject_bool_as_int_and_int_as_bool(self):
        # Bool disguised as integer in NOVA_VULKAN (stage: true -> 1, or stage: false -> 0)
        bad_stage = (
            'NOVA_VULKAN {"ready":false,"stage":false,"loaderApi":"0x400000","instanceApi":"0x0",'
            '"deviceApi":"0x0","enabledApi":"0x0","policy":"none","vendor":"0x0","device":"0x0","driver":"0x0"}'
        )
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "'stage' must be a JSON integer"):
            vvl.verify_vulkan_rejection(bad_stage)

        # Int disguised as bool (ready: 1)
        bad_ready = (
            'NOVA_VULKAN {"ready":1,"stage":8,"loaderApi":"0x401000","instanceApi":"0x401000",'
            '"deviceApi":"0x401000","enabledApi":"0x401000","policy":"classic",'
            '"vendor":"0x5143","device":"0x6050001","driver":"0x1"}'
        )
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "'ready' must be a JSON boolean"):
            vvl.verify_vulkan_log(bad_ready)

        # Bool disguised as integer in NOVA_ANDROID release (sourceReferences: false == 0 in Python!)
        lines = _build_valid_run_lines()
        lines[-1] = lines[-1].replace('"sourceReferences":0', '"sourceReferences":false')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "'sourceReferences' must be a JSON integer"):
            vvl.verify_vulkan_log("\n".join(lines))

        # Bool disguised as integer in NOVA_ANDROID state (flags: true, device: true)
        lines2 = _build_valid_run_lines()
        lines2[3] = lines2[3].replace('"device":1', '"device":true')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "'device' must be a JSON integer"):
            vvl.verify_vulkan_log("\n".join(lines2))

        # Float disguised as int in NOVA_ANDROID present (frame: 1.0)
        lines3 = _build_valid_run_lines()
        lines3[4] = lines3[4].replace('"frame":1', '"frame":1.0')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "'frame' must be a JSON integer"):
            vvl.verify_vulkan_log("\n".join(lines3))

    def test_15_reject_malformed_json_nan_and_schema_tampering(self):
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "non-standard JSON constant"):
            vvl.parse_log_stream('NOVA_ANDROID {"event":"receipt","frame":NaN,"serial":1,"result":2,"deliveredFrame":1}')

        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "invalid JSON"):
            vvl.parse_log_stream('NOVA_VULKAN {"ready":true, broken')

        # Extra unexpected smuggled field in NOVA_VULKAN
        lines = _build_valid_run_lines()
        lines[1] = lines[1].replace('"driver":"0x80000100"}', '"driver":"0x80000100","fallback":"gles3"}')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "schema key mismatch"):
            vvl.verify_vulkan_log("\n".join(lines))

    # --- Lifecycle invariant negative tests ---

    def test_16_reject_missing_touch_cancel_or_stale_input_generation(self):
        # Missing explicit touch cancel (surface-loss FLAG_LOST|FLAG_CANCEL must NOT masquerade as touch cancel!)
        no_cancel = "\n".join(_build_valid_run_lines(include_cancel=False))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "touch cancel recovery"):
            vvl.verify_vulkan_log(no_cancel)

        # Cancel state fails to clear captured mask
        lines = _build_valid_run_lines()
        lines = [line.replace('"flags":27,"active":true,"suspended":false,"focused":true,"generation":2,"pressed":0,"captured":0',
                              '"flags":27,"active":true,"suspended":false,"focused":true,"generation":2,"pressed":0,"captured":2')
                 for line in lines]
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "must clear pressed/captured masks"):
            vvl.verify_vulkan_log("\n".join(lines))

        # Post-cancel input reuses retired generation 1 instead of >= 2
        lines_stale = _build_valid_run_lines()
        idx = next(i for i, l in enumerate(lines_stale) if '"serial":4' in l)
        lines_stale[idx] = lines_stale[idx].replace('"generation":4', '"generation":1')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "stale input generation"):
            vvl.verify_vulkan_log("\n".join(lines_stale))

    def test_17_reject_missing_rotation_or_stale_target_generation(self):
        no_rot = "\n".join(_build_valid_run_lines(include_rotation=False))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "orientation rotation"):
            vvl.verify_vulkan_log(no_rot)

        # Rotated dimensions without advancing targetGeneration above 1
        lines = _build_valid_run_lines()
        rot_state_idx = next(i for i, l in enumerate(lines) if '"width":2400,"height":1080' in l and '"event":"state"' in l)
        lines[rot_state_idx] = lines[rot_state_idx].replace('"targetGeneration":2', '"targetGeneration":1')
        lines[rot_state_idx + 1] = lines[rot_state_idx + 1].replace('"targetGeneration":2', '"targetGeneration":1')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "must advance targetGeneration"):
            vvl.verify_vulkan_log("\n".join(lines))

    def test_18_reject_surface_loss_without_device_advance_or_present_while_lost(self):
        # Device generation stays at 1 across surface loss recovery
        no_adv = "\n".join(_build_valid_run_lines(recovery_device_gen=1))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "must advance device generation"):
            vvl.verify_vulkan_log(no_adv)

        # Missing NOVA_VULKAN re-negotiation after surface loss
        no_vk_reneg = "\n".join(_build_valid_run_lines(include_recovery_vk=False))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "without NOVA_VULKAN re-negotiation"):
            vvl.verify_vulkan_log(no_vk_reneg)

        # Emitting a present while surface is lost
        lines = _build_valid_run_lines()
        lost_idx = next(i for i, l in enumerate(lines) if '"flags":20' in l)
        illegal_present = _and_line(_present_obj(
            frame=5, width=2400, height=1080, device=1, target_gen=2, present_idx=4, outfit=1, mount=2,
        ))
        lines.insert(lost_idx + 1, illegal_present)
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "present emitted while surface is lost"):
            vvl.verify_vulkan_log("\n".join(lines))

    def test_19_reject_leaked_release_and_trailing_events(self):
        # Leaked sourceReferences = 1
        leaked = "\n".join(_build_valid_run_lines(source_references=1))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "leaked sourceReferences=1"):
            vvl.verify_vulkan_log(leaked)

        # Leaked display=true
        lines = _build_valid_run_lines()
        lines[-1] = lines[-1].replace('"display":false', '"display":true')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "leaked display"):
            vvl.verify_vulkan_log("\n".join(lines))

        # Missing release event
        lines_no_rel = _build_valid_run_lines()[:-1]
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "missing clean release event"):
            vvl.verify_vulkan_log("\n".join(lines_no_rel))

        # Trailing event after release
        lines_tail = _build_valid_run_lines()
        lines_tail.append(_and_line(_present_obj(
            frame=99, width=2400, height=1080, device=2, target_gen=3, present_idx=99, outfit=0, mount=3,
        )))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "emitted after release"):
            vvl.verify_vulkan_log("\n".join(lines_tail))

    def test_20_reject_spliced_adapter_wrong_pixel_and_orphan_receipt(self):
        # Spliced NOVA_ANDROID state with different GPU vendor than NOVA_VULKAN
        lines = _build_valid_run_lines()
        lines[3] = lines[3].replace('"vendor":"0x5143"', '"vendor":"0x13b5"')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "does not match NOVA_VULKAN"):
            vvl.verify_vulkan_log("\n".join(lines))

        # Wrong RGBA for outfit=0 (green pixel instead of red)
        lines2 = _build_valid_run_lines()
        lines2[4] = lines2[4].replace('"r":255,"g":0', '"r":0,"g":255')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "expected center pixel RGBA"):
            vvl.verify_vulkan_log("\n".join(lines2))

        # Orphan receipt for unknown serial 99
        lines3 = _build_valid_run_lines()
        lines3.insert(6, _and_line({"event": "receipt", "frame": 2, "serial": 99, "result": 2, "deliveredFrame": 2}))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "unknown input serial 99"):
            vvl.verify_vulkan_log("\n".join(lines3))

        # Shipping application with development abi=1
        lines4 = _build_valid_run_lines(development=False)
        lines4[2] = lines4[2].replace('"abi":3', '"abi":1')
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "disagrees with development=False"):
            vvl.verify_vulkan_log("\n".join(lines4))

    def test_21_negative_mutations_and_clean_restore(self):
        clean_lines = _build_valid_run_lines(
            loader_api="0x401000", instance_api="0x401000", device_api="0x401000",
            enabled_api="0x401000", policy="classic",
        )
        clean_text = "\n".join(clean_lines)
        self.assertEqual(vvl.verify_vulkan_log(clean_text, expected_policy="classic")["status"], "PASSED")

        mutations = [
            # 1. Silent fallback to GLES3
            clean_text.replace('"backend":"vulkan"', '"backend":"gles3"', 1),
            # 2. Duplicate JSON key
            clean_text.replace('"policy":"classic"', '"policy":"classic","policy":"classic"', 1),
            # 3. Bool disguised as int
            clean_text.replace('"sourceReferences":0', '"sourceReferences":false'),
            # 4. Non-zero sourceReferences leak
            clean_text.replace('"sourceReferences":0', '"sourceReferences":2'),
            # 5. Claiming enhanced on Vulkan 1.1 loader/device
            clean_text.replace('"policy":"classic"', '"policy":"enhanced"'),
        ]
        for idx, broken in enumerate(mutations, 1):
            with self.subTest(mutation=idx):
                with self.assertRaises(vvl.VulkanLogVerifyError):
                    vvl.verify_vulkan_log(broken)

        # Clean restore passes identically
        restored = vvl.verify_vulkan_log(clean_text, expected_policy="classic")
        self.assertEqual(restored["status"], "PASSED")
        self.assertEqual(restored["lifecycle"]["sourceReferences"], 0)

    def test_22_cli_run_rejection_and_no_overwrite(self):
        script = _HERE / "verify_vulkan_log.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            run_log = root / "vk_run.log"
            run_log.write_text("\n".join(_build_valid_run_lines()) + "\n", encoding="utf-8")
            verdict_out = root / "verdict.json"

            ok = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(run_log),
                 "--expected-policy", "enhanced", "--out", str(verdict_out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(ok.returncode, 0, ok.stderr)
            parsed = json.loads(ok.stdout)
            self.assertEqual(parsed["status"], "PASSED")
            self.assertEqual(json.loads(verdict_out.read_text(encoding="utf-8")), parsed)

            # Refuses to overwrite existing --out file
            overwrite = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(run_log), "--out", str(verdict_out)],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(overwrite.returncode, 1)
            self.assertIn("refusing to overwrite", overwrite.stderr)

            # Rejection mode succeeds on explicit rejection log
            rej_log = root / "vk_reject.log"
            rej_log.write_text("\n".join([
                _vk_line(ready=False, stage=0, loader_api="0x400000", instance_api="0x0",
                         device_api="0x0", enabled_api="0x0", policy="none",
                         vendor="0x0", device="0x0", driver="0x0"),
                _and_line({
                    "event": "application", "backend": "vulkan", "appBuildId": APP_BUILD_ID,
                    "runtime": 0, "generation": 0, "abi": 1, "managed": False, "development": True, "status": 2,
                }),
            ]) + "\n", encoding="utf-8")
            rej_ok = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(rej_log), "--mode", "rejection", "--expected-stage", "0"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(rej_ok.returncode, 0, rej_ok.stderr)
            self.assertEqual(json.loads(rej_ok.stdout)["status"], "PASSED_EXPLICIT_REJECTION")

            # Wrong expected policy returns exit code 1
            bad_policy = subprocess.run(
                [sys.executable, "-B", str(script), "--log", str(run_log), "--expected-policy", "classic"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(bad_policy.returncode, 1)

    def test_23_reject_inactive_unsuspended_state_and_non_regular_log_path(self):
        # active=false with suspended=false violates host.cpp Suspend() invariant
        lines = _build_valid_run_lines()
        lines.insert(5, _and_line(_state_obj(
            frame=1, flags=8, active=False, suspended=False, focused=False,
            generation=1, width=1080, height=2400, device=1, target_gen=1,
        )))
        with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "active=false requires suspended=true"):
            vvl.verify_vulkan_log("\n".join(lines))

        # Directory passed as --log must be rejected by _check_plain
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaisesRegex(vvl.VulkanLogVerifyError, "expected regular file"):
                vvl._check_plain(Path(tmp))


if __name__ == "__main__":
    unittest.main()
