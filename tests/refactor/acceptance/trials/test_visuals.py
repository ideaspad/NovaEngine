"""Public, synthetic adapter checks. These fixtures never start a game or model."""

import struct
import time
import unittest
from unittest.mock import patch
import zlib

import visuals


def chunk(kind, data=b""):
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))


def png(width=2, height=1, depth=8, color=6, adam=0, raw=b"\0\xff\0\0\xff\0\xff\0\xff",
        before=b"", body=None):
    header = struct.pack(">IIBBBBB", width, height, depth, color, 0, 0, adam)
    if body is None:
        body = chunk(b"IDAT", zlib.compress(raw))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + before + body + chunk(b"IEND")


def reply(**data):
    return {"ok": True, "code": "ok", "data": data}


class Backend:
    def __init__(self):
        self.calls = []
        self.result = dict(reply(frame="F", version=7), image=png(), counts={"readbacks": 1})

    def invoke(self, action, args, deadline_ns):
        self.calls.append((action, args, deadline_ns))
        if isinstance(self.result, Exception):
            raise self.result
        return self.result


class Visuals(unittest.TestCase):
    def setUp(self):
        self.backend = Backend()
        self.case = dict(backend=self.backend, capabilities=["capture", "frame", "pick", "reset"])
        self.state = dict(arm="plus", deadline_ns=time.monotonic_ns() + 10**10)

    def call(self, action, **args):
        return visuals.execute(action, args, self.case, self.state)

    def test_catalog(self):
        self.assertEqual(set(visuals.definitions("base", self.case)), {"capture"})
        actions = visuals.definitions("plus", self.case)
        self.assertEqual(set(actions), {"capture", "frame", "pick"})
        self.assertEqual(actions["capture"]["params"], {})
        self.assertEqual(set(actions["pick"]["params"]), {"frame", "x", "y"})
        self.assertEqual(visuals.definitions("other", self.case), {})
        self.case["capabilities"] = ["pick"]
        self.assertEqual(set(visuals.definitions("plus", self.case)), {"pick"})
        self.assertEqual(self.call("capture")["code"], "denied")
        self.state["arm"] = "base"
        self.assertEqual(self.call("pick", frame="F", x=0, y=0)["code"], "denied")
        self.assertEqual(self.call("invoke")["code"], "denied")
        self.assertFalse(self.backend.calls)

    def test_parameters(self):
        for args in (dict(frame="F", x=True, y=1), dict(frame=3, x=1, y=0), dict(frame="F", x=1),
                     dict(frame="", x=1, y=2), dict(frame="F", x=-1, y=2), dict(frame="F", x=1, y=2**31)):
            self.assertEqual(self.call("pick", **args)["code"], "invalid_arguments")
        self.assertFalse(self.call("capture", path="other")["ok"])
        self.assertFalse(self.call("frame", frame="   ")["ok"])
        self.assertFalse(self.backend.calls)

    def test_passthrough_and_scope(self):
        self.assertEqual(self.call("capture"), self.backend.result)
        self.backend.result = reply(frame="F", version=7, hit=False, painted=True)
        self.assertEqual(self.call("pick", frame="F", x=1, y=0), self.backend.result)
        self.assertEqual(self.call("frame", frame="F"), self.backend.result)
        self.assertEqual(self.backend.calls, [(a, p, self.state["deadline_ns"]) for a, p in
                         [("capture", {}), ("pick", dict(frame="F", x=1, y=0)), ("frame", dict(frame="F"))]])
        for x, y in ((2, 0), (0, 1)):
            self.assertEqual(self.call("pick", frame="F", x=x, y=y)["code"], "out_of_bounds")
        self.assertEqual(len(self.backend.calls), 3)

    def test_first_pick_can_supply_its_own_bounds(self):
        self.assertEqual(self.call("pick", frame="F", x=2, y=0),
                         dict(ok=False, code="out_of_bounds", data={}, counts={"readbacks": 1}))
        self.assertFalse(self.state["visuals"])
        self.assertTrue(self.call("pick", frame="F", x=1, y=0)["ok"])

    def test_opaque_frames_and_no_invented_readbacks(self):
        self.backend.result = reply(frame="issued-by-controller", version="V", condition="available")
        self.assertEqual(self.call("frame", frame="issued-by-controller"), self.backend.result)
        self.backend.result = dict(reply(frame="F", version=0), image=png())
        self.assertEqual(self.call("capture"), self.backend.result)
        self.assertNotIn("counts", self.backend.result)

    def test_expiry_and_missing_backend(self):
        self.call("capture")
        failure = dict(ok=False, code="expired", data={"condition": "reload"})
        self.backend.result = failure
        self.assertEqual(self.call("frame", frame="F"), failure)
        self.backend.result = dict(ok=False, code="readback_failed", data={}, counts={"readbacks": 1})
        self.assertEqual(self.call("capture"), self.backend.result)
        self.assertEqual(len(self.backend.calls), 3)
        self.case["backend"] = None
        self.assertEqual(visuals.definitions("plus", self.case), {})
        self.assertEqual(self.call("capture")["code"], "unavailable")

    def test_immutable_identity(self):
        self.call("capture")
        for result in (reply(frame="other", version=7), reply(frame="F", version=8), reply(frame="F", version="7"),
                       dict(reply(frame="F", version=7), image=png(1, 2, raw=b"\0" * 10))):
            self.backend.result = result
            self.assertEqual(self.call("frame", frame="F"), {"ok": False, "code": "stale", "data": {}})
        self.backend.result = dict(reply(frame="F", version=8), image=png(), counts={"readbacks": 1})
        self.assertEqual(self.call("capture"), dict(ok=False, code="stale", data={}, counts={"readbacks": 1}))
        # A new attempt can have a different controller binding under the same label.
        self.state.pop("visuals")
        self.assertTrue(self.call("capture")["ok"])

    def test_identity_is_required(self):
        for result in (reply(), reply(frame="F"), reply(version=1), reply(frame="", version=1),
                       reply(frame="F", version=True), reply(frame="F", version=-1),
                       reply(frame="F", version=None), reply(frame="F", version=" ")):
            self.backend.result = dict(result, image=png(), counts={"readbacks": 1})
            for action, args in (("capture", {}), ("frame", {"frame": "F"}),
                                 ("pick", {"frame": "F", "x": 0, "y": 0})):
                self.assertEqual(self.call(action, **args),
                                 dict(ok=False, code="unbound", data={}, counts={"readbacks": 1}))
        self.assertFalse(self.state["visuals"])

    def test_same_id_and_size_cannot_replace_pixels(self):
        self.assertTrue(self.call("capture")["ok"])
        changed = png(raw=b"\0\xff\0\0\xff\0\xfe\0\xff")
        self.backend.result = dict(reply(frame="F", version=7), image=changed, counts={"readbacks": 1})
        for action, args in (("capture", {}), ("frame", {"frame": "F"}),
                             ("pick", {"frame": "F", "x": 0, "y": 0})):
            self.assertEqual(self.call(action, **args),
                             dict(ok=False, code="stale", data={}, counts={"readbacks": 1}))
        self.backend.result = dict(reply(frame="F", version=7), image=png())
        self.assertTrue(self.call("frame", frame="F")["ok"])

    def test_filters_compression_and_segmentation_preserve_content(self):
        # Two equal rows. The second pixel differs from its left neighbour.
        row = b"\x04\x08\x0c\x10\x08\x10\x18\x20"
        base = b"\0" + row
        self.backend.result = dict(reply(frame="F", version=7), image=png(height=2, raw=base + base))
        self.assertTrue(self.call("capture")["ok"])
        for scan in (base, b"\1" + row[:4] * 2, b"\2" + b"\0" * 8,
                     b"\3" + b"\2\4\6\10" * 2, b"\4" + b"\0" * 8):
            values = zlib.compress(base + scan, level=0)
            encoded = png(height=2, body=chunk(b"IDAT", values[:3]) + chunk(b"IDAT", values[3:]))
            self.backend.result = dict(reply(frame="F", version=7), image=encoded)
            self.assertTrue(self.call("frame", frame="F")["ok"])

    def test_palette_and_opacity_are_bound(self):
        def indexed(red, alpha):
            palette = chunk(b"PLTE", bytes((red, 0, 0))) + chunk(b"tRNS", bytes([alpha]))
            return png(depth=1, color=3, before=palette, raw=b"\0\0")

        self.backend.result = dict(reply(frame="F", version=7), image=indexed(128, 255))
        self.assertTrue(self.call("capture")["ok"])
        for replacement in (indexed(127, 255), indexed(128, 254)):
            self.backend.result = dict(reply(frame="F", version=7), image=replacement)
            self.assertEqual(self.call("frame", frame="F")["code"], "stale")

    def test_deadlines(self):
        self.state["deadline_ns"] = 0
        self.assertEqual(self.call("capture")["code"], "timeout")
        self.assertFalse(self.backend.calls)
        self.state["deadline_ns"] = 2
        for ticks in ([1, 2], [1, 1, 2]):
            with patch.object(visuals.time, "monotonic_ns", side_effect=ticks):
                self.assertEqual(self.call("capture"), dict(ok=False, code="timeout", data={},
                                                           counts={"readbacks": 1}))
        self.assertFalse(self.state["visuals"])

    def test_exception_is_not_retried(self):
        self.backend.result = RuntimeError()
        with self.assertRaises(RuntimeError):
            self.call("capture")
        self.assertEqual(len(self.backend.calls), 1)

    def test_complete_images(self):
        split = zlib.compress(b"\0" * 9)
        for image in (png(), png(body=chunk(b"IDAT", split[:4]) + chunk(b"IDAT", split[4:])),
                      png(2, 2, 1, 3, raw=b"\0\x40\0\x80", before=chunk(b"PLTE", b"\xff" * 6)),
                      png(8, 8, adam=1, raw=b"\0" * (64 * 4 + 15)),
                      png(300, 300, raw=(b"\4" + b"\xff" * 1200) * 300)):
            self.state.pop("visuals", None)
            self.backend.result = dict(reply(frame="F", version=7), image=image)
            self.assertEqual(self.call("capture"), self.backend.result)

    def test_bad_images(self):
        good = png()
        stream = zlib.compress(b"\0" * 9)
        broken = [None, "png", b"", good[:8], good[:-1], good + b"extra", good[:19] + b"\1" + good[20:],
                  png(0), png(2**31), png(color=4, depth=1), png(adam=2), png(before=chunk(b"ABCD")),
                  png(before=chunk(b"PLTE", b"x")), png(depth=1, color=3, raw=b"\0\0"),
                  png(raw=b"\x05" + b"\0" * 8), png(raw=b"\0" * 8), png(raw=b"\0" * 10),
                  png(body=chunk(b"IDAT", b"broken")), png(body=chunk(b"IDAT", stream + stream)),
                  png(body=chunk(b"IDAT", stream[:-1])),
                  png(body=chunk(b"IDAT", stream[:3]) + chunk(b"tEXt") + chunk(b"IDAT", stream[3:])),
                  png(300, 300, raw=(b"\4" + b"\xff" * 1200) * 299 + b"\5" + b"\xff" * 1200)]
        for i, image in enumerate(broken):
            with self.subTest(index=i):
                self.backend.result = dict(reply(frame="F", version=i), image=image, counts={"readbacks": 1})
                self.assertEqual(self.call("capture"), dict(ok=False, code="invalid_image", data={},
                                                           counts={"readbacks": 1}))
        self.backend.result = reply(frame="F", version=7)
        self.assertEqual(self.call("capture")["code"], "invalid_image")
        self.assertEqual(self.state["visuals"], {})

    def test_image_limit_preserves_original_for_loop(self):
        image = png(before=chunk(b"tEXt", b"note\0" + b"x" * (2 * 1024 * 1024)))
        self.backend.result = dict(reply(frame="F", version=7), image=image)
        result = self.call("capture")
        self.assertFalse(result["ok"])
        self.assertEqual(result["code"], "image_limit")
        self.assertIs(result["image"], image)
        self.assertFalse(self.state["visuals"])


if __name__ == "__main__":
    unittest.main()
