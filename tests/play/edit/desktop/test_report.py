"""Small offline format fixtures. No desktop, game or test outcomes are synthesized."""

from base64 import b64decode
from copy import deepcopy
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zlib


SOURCE = Path(__file__).resolve().with_name("report.py")
SPEC = importlib.util.spec_from_file_location("edit_desktop_report", SOURCE)
report = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(report)


class DesktopReportTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.ppm = b"P6\n2 1\n255\n\x01\x02\x03\x07\x08\x09"
        self.rgba = b"\x01\x02\x03\xff\x07\x08\x09\x00"
        self.entry = dict(name="test", file="test.ppm", filename="001.rgba",
                          screen=sha256(self.ppm).hexdigest(), sha256=sha256(self.rgba).hexdigest())
        (self.root / "test.ppm").write_bytes(self.ppm)
        (self.root / "001.rgba").write_bytes(self.rgba)

    def test_screen_bytes_unchanged_even_if_gpu_differs(self):
        payloads = {}
        shot = report.files(self.root, self.entry, 1, (2, 1), payloads)
        self.assertEqual(shot["maxDelta"], 0)
        changed = self.rgba[:-2] + b"\x0b\x00"
        (self.root / "001.rgba").write_bytes(changed)
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            report.files(self.root, self.entry, 1, (2, 1), payloads)
        self.entry["sha256"] = sha256(changed).hexdigest()
        self.assertEqual(report.files(self.root, self.entry, 1, (2, 1), payloads)["maxDelta"], 2)
        self.assertEqual(zlib.decompress(b64decode(payloads[shot["screen"]])), self.ppm)
        (self.root / "test.ppm").write_bytes(self.ppm[:-1])
        with self.assertRaisesRegex(ValueError, "size"):
            report.files(self.root, self.entry, 1, (2, 1), payloads)

    def test_both_filenames_and_hashes_are_required(self):
        for changes in (dict(name=".."), dict(name="nul", file="nul.ppm"), dict(file="../test.ppm"),
                        dict(filename="002.rgba"), dict(filename="E:/other/001.rgba"),
                        dict(screen=None), dict(sha256=None)):
            with self.subTest(changes=changes), self.assertRaises(ValueError):
                report.files(self.root, dict(self.entry, **changes), 1, (2, 1), {})

    def test_cold_run_is_pinned_before_pairing(self):
        shot = dict(view={"revision": "final"}, step={"elapsed": 0}, mouse=None, screen="p", sha256="g")
        sample = dict(build="build", session="session", frames={"final": shot})
        group = dict(preview=dict(sample, capture="capture", after="after"),
                     cold=dict(sample, coldFrom="capture", before="after"), pack=deepcopy(sample))
        self.assertEqual(report.paired(group), 1)
        group["pack"]["frames"]["final"]["screen"] = "different"
        self.assertEqual(report.paired(group), 0)
        for key in ("coldFrom", "session", "before", "build"):
            damaged = deepcopy(group)
            damaged["cold"][key] = "different"
            with self.assertRaisesRegex(ValueError, "not linked"):
                report.paired(damaged)
        group["pack"]["frames"]["final"]["mouse"] = ["down", 404, 612]
        with self.assertRaisesRegex(ValueError, "input differs"):
            report.paired(group)

    def test_input_release_and_receipt(self):
        size = (432, 720)
        self.assertTrue(report.mouse_at(["down", 404, 612], size, False))
        self.assertFalse(report.mouse_at(["up", 404, 612], size, True))
        for edge in (["up", 404, 612], ["down", 432, 612], ["down", 408, -1]):
            with self.assertRaises(ValueError):
                report.mouse_at(edge, size, False)
        record = dict(frame=2, device=1, epoch=1, completion=10, vendor=1, adapter=1, records=1,
                      drawCalls=1, submitted=1, readback=1, presented=1)
        self.assertEqual(report.receipt(record, 1)["frame"], 2)
        for key in ("frame", "readback", "presented", "completion"):
            with self.assertRaises(ValueError):
                report.receipt(dict(record, **{key: 0}), 1)

    def test_file_projection_and_no_external_resources(self):
        projected = report.fields({"file": "D:/private/asset.json", "extra": "keep private"}, "file")
        self.assertEqual(projected, {"file": "asset.json"})
        with self.assertRaises(ValueError):
            report.fields({"path": "https://example.invalid/query"}, "path")
        with self.assertRaisesRegex(ValueError, "duplicate"):
            report.unique([("screen", "first"), ("screen", "second")])
        data = {"test": "</script><script>external()</script>"}
        html = report.render(data).decode("utf-8")
        embedded = html.split('id="data">', 1)[1].split("</script>", 1)[0]
        self.assertEqual(json.loads(embedded), data)
        self.assertNotIn("http://", html)
        self.assertNotIn("https://", html)
        self.assertIn("default-src 'none'", html)

    def test_cli_refuses_overwrite_or_writing_into_capture(self):
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", str(SOURCE),
               "--runs", *([str(self.root)] * 6), "--out"]
        old = self.root / "existing.html"
        old.write_bytes(b"unchanged")
        for name, why in ((old.name, "new .html"), ("inside.html", "outside")):
            result = subprocess.run(cmd + [str(self.root / name)], capture_output=True)
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn(why, json.loads(result.stdout)["error"])
        self.assertEqual(old.read_bytes(), b"unchanged")
        self.assertFalse((self.root / "inside.html").exists())


if __name__ == "__main__":
    unittest.main()
