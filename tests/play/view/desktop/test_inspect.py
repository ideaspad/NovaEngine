"""Independent negative cases for the self-contained read-only example. No device activation."""
import contextlib
from hashlib import sha256
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
from zipfile import ZipFile
import zlib

import inspect_scene as app
from make_example import installed, same_textures


class Inputs(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.file = self.root / "source.json"
        self.copy = self.root / "手改 副本.json"
        self.sample = '{"guid":"a","children":[{"localId":"18","overrides":[{"field":"width","value":420}]}]}'
        self.file.write_text(self.sample, encoding="utf-8")

    def test_only_one_changed_integer(self):
        for value in (1, 2, 3, 400, 540):
            raw = self.sample.replace("420", str(value)).encode()
            self.copy.write_bytes(b"\xef\xbb\xbf" + raw)
            self.assertEqual(app.custom_scene("Starport", self.file, self.copy), (raw, value))
        self.assertEqual(self.file.read_text(encoding="utf-8"), self.sample)

    def test_not_a_free_form_patch(self):
        for raw in [self.sample.replace("420", v) for v in ("0", "541", "3.0", "true", "420", '"1"',
                                                            '2,"value":401', '2,"extra":false')] + [
                self.sample.replace('"a"', '"b"'), self.sample.replace('"width"', '"speed"'),
                self.sample.replace('"18"', '"16"'), "null", '{"guid":"a","children":null}']:
            self.copy.write_text(raw, encoding="utf-8")
            with self.subTest(raw=raw), self.assertRaises(ValueError):
                app.custom_scene("Starport", self.file, self.copy)

    def test_pins_and_changed_contents(self):
        with patch.object(app, "ROOT", self.root):
            manifest = app.write(self.root / "sample.json", {"files": app.inventory(self.root)})
            pin = app.digest(manifest)
            self.assertEqual(app.verify(pin.upper()), app.verify(None))
            for bad in ("", "b", pin + " ", "F" * 64):
                with self.assertRaisesRegex(ValueError, "unexpected manifest"):
                    app.verify(bad)
            self.file.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "package changed"):
                app.verify(pin)

    def test_repeated_settings_do_not_override_the_first(self):
        with contextlib.redirect_stderr(io.StringIO()):
            for name in ("--out", "--scene", "--pin"):
                with self.assertRaises(SystemExit) as result:
                    app.arguments(["Starport", name, "first", name + "=second"])
                self.assertEqual(result.exception.code, 2)

    def test_offline_never_calls_an_edit_command(self):
        with patch.object(app.subprocess, "run") as process:
            for name in ("plan", "commit", "export"):
                with self.assertRaisesRegex(ValueError, "read-only"):
                    app.invoke(self.root, {}, name)
            process.assert_not_called()

    def test_zip_contains_only_the_advertised_tree(self):
        for i, bad in enumerate(("wrong/file", "good//file", "good/../file", "good/abc\\file")):
            archive = self.root / f"{i}.zip"
            with ZipFile(archive, "x") as file:
                file.writestr(bad.replace("\\", "/"), b"example")
            # zipfile normalizes the separator while writing on Windows. Exercise the wire name.
            if "\\" in bad:
                archive.write_bytes(archive.read_bytes().replace(b"good/abc/file", bad.encode()))
            with self.assertRaisesRegex(ValueError, "expected files"):
                installed(archive, app.digest(archive), "good", self.root / "dest")
            self.assertFalse((self.root / "dest").exists())

    def test_coverage_cannot_come_from_a_different_texture(self):
        rgba = bytes([40, 50, 60, 127])
        packed = self.root / "startup.pack"
        for raw in (b"payload" + rgba, b"payload" + bytes(4)):
            packed.write_bytes(raw)
            record = dict(width=1, height=1, offset=0, size=len(raw), pack="startup",
                          sha256=sha256(raw).hexdigest())
            (self.root / "catalog.json").write_text(json.dumps({"assets": {"0000000000000001": record}}))
            with patch("make_example.textures", return_value={1: b"img!\1\0\1\0" + rgba}), \
                    patch("make_example.masks", return_value={"1": True}):
                if raw.endswith(rgba):
                    self.assertEqual(same_textures(self.root, 0, "test"), {"1": True})
                else:
                    with self.assertRaisesRegex(ValueError, "coverage"):
                        same_textures(self.root, 0, "test")

    def test_png_is_lossless_and_requires_a_complete_p6(self):
        dst = self.root / "screen.png"
        rows = bytes(range(18))
        header = b"P6\n3 2\n255\n"
        with self.assertRaises(ValueError):
            app.save_pixels(header + rows[:-1], (3, 2), dst)
        app.save_pixels(header + rows, (3, 2), dst)
        raw = dst.read_bytes()
        self.assertEqual(raw[:8], b"\x89PNG\r\n\x1a\n")
        self.assertEqual(zlib.decompress(raw[raw.index(b"IDAT") + 4:]), b"\0" + rows[:9] + b"\0" + rows[9:])


class Pixel(unittest.TestCase):
    def setUp(self):
        self.target = dict(id="ship", objectGeneration=5)
        self.hit = dict(viewport="main", frame=3, submission=19, instance="ship", address={}, point=[1, 0])
        self.positive = dict(self.hit, status="selected", ok=True, point=[1.5, .5], mode="presented", hostBound=False,
                             observationPin="pin", observationPinned=True, writesAuthorized=False, selected=self.target,
                             contributors=[dict(instance="ship", objectGeneration=5, contribution=1)])
        self.miss = dict(self.positive, ok=False, status="refused", selected=None, reasons=["no_hit"],
                         hitStack=[], contributors=[dict(instance=None, contribution=1)])

    def center(self, result):
        with patch.object(app, "invoke", return_value=result) as invoke:
            sample = app.sample_center(None, None, None, self.hit, {}, bytes(range(8)), (2, 1),
                                       dict(selected=self.target, observationPin="pin"))
            self.assertEqual(invoke.call_args.args[4], dict(self.hit, point=[1.5, .5]))
            self.assertEqual(self.hit["point"], [1, 0])
            return sample

    def test_logical_pick_and_coverage_are_separate(self):
        ok = self.center(self.positive)
        self.assertEqual(ok, dict(point=[1.5, .5], covered=True, rgb="#040506"))
        miss = self.center(self.miss)
        self.assertFalse(miss["covered"])
        self.assertIn("像素中心", miss["warning"])

    def test_require_the_same_frame_and_object(self):
        for wrong in [dict(self.positive, **{k: v}) for k, v in (
                ("frame", 6), ("viewport", "else"), ("point", [1, 0]), ("submission", 2),
                ("observationPin", "other"), ("writesAuthorized", True), ("observationPinned", False),
                ("contributors", []), ("contributors", [dict(instance="ship", objectGeneration=4, contribution=1)]),
                ("contributors", [dict(instance="ship", objectGeneration=5, contribution=0)]))]:
            with self.assertRaises(ValueError):
                self.center(wrong)

    def test_no_hit_is_distinct_from_missing_evidence(self):
        for bad in [dict(self.miss, reasons=["no_hit", "missing_layers"]), dict(self.miss, hitStack=[{}]),
                    dict(self.miss, contributors=self.positive["contributors"]), dict(self.miss, reasons=["expired"])]:
            with self.assertRaisesRegex(ValueError, "uncertain"):
                self.center(bad)


if __name__ == "__main__":
    unittest.main()
