import unittest

from fixtures import BLACK, DOMAINS, GREEN, RED, STRIDE, UBOS, W, fixtures
from reflection import check_fields, resources
from run import diff, profile_flags


class PipelineTests(unittest.TestCase):
    def test_device_profiles_do_not_fall_back(self):
        device = dict(deviceName="NVIDIA GeForce RTX 3060 Ti", vendorID="0x10de", deviceID="0x24c9",
                      deviceType="PHYSICAL_DEVICE_TYPE_DISCRETE_GPU", apiVersion="1.3.280")
        self.assertEqual(profile_flags("rtx2070", [device]), [])
        self.assertEqual(profile_flags("rtx3060ti", [device]), ["-DNOVA_SHADER_RTX3060_TI=1"])
        with self.assertRaisesRegex(ValueError, "unknown device"):
            profile_flags("auto", [device])
        for devices in ([], [device, device], [dict(device, deviceName="NVIDIA GeForce RTX 2070")],
                        [dict(device, vendorID="0x1234")], [dict(device, deviceID="0x1f02")],
                        [dict(device, deviceType="PHYSICAL_DEVICE_TYPE_CPU")],
                        [dict(device, apiVersion="1.2.999")], [dict(device, apiVersion="1.3")]):
            with self.subTest(devices=devices), self.assertRaisesRegex(ValueError, "expected one discrete"):
                profile_flags("rtx3060ti", devices)

    def test_duplicate_across_stages(self):
        block = {"ubos": [{"set": 0, "binding": 1, "name": "Frame"}]}
        image = {"separate_images": [{"set": 0, "binding": 1, "name": "atlas"}]}
        with self.assertRaisesRegex(ValueError, "set=0 binding=1 conflict: Frame and atlas"):
            resources(block, image)
        image["separate_images"][0]["set"] = 1
        self.assertEqual(len(resources(block, image)), 2)

    def test_first_layout_error(self):
        with self.assertRaisesRegex(ValueError, "^tint.offset: expected 64, got 80$"):
            check_fields({"tint.offset": 80, "bytes": 112}, {"tint.offset": 64, "bytes": 96})

    def test_fixtures(self):
        cases, vertices, expected = fixtures()
        self.assertEqual(DOMAINS, ("sprite", "sdf", "rmlui"))
        self.assertEqual(len(cases), 26)
        self.assertEqual(len(cases), len(expected))
        self.assertLessEqual(len(vertices)*4, 16384)
        self.assertEqual(set(range(len(DOMAINS))), {c["domain"] for c in cases})
        for i, c in enumerate(cases):
            name = c["name"]
            self.assertEqual(len(expected[name]), W*c["h"]*4)
            self.assertLessEqual((c["start"] + c["count"])*STRIDE, len(vertices)*4)
            if c["tex"] == 5:
                self.assertIn(cases[i-1]["name"], ["sprite", "transparent"])
            if c["rejects"]:
                with self.assertRaises(ValueError):
                    diff(expected[name], expected[c["rejects"]], c["tolerance"], name)

    def test_sentinel(self):
        p = [1, 2, .5, 1]
        for block, valid in zip(UBOS, [False, True, False], strict=True):
            self.assertEqual(len(block), 24)
            result = [sum(block[i+4*j]*p[j] for j in range(4)) for i in range(4)]
            self.assertEqual(result == block[20:], valid)
            self.assertNotEqual(result, block[16:20])

    def test_coverage_and_depth(self):
        _, _, expected = fixtures()
        for h in (37, 43):
            raw = expected["clip"+str(h)]
            actual = {(i%W, i//W) for i in range(W*h) if raw[i*4:i*4+4] != bytes(BLACK)}
            self.assertEqual(actual, {(x,y) for x in range(7,18) for y in range(3,8)})
        for name, rgba in (("front", GREEN), ("back", BLACK), ("near_first", GREEN), ("far_only", RED),
                           ("far_first", GREEN), ("depth_gate", GREEN), ("missing_z", BLACK)):
            self.assertEqual(expected[name][1202*4:1203*4], bytes(rgba))

    def test_tolerance_and_position(self):
        self.assertEqual(diff(b"abc", b"abb", 1, "edge"), 1)
        with self.assertRaisesRegex(ValueError, r"\(1,1\) channel=2"):
            diff(bytes(266)+b"b", bytes(266)+b"a", 0, "solid")
        with self.assertRaisesRegex(ValueError, "length"):
            diff(b"", b"abcd", 1, "empty")
