"""TEST-010-09/13. Authoring through the startup-only content CLI."""
from hashlib import sha256
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import zlib


ROOT = Path(__file__).resolve().parents[3]
SCRIPT = ROOT / "samples/library/cook_game.py"


def png(seed):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

    header = struct.pack(">IIBBBBB", 2, 1, 8, 6, 0, 0, 0)
    data = bytes([0, 11, seed, 84, 99, 0, seed, 1, 0])
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(data)) + chunk(b"IEND", b""))


def read(path):
    return json.loads(path.read_bytes())


class GameCookTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.work = Path(temp.name)
        self.art = self.work / "界面 images"
        self.art.mkdir()
        self.manifest = self.art / "textures.json"
        (self.art / "tile.png").write_bytes(png(4))

    def invoke(self, textures, *, namespace="dots", name="out", failure=None, matrix=False):
        data = {"namespace": namespace, "textures": textures}
        self.manifest.write_text(json.dumps(data), encoding="utf-8-sig")
        out = self.work / name
        command = [sys.executable, "-I", "-B", "-S", str(SCRIPT), "--manifest", str(self.manifest),
                   "--out", str(out)]
        if not matrix:
            command += ["--target", "windows", "--profile", "shipping"]
        else:
            command += ["--jobs", "2"]
        result = subprocess.run(command, cwd=self.work, capture_output=True, text=True,
                                encoding="utf-8", errors="replace")
        if failure:
            self.assertNotEqual(0, result.returncode)
            self.assertIn(failure, result.stderr)
            self.assertEqual([], list(out.rglob("pins.json")))
        else:
            self.assertEqual(0, result.returncode, result.stderr)
        return out

    def test_one_image_all_targets_and_profiles(self):
        out = self.invoke(["tile.png"], matrix=True)
        result = read(out / "manifest.json")
        guid = result["textures"][0]["guid"]
        self.assertEqual(read(out / "source/nova.project.json")["groups"], {"startup": ["dots:art/tile"]})
        self.assertEqual(read(out / "source/assets.ids.json")["events"],
                         [{"allocate": guid, "key": "dots:art/tile"}])
        self.assertEqual(len(result["packages"]), 8)
        for target in ("windows", "android", "ios", "web"):
            for profile, abi in (("shipping", 3), ("development", 1)):
                dest = out / target / profile
                self.assertEqual({p.name for p in dest.iterdir()}, {"pins.json", "p"})
                folder = dest / "p"
                files = {"startup.pack", "catalog.json", "delivery.json"}
                if profile == "development":
                    files.add("sources.json")
                self.assertEqual({p.name for p in folder.iterdir()}, files)
                delivery = read(folder / "delivery.json")
                self.assertEqual((delivery["target"], delivery["profile"], delivery["abi"]),
                                 (target, profile, abi))
                self.assertEqual(set(delivery["packs"]), {"startup"})
                pin = sha256((folder / "delivery.json").read_bytes()).hexdigest()
                self.assertEqual(read(dest / "pins.json"), {"p": pin})
                self.assertEqual(result["packages"][f"{target}/{profile}"], {"p": pin})
                catalog = read(folder / "catalog.json")
                self.assertEqual(set(catalog["assets"]), {guid})
                row = catalog["assets"][guid]
                self.assertEqual(row["sha256"], result["blocks"][0])
                self.assertEqual(row["slices"], [])
                start = row["offset"] + 40
                self.assertEqual((folder / "startup.pack").read_bytes()[start:start + 8],
                                 bytes([11, 4, 84, 99, 0, 4, 1, 0]))

    def test_slot_order_and_explicit_identity(self):
        names = [f"i{i}" for i in reversed(range(16))]
        for i, name in enumerate(names):
            (self.art / (name + ".png")).write_bytes(png(i))
        textures = [{"key": name, "file": name + ".png"} for name in names]
        textures[4]["guid"] = "8899001100bbccdd"
        out = self.invoke(textures)
        header = (out / "project.h").read_text("ascii")
        ids = re.findall(r"\{0x([a-f0-9]{16})ULL,", header)
        self.assertEqual(len(ids), 16)
        self.assertEqual(ids[4], textures[4]["guid"])
        assets = read(out / "windows/shipping/p/catalog.json")["assets"]
        self.assertEqual([assets[k]["key"] for k in ids], ["dots:art/" + n for n in names])

    def test_same_key_survives_reorder_relocation_and_pixel_change(self):
        def identities(path):
            return {s["key"]: s["guid"] for s in read(path / "manifest.json")["textures"]}

        tile = {"key": "tile", "file": "tile.png"}
        sky = {"key": "sky", "file": "tile.png"}
        old = identities(self.invoke([tile, sky]))
        (self.art / "新.png").write_bytes(png(5))
        tile["file"] = "新.png"
        self.assertEqual(identities(self.invoke([sky, tile], name="v2")), old)
        other = identities(self.invoke([tile], name="other", namespace="berries"))
        self.assertNotIn(other["berries:art/tile"], old.values())

    def test_invalid_slots_and_paths(self):
        (self.work / "external.png").write_bytes(png(1))
        slot = {"key": "ink", "file": "tile.png", "guid": "123456789abcdef0"}
        cases = [
            ([], "1 to 16"), (["tile.png"] * 17, "1 to 16"),
            (["tile.png", "tile.png"], "duplicate key"),
            ([slot, dict(slot, key="sky")], "duplicate key or guid"),
            ([dict(slot, guid="0" * 16)], "invalid guid"),
            (["../external.png"], "invalid_path"),
            (["missing.png"], "missing PNG"),
            ([dict(slot, key="bad/key")], "must match"),
        ]
        for i, (items, failure) in enumerate(cases):
            with self.subTest(case=i):
                self.invoke(items, name=f"case{i}", failure=failure)
        self.invoke(["tile.png"], namespace="bad:name", failure="must match")

    def test_bad_last_image_publishes_no_pin(self):
        (self.art / "error.png").write_bytes(b"not a png")
        self.invoke(["tile.png", "error.png"], failure="expected_png")


if __name__ == "__main__":
    unittest.main()
