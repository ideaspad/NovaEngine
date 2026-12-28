"""Synthetic PNG positive, negative, and tamper tests for LBSHIP-05 screenshot verification."""
from __future__ import annotations

import base64
import copy
import json
import math
import os
from pathlib import Path
import stat
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zlib

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import check_screenshots as cs


def _make_canvas_rgba(
    img_w: int,
    img_h: int,
    *,
    color: str,
    alpha: int = 255,
    rect: tuple[int, int, int, int] | None = None,
    chrome_rgba: tuple[int, int, int, int] = (32, 34, 38, 255),
    bg_rgba: tuple[int, int, int, int] = (0, 0, 0, 255),
) -> bytearray:
    """Render a synthetic mobile browser screenshot with optional chrome + NovaEngine canvas."""
    buf = bytearray(img_w * img_h * 4)
    # Fill outer browser chrome
    cr, cg, cb, ca = chrome_rgba
    buf[0::4] = bytes([cr]) * (img_w * img_h)
    buf[1::4] = bytes([cg]) * (img_w * img_h)
    buf[2::4] = bytes([cb]) * (img_w * img_h)
    buf[3::4] = bytes([ca]) * (img_w * img_h)

    left, top, cw, ch = rect if rect is not None else (0, 0, img_w, img_h)
    br, bg, bb, ba = bg_rgba
    # Fill canvas background
    for y in range(top, top + ch):
        row_start = 4 * (y * img_w + left)
        for x in range(cw):
            off = row_start + 4 * x
            buf[off] = br
            buf[off + 1] = bg
            buf[off + 2] = bb
            buf[off + 3] = ba

    # Draw centered square of side = min(cw, ch) / 2 over canvas
    sr, sg, sb, sa = cs.expected_swatch_rgba(color, alpha)
    side = min(cw, ch) / 2.0
    x0 = math.floor(left + cw / 2.0 - side / 2.0)
    x1 = math.ceil(left + cw / 2.0 + side / 2.0)
    y0 = math.floor(top + ch / 2.0 - side / 2.0)
    y1 = math.ceil(top + ch / 2.0 + side / 2.0)
    for y in range(max(top, y0), min(top + ch, y1)):
        for x in range(max(left, x0), min(left + cw, x1)):
            off = 4 * (y * img_w + x)
            buf[off] = sr
            buf[off + 1] = sg
            buf[off + 2] = sb
            buf[off + 3] = sa
    return buf


def _set_pixel(buf: bytearray, width: int, x: int, y: int, rgba: tuple[int, int, int, int]) -> None:
    off = 4 * (y * width + x)
    buf[off] = rgba[0]
    buf[off + 1] = rgba[1]
    buf[off + 2] = rgba[2]
    buf[off + 3] = rgba[3]


def _chunk(ctype: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(ctype + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + ctype + payload + struct.pack(">I", crc)


def _encode_adam7_rgba8(width: int, height: int, rgba: bytes) -> bytes:
    raw = bytearray()
    for x0, y0, dx, dy in cs._ADAM7_PASSES:
        pw = (width - x0 + dx - 1) // dx if width > x0 else 0
        ph = (height - y0 + dy - 1) // dy if height > y0 else 0
        if pw == 0 or ph == 0:
            continue
        for py in range(ph):
            raw.append(0)  # Filter None
            sy = y0 + py * dy
            for px in range(pw):
                sx = x0 + px * dx
                off = 4 * (sy * width + sx)
                raw.extend(rgba[off : off + 4])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 1)
    return (
        cs.PNG_SIGNATURE
        + _chunk(b"IHDR", ihdr)
        + _chunk(b"IDAT", zlib.compress(bytes(raw)))
        + _chunk(b"IEND", b"")
    )


def _write_png(path: Path, data: bytes) -> str:
    path.write_bytes(data)
    return cs.sha256_bytes(data)


def _write_json(path: Path, obj: dict) -> str:
    raw = (json.dumps(obj, sort_keys=True, separators=(",", ":")) + "\n").encode("utf-8")
    path.write_bytes(raw)
    return cs.sha256_bytes(raw)


class PngDecoderTests(unittest.TestCase):
    def test_all_five_png_scanline_filters_roundtrip_rgba8_and_rgb8(self):
        w, h = 23, 19
        rgba = bytearray(w * h * 4)
        for y in range(h):
            for x in range(w):
                off = 4 * (y * w + x)
                rgba[off] = (x * 11 + y * 7) & 0xFF
                rgba[off + 1] = (x * 5 + y * 13) & 0xFF
                rgba[off + 2] = (x * 3 ^ y * 17) & 0xFF
                rgba[off + 3] = 255

        for ctype in (6, 2):
            for ftype in (0, 1, 2, 3, 4):
                png_bytes = cs.encode_png_rgba(w, h, bytes(rgba), filter_type=ftype, color_type=ctype)
                img = cs.decode_png(png_bytes)
                self.assertEqual((img.width, img.height, img.color_type, img.bit_depth), (w, h, ctype, 8))
                self.assertEqual(img.rgba, bytes(rgba), f"mismatch for color_type={ctype} filter={ftype}")

    def test_adam7_interlaced_png_decoding(self):
        w, h = 17, 13
        rgba = bytearray(w * h * 4)
        for y in range(h):
            for x in range(w):
                off = 4 * (y * w + x)
                rgba[off] = (x * 15) & 0xFF
                rgba[off + 1] = (y * 19) & 0xFF
                rgba[off + 2] = ((x + y) * 7) & 0xFF
                rgba[off + 3] = 200 if (x + y) % 2 == 0 else 255
        png = _encode_adam7_rgba8(w, h, bytes(rgba))
        img = cs.decode_png(png)
        self.assertEqual(img.interlace, 1)
        self.assertEqual(img.rgba, bytes(rgba))

    def test_split_idat_and_ancillary_chunks(self):
        w, h = 20, 30
        rgba = bytes(_make_canvas_rgba(w, h, color="red"))
        raw = bytearray()
        for y in range(h):
            raw.append(0)
            raw.extend(rgba[y * w * 4 : (y + 1) * w * 4])
        zdata = zlib.compress(bytes(raw))
        mid = len(zdata) // 2
        png = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
            + _chunk(b"tEXt", b"Software\x00NovaEngine")
            + _chunk(b"IDAT", zdata[:mid])
            + _chunk(b"IDAT", zdata[mid:])
            + _chunk(b"tEXt", b"Comment\x00trailing-ancillary")
            + _chunk(b"IEND", b"")
        )
        img = cs.decode_png(png)
        self.assertEqual(img.rgba, rgba)

    def test_indexed_palette_with_trns_and_grayscale_and_16bit(self):
        # Indexed 4-bit palette (2 pixels per byte) with tRNS
        plte = bytes([0, 0, 0, 255, 0, 0, 0, 255, 0, 10, 20, 30])
        trns = bytes([255, 255, 255, 128])
        # 4x1 row: indices [0, 1, 2, 3] -> bytes [0x01, 0x23]
        raw_idx = b"\x00\x01\x23"
        png_idx = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 4, 1, 4, 3, 0, 0, 0))
            + _chunk(b"PLTE", plte)
            + _chunk(b"tRNS", trns)
            + _chunk(b"IDAT", zlib.compress(raw_idx))
            + _chunk(b"IEND", b"")
        )
        img_idx = cs.decode_png(png_idx)
        self.assertEqual(img_idx.pixel(0, 0), (0, 0, 0, 255))
        self.assertEqual(img_idx.pixel(1, 0), (255, 0, 0, 255))
        self.assertEqual(img_idx.pixel(2, 0), (0, 255, 0, 255))
        self.assertEqual(img_idx.pixel(3, 0), (10, 20, 30, 128))

        # 16-bit RGBA (2x1)
        raw_16 = b"\x00" + struct.pack(">HHHHHHHH", 0xFF00, 0x0000, 0x0000, 0xFFFF, 0x0000, 0x8000, 0x0000, 0xFFFF)
        png_16 = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 16, 6, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(raw_16))
            + _chunk(b"IEND", b"")
        )
        img_16 = cs.decode_png(png_16)
        self.assertEqual(img_16.pixel(0, 0), (255, 0, 0, 255))
        self.assertEqual(img_16.pixel(1, 0), (0, 128, 0, 255))

        # 1-bit grayscale (2x1: pixels 0 and 1 -> 0x40)
        png_g1 = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 1, 0, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b"\x00\x40"))
            + _chunk(b"IEND", b"")
        )
        img_g1 = cs.decode_png(png_g1)
        self.assertEqual(img_g1.pixel(0, 0), (0, 0, 0, 255))
        self.assertEqual(img_g1.pixel(1, 0), (255, 255, 255, 255))

        # 8-bit grayscale + alpha
        png_ga = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 4, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b"\x00\x00\xff\x7f\x80"))
            + _chunk(b"IEND", b"")
        )
        img_ga = cs.decode_png(png_ga)
        self.assertEqual(img_ga.pixel(0, 0), (0, 0, 0, 255))
        self.assertEqual(img_ga.pixel(1, 0), (127, 127, 127, 128))

    def test_malformed_and_tampered_png_rejected(self):
        good = cs.encode_png_rgba(12, 20, bytes(_make_canvas_rgba(12, 20, color="red")))

        # Bad signature
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(b"NOT_A_PNG" + good[8:])

        # Corrupted CRC (flip last byte of IHDR CRC)
        bad_crc = bytearray(good)
        bad_crc[8 + 4 + 4 + 13] ^= 0x01
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(bytes(bad_crc))

        # Trailing garbage after IEND
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(good + b"\x00")

        # Truncated file
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(good[:-5])

        # Non-empty IEND
        non_empty_iend = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 2, 8, 6, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b"\x00" + b"\x00" * 8 + b"\x00" + b"\x00" * 8))
            + _chunk(b"IEND", b"x")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(non_empty_iend)

        # Non-contiguous IDAT chunks
        zdata = zlib.compress(b"\x00" + b"\x00" * 8)
        non_contig = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0))
            + _chunk(b"IDAT", zdata[:4])
            + _chunk(b"tEXt", b"A\x00B")
            + _chunk(b"IDAT", zdata[4:])
            + _chunk(b"IEND", b"")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(non_contig)

        # Unsupported filter byte (5)
        bad_filter = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b"\x05" + b"\x00" * 8))
            + _chunk(b"IEND", b"")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(bad_filter)

        # Missing PLTE for indexed color type 3
        missing_plte = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 3, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b"\x00\x00\x00"))
            + _chunk(b"IEND", b"")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(missing_plte)

        # Decompression bomb / oversized payload rejected
        oversized = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b"\x00" * 1000))
            + _chunk(b"IEND", b"")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(oversized)

        # Zero width in IHDR rejected
        zero_w = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 0, 10, 8, 6, 0, 0, 0))
            + _chunk(b"IDAT", zlib.compress(b""))
            + _chunk(b"IEND", b"")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(zero_w)

        # Corrupted zlib stream rejected
        bad_zlib = (
            cs.PNG_SIGNATURE
            + _chunk(b"IHDR", struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0))
            + _chunk(b"IDAT", b"\x78\x9c\xff\xff\xff\xff")
            + _chunk(b"IEND", b"")
        )
        with self.assertRaises(cs.ScreenshotError):
            cs.decode_png(bad_zlib)


class MobileScreenshotVerifierTests(unittest.TestCase):
    def _viewport_shots(self, root: Path) -> dict:
        shots = []
        for direction, color, size, screen, rect, angle in (
            ("portrait", "red", (160, 320), (160, 352), (0, 85, 160, 90), 0),
            ("landscape", "green", (320, 145), (352, 160), (88, 4, 144, 81), 90),
        ):
            w, h = size
            x, y, cw, ch = rect
            geometry = {
                "nowMs": len(shots) * 100 + 10, "innerWidth": w, "innerHeight": h,
                "screenWidth": screen[0], "screenHeight": screen[1], "dpr": 1,
                "type": direction + "-primary", "angle": angle,
                "x": x, "y": y, "cssWidth": cw, "cssHeight": ch, "width": cw, "height": ch,
            }
            png = cs.encode_png_rgba(w, h, _make_canvas_rgba(w, h, color=color, rect=rect))
            name = direction + ".png"
            shots.append({
                "name": direction, "file": name, "sha256": _write_png(root / name, png),
                "expectedColor": color, "orientation": direction,
                "viewport": {"width": w, "height": h}, "geometry": geometry,
            })
        return {"schema": "nova.platform.mobile_web.screenshots.v1", "shots": shots}

    def test_measured_fixed_aspect_canvas_in_portrait_and_landscape(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            record = self._viewport_shots(root)
            path = root / "screenshots.json"
            result = cs.verify_screenshot_manifest(path, _write_json(path, record))
            self.assertEqual(result["orientations"], ["landscape", "portrait"])
            for raw, shot in zip(record["shots"], result["shots"], strict=True):
                self.assertEqual(shot["geometry"], raw["geometry"])
                self.assertGreater(shot["rect"]["width"], shot["rect"]["height"])
                self.assertEqual((shot["centerPointsChecked"], shot["borderPointsChecked"]), (9, 16))

            # The same horizontal sub-rect with no viewport evidence stays invalid.
            first = record["shots"][0]
            with self.assertRaisesRegex(cs.ScreenshotError, "portrait"):
                cs.verify_screenshot(root / first["file"], first["sha256"], expected_color="red",
                                     orientation="portrait", rect=result["shots"][0]["rect"])

    def test_reject_false_geometry_and_reordered_screenshots(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            original = self._viewport_shots(root)
            path = root / "screenshots.json"
            for field, value in (
                ("x", False), ("x", -1), ("y", 231), ("x", 2), ("x", 10**400), ("y", float("nan")),
                ("innerHeight", 310), ("width", 159), ("screenWidth", 370), ("type", "landscape-primary"),
                ("dpr", True), ("cssHeight", 160), ("angle", 90), ("nowMs", 110),
            ):
                record = copy.deepcopy(original)
                record["shots"][0]["geometry"][field] = value
                with self.subTest(field=field, value=value), self.assertRaises(cs.ScreenshotError):
                    cs.verify_screenshot_manifest(path, _write_json(path, record))
            for change in (
                {"geometry": None}, {"orientation": "landscape"}, {"expectedColor": "green"},
                {"canvasSize": {"width": 160, "height": 91}},
                {"rect": {"left": 0, "top": 86, "width": 160, "height": 90}},
            ):
                record = copy.deepcopy(original)
                record["shots"][0].update(change)
                with self.subTest(change=change), self.assertRaises(cs.ScreenshotError):
                    cs.verify_screenshot_manifest(path, _write_json(path, record))
            record = copy.deepcopy(original)
            del record["shots"][0]["geometry"]
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot_manifest(path, _write_json(path, record))
            self.assertEqual(cs.verify_screenshot_manifest(path, _write_json(path, original))["verifiedCount"], 2)

    def test_fractional_dpr_maps_css_pixels_to_unscaled_png(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            geometry = self._viewport_shots(root)["shots"][0]["geometry"]
            geometry.update(dpr=1.5, width=240, height=135, y=86)
            path = root / "scaled.png"
            rgba = _make_canvas_rgba(240, 480, color="red", rect=(0, 129, 240, 135))
            pin = _write_png(path, cs.encode_png_rgba(240, 480, rgba))
            result = cs.verify_screenshot(path, pin, expected_color="red", orientation="portrait", geometry=geometry)
            self.assertEqual(result["rect"], {"left": 0, "top": 129, "width": 240, "height": 135})
            _set_pixel(rgba, 240, 120, 196, (0, 255, 0, 255))
            pin = _write_png(path, cs.encode_png_rgba(240, 480, rgba))
            with self.assertRaisesRegex(cs.ScreenshotError, "center swatch pixel"):
                cs.verify_screenshot(path, pin, expected_color="red", orientation="portrait", geometry=geometry)

    def _presentation_pair(self, root: Path) -> tuple[dict, dict, dict]:
        identity = dict(browserTarget="android-chrome", packageKey="web/development/native",
                        matrixPin="1" * 64, receiptPin="2" * 64, buildId="3" * 64)
        manifest = {**self._viewport_shots(root), **identity}
        events = []
        for i, shot in enumerate(manifest["shots"]):
            sample = shot["geometry"]
            ref = dict(frame=i + 1, device=1, targetGeneration=i + 1, revision=("a", "b")[i] * 64)
            shot.update(ref, presentIndex=len(events), afterMs=sample["nowMs"] + 2)
            r, g, b, a = cs.expected_swatch_rgba(shot["expectedColor"])
            events.append(dict(event="present", nowMs=sample["nowMs"] - 2, **ref,
                               r=r, g=g, b=b, a=a, width=sample["width"], height=sample["height"]))
            events.append(dict(event="sample", nowMs=sample["nowMs"] + 1))
        events.append(dict(event="stopped", nowMs=120))
        session = dict(schema="nova.platform.mobile_web.session.v1", events=events, **identity)
        return manifest, session, identity

    def test_screenshots_match_active_surface_and_simultaneous_rotation(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest, session, _ = self._presentation_pair(root)
            first, second = manifest["shots"]
            rotations = [copy.deepcopy(shot["geometry"]) for shot in (first, second)]
            session["observation"] = {"rotation": rotations}
            events = session["events"]
            events.insert(0, dict(event="startup", nowMs=1, width=160, height=90, dpr=1))
            # Only the last resize before the next presentation is relevant.
            events.insert(3, dict(event="resize", nowMs=80, width=320, height=180, dpr=2))
            events.insert(4, dict(event="resize", nowMs=100, width=144, height=81, dpr=1))
            first["presentIndex"], second["presentIndex"] = 1, 5
            path, trace = root / "screenshots.json", root / "session.json"

            def verify(source, shots=manifest):
                return cs.verify_screenshot_manifest(path, _write_json(path, shots),
                                                     session_path=trace, session_pin=_write_json(trace, source))

            result = verify(session)
            self.assertEqual(result["verifiedCount"], 2)
            for key, value in (("screenHeight", 360), ("angle", 180), ("type", "portrait-secondary"),
                               ("innerHeight", 319), ("cssWidth", 159.95), ("x", False), ("y", 85.5)):
                changed = copy.deepcopy(session)
                changed["observation"]["rotation"][0][key] = value
                with self.subTest(field=key), self.assertRaisesRegex(cs.ScreenshotError, "rotation sample"):
                    verify(changed)

            # A different sample time does not attest to this screenshot's layout.
            later = copy.deepcopy(session)
            later["observation"]["rotation"][0].update(nowMs=11, screenHeight=360)
            self.assertEqual(verify(later)["verifiedCount"], 2)
            later["observation"]["rotation"][0]["nowMs"] = 10 + 1e-8
            with self.assertRaisesRegex(cs.ScreenshotError, "rotation sample"):
                verify(later)
            later["observation"]["rotation"][0].update(screenHeight=352, y=85 + 1e-8)
            self.assertEqual(verify(later)["verifiedCount"], 2)

            # A pinned trailing measurement also belongs to the same capture.
            images = copy.deepcopy(manifest)
            images["shots"][0]["afterGeometry"] = dict(first["geometry"], nowMs=first["afterMs"])
            later["observation"]["rotation"][0].update(nowMs=first["afterMs"], angle=180)
            with self.assertRaisesRegex(cs.ScreenshotError, "rotation sample"):
                verify(later, images)

            del session["observation"]
            for index, key, value in ((0, "dpr", 2), (4, "dpr", 2), (0, "dpr", True),
                                      (4, "width", 145), (0, "height", 89)):
                changed = copy.deepcopy(session)
                changed["events"][index][key] = value
                with self.subTest(surface=index, field=key), self.assertRaisesRegex(cs.ScreenshotError, "active surface"):
                    verify(changed)
            # Some earlier resizes only recorded backing dimensions.
            del events[4]["dpr"]
            self.assertEqual(verify(session)["verifiedCount"], 2)

    def test_session_binding_rejects_stale_and_mismatched_presentations(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest, session, identity = self._presentation_pair(root)
            path, trace = root / "screenshots.json", root / "session.json"
            pin, trace_pin = _write_json(path, manifest), _write_json(trace, session)

            def verify(candidate, source):
                return cs.verify_screenshot_manifest(path, _write_json(path, candidate),
                                                     session_path=trace, session_pin=_write_json(trace, source))

            result = verify(manifest, session)
            self.assertEqual(result["sessionPin"], trace_pin)
            self.assertEqual([shot["presentIndex"] for shot in result["shots"]], [0, 2])
            for args in (dict(session_path=trace), dict(session_pin=trace_pin),
                         dict(session_path=trace, session_pin="0" * 64)):
                with self.assertRaises(cs.ScreenshotError):
                    cs.verify_screenshot_manifest(path, pin, **args)
            for field, value in (("presentIndex", False), ("presentIndex", 1), ("presentIndex", -1),
                                 ("device", True), ("frame", 9), ("targetGeneration", 2),
                                 ("revision", "c" * 64), ("afterMs", 6), ("afterMs", 300)):
                changed = copy.deepcopy(manifest)
                changed["shots"][0][field] = value
                with self.subTest(field=field, value=value), self.assertRaises(cs.ScreenshotError):
                    verify(changed, session)
            for i, change in ((0, {"frame": True}), (0, {"r": 250}), (0, {"width": 150}),
                              (0, {"nowMs": 10.5}), (1, {"event": "resize"}),
                              (1, {"event": "present"}), (1, {"event": "webglcontextlost"})):
                changed = copy.deepcopy(session)
                changed["events"][i].update(change)
                with self.subTest(change=change), self.assertRaises(cs.ScreenshotError):
                    verify(manifest, changed)
            for event in ("pointerdown", "pointerup", "pointercancel", "lostpointercapture",
                          "input", "state", "blur", "focus", "unknown"):
                changed = copy.deepcopy(session)
                changed["events"][1]["event"] = event
                with self.subTest(event=event), self.assertRaisesRegex(cs.ScreenshotError,
                                                                       "presentation changed"):
                    verify(manifest, changed)
            # Both passive record types are valid through the end of the
            # capture window. An input at the same timestamp is ambiguous.
            passive = copy.deepcopy(session)
            passive["events"][1].update(event="receipt", nowMs=manifest["shots"][0]["afterMs"])
            verify(manifest, passive)
            passive["events"][1]["event"] = "pointerup"
            with self.assertRaisesRegex(cs.ScreenshotError, "presentation changed"):
                verify(manifest, passive)
            passive["events"][1]["nowMs"] += 1
            verify(manifest, passive)
            for key in identity:
                with self.subTest(key=key), self.assertRaises(cs.ScreenshotError):
                    verify(manifest, {**session, key: "7" * 64})
            self.assertEqual(verify(manifest, session), result)
            output = root / "result.json"
            subprocess.run([sys.executable, "-B", _HERE / "check_screenshots.py", "verify-manifest",
                            "--manifest", path, "--manifest-pin", pin, "--session", trace,
                            "--session-pin", trace_pin, "--out", output], check=True, stdout=subprocess.DEVNULL)
            self.assertEqual(json.loads(output.read_bytes()), result)

    def test_replay_raw_capture_and_reject_wrong_command_pair(self):
        import cdp_capture as cdp

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = self._viewport_shots(root)
            commands, responses = [], []

            def emit(method, params, result):
                identifier = len(commands) + 1
                commands.append(dict(id=identifier, method=method, params=params))
                responses.append(dict(id=identifier, result=result))

            def measure(geometry):
                emit("Runtime.evaluate", dict(expression=cdp.ROTATION_POLL_EXPRESSION, returnByValue=True),
                     dict(result=dict(type="object", value=geometry)))

            for shot in manifest["shots"]:
                shot["afterMs"] = shot["geometry"]["nowMs"] + 2
                measure(shot["geometry"])
                data = base64.b64encode((root / shot["file"]).read_bytes()).decode("ascii")
                emit("Page.captureScreenshot", dict(format="png", fromSurface=True, captureBeyondViewport=False),
                     dict(data=data))
                measure({**shot["geometry"], "nowMs": shot["afterMs"]})

            def write_rows(path, rows):
                data = "".join(json.dumps(row) + "\n" for row in rows).encode("utf-8")
                path.write_bytes(data)
                return cs.sha256_bytes(data)

            path = root / "screenshots.json"
            pin = _write_json(path, manifest)
            sent, received = root / "commands.ndjson", root / "cdp.ndjson"
            sent_pin, recv_pin = write_rows(sent, commands), write_rows(received, responses)
            output = root / "checked.json"
            subprocess.run([sys.executable, "-B", _HERE / "check_screenshots.py", "verify-manifest",
                            "--manifest", path, "--manifest-pin", pin, "--commands", sent,
                            "--commands-pin", sent_pin, "--cdp", received, "--cdp-pin", recv_pin,
                            "--out", output], check=True, stdout=subprocess.DEVNULL)
            trace = json.loads(output.read_bytes())["capture"]
            self.assertEqual([v["commandId"] for v in trace["shots"]], [2, 5])
            bindings = dict(commands_path=sent, commands_pin=sent_pin, cdp_path=received, cdp_pin=recv_pin)
            for key in bindings:
                with self.subTest(missing=key), self.assertRaises(cs.ScreenshotError):
                    cs.verify_screenshot_manifest(path, pin, **{**bindings, key: None})
            responses[1]["result"], responses[4]["result"] = responses[4]["result"], responses[1]["result"]
            bindings["cdp_pin"] = write_rows(received, responses)
            with self.assertRaisesRegex(cs.ScreenshotError, "CDP screenshot evidence"):
                cs.verify_screenshot_manifest(path, pin, **bindings)

    def test_compositor_larger_than_layout_requires_physical_cdp_bounds_and_edges(self):
        import cdp_capture as cdp

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # A horizontal canvas inset in a landscape viewport. The surface
            # has extra body pixels below the fold and no extra canvas pixels.
            shot = self._viewport_shots(root)["shots"][1]
            shot["afterMs"] = shot["geometry"]["nowMs"] + 1
            g = shot["geometry"]
            visible = dict(width=320, height=145, scale=1, offsetLeft=0, offsetTop=0, pageLeft=0, pageTop=0)
            g.update(visualViewport=visible, background="rgb(16, 19, 25)", scrollX=0, scrollY=0,
                     outerWidth=352, outerHeight=160, bodyWidth=320, bodyHeight=145)
            viewport = dict(pageX=0, pageY=0, clientWidth=320, clientHeight=145)
            visual = dict(viewport, scale=1, zoom=1, offsetX=0, offsetY=0)
            layout = dict(layoutViewport=viewport, visualViewport=visual,
                          cssLayoutViewport=viewport.copy(), cssVisualViewport=visual.copy())

            def check(*, size=(320, 156), geom=g, measurements=layout, damage=None,
                      pinned=True, rect=(88, 4, 144, 81)):
                w, h = size
                pixels = _make_canvas_rgba(w, h, color="green", rect=rect, chrome_rgba=(16, 19, 25, 255))
                if damage:
                    _set_pixel(pixels, w, *damage, (255, 255, 255, 255))
                png = cs.encode_png_rgba(w, h, pixels)
                digest = _write_png(root / shot["file"], png)
                after = {**geom, "nowMs": shot["afterMs"]}
                entry = dict(shot, geometry=geom, viewport=dict(width=w, height=h), sha256=digest,
                             afterGeometry=after, layoutBefore=measurements, layoutAfter=measurements)
                path = root / "compositor.json"
                pin = _write_json(path, dict(schema="nova.platform.mobile_web.screenshots.v1",
                                             shots=[entry], requireBothColors=False, requireBothOrientations=False))
                if not pinned:
                    return cs.verify_screenshot_manifest(path, pin)
                query = dict(method="Page.getLayoutMetrics", params={})
                poll = dict(method="Runtime.evaluate",
                            params=dict(expression=cdp.ROTATION_POLL_EXPRESSION, returnByValue=True))
                capture = dict(method="Page.captureScreenshot",
                               params=dict(format="png", fromSurface=True, captureBeyondViewport=False))
                frames = [measurements, dict(result=dict(type="object", value=geom)),
                          dict(data=base64.b64encode(png).decode("ascii")),
                          dict(result=dict(type="object", value=after)), measurements]
                sent, received = root / "commands.ndjson", root / "cdp.ndjson"
                for file, records in (
                    (sent, [query, poll, capture, poll, query]),
                    (received, [dict(result=frame) for frame in frames]),
                ):
                    file.write_bytes(b"".join((json.dumps(dict(message, id=i)) + "\n").encode("utf8")
                                              for i, message in enumerate(records, 1)))
                return cs.verify_screenshot_manifest(
                    path, pin, commands_path=sent, commands_pin=cs.sha256_bytes(sent.read_bytes()),
                    cdp_path=received, cdp_pin=cs.sha256_bytes(received.read_bytes()),
                )

            valid = check()
            self.assertEqual(valid["shots"][0]["visiblePixels"], [320, 145])
            self.assertEqual(valid["shots"][0]["extraBackgroundRows"], 11)
            self.assertEqual(check(size=(320, 145))["shots"][0]["extraBackgroundRows"], 0)
            for change in (
                dict(pinned=False), dict(size=(321, 156)), dict(size=(320, 144)), dict(size=(320, 164)),
                dict(geom={**g, "scrollX": 2}), dict(geom={**g, "scrollY": False}),
                dict(geom={**g, "visualViewport": {**visible, "scale": 2}}),
                dict(geom={**g, "bodyWidth": 319}), dict(geom={**g, "bodyHeight": 144}),
                dict(geom={**g, "outerHeight": 154}), dict(geom={**g, "background": "rgb(0, 0, 0)"}),
                dict(measurements={**layout, "visualViewport": {**visual, "clientHeight": 156}}),
                dict(measurements={**layout, "cssLayoutViewport": {**viewport, "clientWidth": 321}}),
                dict(measurements={**layout, "cssVisualViewport": {**visual, "zoom": 1.2}}),
                dict(rect=(88, 5, 144, 81)), dict(rect=(89, 4, 144, 81)),
            ):
                with self.subTest(change=change), self.assertRaises(cs.ScreenshotError):
                    check(**change)
            # Regenerate every pin and CDP response. These mutations must
            # still fail at the exact edge or in the lower background rows.
            for point in ((88, 20), (231, 20), (200, 4), (200, 84),
                          (87, 20), (232, 20), (200, 3), (200, 85), (2, 145), (319, 155)):
                with self.subTest(point=point), self.assertRaisesRegex(cs.ScreenshotError, "bounds|background"):
                    check(damage=point)
            self.assertEqual(check(), valid)

    def test_portrait_and_landscape_positive_cases(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # 1. Portrait red full-canvas PNG (Paeth filter)
            p_red_rgba = bytes(_make_canvas_rgba(120, 220, color="red"))
            p_red_png = cs.encode_png_rgba(120, 220, p_red_rgba, filter_type=4, color_type=6)
            p_red_path = root / "portrait_red.png"
            p_red_pin = _write_png(p_red_path, p_red_png)
            v1 = cs.verify_screenshot(p_red_path, p_red_pin, expected_color="red", orientation="portrait")
            self.assertEqual(v1["status"], "PASSED")
            self.assertEqual(v1["centerPointsChecked"], 9)
            self.assertEqual(v1["borderPointsChecked"], 16)
            self.assertLess(v1["aspectRatio"], 1.0)

            # 2. Portrait green inside mobile browser chrome with explicit rect/viewport/canvasSize (RGB8)
            rect_p = (10, 48, 180, 320)
            p_green_rgba = bytes(_make_canvas_rgba(200, 420, color="green", rect=rect_p))
            p_green_png = cs.encode_png_rgba(200, 420, p_green_rgba, filter_type=1, color_type=2)
            p_green_path = root / "portrait_green.png"
            p_green_pin = _write_png(p_green_path, p_green_png)
            v2 = cs.verify_screenshot(
                p_green_path,
                p_green_pin,
                expected_color="green",
                orientation="portrait",
                rect={"left": 10, "top": 48, "width": 180, "height": 320},
                viewport={"width": 200, "height": 420},
                canvas_size=(180, 320),
            )
            self.assertEqual(v2["status"], "PASSED")
            self.assertEqual(v2["colorType"], 2)

            # 3. Landscape green inside browser chrome (Sub/Up filter)
            rect_l = (24, 30, 320, 180)
            l_green_rgba = bytes(_make_canvas_rgba(380, 220, color="green", rect=rect_l))
            l_green_png = cs.encode_png_rgba(380, 220, l_green_rgba, filter_type=2, color_type=6)
            l_green_path = root / "landscape_green.png"
            l_green_pin = _write_png(l_green_path, l_green_png)
            v3 = cs.verify_screenshot(
                l_green_path,
                l_green_pin,
                expected_color="green",
                orientation="landscape",
                rect={"left": 24, "top": 30, "width": 320, "height": 180},
                viewport={"width": 380, "height": 220},
                canvas_size=(320, 180),
            )
            self.assertEqual(v3["status"], "PASSED")
            self.assertGreater(v3["aspectRatio"], 1.0)

            # 4. Half-opacity diagnostic (alpha=128)
            l_half_rgba = bytes(_make_canvas_rgba(240, 140, color="red", alpha=128))
            l_half_png = cs.encode_png_rgba(240, 140, l_half_rgba, filter_type=3)
            l_half_path = root / "landscape_half_red.png"
            l_half_pin = _write_png(l_half_path, l_half_png)
            v4 = cs.verify_screenshot(
                l_half_path,
                l_half_pin,
                expected_color="red",
                orientation="landscape",
                alpha=128,
            )
            self.assertEqual(v4["status"], "PASSED")
            self.assertEqual(v4["alpha"], 128)

    def test_every_single_center_and_border_point_tamper_detected_and_restore_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            w, h = 160, 280
            base_rgba = _make_canvas_rgba(w, h, color="red")
            rect = cs.CanvasRect(0.0, 0.0, float(w), float(h))
            center_pts, border_pts = cs.sample_grid_points(rect)
            self.assertEqual(len(center_pts), 9)
            self.assertEqual(len(border_pts), 16)
            self.assertEqual(len(set(center_pts + border_pts)), 25)

            # Tamper each of the 9 center points individually (1 pixel off!)
            for idx, (cx, cy) in enumerate(center_pts):
                tampered = bytearray(base_rgba)
                _set_pixel(tampered, w, cx, cy, (254, 0, 0, 255))
                p = root / f"tamper_center_{idx}.png"
                pin = _write_png(p, cs.encode_png_rgba(w, h, bytes(tampered)))
                with self.assertRaises(cs.ScreenshotError, msg=f"center point {idx} ({cx},{cy}) tamper missed"):
                    cs.verify_screenshot(p, pin, expected_color="red", orientation="portrait")

            # Tamper each of the 16 dark background border points individually (1 pixel off!)
            for idx, (bx, by) in enumerate(border_pts):
                tampered = bytearray(base_rgba)
                _set_pixel(tampered, w, bx, by, (0, 0, 1, 255))
                p = root / f"tamper_border_{idx}.png"
                pin = _write_png(p, cs.encode_png_rgba(w, h, bytes(tampered)))
                with self.assertRaises(cs.ScreenshotError, msg=f"border point {idx} ({bx},{by}) tamper missed"):
                    cs.verify_screenshot(p, pin, expected_color="red", orientation="portrait")

            # Restore clean original -> PASS
            clean_path = root / "restored.png"
            clean_pin = _write_png(clean_path, cs.encode_png_rgba(w, h, bytes(base_rgba)))
            verdict = cs.verify_screenshot(clean_path, clean_pin, expected_color="red", orientation="portrait")
            self.assertEqual(verdict["status"], "PASSED")

    def test_sha256_pinning_orientation_aspect_and_color_negatives(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            p_red = cs.encode_png_rgba(120, 200, bytes(_make_canvas_rgba(120, 200, color="red")))
            p_path = root / "p_red.png"
            p_pin = _write_png(p_path, p_red)

            # Wrong SHA-256 pin
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, "0" * 64, expected_color="red", orientation="portrait")

            # Invalid pin syntax (uppercase / short)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin.upper(), expected_color="red", orientation="portrait")
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, "abcd", expected_color="red", orientation="portrait")

            # Wrong orientation (portrait image claimed as landscape)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="red", orientation="landscape")

            # Landscape image claimed as portrait
            l_green = cs.encode_png_rgba(200, 120, bytes(_make_canvas_rgba(200, 120, color="green")))
            l_path = root / "l_green.png"
            l_pin = _write_png(l_path, l_green)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(l_path, l_pin, expected_color="green", orientation="portrait")

            # Square image rejected for BOTH portrait and landscape
            sq_red = cs.encode_png_rgba(160, 160, bytes(_make_canvas_rgba(160, 160, color="red")))
            sq_path = root / "square.png"
            sq_pin = _write_png(sq_path, sq_red)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(sq_path, sq_pin, expected_color="red", orientation="portrait")
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(sq_path, sq_pin, expected_color="red", orientation="landscape")

            # Portrait image with landscape canvas rect rejected
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(
                    p_path,
                    p_pin,
                    expected_color="red",
                    orientation="portrait",
                    rect={"left": 0, "top": 0, "width": 120, "height": 80},
                )

            # Swapped color (red checked as green)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="green", orientation="portrait")

            # Solid full-screen red (missing dark background border!)
            solid_red = bytearray([255, 0, 0, 255] * (120 * 200))
            sr_path = root / "solid_red.png"
            sr_pin = _write_png(sr_path, cs.encode_png_rgba(120, 200, bytes(solid_red)))
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(sr_path, sr_pin, expected_color="red", orientation="portrait")

            # Blank all-black screenshot (missing center swatch!)
            blank = bytearray([0, 0, 0, 255] * (120 * 200))
            bl_path = root / "blank.png"
            bl_pin = _write_png(bl_path, cs.encode_png_rgba(120, 200, bytes(blank)))
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(bl_path, bl_pin, expected_color="red", orientation="portrait")

            # Transparent pixel on center swatch rejected even with non-zero tolerance
            trans_buf = _make_canvas_rgba(120, 200, color="red")
            _set_pixel(trans_buf, 120, 60, 100, (255, 0, 0, 254))
            tr_path = root / "transparent.png"
            tr_pin = _write_png(tr_path, cs.encode_png_rgba(120, 200, bytes(trans_buf)))
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(tr_path, tr_pin, expected_color="red", orientation="portrait", tolerance=4)

            # Bounded RGB tolerance works when within bound and rejects when exceeded
            p3_buf = _make_canvas_rgba(120, 200, color="green")
            _set_pixel(p3_buf, 120, 60, 100, (3, 252, 2, 255))
            p3_path = root / "p3_shift.png"
            p3_pin = _write_png(p3_path, cs.encode_png_rgba(120, 200, bytes(p3_buf)))
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p3_path, p3_pin, expected_color="green", orientation="portrait", tolerance=0)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p3_path, p3_pin, expected_color="green", orientation="portrait", tolerance=2)
            ok_p3 = cs.verify_screenshot(p3_path, p3_pin, expected_color="green", orientation="portrait", tolerance=4)
            self.assertEqual(ok_p3["status"], "PASSED")

            # Invalid alpha / tolerance / bool-as-int / out-of-bounds rect / viewport mismatch
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="red", orientation="portrait", alpha=0)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="red", orientation="portrait", tolerance=17)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="red", orientation="portrait", tolerance=False)  # type: ignore[arg-type]
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="red", orientation="portrait", viewport={"width": 120, "height": 201})
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(p_path, p_pin, expected_color="red", orientation="portrait", canvas_size=(120, 199))
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(
                    p_path,
                    p_pin,
                    expected_color="red",
                    orientation="portrait",
                    rect={"left": 10, "top": 0, "width": 120, "height": 200},
                )

    def test_manifest_verification_negatives_and_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            shots_dir = root / "shots"
            shots_dir.mkdir()

            p_red_pin = _write_png(
                shots_dir / "p_red.png",
                cs.encode_png_rgba(120, 220, bytes(_make_canvas_rgba(120, 220, color="red"))),
            )
            l_green_pin = _write_png(
                shots_dir / "l_green.png",
                cs.encode_png_rgba(220, 120, bytes(_make_canvas_rgba(220, 120, color="green"))),
            )

            base_manifest = {
                "schema": "nova.platform.mobile_web.screenshots.v1",
                "browserTarget": "android-chrome",
                "packageKey": "web/shipping/managed",
                "matrixPin": "a" * 64,
                "receiptPin": "b" * 64,
                "buildId": "c" * 64,
                "shots": [
                    {
                        "name": "initial_portrait_red",
                        "file": "shots/p_red.png",
                        "sha256": p_red_pin,
                        "expectedColor": "red",
                        "orientation": "portrait",
                        "viewport": {"width": 120, "height": 220},
                        "canvasSize": {"width": 120, "height": 220},
                        "rect": {"left": 0, "top": 0, "width": 120, "height": 220},
                    },
                    {
                        "name": "rotated_landscape_green",
                        "file": "shots/l_green.png",
                        "sha256": l_green_pin,
                        "expectedColor": "green",
                        "orientation": "landscape",
                        "viewport": {"width": 220, "height": 120},
                        "canvasSize": {"width": 220, "height": 120},
                        "rect": {"left": 0, "top": 0, "width": 220, "height": 120},
                    },
                ],
            }
            man_path = root / "manifest.json"
            man_pin = _write_json(man_path, base_manifest)

            verdict = cs.verify_screenshot_manifest(man_path, man_pin)
            self.assertEqual(verdict["status"], "PASSED")
            self.assertEqual(verdict["verifiedCount"], 2)
            self.assertEqual(verdict["orientations"], ["landscape", "portrait"])
            self.assertEqual(verdict["colors"], ["green", "red"])

            # Missing landscape fails coverage check
            only_portrait = copy.deepcopy(base_manifest)
            only_portrait["shots"] = [only_portrait["shots"][0]]
            op_path = root / "only_portrait.json"
            op_pin = _write_json(op_path, only_portrait)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot_manifest(op_path, op_pin)

            # Missing green color (portrait red + landscape red) fails color coverage check
            l_red_pin = _write_png(
                shots_dir / "l_red.png",
                cs.encode_png_rgba(220, 120, bytes(_make_canvas_rgba(220, 120, color="red"))),
            )
            only_red = copy.deepcopy(base_manifest)
            only_red["shots"][1]["file"] = "shots/l_red.png"
            only_red["shots"][1]["sha256"] = l_red_pin
            only_red["shots"][1]["expectedColor"] = "red"
            or_path = root / "only_red.json"
            or_pin = _write_json(or_path, only_red)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot_manifest(or_path, or_pin)

            # Duplicate shot name rejected
            dup_name = copy.deepcopy(base_manifest)
            dup_name["shots"][1]["name"] = dup_name["shots"][0]["name"]
            dn_path = root / "dup_name.json"
            dn_pin = _write_json(dn_path, dup_name)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot_manifest(dn_path, dn_pin)

            # Non-finite / bool rect values rejected
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(
                    shots_dir / "p_red.png",
                    p_red_pin,
                    expected_color="red",
                    orientation="portrait",
                    rect={"left": float("nan"), "top": 0, "width": 120, "height": 220},
                )
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot(
                    shots_dir / "p_red.png",
                    p_red_pin,
                    expected_color="red",
                    orientation="portrait",
                    rect={"left": False, "top": 0, "width": 120, "height": 220},  # type: ignore[dict-item]
                )

            # Path traversal and Windows drive-relative path escapes rejected
            for bad_rel in ("../p_red.png", "C:foo.png", "C:/foo.png", "shots/C:bar.png", "shots\\p_red.png"):
                trav = copy.deepcopy(base_manifest)
                trav["shots"][0]["file"] = bad_rel
                tr_path = root / f"trav_{abs(hash(bad_rel))}.json"
                tr_pin = _write_json(tr_path, trav)
                with self.assertRaises(cs.ScreenshotError, msg=f"expected rejection for shot.file={bad_rel!r}"):
                    cs.verify_screenshot_manifest(tr_path, tr_pin)

            # Symlink / reparse point check must run BEFORE .resolve() in CLI and verify_screenshot_manifest
            p_red_real = shots_dir / "p_red.png"
            orig_lstat = Path.lstat

            def fake_symlink_lstat(self: Path):
                if self.name in ("sym_image.png", "sym_manifest.json", "sym_base"):
                    return os.stat_result((stat.S_IFLNK | 0o777, 0, 0, 1, 0, 0, 0, 0, 0, 0))
                return orig_lstat(self)

            with mock.patch.object(Path, "lstat", fake_symlink_lstat):
                rc_sym_img = cs.main([
                    "verify-image",
                    "--image", str(root / "sym_image.png"),
                    "--sha256", p_red_pin,
                    "--color", "red",
                    "--orientation", "portrait",
                ])
                self.assertEqual(rc_sym_img, 1)

                rc_sym_man = cs.main([
                    "verify-manifest",
                    "--manifest", str(root / "sym_manifest.json"),
                    "--manifest-pin", man_pin,
                ])
                self.assertEqual(rc_sym_man, 1)

                rc_sym_base = cs.main([
                    "verify-manifest",
                    "--manifest", str(man_path),
                    "--manifest-pin", man_pin,
                    "--base-dir", str(root / "sym_base"),
                ])
                self.assertEqual(rc_sym_base, 1)

            # Real OS symlink/junction test when permitted by host OS
            link_path = root / "real_link.png"
            try:
                link_path.symlink_to(p_red_real)
            except OSError:
                link_path = None
            if link_path is not None:
                self.assertEqual(
                    cs.main([
                        "verify-image",
                        "--image", str(link_path),
                        "--sha256", p_red_pin,
                        "--color", "red",
                        "--orientation", "portrait",
                    ]),
                    1,
                )

            if os.name == "nt":
                junction_dir = root / "junction_base"
                mk = subprocess.run(
                    ["cmd", "/c", "mklink", "/J", str(junction_dir), str(root)],
                    capture_output=True, text=True, check=False,
                )
                if mk.returncode == 0:
                    try:
                        self.assertEqual(
                            cs.main([
                                "verify-manifest",
                                "--manifest", str(man_path),
                                "--manifest-pin", man_pin,
                                "--base-dir", str(junction_dir),
                            ]),
                            1,
                        )
                    finally:
                        subprocess.run(["cmd", "/c", "rmdir", str(junction_dir)],
                                       capture_output=True, text=True, check=False)

            # Duplicate JSON key rejected even if pinned
            dup_path = root / "dup.json"
            dup_bytes = b'{"schema":"nova.platform.mobile_web.screenshots.v1","schema":"dup"}\n'
            dup_path.write_bytes(dup_bytes)
            with self.assertRaises(cs.ScreenshotError):
                cs.verify_screenshot_manifest(dup_path, cs.sha256_bytes(dup_bytes))

            # CLI smoke & exit codes
            script = _HERE / "check_screenshots.py"
            out_file = root / "verdict.json"
            r_ok = subprocess.run(
                [
                    sys.executable, "-B", str(script), "verify-manifest",
                    "--manifest", str(man_path),
                    "--manifest-pin", man_pin,
                    "--out", str(out_file),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertTrue(out_file.is_file())

            # Refuses to overwrite existing --out
            r_overwrite = subprocess.run(
                [
                    sys.executable, "-B", str(script), "verify-manifest",
                    "--manifest", str(man_path),
                    "--manifest-pin", man_pin,
                    "--out", str(out_file),
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_overwrite.returncode, 1)

            # CLI verify-image pass and fail
            r_img_ok = subprocess.run(
                [
                    sys.executable, "-B", str(script), "verify-image",
                    "--image", str(shots_dir / "p_red.png"),
                    "--sha256", p_red_pin,
                    "--color", "red",
                    "--orientation", "portrait",
                    "--viewport", "120,220",
                    "--rect", "0,0,120,220",
                    "--canvas-size", "120,220",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_img_ok.returncode, 0, r_img_ok.stderr)

            r_img_bad = subprocess.run(
                [
                    sys.executable, "-B", str(script), "verify-image",
                    "--image", str(shots_dir / "p_red.png"),
                    "--sha256", p_red_pin,
                    "--color", "green",
                    "--orientation", "portrait",
                ],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(r_img_bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
