"""Read-only lab checker regression. New identities below are simulated inputs,
not new game runs. Only the two public source-kit play traces are copied.
"""

from contextlib import contextmanager, redirect_stdout
from hashlib import sha256
from io import StringIO
import json
import os
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from uuid import uuid4

import Review


FRAMES = "initial hover pressed cancelled disabled denied success expired reset reloaded".split()
BOTH = "sword-and-gem"


def pin(raw):
    return sha256(raw).hexdigest()


def encode(data):
    return json.dumps(data, ensure_ascii=False, allow_nan=False, separators=(",", ":")).encode()


@contextmanager
def replace(path, data):
    previous = path.read_bytes()
    try:
        path.write_bytes(data)
        yield
    finally:
        path.write_bytes(previous)


class Checker:
    def invoke(self, args, code=2):
        output = StringIO()
        with redirect_stdout(output):
            result = Review.main(args, root=self.root)
        self.assertIs(type(result), int)
        self.assertEqual(result, code, output.getvalue()[:300])
        self.assertEqual(len(output.getvalue().splitlines()), 1)
        report = json.loads(output.getvalue())
        self.assertIs(type(report), dict)
        if code == 2:
            self.assertIs(type(report["error"]), str)
            self.assertTrue(report["error"].strip())
            self.assertIs(report["matches"], False)
        return report

    def matches(self, args, scope, kind):
        both = scope == BOTH
        result = self.invoke([*args, "--scope", scope], 0 if both else 1)
        self.assertEqual((result["input"], result["scope"]), (kind, scope))
        self.assertIs(result["matches"], both)
        self.assertEqual((result["frames"], result["inputs"]), (20, 28))
        self.assertEqual(result["changedPixels"], 5781)
        self.assertEqual(result["byRegion"], {"sword": 5397, "gem": 384})
        self.assertEqual(result["outsideChanges"], 0 if both else 384)
        self.assertEqual(result["firstOutside"], None if both else [677, 258])


class Controls(Checker, unittest.TestCase):
    def setUp(self):
        directory = TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)

    def test_missing_or_mixed_modes_cannot_report_success(self):
        single = ["--before", str(self.root), "0" * 64]
        second = ["--after", str(self.root), "1" * 64]
        for args in ([], ["--example"], ["--scope", BOTH], ["--example", "--scope", "gem"],
                     ["--scope", BOTH, *single], ["--scope", BOTH, *second],
                     ["--example", "--scope", BOTH, *single, *second],
                     ["--example", "--scope", BOTH, "--done"]):
            with self.subTest(args=args):
                self.invoke(args)

    def test_no_samples_and_no_self_declared_success(self):
        args = ["--example", "--scope", BOTH]
        self.invoke(args)
        for side in ("A", "B"):
            folder = self.root / "Samples" / side
            folder.mkdir(parents=True)
            (folder / "play.json").write_bytes(encode({"matches": True, "completed": True}))
        self.invoke(args)
        self.assertEqual(sorted(path.name for path in self.root.rglob("*") if path.is_file()),
                         ["play.json", "play.json"])


SOURCE, PIN = os.environ.get("NOVA_REF_CODE_ROOT"), os.environ.get("NOVA_REF_CODE_PIN")


class Recorded(Checker, unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = None

    def setUp(self):
        # Bad evidence must fail counted tests. Share only a fully verified copy.
        cls = type(self)
        if cls.root is not None:
            return
        self.assertTrue(SOURCE and PIN, "requires the public source-kit recording and summary pin")
        source = Path(SOURCE)
        self.assertTrue((source / "summary.json").is_file(), "missing source-kit summary")
        summary = (source / "summary.json").read_bytes()
        self.assertEqual(pin(summary), PIN, "source-kit summary pin mismatch")
        record = json.loads(summary)
        self.assertIs(type(record), dict)
        files = record.get("files")
        self.assertIs(type(files), dict, "source-kit summary requires a files map")
        root = Path(cls.enterClassContext(TemporaryDirectory())) / "双卡 练习"
        for side, mode, pid in (("A", "play", 32448), ("B", "play-b", 24816)):
            sample = root / "Samples" / side
            derived = root / "模拟录制" / side
            sample.mkdir(parents=True)
            derived.mkdir(parents=True)
            for name in ("play.json", *(n + ".rgba" for n in FRAMES)):
                key = f"{mode}/evidence/{name}"
                self.assertIn(key, files)
                self.assertTrue((source / key).is_file(), f"missing source-kit file: {key}")
                raw = (source / key).read_bytes()
                self.assertEqual(pin(raw), files[key], f"source-kit file changed: {key}")
                (sample / name).write_bytes(raw)
                if name == "play.json":
                    raw = encode(dict(json.loads(raw), session=str(uuid4()), pid=pid))
                (derived / name).write_bytes(raw)
        cls.a = root / "模拟录制/A"
        cls.b = root / "模拟录制/B"
        cls.root = root

    def capture(self, before=None, after=None):
        a, b = before or self.a, after or self.b
        return ["--before", str(a), pin((a / "play.json").read_bytes()),
                "--after", str(b), pin((b / "play.json").read_bytes())]

    def reject(self, *args):
        self.invoke([*(args or self.capture()), "--scope", BOTH])

    def test_same_inputs_two_scopes_and_two_modes(self):
        for scope in ("sword", BOTH):
            self.matches(["--example"], scope, "sample")
            self.matches(self.capture(), scope, "capture")

    def test_valid_files_still_need_one_mode_and_explicit_scope(self):
        self.invoke(["--example"])
        self.invoke(self.capture())
        self.reject("--example", "--example")
        self.reject("--example", "--scope", "sword")
        self.reject(*self.capture(), *self.capture()[:3])
        self.reject("--example", *self.capture())
        self.reject(*self.capture()[:3])
        self.reject(*self.capture()[3:])

    def test_capture_identity_and_pin(self):
        wrong = self.capture()
        wrong[-1] = "0" * 64
        self.reject(*wrong)
        self.reject(*self.capture(self.b, self.a))
        self.reject(*self.capture(self.a, self.a))
        self.reject(*self.capture(self.root / "Samples/A", self.root / "Samples/B"))
        path = self.b / "play.json"
        for kind in ("Samples/A", "Samples/B", "模拟录制/A"):
            session = json.loads((self.root / kind / "play.json").read_bytes())["session"]
            altered = dict(json.loads(path.read_bytes()), session=session)
            with self.subTest(kind=kind), replace(path, encode(altered)):
                self.reject()

    def test_rehashed_false_receipts_inputs_and_layers(self):
        path = self.b / "play.json"
        for field, value in (
            (("session",), "invalid"), (("pid",), True), (("inputs", 2, "x"), 704),
            (("inputs", 1, "serial"), 1), (("frames", 1, "receipt", "presented"), 0),
            (("frames", 4, "receipt", "submitted"), True), (("frames", 9, "receipt", "readback"), 0),
            (("frames", 7, "receipt", "status"), 1), (("frames", 3, "receipt", "frame"), 1),
            (("frames", 3, "receipt", "endQpc"), 0), (("frames", 9, "revision"), "0" * 64),
            (("frames", 6, "game", "grants"), 0), (("frames", 5, "grants"), 1),
            (("frames", 6, "game", "right", "layers", 1, "placements", 0), "16"),
            (("frames", 0, "game", "right", "layers", 1, "file"), "assets/sword.json"),
            (("frames", 0, "game", "right", "opacity"), 1),
            (("frames", 2, "game", "right", "instance"), 3),
            (("frames", 2, "file"), "initial.rgba"),
        ):
            doc = json.loads(path.read_bytes())
            target = doc
            for key in field[:-1]:
                target = target[key]
            self.assertNotEqual(encode(target[field[-1]]), encode(value))
            target[field[-1]] = value
            with self.subTest(field=field), replace(path, encode(doc)):
                self.reject()

    def test_different_clock_is_valid_but_not_out_of_order(self):
        path = self.a / "play.json"
        doc = json.loads(path.read_bytes())
        for row in doc["frames"]:
            row["receipt"]["beginQpc"] += 500
            row["receipt"]["endQpc"] += 500
        with replace(path, encode(doc)):
            self.matches(self.capture(), BOTH, "capture")
        doc["frames"][1]["receipt"]["beginQpc"] = doc["frames"][0]["receipt"]["endQpc"] - 1
        with replace(path, encode(doc)):
            self.reject()

    def test_pixel_and_receipt_forgery_then_recovery(self):
        path = self.b / "play.json"
        for index in (0, 6, 9):
            doc = json.loads(path.read_bytes())
            row = doc["frames"][index]
            image = self.b / row["file"]
            data = image.read_bytes()
            altered = bytes([data[0] ^ 1]) + data[1:]
            with self.subTest(frame=row["name"]), replace(image, altered):
                self.reject()
                row["sha256"] = pin(altered)
                with replace(path, encode(doc)):
                    self.reject()
        with replace(self.a / "hover.rgba", b""):
            self.reject()
        self.matches(self.capture(), BOTH, "capture")

    def test_rehashed_gem_pixel_with_unchanged_difference_counts(self):
        # Change an already different pixel. Aggregate region counts alone
        # cannot distinguish this image from the real render.
        path = self.b / "play.json"
        image = self.b / "initial.rgba"
        before = (self.a / image.name).read_bytes()
        after = bytearray(image.read_bytes())
        start = 4 * (960 * 258 + 677)
        self.assertNotEqual(before[start:start + 4], after[start:start + 4])
        after[start] = next(v for v in (0, 127, 255) if v not in (before[start], after[start]))
        doc = json.loads(path.read_bytes())
        doc["frames"][0]["sha256"] = pin(after)
        with replace(image, after), replace(path, encode(doc)):
            self.reject()

    def test_sample_input_pin_cannot_be_replaced(self):
        path = self.root / "Samples/B/play.json"
        with replace(path, (self.b / "play.json").read_bytes()):
            self.invoke(["--example", "--scope", BOTH])
        self.matches(["--example"], BOTH, "sample")


if __name__ == "__main__":
    unittest.main(defaultTest=None if SOURCE or PIN else "Controls")
