"""Small offline checks. Set NOVA_REOPEN_EVIDENCE to replay a real exercise."""
from copy import deepcopy
from hashlib import sha256
import importlib.util
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("reopen_pixels", Path(__file__).with_name("pixels.py"))
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
ROOT = os.environ.get("NOVA_REOPEN_EVIDENCE")


class Regions(unittest.TestCase):
    def test_region_and_first_changed_byte(self):
        a = bytes.fromhex("112233ff") * 8
        b = bytes.fromhex("112234ff") + a[4:]
        c = b[:-4] + bytes.fromhex("112232ff")
        with patch.multiple(p, W=4, H=2):
            def checked(candidate):
                return p.scope(dict(a=a, b=candidate), "a", "b", gem=(0, 0, 1, 1))
            self.assertEqual(checked(b), dict(gem=1))
            with self.assertRaisesRegex(ValueError, "unchanged"):
                checked(a)
            with self.assertRaisesRegex(ValueError, r"\(3,1\) 112233ff -> 112232ff"):
                checked(c)

    def test_wrong_channels(self):
        self.assertEqual(p.blend(b"\0\0\0\xff", bytes.fromhex("ff8040ff"), 128),
                         bytes.fromhex("804020ff"))
        with self.assertRaisesRegex(ValueError, r"\(1,0\)"):
            p.exact("restored", b"12345678", b"12345679")

    def test_empty_glyph_rejected(self):
        with patch.object(p, "strip", return_value=bytes.fromhex("183453ff") * 960):
            with self.assertRaisesRegex(ValueError, "wrong projected caption"):
                p.compare({"initial": b""})

    def test_replay_and_bad_names(self):
        trace = dict(width=p.W, height=p.H, frames=[dict(name=k, file=k + ".rgba") for k in p.STEPS])
        trace["frames"][1]["name"] = "initial"
        with self.assertRaisesRegex(ValueError, "sequence"):
            p.verify(Path(), trace)
        trace["frames"][1]["name"] = "held"
        trace["frames"][0]["file"] = "held.rgba"
        with self.assertRaisesRegex(ValueError, "path"):
            p.verify(Path(), trace)


@unittest.skipUnless(ROOT, "set NOVA_REOPEN_EVIDENCE to the captured assets.json directory")
class Replay(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(ROOT)
        cls.trace = json.loads((cls.root / "assets.json").read_bytes())

    def test_actual(self):
        report = p.verify(self.root, self.trace)
        self.assertEqual(report["frames"], 28)
        self.assertGreater(report["changed"]["stars"]["spark"], 0)

    def test_bad_digest(self):
        trace = deepcopy(self.trace)
        trace["frames"][0]["sha256"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "digest"):
            p.verify(self.root, trace)

    def test_wrong_but_repinned_pixels(self):
        # In-memory replacements only. Leave the feedback strip of each
        # target intact to exercise the region checks, independently of text.
        from io import BytesIO
        read = Path.open
        def reject(target, data):
            trace = deepcopy(self.trace)
            row = next(r for r in trace["frames"] if r["name"] == target)
            row["sha256"] = sha256(data).hexdigest()
            def patched(path, *args, **kwargs):
                if path == self.root / row["file"]:
                    return BytesIO(data)
                return read(path, *args, **kwargs)
            with patch.object(Path, "open", patched), self.assertRaises(ValueError):
                p.verify(self.root, trace)

        for old, target in (("initial", "scene"), ("scene", "prefab"), ("prefab", "label"),
                            ("label", "width"), ("beforeSample", "afterSample"), ("afterEnd", "scoped")):
            with self.subTest(replay=target):
                data = bytearray((self.root / (target + ".rgba")).read_bytes())
                end = 4 * p.W * 400
                data[:end] = (self.root / (old + ".rgba")).read_bytes()[:end]
                reject(target, data)
        for target, x, y in (("sceneBad", 680, 258), ("label", 700, 126), ("label", 716, 268),
                             ("beforeSample", 717, 263), ("beforeSample", 730, 270),
                             ("oldBirth", 224, 262), ("scoped", 230, 190), ("restored", 0, 0)):
            with self.subTest(frame=target):
                data = bytearray((self.root / (target + ".rgba")).read_bytes())
                data[(y * p.W + x)*4] ^= 1
                reject(target, data)


if __name__ == "__main__":
    unittest.main()
