"""Format fixtures only. The test bytes are not acceptance captures."""

from base64 import b64decode
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib


HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("view_report", HERE / "report.py")
report = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(report)


class ViewerTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.folder = Path(work.name)
        self.source = self.folder / "记录.json"
        self.out = self.folder / "展示.html"
        self.first = b"P6\n2 1\n255\n\x00\x01\x02\x07\x08\x09"
        self.second = b"P6\n1 2\n255\n\x09\x01\x02\x07\x08\x09"
        self.one = self.shot("初始画面", self.first)
        self.two = self.shot("raw", self.second, size=[1, 2], status="readback", compare="初始画面",
                             receipt={"readback": 1, "presented": 0}, mouse=["up", 0, 1])
        self.failed = dict(name="miss", status="failed", visible="初始画面", receipt={"presented": 0})
        self.denied = dict(name="denied", status="rejected", agent={"object": 2**61+3, "action": "rejected"})

    def shot(self, name, raw, **extra):
        file = name + ".ppm"
        (self.folder / file).write_bytes(raw)
        return dict(name=name, file=file, screen=sha256(raw).hexdigest(), **extra)

    def write(self, *frames, **metadata):
        obj = dict(game="fixture", size=[2, 1], frames=frames, **metadata)
        self.source.write_text(json.dumps(obj, ensure_ascii=False), encoding="utf-8")
        return sha256(self.source.read_bytes()).hexdigest()

    def build(self, pin=None):
        return report.generate([self.source], self.out, None if pin is None else [pin])

    def test_states_retain_original_bytes_and_ids(self):
        pin = self.write(self.one, self.two, self.failed, self.denied,
                         title="示例</script><script>example()</script>", ignored="not-exported")
        result = self.build(pin)
        self.assertEqual(result["states"], {"presented": 1, "readback": 1, "failed": 1, "rejected": 1})
        self.assertEqual(result["manifests"], [pin])
        self.assertEqual(result["uniquePpm"], 2)
        self.assertEqual(result["sha256"], sha256(self.out.read_bytes()).hexdigest())
        page = self.out.read_text(encoding="utf-8")
        record, = json.loads(page.split('id="data">')[1].split("</script>")[0])
        self.assertEqual(record["frames"][3]["agent"]["object"], str(2**61+3))
        self.assertNotIn("screen", record["frames"][2])
        self.assertEqual(record["title"], "示例</script><script>example()</script>")
        self.assertNotIn("not-exported", page)
        self.assertNotIn("http://", page)
        self.assertNotIn("https://", page)
        raw = re.findall(r'id="ppm-[a-f0-9]{64}">([^<]+)</script>', page)
        self.assertEqual([zlib.decompress(b64decode(item)) for item in raw], [self.first, self.second])

    def test_wrong_hash_duplicate_content_and_replaced_input(self):
        self.write(self.one)
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            self.build("0"*64)
        duplicate = self.shot("clone", self.first)
        self.write(self.one, duplicate)
        (self.folder / "clone.ppm").write_bytes(self.second)
        with self.assertRaisesRegex(ValueError, "SHA-256"):
            self.build()
        self.assertFalse(self.out.exists())
        (self.folder / "clone.ppm").write_bytes(self.first)
        self.assertEqual(self.build()["uniquePpm"], 1)

    def test_misleading_headers_sizes_or_receipts(self):
        changed = self.shot("bad", self.first.replace(b"P6", b"P5"))
        for frame in (changed, dict(self.one, size=[1, 2]), dict(self.one, size=[True, 2]),
                      dict(self.one, status="unknown"), dict(self.one, receipt={"presented": 0}),
                      dict(self.two, receipt={"readback": 0}), dict(name="missing"),
                      dict(self.one, screen=None), dict(self.one, agent={"input": "D:/secret/data"})):
            with self.subTest(frame=frame), self.assertRaises(ValueError):
                self.write(frame)
                self.build()
            self.assertFalse(self.out.exists())

    def test_uncertain_visibility_must_not_borrow_pixels(self):
        for records in ((self.failed, self.one), (self.one, self.one),
                        (self.one, self.two, dict(self.failed, visible="raw")),
                        (self.one, dict(self.failed, visible="missing")),
                        (dict(self.one, compare="missing"),), (dict(self.one, compare=self.one["name"]),)):
            with self.subTest(records=records), self.assertRaises(ValueError):
                self.write(*records)
                self.build()
            self.assertFalse(self.out.exists())

    def test_reject_untrusted_paths_and_reused_output(self):
        for name in ("../x.ppm", "C:/x.ppm", "folder\\x.ppm", "NUL.ppm", "con .ppm", "LPT¹.log.ppm"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "sibling"):
                self.write(dict(self.one, file=name))
                self.build()
        self.write(self.one)
        self.out.write_bytes(b"old")
        with self.assertRaisesRegex(ValueError, "new .html"):
            self.build()
        self.assertEqual(self.out.read_bytes(), b"old")

    def test_cli_refuses_duplicate_fields(self):
        self.source.write_text('{"game":"a","game":"b"}', encoding="utf-8")
        result = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", str(HERE / "report.py"),
                                 "--runs", str(self.source), "--out", str(self.out)], capture_output=True)
        self.assertEqual(result.returncode, 2, result.stderr)
        self.assertIn("duplicate", json.loads(result.stdout)["error"])
        self.assertFalse(self.out.exists())

    @unittest.skipUnless(shutil.which("node"), "requires Node for viewer interaction checks")
    def test_viewer_selects_prior_pixels_only_when_explicit(self):
        self.write(self.one, self.two, self.failed, self.denied, focus="raw")
        self.build()
        result = subprocess.run(["node", str(HERE / "check_viewer.cjs"), str(self.out)],
                                 capture_output=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        stats = json.loads(result.stdout)
        self.assertEqual((stats["observations"], stats["images"], stats["priorImages"],
                          stats["withoutImage"]), (4, 3, 1, 1))


if __name__ == "__main__":
    unittest.main()
