"""The Controls class is self-contained. Recorded requires an authenticated replay."""
from hashlib import sha256
import importlib.util
from io import BytesIO
import json
import os
from pathlib import Path
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("shop_pixels", Path(__file__).with_name("pixels.py"))
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)


class Controls(unittest.TestCase):
    def test_exact_and_location(self):
        a = b"\x00" * 16
        p.exact("same", a, bytearray(a))
        with self.assertRaisesRegex(ValueError, r"\(3,0\)"):
            p.exact("changed", a, a[:-1] + b"X")
        with self.assertRaisesRegex(ValueError, "size"):
            p.exact("short", a, a[:12])

    def test_helper_rejects_unrelated_changes(self):
        # A 6 by 2 scene. Four columns are the control crops, two are background.
        def col(i):
            return (i, 0, i+1, 2)
        frame = bytes(range(48))
        old = {name: frame for name in ("initial", "denied")}
        expected = bytearray(frame)
        ink = b"\x02\x12\x04\xff"
        expected[12:16] = expected[36:40] = ink
        with patch.multiple(p, WIDTH=6, LEFT=col(0), RIGHT=col(1), COUNT=col(2), FEEDBACK=col(3),
                            REFERENCE={"locked": sha256(ink*2).hexdigest()}):
            p.composite("success", old, expected)
            for i in range(6):
                wrong = bytearray(expected)
                wrong[i*4] ^= 1
                with self.subTest(column=i), self.assertRaises(ValueError):
                    p.composite("success", old, wrong)

    def test_no_stars_or_wrong_card(self):
        frame = bytes(p.BYTES)
        with self.assertRaisesRegex(ValueError, "visible star"):
            p.stars({"f": frame, "end": frame}, "f", "end", "left")
        changed = bytearray(frame)
        i = 4*(p.WIDTH*262+660)
        changed[i:i+320] = bytes([1])*320
        self.assertEqual(p.stars({"f": changed, "end": frame}, "f", "end", "right"), 80)
        with self.assertRaisesRegex(ValueError, "outside"):
            p.stars({"f": changed, "end": frame}, "f", "end", "left")


class Recorded(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(os.environ["NOVA_REF_CODE_ROOT"]).resolve(strict=True)
        pin = os.environ["NOVA_REF_CODE_PIN"]
        manifest = (cls.root / "summary.json").read_bytes()
        if sha256(manifest).hexdigest() != pin:
            raise ValueError("untrusted recording manifest")
        doc = json.loads(manifest)
        if doc["task"] != "RFFLOW-01-CS-LIVE" or doc["schema"] != 1:
            raise ValueError("wrong exercise")
        cls.expected = doc["pixels"]
        for run in ("play", "play-b", "gated", "sequence", "restored"):
            names = p.play.PLAY_FRAMES + (p.EXTRA if run == "sequence" else ())
            for name in ("play.json", *(key + ".rgba" for key in names)):
                relative = f"{run}/evidence/{name}"
                if sha256((cls.root / relative).read_bytes()).hexdigest() != doc["files"][relative]:
                    raise ValueError(f"changed archive: {relative}")

    def test_five_recordings(self):
        result = p.verify(self.root)
        self.assertEqual(result, self.expected)
        self.assertEqual(result["frames"], 58)
        self.assertEqual(result["series"]["play"], result["series"]["restored"])

    def test_rehashed_frame_substitution(self):
        # Only substitute in memory. The pixel rule must fail even when the
        # recording's per-frame SHA has been changed to match the replacement.
        original_open = Path.open
        for target, old in (("success", "left"), ("left", "leftEnd"), ("leftEnd", "rightEnd"),
                            ("rightDown", "right"), ("right", "rightEnd"), ("repeat", "right"),
                            ("reloaded", "reset")):
            folder = self.root / "sequence/evidence"
            doc = json.loads((folder / "play.json").read_bytes())
            data = (folder / (old + ".rgba")).read_bytes()
            next(f for f in doc["frames"] if f["name"] == target)["sha256"] = sha256(data).hexdigest()
            def replace(path, *args, **kwargs):
                if path == folder / (target + ".rgba"):
                    return BytesIO(data)
                if path == folder / "play.json":
                    return BytesIO(json.dumps(doc).encode())
                return original_open(path, *args, **kwargs)
            with self.subTest(frame=target), patch.object(Path, "open", replace), self.assertRaises(ValueError):
                p.verify(self.root)


if __name__ == "__main__":
    unittest.main(defaultTest=None if "NOVA_REF_CODE_ROOT" in os.environ else "Controls")
