"""TEST-010-12 / V07. Set NOVA_TRACE_HISTORY to the compiled history_test for a live wire test."""

import copy
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile
import unittest
import zlib

ROOT = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(ROOT / "tools" / name) for name in ("qa_cli", "asset_baker", "project_builder")]
try:
    import nova_trace
    import trace_catalog
    import trace_images
    from nova_builder.library_project import build_project
    from nova_builder.library_sample import sample_files
finally:
    del sys.path[:3]


def pixels(width, height):
    return bytes((i + i // 16384) % 256 for i in range(width * height * 4))


def fixture(width, height, platform="ios"):
    frame = dict(platform=platform, width=width, height=height, records=1, readback="ready", presented=True)
    frame.update({key: str(i) for i, key in enumerate(("mount", *nova_trace.TICKET), 1)})
    frame.update({key: digit * 64 for key, digit in zip(nova_trace.DIGESTS, "abcd")})
    identity = dict(run="0000000000000001", id=9, generation=7, session="3", seq="21")
    expected = dict(frame, **identity)
    reply = dict(identity, protocol=2, role="read", result="ok", reason="none", records=[], truncated=False,
                 next=0, frames=[frame], rgba=pixels(width, height).hex())
    replies = []
    for index, (first, count) in enumerate(trace_images.image_parts(expected)):
        replies.append(dict(reply, seq=str(index + 21), first=first, count=count,
                            rgba=reply["rgba"][first * 8:(first + count) * 8]))
    return expected, reply, replies


class Parts(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "image.png"

    def verify(self, metadata, width, height):
        raw = pixels(width, height)
        png = self.path.read_bytes()
        self.assertEqual(metadata["rgbaSha256"], hashlib.sha256(raw).hexdigest())
        self.assertEqual(metadata["pngSha256"], hashlib.sha256(png).hexdigest())
        self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
        offset = 8
        for name in (b"IHDR", b"IDAT", b"IEND"):
            length, tag = struct.unpack_from(">I4s", png, offset)
            self.assertEqual(name, tag)
            end = offset + 8 + length
            body = png[offset + 8:end]
            self.assertEqual(zlib.crc32(tag + body), struct.unpack_from(">I", png, end)[0])
            if tag == b"IHDR":
                self.assertEqual(body, struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            if tag == b"IDAT":
                rows = zlib.decompress(body)
                stride = width * 4
                self.assertEqual(rows, b"".join(b"\0" + raw[i:i + stride] for i in range(0, len(raw), stride)))
            offset = end + 4
        self.assertEqual(offset, len(png))

    def test_monolithic_limit_unchanged(self):
        for platform in ("windows", "web", "android", "ios"):
            expected, small, parts = fixture(64, 32, platform)
            self.assertEqual(trace_images.readback_rgba(small, expected), pixels(64, 32))
            with self.assertRaises(ValueError):
                trace_images.readback_rgba(parts[0], expected)
            expected, large, _ = fixture(128, 64, platform)
            with self.assertRaises(ValueError):
                trace_images.readback_rgba(large, expected)
        expected, small, _ = fixture(1, 1, "other")
        with self.assertRaises(ValueError):
            trace_images.readback_rgba(small, expected)

    def test_mobile_catalogs(self):
        base = self.path.parent
        source, tools = base / "source", base / "tools"
        for name, data in sample_files(ROOT).items():
            dest = source / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes(data)
        for name, origin in (("share/NovaModules/generate.py", "engine/bridges/registration/generate.py"),
                             ("share/NovaMetadata/library_metadata.py", "tools/binding_generator/library_metadata.py")):
            dest = tools / name
            dest.parent.mkdir(parents=True)
            shutil.copyfile(ROOT / origin, dest)
        for target, other in (("android", "ios"), ("ios", "android")):
            output = base / target
            receipt = build_project(source, output, target=target, tools=tools)
            directory = output / receipt["directory"]
            catalog = trace_catalog.load(directory, target=target)
            self.assertEqual(catalog["delivery"], receipt["delivery"]["sha256"])
            self.assertEqual(catalog["sourceMap"], receipt["sourceMap"]["sha256"])
            with self.assertRaises(ValueError):
                trace_catalog.load(directory, target=other)

    def test_reassemble_and_export(self):
        for width, height in ((128, 64), (128, 128), (4097, 3), (129, 128)):
            with self.subTest(width=width, height=height):
                expected, _, replies = fixture(width, height)
                self.assertEqual(trace_images.readback_parts(replies, expected), pixels(width, height))
                metadata = trace_images.save_parts(iter(replies), expected, self.path)
                self.verify(metadata, width, height)
                with self.assertRaises(FileExistsError):
                    trace_images.save_parts(replies, expected, self.path)
                self.path.unlink()

    def test_incomplete_or_modified_parts(self):
        expected, _, replies = fixture(129, 128)
        for invalid in ([], replies[:-1], replies + [None], replies[::-1], replies[:1] + replies):
            with self.assertRaises(ValueError):
                trace_images.save_parts(invalid, expected, self.path)
            with self.assertRaises(ValueError):
                trace_images.ScreenshotView(invalid, expected)
        for key, value in (("first", 4097), ("count", 4095), ("first", True), ("count", 4096.0),
                           ("seq", "21"), ("session", "2"), ("generation", 8), ("rgba", "aa"),
                           ("rgba", "XX" * 16384), ("reason", "history"), ("truncated", True),
                           ("role", "control"), ("padding", "0" * 32768)):
            bad = copy.deepcopy(replies)
            bad[1][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                trace_images.save_parts(bad, expected, self.path)
        for key, value in (("frame", "99"), ("device", "5"), ("presented", False), ("platform", "android"),
                           ("readback", "lost"), ("delivery", "0" * 64)):
            bad = copy.deepcopy(replies)
            bad[1]["frames"][0][key] = value
            with self.subTest(key=key), self.assertRaises(ValueError):
                trace_images.save_parts(bad, expected, self.path)
        self.assertFalse(self.path.exists())

    @unittest.skipUnless(os.environ.get("NOVA_TRACE_HISTORY"), "requires compiled history_test")
    def test_native_session(self):
        log = io.BytesIO()
        with nova_trace.Local([os.environ["NOVA_TRACE_HISTORY"], "--image-session"], cwd=self.path.parent,
                              raw=log) as local:
            client = nova_trace.Client(local.exchange, run="0000000000000001", target="android")
            client.command(dict(op="hello", role="control"))
            client.command(dict(op="hello", role="read"))
            step = {"op": "step", "session": "control", "mode": "plain", "capture": "pixels", "as": "a"}
            submitted = client.command(step)
            full = client.command(dict(op="image", session="read", frame="a"))
            self.assertEqual(full["reason"], "response_capacity")
            metadata = client.export_image("read", "a", self.path)
            self.assertEqual((metadata["firstSeq"], metadata["lastSeq"]), ("2", "6"))
            self.verify(metadata, 129, 128)
            archived = [json.loads(line) for line in log.getvalue().splitlines()[4:]]
            expected = dict(submitted["frames"][0], seq="2", session=full["session"],
                            run=submitted["run"], id=submitted["id"], generation=submitted["generation"])
            view = trace_images.ScreenshotView(archived, expected, x=2, y=3, numerator=2)
            archived[0]["frames"][0]["device"] = "999"
            region = client.command(dict(op="region", session="read", **view.region(2, 3, 2, 2)))
            self.assertEqual((region["result"], region["seq"]), ("ok", "7"))
            self.assertEqual(region["records"][0]["index"], 0)
        self.assertEqual(len(log.getvalue().splitlines()), 10)
        self.assertTrue(all(len(line) <= 65536 for line in log.getvalue().splitlines()))


if __name__ == "__main__":
    unittest.main()
