"""N00 G12 wire fixtures, independent of SDKs. These bytes are never device artifacts."""
from __future__ import annotations

import array
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_builder import prewarm_v2 as package
from nova_builder.prewarm import ShaderPackageError, probe_apple_metal_sdk, verify_nvsh_v2_bytes
from nova_builder.shader_inspect import (
    BACKEND_VULKAN,
    ShaderInspectError,
    inspect_shader_package_bytes,
    inspect_shader_package_file,
)


LOCK = dict(expected_min_ios=15 << 16, expected_msl=(2 << 16) + (4 << 8))
METAL_PATH = "shaders/ios/Metal/shaders.nvsh"


def library_fixture():
    # Minimal MTLB envelope for structural validation. The module is not executable.
    records = b"".join(
        struct.pack("<I4s5H4sH7s4sHB4s", 42, b"VERS", 8, 2, 4, 2, 4,
                    b"NAME", 7, name, b"TYPE", 1, kind, b"ENDT")
        for kind, name in enumerate((b"vsMain", b"fsMain")))
    data = bytearray(92) + records + bytes(4)
    struct.pack_into("<4s5HBBQQQ", data, 0, b"MTLB", 1, 2, 6, 0x8200, 15, 0, 0, len(data), 88, len(records))
    struct.pack_into("<QQI", data, 72, 92 + len(records), 4, 2)
    return bytes(data)


LIB = library_fixture()
LIB_SHA = hashlib.sha256(LIB).hexdigest()


def reseal(blob):
    blob[56:88] = bytes(32)
    blob[56:88] = hashlib.sha256(blob).digest()
    return bytes(blob)


def metal_wire(stages=None):
    # RFC-0014 §6.1 two stages, one mapping, a shared library and two names.
    if stages is None:
        stages = [dict(variantKey=key * 64, layoutSha256="3" * 64, reflectionSha256="4" * 64,
                       stage=stage, entryPoint=entry)
                  for key, stage, entry in (("1", "vertex", "vsMain"), ("2", "fragment", "fsMain"))]
    data = bytearray(424) + LIB
    struct.pack_into("<4sHHI4B10I", data, 0, b"NVSH", 2, 0, 88, 5, 1, 1, 0,
                     len(data), 2, 88, 1, 344, 1, 392, 412, 12, 424)
    cursor = 0
    for i, item in enumerate(stages):
        vs = item["stage"] == "vertex"
        struct.pack_into("<32s32s32sBBH5I", data, 88 + i * 128,
                         bytes.fromhex(item["variantKey"]), bytes.fromhex(item["layoutSha256"]),
                         bytes.fromhex(item["reflectionSha256"]), 1 if vs else 2, 0, 0,
                         0, 412 + 6 * i, 6, cursor, int(vs))
        cursor += int(vs)
        data[412 + 6 * i:418 + 6 * i] = item["entryPoint"].encode()
    struct.pack_into("<32s4I", data, 344, bytes.fromhex(LIB_SHA), 424, len(LIB), *LOCK.values())
    struct.pack_into("<5I", data, 392, 0, 0, 0, 1, 2)
    return reseal(data)


def metal_manifest():
    stages = []
    for role, entry in (("vertex", "vsMain"), ("fragment", "fsMain")):
        vs = role == "vertex"
        request = dict(shaderId=entry, source=["fixture.slang", "a" * 64], sourceEntry=entry,
                       dependencies=[], defines=[], tools=[["test", "1", "b" * 64]], options=[["test", ["-O"]]])
        ubo = [0, 0, "buffer", 16, [["v", "f32", 4, 1, 0, 16, 1, 0, 0, False]]]
        reflection = dict(layout=dict(inputs=[], resources=[ubo] if vs else []),
                          blocks=[[0, 0, "view", False]] if vs else [], pairs=[],
                          metalBindings=[[0, 0, 0, "buffer", 2]] if vs else [])
        key = package.compute_stage_variant_key(
            target="ios", backend_type="Metal", nvsh_version=2, stage=role, entry_point=entry,
            output_orientation="Direct", request=request, layout_sha256=package.canonical_sha256_v2(reflection["layout"]))
        stages.append(dict(stage=role, entryPoint=entry, request=request, variantKey=key, payloadSha256=LIB_SHA,
                           bundlePath=METAL_PATH, reflection=reflection, outputOrientation="Direct"))
    v, f = stages
    inputs, layout, _, mapping_sha = package.merge_program_reflection(
        v["reflection"], f["reflection"], is_essl=False, is_metal=True)
    key = package.compute_program_key(
        target="ios", backend_type="Metal", vs_key=v["variantKey"], fs_key=f["variantKey"],
        vs_payload_sha256=LIB_SHA, fs_payload_sha256=LIB_SHA,
        vs_reflection_sha256=package.canonical_sha256_v2(v["reflection"]),
        fs_reflection_sha256=package.canonical_sha256_v2(f["reflection"]),
        inputs=inputs, material_layout=layout, mapping_sha256=mapping_sha, link_options=[])
    state = package.read_builtin_passes()[0]["state"]
    state["vertexLayout"] = dict(buffers=[], attributes=[])
    pipeline = package.compute_pipeline_key(
        program_key=key, vertex_layout=state["vertexLayout"], primitive=state["primitive"],
        depth_stencil=state["depthStencil"], color_targets=state["colorTargets"], sample_count=1)
    return package.build_pso_prewarm_v2(
        target="ios", backend_type="Metal", build_id="fixture", stages=stages,
        programs=[dict(vs=v["variantKey"], fs=f["variantKey"])], pipelines=[dict(programKey=key, **state)],
        uses=[["builtin", "Runtime2D.fixture", "main", "", "bootstrap", 0, pipeline]])


def dxil_wire():
    # A one-byte part before DXIL keeps its offset unaligned, as in real DXC output.
    return struct.pack("<4s16s5I4sIc4sIII4sIII4s", b"DXBC", b"\x11" * 16, 1, 85, 2, 40, 49,
                       b"TEST", 1, b"x", b"DXIL", 28, 0x10060, 7, b"DXIL", 0x100, 16, 4, b"BC\xc0\xde")


def windows_stage(payload):
    return dict(shaderId="vs", variantKey="1" * 64, entryPoint="vsMain", stageBit=1,
                targetBackend=4, payloadFormat=3, surfaceKind=0, payload=payload,
                reflectionSha256="2" * 64, layoutSha256="3" * 64)


class NativePrewarmTests(unittest.TestCase):
    def test_vulkan11_spirv_header_versions(self):
        def validate(version):
            package._validate_nvsh_payload(
                package.RHI_BACKEND_VULKAN, package.PAYLOAD_FMT_SPIRV13, package.STAGE_BIT_VERTEX,
                struct.pack("<5I", 0x07230203, version, 0, 1, 0), "main", ctx={})

        for minor in range(4):
            validate(0x00010000 | minor << 8)
        for version in (0x00010201, 0x00010400, 0x00010500, 0x00010600):
            with self.subTest(version=hex(version)), self.assertRaises(ShaderPackageError) as error:
                validate(version)
            self.assertEqual(error.exception.code, "shader_target")

    def test_profiles_and_no_placeholder_artifacts(self):
        self.assertEqual(set(package.SHADER_PACKAGE_TARGETS), {
            ("web", "WebGL2"), ("android", "GLES3"), ("android", "Vulkan"), ("windows", "D3D12"), ("ios", "Metal")})
        for target, backend, code in (("windows", "Vulkan", "shader_target"), ("macos", "Metal", "shader_target"),
                                      ("windows", "D3D12", "shader_artifact"), ("ios", "Metal", "shader_artifact")):
            with self.subTest(target=target, backend=backend), self.assertRaises(ShaderPackageError) as error:
                package.build_default_builtin_prewarm_v2(target=target, backend_type=backend, build_id="fixture")
            self.assertEqual(error.exception.code, code)

    def test_android_and_web_are_not_interchangeable(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundles = {}
            for target, backend in (("web", "WebGL2"), ("android", "GLES3"), ("android", "Vulkan")):
                manifest, files = package.build_default_builtin_prewarm_v2(
                    target=target, backend_type=backend, build_id="fixture")
                rel, blob = next(iter(files.items()))
                bundles[backend] = blob
                dest = root / rel
                dest.parent.mkdir(parents=True)
                dest.write_bytes(blob)
                raw = package.canonical_json_v2_bytes(manifest)
                package.validate_pso_prewarm_v2(raw, package_root=root, expected_target=target, expected_backend=backend)
                if target == "android":
                    dest.write_bytes(bundles["WebGL2"])
                    with self.assertRaises(ShaderPackageError):
                        package.validate_pso_prewarm_v2(raw, package_root=root)

    def test_dxil_and_metal_are_distinct_versions(self):
        stage = windows_stage(dxil_wire())
        blob = package.serialize_nvsh_v1_bytes(4, [stage])
        self.assertEqual(package.verify_nvsh_v1_bytes(blob)["entries"][0]["payloadSize"], 85)
        with self.assertRaises(ShaderPackageError):
            verify_nvsh_v2_bytes(blob, **LOCK)
        with self.assertRaises(ShaderPackageError):
            package.verify_nvsh_v1_bytes(metal_wire())
        with self.assertRaises(ShaderPackageError):
            package.serialize_nvsh_v1_bytes(5, [dict(stage, targetBackend=5)])
        with self.assertRaises(ShaderPackageError):
            package.serialize_nvsh_v1_bytes(4, [dict(stage, uniformBlocks=[(0, 0, 0, "u")])])

    def test_dxil_rejects_bad_containers(self):
        bad = [b"DXBC" + bytes(32)]
        for pos, value in ((20, 2), (24, 84), (28, 0), (36, 52), (49, 0), (53, 128),
                           (57, 0x60), (57, 0x10050), (61, 3), (69, 0x200), (73, 12), (77, 8), (81, 0)):
            item = bytearray(dxil_wire())
            struct.pack_into("<I", item, pos, value)
            bad.append(bytes(item))
        for i, data in enumerate(bad):
            with self.subTest(case=i), self.assertRaises(ShaderPackageError):
                package.serialize_nvsh_v1_bytes(4, [windows_stage(data)])

    def test_metal_shared_library_and_lock(self):
        blob = metal_wire()
        parsed = verify_nvsh_v2_bytes(blob, **LOCK)
        self.assertEqual(len(parsed["libraries"]), 1)
        self.assertEqual([s["entryPoint"] for s in parsed["entries"]], ["vsMain", "fsMain"])
        self.assertEqual(parsed["entries"][0]["metalBindings"], [[0, 0, 0, "buffer", 2]])
        self.assertEqual(parsed["entries"][1]["metalBindings"], [])
        for key in LOCK:
            with self.subTest(field=key), self.assertRaises(ShaderPackageError):
                verify_nvsh_v2_bytes(blob, **{**LOCK, key: LOCK[key] + 1})

    def test_metal_rejects_resealed_defects(self):
        for offset, value in (
                (4, b"\x01"), (13, b"\x02"), (14, b"\x02"), (15, b"\x01"), (20, b"\xff" * 4),
                (32, b"\x01"), (88, bytes(32)), (188, b"\x01"), (208, b"\x01"),
                (216, b"\x11" * 32), (313, b"\x01"), (324, b"\x07"), (328, b"\x00"),
                (344, b"\xff" * 32), (376, b"\xa9"), (384, bytes(4)), (400, b"\x01"),
                (408, b"\x00"), (408, b"\x03"), (412, b"\0"), (412, b"\xff"),
                (418, b"vsMain"), (424, b"!")):
            bad = bytearray(metal_wire())
            bad[offset:offset + len(value)] = value
            with self.subTest(offset=offset, value=value), self.assertRaises(ShaderPackageError):
                verify_nvsh_v2_bytes(reseal(bad), **LOCK)

    def test_rehashed_metal_device_target(self):
        for index in (0, 11, 12, 14, 15, 16, 24, 32, 72, 80, 88, 92, 96, 100, 106, 108, 110, 123, 130):
            bad = bytearray(metal_wire())
            bad[424 + index] ^= 5 if index == 11 else 128
            bad[344:376] = hashlib.sha256(bad[424:]).digest()
            with self.subTest(index=index), self.assertRaises(ShaderPackageError):
                verify_nvsh_v2_bytes(reseal(bad), **LOCK)

    def test_metal_round_trip_cross_checks_manifest_and_bundle(self):
        doc = metal_manifest()
        raw = package.canonical_json_v2_bytes(doc)
        blob = metal_wire(doc["stages"])
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            path = root / METAL_PATH
            path.parent.mkdir(parents=True)
            with self.assertRaises(ShaderPackageError):
                package.validate_pso_prewarm_v2(raw, package_root=root, **LOCK)
            path.write_bytes(blob)
            with self.assertRaises(ShaderPackageError):
                package.validate_pso_prewarm_v2(raw, package_root=root)
            self.assertEqual(package.validate_pso_prewarm_v2(raw, package_root=root, **LOCK), doc)
            for pos in (120, 152, 392, 412):
                changed = bytearray(blob)
                changed[pos] ^= 1
                if pos == 412:
                    # Keep the wire entry and MTLB name consistent so the manifest must catch the drift.
                    changed[changed.index(blob[412:418], 424)] ^= 1
                    changed[344:376] = hashlib.sha256(changed[424:]).digest()
                modified = reseal(changed)
                verify_nvsh_v2_bytes(modified, **LOCK)
                path.write_bytes(modified)
                with self.subTest(offset=pos), self.assertRaises(ShaderPackageError):
                    package.validate_pso_prewarm_v2(raw, package_root=root, **LOCK)

    def test_metal_lock_is_required_and_exact(self):
        for options in ({}, dict(expected_min_ios=LOCK["expected_min_ios"]),
                        dict(LOCK, expected_msl=float(LOCK["expected_msl"]))):
            with self.subTest(options=options), self.assertRaises(ShaderPackageError) as caught:
                verify_nvsh_v2_bytes(metal_wire(), **options)
            self.assertEqual(caught.exception.code, "shader_target")

    def test_metal_reflection_rejects_repeated_and_skipped_indices(self):
        reflection = dict(layout=dict(inputs=[], resources=[
            [0, 1, "texture", 0, []], [1, 0, "texture", 0, []], [1, 3, "sampler", 0, []]]),
            blocks=[], pairs=[], metalBindings=[[0, 1, 0, "texture", 0], [1, 0, 0, "texture", 1],
                                                [1, 3, 0, "sampler", 0]])
        args = dict(stage="fragment", is_essl=False, is_metal=True)
        package.validate_stage_reflection(reflection, **args)
        for invalid in (0, 2):
            reflection["metalBindings"][1][-1] = invalid
            with self.subTest(index=invalid), self.assertRaises(ShaderPackageError):
                package.validate_stage_reflection(reflection, **args)

    def test_preexisting_stage_metadata_must_match_derived_key_and_target(self):
        doc = metal_manifest()
        for key, value in (("nvshVersion", 1), ("variantKey", "e" * 64),
                           ("layoutSha256", "e" * 64), ("reflectionSha256", "e" * 64)):
            with self.subTest(field=key), self.assertRaises(ShaderPackageError) as caught:
                package.build_pso_prewarm_v2(
                    target="ios", backend_type="Metal", build_id="fixture",
                    stages=[{**doc["stages"][0], key: value}, doc["stages"][1]],
                    programs=doc["programs"], pipelines=doc["pipelines"], uses=doc["uses"])
            self.assertEqual(caught.exception.details["field"], key)

    def test_reject_extra_nvsh_entries_even_when_keys_and_hashes_match(self):
        doc, files = package.build_default_builtin_prewarm_v2(
            target="android", backend_type="Vulkan", build_id="fixture")
        # Two whole copies are named, but only part of each bundle is referenced.
        rel, blob = next(iter(files.items()))
        alias = "shaders/android/Vulkan/second.nvsh"
        doc["stages"][0]["bundlePath"] = alias
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / rel).parent.mkdir(parents=True)
            (root / rel).write_bytes(blob)
            (root / alias).write_bytes(blob)
            with self.assertRaisesRegex(ShaderPackageError, "Unreferenced stage"):
                package.validate_pso_prewarm_v2(package.canonical_json_v2_bytes(doc), package_root=root)

    def test_probe_apple_metal_sdk_fail_closed_and_mocked_darwin(self):
        class _FakeProc:
            def __init__(self, rc: int, stdout: str = "", stderr: str = ""):
                self.returncode = rc
                self.stdout = stdout
                self.stderr = stderr

        for non_mac in ("win32", "linux"):
            res = probe_apple_metal_sdk(platform_name=non_mac)
            self.assertFalse(res["available"])
            self.assertIn("macOS", res["reason"])

        no_xcrun = probe_apple_metal_sdk(platform_name="darwin", which_fn=lambda _name: None)
        self.assertFalse(no_xcrun["available"])
        self.assertIn("xcrun", no_xcrun["reason"])

        missing_metal = probe_apple_metal_sdk(
            platform_name="darwin",
            which_fn=lambda _name: "/usr/bin/xcrun",
            run_fn=lambda *_a, **_kw: _FakeProc(1, "", "unable to find utility metal"),
        )
        self.assertFalse(missing_metal["available"])
        self.assertIn("metal", missing_metal["reason"])

        mocked_ok = probe_apple_metal_sdk(
            platform_name="darwin",
            which_fn=lambda _name: "/usr/bin/xcrun",
            run_fn=lambda cmd, **_kw: _FakeProc(0, f"/Xcode/{cmd[-1]}\n"),
        )
        self.assertTrue(mocked_ok["available"])
        self.assertEqual(mocked_ok["tools"]["metal"], "/Xcode/metal")
        self.assertEqual(mocked_ok["tools"]["metallib"], "/Xcode/metallib")

    def test_live_apple_metal_sdk_prewarm_honest_skip(self):
        probe = probe_apple_metal_sdk()
        if not probe["available"]:
            self.skipTest(f"Apple Metal SDK unavailable: {probe['reason']}")
        self.assertTrue(Path(probe["tools"]["metal"]).exists())
        self.assertTrue(Path(probe["tools"]["metallib"]).exists())

    def test_nvsh_v2_non_bytes_pathological_mtlb_and_metal_slot_limits(self):
        for bad_raw in ("NVSH", None, 123, []):
            with self.subTest(bad_raw=type(bad_raw).__name__), self.assertRaises(ShaderPackageError) as caught:
                verify_nvsh_v2_bytes(bad_raw, **LOCK)  # type: ignore[arg-type]
            self.assertEqual(caught.exception.code, "shader_artifact")

        # Pathological MTLB function count (0xFFFFFFFF) must fail fast, not spin.
        bad_mtlb = bytearray(metal_wire())
        struct.pack_into("<I", bad_mtlb, 424 + 88, 0xFFFFFFFF)
        bad_mtlb[344:376] = hashlib.sha256(bad_mtlb[424:]).digest()
        with self.assertRaises(ShaderPackageError) as caught:
            verify_nvsh_v2_bytes(reseal(bad_mtlb), **LOCK)
        self.assertEqual(caught.exception.code, "shader_target")

        # Metal reflection exceeding hardware texture slot limit (8 textures -> index 8 is out of bounds).
        resources = [[0, i, "texture", 0, []] for i in range(9)]
        metal_bindings = [[0, i, 0, "texture", i] for i in range(9)]
        refl = {"layout": {"inputs": [], "resources": resources}, "blocks": [], "pairs": [], "metalBindings": metal_bindings}
        with self.assertRaises(ShaderPackageError) as caught:
            package.validate_stage_reflection(refl, stage="fragment", is_essl=False, is_metal=True)
        self.assertEqual(caught.exception.code, "shader_target")

    def test_nvsh_v1_serializer_and_verifier_integer_bounds_and_wire_strictness(self):
        base = windows_stage(dxil_wire())
        # u16 overflow / bool / negative on entry header counts must fail with ShaderPackageError (not struct.error).
        for field in ("samplerSlotCount", "uniformBlockCount", "vertexAttributeCount"):
            for bad_val in (-1, 0x10000, True, "1", 1.5):
                with self.subTest(field=field, bad_val=bad_val), self.assertRaises(ShaderPackageError):
                    package.serialize_nvsh_v1_bytes(4, [dict(base, **{field: bad_val})])

        # Duplicate variantKey and mismatched payloadSha256 and zero reflectionSha256 rejected on serialize.
        with self.assertRaises(ShaderPackageError):
            package.serialize_nvsh_v1_bytes(4, [base, dict(base)])
        with self.assertRaises(ShaderPackageError):
            package.serialize_nvsh_v1_bytes(4, [dict(base, payloadSha256="a" * 64)])
        with self.assertRaises(ShaderPackageError):
            package.serialize_nvsh_v1_bytes(4, [dict(base, reflectionSha256="0" * 64)])
        with self.assertRaises(ShaderPackageError):
            package.serialize_nvsh_v1_bytes(4, [dict(base, stageBit=2, fixupClipspace=True)])

        # Verify NVSH v1 rejects headerFlags != 0, reserved header bytes, entry padding, unknown flags, zero digests.
        valid = package.serialize_nvsh_v1_bytes(4, [base])
        mutations = [
            ("header_flags", 6, struct.pack("<H", 1)),
            ("reserved_hdr", 13, b"\x01"),
            ("entry_pad0", 88 + 31, b"\x01"),
            ("entry_pad1", 88 + 42, struct.pack("<H", 1)),
            ("entry_pad2", 88 + 68, struct.pack("<I", 1)),
            ("unknown_flags", 88 + 32, struct.pack("<I", 1 | 0x8)),
            ("zero_refl_sha", 88 + 112, bytes(32)),
            ("zero_layout_sha", 88 + 144, bytes(32)),
        ]
        for label, off, patch_bytes in mutations:
            with self.subTest(case=label):
                mut = bytearray(valid)
                mut[off : off + len(patch_bytes)] = patch_bytes
                with self.assertRaises(ShaderPackageError):
                    package.verify_nvsh_v1_bytes(reseal(mut))
        with self.assertRaises(ShaderPackageError):
            package.verify_nvsh_v1_bytes("not-bytes")  # type: ignore[arg-type]

    def test_shader_inspect_robustness_on_corrupt_containers(self):
        # Non-bytes input raises structured ShaderInspectError instead of TypeError.
        for bad in ("NVSH", None, 42, []):
            with self.subTest(bad=type(bad).__name__), self.assertRaises(ShaderInspectError) as err:
                inspect_shader_package_bytes(bad)  # type: ignore[arg-type]
            self.assertEqual(err.exception.code, "invalid_input")

        # Typed memoryview (e.g. uint32 array) is safely cast to raw bytes.
        doc, files = package.build_default_builtin_prewarm_v2(target="android", backend_type="Vulkan", build_id="insp1")
        vk_blob = next(iter(files.values()))
        # Pad length to multiple of 4 is already guaranteed for SPIR-V bundle; check if multiple of 4.
        if len(vk_blob) % 4 == 0:
            arr = array.array("I")
            arr.frombytes(vk_blob)
            rep = inspect_shader_package_bytes(memoryview(arr))
            self.assertTrue(rep["ok"], rep)
            self.assertEqual(rep["variantCount"], len(doc["stages"]))

        # Truncation across every header boundary fails closed with zeroed aggregates.
        for cut in (0, 1, 4, 7, 8, 12, 55, 87):
            rep = inspect_shader_package_bytes(vk_blob[:cut])
            self.assertFalse(rep["ok"])
            self.assertEqual(rep["integrityStatus"], "truncated")
            self.assertEqual(rep["variantCount"], 0)
            self.assertEqual(rep["entryPoints"], [])

        # Corrupt NVSH v1 containers: header-overlap payloadRegionOffset, overlapping sections, Vulkan remaps, pad/flags.
        overlap_payload = bytearray(vk_blob)
        struct.pack_into("<I", overlap_payload, 52, 40)  # payloadRegionOffset < 88
        rep_ov = inspect_shader_package_bytes(reseal(overlap_payload))
        self.assertFalse(rep_ov["ok"])
        self.assertEqual(rep_ov["integrityStatus"], "bounds_overflow")

        overlap_sections = bytearray(vk_blob)
        struct.pack_into("<I", overlap_sections, 44, 88)  # stringTableOffset overlaps entryTable
        rep_sec = inspect_shader_package_bytes(reseal(overlap_sections))
        self.assertFalse(rep_sec["ok"])
        self.assertEqual(rep_sec["integrityStatus"], "corrupt_table")

        vk_with_remaps = bytearray(vk_blob)
        struct.pack_into("<I", vk_with_remaps, 28, 1)  # uniformRemapCount=1 on Vulkan
        rep_vk_rm = inspect_shader_package_bytes(reseal(vk_with_remaps))
        self.assertFalse(rep_vk_rm["ok"])
        self.assertEqual(rep_vk_rm["cppIntegrityStatus"], "InvalidRemapTable")

        for label, off, patch_bytes in (
            ("pad1", 88 + 42, struct.pack("<H", 1)),
            ("pad2", 88 + 68, struct.pack("<I", 1)),
            ("unknown_flag", 88 + 32, struct.pack("<I", 1 | 0x10)),
            ("vk_gl_flag", 88 + 32, struct.pack("<I", 1 | 2)),
        ):
            with self.subTest(v1_corrupt=label):
                mut = bytearray(vk_blob)
                mut[off : off + len(patch_bytes)] = patch_bytes
                rep_m = inspect_shader_package_bytes(reseal(mut))
                self.assertFalse(rep_m["ok"])
                self.assertEqual(rep_m["integrityStatus"], "corrupt_table")

        # NVSH v2: zero library digest rejected even when verify_checksums=False; pathological MTLB count rejected.
        zero_lib_v2 = bytearray(metal_wire())
        zero_lib_v2[344:376] = bytes(32)
        rep_z = inspect_shader_package_bytes(reseal(zero_lib_v2), verify_checksums=False)
        self.assertFalse(rep_z["ok"])
        self.assertEqual(rep_z["cppIntegrityStatus"], "InvalidMetalLibrary")

        bad_mtlb_v2 = bytearray(metal_wire())
        struct.pack_into("<I", bad_mtlb_v2, 424 + 88, 0xFFFFFFFF)
        bad_mtlb_v2[344:376] = hashlib.sha256(bad_mtlb_v2[424:]).digest()
        rep_cnt = inspect_shader_package_bytes(reseal(bad_mtlb_v2))
        self.assertFalse(rep_cnt["ok"])
        self.assertEqual(rep_cnt["cppIntegrityStatus"], "InvalidMetalLibrary")

        # File inspector on truncated file & clean failure.
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "tiny.nvsh"
            p.write_bytes(b"NVSH")
            rep_f = inspect_shader_package_file(p)
            self.assertFalse(rep_f["ok"])
            self.assertEqual(rep_f["integrityStatus"], "truncated")
