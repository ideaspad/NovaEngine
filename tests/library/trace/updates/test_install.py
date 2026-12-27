"""Verify the handoff from Resources to Graphics and Trace on both targets."""

import sys
from pathlib import Path
import tempfile
import unittest

GRAPHICS = Path(__file__).resolve().parents[2] / "resources/graphics"
sys.path.insert(0, str(GRAPHICS))
try:
    import build_web
    from run_isolated import ROOT, digest, inventory, publish_sdk, read, write
finally:
    sys.path.remove(str(GRAPHICS))


class SdkManifest(unittest.TestCase):
    def test_publish_after_repair(self):
        for before_p, before_q in [(None, b"ok"), (b"ok", None), (b"changed", b"changed"),
                                   (b"ok", b"changed"), (b"changed", b"ok")]:
            with self.subTest(p=before_p, q=before_q), tempfile.TemporaryDirectory() as directory:
                work = Path(directory)
                p = work / "retired-P/runtime/entry"
                q = work / "retired-SDK Q/runtime/entry"
                p.parent.mkdir(parents=True)
                q.parent.mkdir(parents=True)
                p.write_bytes(b"ok")
                expected = inventory(work / "retired-P")
                for path, value in ((p, before_p), (q, before_q)):
                    if value is None:
                        path.unlink(missing_ok=True)
                    else:
                        path.write_bytes(value)
                summary = {}
                with self.assertRaisesRegex(RuntimeError, "retired CPU SDK changed"):
                    publish_sdk(work, expected, summary)
                for name in ("summary.json", "sdk.pending", "sdk.json"):
                    self.assertFalse((work / name).exists())
                self.assertNotIn("sdk", summary)

                p.write_bytes(b"ok")
                q.write_bytes(b"ok")
                publish_sdk(work, expected, summary)
                self.assertEqual(read(work / "sdk.json"), expected)
                self.assertEqual(read(work / "summary.json")["sdk"], digest(work / "sdk.json"))
                self.assertFalse((work / "sdk.pending").exists())


    def test_web_requires_the_provider_receipt_before_copying(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            sdk = work / "consumer-sdk"
            for name in build_web.CPU:
                (sdk / name).mkdir(parents=True)
                (sdk / name / "empty.a").write_bytes(b"")
            for name, folder, header in (("runtime", "library", "frame.hpp"),
                                         ("world", "scene/library", "world.hpp"),
                                         ("resources", "asset/library", "resources_change.hpp")):
                dest = sdk / name / "include/nova" / header
                dest.parent.mkdir(parents=True)
                dest.write_bytes((ROOT / "engine" / folder / "public/nova" / header).read_bytes())
            manifest = inventory(sdk)
            write(work / "consumer-sdk.json", manifest)
            receipt = work / "inputs.json"
            port = build_web.PORT.as_posix()
            for i, bad in enumerate((None, [], {}, {"provider": None}, {"provider": {}},
                                     {"provider": {port: "0" * 64}})):
                with self.subTest(receipt=bad):
                    dest = work / f"copy-{i}"
                    if bad is not None:
                        write(receipt, bad)
                    with self.assertRaisesRegex(RuntimeError, "missing Resources|different texture port"):
                        build_web.copy_sdk(sdk, dest, False)
                    self.assertFalse(dest.exists())
                    receipt.unlink(missing_ok=True)
                    write(receipt, {"provider": {port: digest(ROOT / build_web.PORT)}})
                    self.assertEqual(build_web.copy_sdk(sdk, dest, False), manifest)
                    receipt.unlink()


if __name__ == "__main__":
    unittest.main()
