"""CPU-only fixtures for preview installation checks and the screen replay."""
from argparse import Namespace
import json
from pathlib import Path
from runpy import run_path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

p = SimpleNamespace(**run_path(str(Path(__file__).resolve().with_name("preview_pixels.py"))))


class PreviewTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.build = Path(temp.name).resolve()
        self.app = self.build / "app"
        (self.app / "art").mkdir(parents=True)
        for name in p.MODULES:
            (self.app / name).write_bytes(name.encode())
        self.images = [bytes([i]) * (i + 1) for i in range(16)]
        for name, image in zip(p.SLOTS, self.images, strict=True):
            (self.app / "art" / name).write_bytes(image)
        art = p.inventory(self.app / "art")
        self.cfg = dict(project="starport", profile="preview", width=p.W, height=p.H, art="art",
                        slots=list(p.SLOTS), artPin=p.sha(p.canonical(art)), sdkId="a" * 64)
        self.info = dict(schema="nova.application.build.v1", name="Starport", project="starport",
                         profile="preview", target="windows-x64", backend="D3D12", business="A",
                         inputs={"Assets/p/" + name: digest for name, digest in art.items()},
                         configuration=self.cfg, sdkPin=self.cfg["sdkId"])
        self.pin = self.write_build()

    def write_build(self):
        (self.app / "application.json").write_bytes(p.canonical(self.cfg))
        self.info["files"] = p.inventory(self.app)
        raw = p.canonical(self.info)
        (self.build / "build.json").write_bytes(raw)
        return p.sha(raw)

    def test_preview_batch(self):
        app, cfg, images, report = p.checked_build(self.build, self.pin)
        self.assertEqual((app, cfg, images), (self.app, self.cfg, self.images))
        batch = run_path(str(p.VERIFY))["envelope"](images)
        self.assertEqual(report["upload"], p.sha(batch))
        self.assertEqual(report["directPreview"], p.disk(app / "NovaDirectPreview.dll"))
        self.assertEqual(report["preview"], self.pin)
        self.assertNotIn("pack", report)

    def test_mixed_profile(self):
        for key, bad in (("profile", "pack"), ("business", "B"), ("backend", "WARP"), ("name", "Starfall")):
            old = self.info[key]
            self.info[key] = bad
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "preview build"):
                p.checked_build(self.build, self.write_build())
            self.info[key] = old

    def test_reordered_slots(self):
        self.cfg["slots"].reverse()
        with self.assertRaisesRegex(ValueError, "slots"):
            p.checked_build(self.build, self.write_build())

    def test_wrong_art_pin(self):
        self.cfg["artPin"] = "0" * 64
        with self.assertRaisesRegex(ValueError, "art digest"):
            p.checked_build(self.build, self.write_build())

    def test_wrong_theme(self):
        self.info["inputs"]["Assets/p/15.png"] = "b" * 64
        with self.assertRaisesRegex(ValueError, "slots"):
            p.checked_build(self.build, self.write_build())

    def test_missing_or_different_dll(self):
        (self.app / "NovaDirectPreview.dll").unlink()
        with self.assertRaisesRegex(ValueError, "app files"):
            p.checked_build(self.build, self.pin)
        with self.assertRaisesRegex(ValueError, "app files"):
            p.checked_build(self.build, self.write_build())

    def test_unexpected_image(self):
        (self.app / "art/16.png").write_bytes(b"extra")
        with self.assertRaisesRegex(ValueError, "slots"):
            p.checked_build(self.build, self.write_build())

    def test_loaded_modules(self):
        # Model the two Win32 lookups without loading either fixture file.
        paths = {i: self.app / name for i, name in enumerate(p.MODULES, 1)}

        def filename(handle, output, size):
            output.value = str(paths[handle])
            return len(output.value)

        functions = {"GetModuleHandleW": lambda name: p.MODULES.index(name) + 1,
                     "GetModuleFileNameW": filename}
        gpu = SimpleNamespace(_bind=lambda kernel, name, *args: functions[name], _ok=lambda value: value)
        lib = SimpleNamespace(_handle=1)
        with patch.object(p.c, "WinDLL", create=True):
            self.assertEqual(p.loaded(gpu, lib, self.app),
                             {name: p.disk(self.app / name) for name in p.MODULES})
            with self.assertRaisesRegex(ValueError, "surface handle"):
                p.loaded(gpu, SimpleNamespace(_handle=9), self.app)
            paths[2] = self.build / "NovaDirectPreview.dll"
            paths[2].write_bytes((self.app / "NovaDirectPreview.dll").read_bytes())
            with self.assertRaisesRegex(ValueError, "different loaded module"):
                p.loaded(gpu, lib, self.app)

    def test_no_implicit_desktop_access(self):
        with self.assertRaisesRegex(ValueError, "reserve the desktop"):
            p.live(Namespace(exclusive_desktop=False))

    def test_replay(self):
        # Synthetic full-size pixels stay in memory. No native library is loaded.
        args = Namespace(build=self.build, pin=self.pin, out=self.build / "proof")
        identity = p.checked_build(self.build, self.pin)[-1]
        frames, memory = [], {}
        report = dict(identity, loaded={name: p.disk(self.app / name) for name in p.MODULES},
                      uploadStatus=0, rejectedGrids=p.REJECTIONS, frames=frames)
        for number, (name, count) in enumerate(p.pixels.PLAN, 1):
            receipt = dict(frame=number, device=1, epoch=1, completion=number,
                           vendor=2, adapter=3, records=count, drawCalls=count,
                           submitted=1, readback=1, presented=1)
            meta = dict(code=0, receipt=receipt)
            first = bytes([number % 2, 44, 55, 255])
            top = (first + bytes.fromhex("030405ff")) * p.pixels.SIZE[0]
            bottom = bytes.fromhex("060708ff090a0bff") * p.pixels.SIZE[0]
            raw = (top + bottom) * p.pixels.SIZE[1]
            client = p.pixels.ppm(first[:3] * (p.pixels.SIZE[0] * p.pixels.SIZE[1]))
            memory[name + ".json"] = p.canonical(meta)
            memory[name + ".rgba"] = raw
            memory[name + ".ppm"] = client
            frames.append(p.checked_frame(number, name, count, number - 1, meta, raw, client))
        read = Path.read_bytes

        def source(path):
            return memory[path.name] if path.parent == args.out else read(path)

        def replay(obj):
            memory["pixels.json"] = p.canonical(obj)
            return p.replay(args, p.sha(memory["pixels.json"]))

        with patch.object(Path, "read_bytes", source):
            result = replay(report)
            self.assertEqual(result["checked"], 1458000)
            self.assertEqual(result["rejectedPhases"], 9)
            for change in ({"pack": self.pin}, {"directPreview": "b" * 64}, {"uploadStatus": 2704},
                           {"upload": "c" * 64}, {"loaded": {}}, {"phase": [1, 0]}, {"rejectedGrids": []}):
                with self.subTest(field=list(change)), self.assertRaisesRegex(ValueError, "identity"):
                    replay({**report, **change})
            with self.assertRaisesRegex(ValueError, "unknown capture"):
                p.replay(args, "f" * 64)
            bad = json.loads(memory["all.json"])
            bad["receipt"]["adapter"] = 0
            memory["all.json"] = p.canonical(bad)
            with self.assertRaisesRegex(ValueError, "receipt"):
                replay(report)


if __name__ == "__main__":
    unittest.main()
