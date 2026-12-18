"""NVSH v2 structural vectors only. Libraries here are not iPhoneOS executables."""
from copy import deepcopy
from hashlib import sha256
import struct
import unittest

from nova_shader.metal_bundle import parse_nvsh_v2, serialize_nvsh_v2
from nova_shader.request import ShaderError


LOCK = dict(min_ios=15 << 16, msl_version=2 << 16 | 4 << 8)


def library_fixture():
    # Minimal MTLB envelope for structural validation. The module is not executable.
    data = bytearray(118)
    struct.pack_into("<4s5HBBQQQ", data, 0, b"MTLB", 1, 2, 6, 0x8200, 15, 0, 0, len(data), 88, 22)
    struct.pack_into("<QQII4s5H4s", data, 72, 114, 4, 1, 22, b"VERS", 8, 2, 4, 2, 4, b"ENDT")
    return bytes(data)


def fixture(blob=None):
    if blob is None:
        blob = library_fixture()
    stages = []
    for i, name in enumerate(("vertex", "fragment")):
        binding = 2 if i == 0 else 0
        stages.append(dict(
            variantKey=f"{i + 1:064x}", nvshVersion=2, stage=name, outputOrientation="Direct",
            layoutSha256="22" * 32, reflectionSha256="33" * 32, payloadSha256=sha256(blob).hexdigest(),
            entryPoint=name + "Main", reflection=dict(layout=dict(resources=[[1, 0, "buffer", 32, []]]),
                                                       metalBindings=[[1, 0, 0, "buffer", binding]])))
    return stages, {st["variantKey"]: blob for st in stages}


class MetalBundleTests(unittest.TestCase):
    def test_shared_library_and_exact_replay(self):
        stages, data = fixture()
        raw = serialize_nvsh_v2(stages, data, **LOCK)
        self.assertEqual(raw, serialize_nvsh_v2(stages[::-1], data, **LOCK))
        self.assertEqual(struct.unpack_from("<I", raw, 28)[0], 1)
        self.assertEqual(raw.count(next(iter(data.values()))), 1)
        result = parse_nvsh_v2(raw, **LOCK)
        for st in stages:
            record = result[st["variantKey"]]
            self.assertEqual(record["metalBindings"], st["reflection"]["metalBindings"])
            self.assertEqual(record["entryPoint"], st["entryPoint"])
        with self.assertRaisesRegex(ShaderError, "target version"):
            parse_nvsh_v2(raw, min_ios=16 << 16, msl_version=LOCK["msl_version"])

    def test_rehashed_invalid_ranges_targets_and_bindings(self):
        raw = serialize_nvsh_v2(*fixture(), **LOCK)
        for offset in (4, 12, 13, 14, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52,
                       88 + 98, 88 + 100, 88 + 104, 88 + 112, 88 + 120, 216 + 97,
                       344, 344 + 32, 344 + 36, 344 + 40, 344 + 44,
                       392 + 8, 392 + 12, 392 + 16, len(raw) - 1):
            damaged = bytearray(raw)
            damaged[offset] ^= 1
            damaged[56:88] = bytes(32)
            damaged[56:88] = sha256(damaged).digest()
            with self.subTest(offset=offset), self.assertRaises(ShaderError):
                parse_nvsh_v2(damaged, **LOCK)
        with self.assertRaises(ShaderError):
            parse_nvsh_v2(raw[:-1], **LOCK)

    def test_reject_rehashed_metal_target(self):
        raw = serialize_nvsh_v2(*fixture(), **LOCK)
        for index in (0, 11, 12, 14, 15, 16, 24, 32, 72, 80, 88, 92, 96, 100, 106, 108, 110):
            blob = bytearray(library_fixture())
            blob[index] ^= 5 if index == 11 else 128
            with self.subTest(index=index), self.assertRaises(ShaderError):
                serialize_nvsh_v2(*fixture(bytes(blob)), **LOCK)
            bad = bytearray(raw)
            bad[-len(blob):] = blob
            bad[344:376] = sha256(blob).digest()
            bad[56:88] = bytes(32)
            bad[56:88] = sha256(bad).digest()
            with self.subTest(index=index), self.assertRaises(ShaderError):
                parse_nvsh_v2(bad, **LOCK)

    def test_reject_wrong_bindings_and_conflicting_entry(self):
        stages, data = fixture()
        bad = deepcopy(stages)
        bad[0]["reflection"]["metalBindings"][0][4] = 1
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(bad, data, **LOCK)
        stages[1]["entryPoint"] = stages[0]["entryPoint"]
        with self.assertRaises(ShaderError):
            serialize_nvsh_v2(stages, data, **LOCK)
