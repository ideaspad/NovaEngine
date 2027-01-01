"""Black-box regressions for the two original PLCASE-01 projects."""
from hashlib import sha256
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
import zlib


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
GAMES = ROOT / "games"
SHOP = ROOT / "tests/refactor/consumer/game"


def snapshot(root):
    return {p.relative_to(root).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in root.rglob("*") if p.is_file()}


class Origins(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory(prefix="原作 复跑 ")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.assertFalse(self.root.resolve().is_relative_to(ROOT))

    def copy(self, name, run, source=None):
        # Deliberately move only one record and one project. No SDK, Git, other
        # game, generated player sources or sibling validator are in this prefix.
        prefix = self.root / run
        prefix.mkdir()
        fixture = name.lower() + ".json"
        shutil.copyfile(HERE / "check.py", prefix / "check.py")
        shutil.copyfile(HERE / fixture, prefix / fixture)
        if source is None:
            subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", HERE / "export_original.py",
                            "--game", name, "--project", GAMES / name, "--out", prefix / "可改 副本"],
                           check=True, capture_output=True, timeout=30)
        else:
            shutil.copytree(source, prefix / "可改 副本")
        return prefix / "可改 副本"

    def run_check(self, name, project, code=None, *options):
        before = snapshot(project.parent)
        proc = subprocess.run([sys.executable, "-I", "-B", "-S", "-X", "utf8", "check.py",
                               "--game", name, "--project", project.name, *options],
                              cwd=project.parent, capture_output=True, timeout=30)
        self.assertEqual(proc.returncode, 2 if code else 0, (proc.stdout, proc.stderr))
        self.assertEqual(proc.stderr, b"")
        self.assertEqual(snapshot(project.parent), before)
        response = json.loads(proc.stdout)
        self.assertEqual(response["stage"], "origin")
        self.assertIs(response["ok"], not code)
        if code:
            self.assertEqual(response["error"]["code"], code, response)
            return response["error"]["reason"]
        return response["result"]

    def test_two_independent_copies(self):
        for name, orientation, count in (("Starfall", "landscape", 4), ("Starport", "portrait", 1)):
            with self.subTest(name=name):
                project = self.copy(name, name)
                result = self.run_check(name, project)
                raw = snapshot(project)
                table = json.dumps(raw, sort_keys=True, separators=(",", ":")).encode()
                self.assertEqual(result["projectSha256"], sha256(table).hexdigest())
                self.assertEqual(result["sourceSha256"], {k: v for k, v in raw.items() if k.startswith("Scripts/")})
                self.assertEqual(len(result["sourceSha256"]), count)
                self.assertEqual(result["game"], name.lower())
                self.assertEqual(result["orientation"], orientation)
                self.assertEqual(result["entry"], "Scripts/Game.cs")
                self.assertEqual(result["themes"], ["p", "q"])
                self.assertEqual(result["pngCount"], 32)
                self.assertEqual(result["permission"]["externalDistribution"], "not assessed")

    def test_only_the_readme_changed_since_the_original_record(self):
        for game in ("Starfall", "Starport"):
            record = json.loads((HERE / (game.lower() + ".json")).read_bytes())
            history = record["origin"].pop("readmeUpdate")
            record["projectLfSha256"]["README.md"] = history["previousReadmeLfSha256"]
            prior = (json.dumps(record, ensure_ascii=False, indent=2) + "\n").encode()
            self.assertEqual(sha256(prior).hexdigest(), history["previousFixtureLfSha256"])
            project = self.copy(game, "changed-" + game)
            readme = project / "README.md"
            readme.write_bytes(readme.read_bytes().replace(b"NovaSDK", b"WrongSDK"))
            self.assertIn("README.md", self.run_check(game, project, "text_mismatch"))
            self.run_check(game, self.copy(game, "restored-" + game))

    def test_png_records_against_unfiltered_rgba_rows(self):
        # All 64 historical PNGs use 8-bit RGBA, no interlace and filter 0.
        # Read the scanlines directly, independent of the SDK and cooked packs.
        for game, changed in (("Starfall", "sky"), ("Starport", "15")):
            record = json.loads((HERE / (game.lower() + ".json")).read_bytes())
            root = GAMES / game
            manifest = json.loads((root / "nova.project.json").read_bytes())
            layout = manifest["textures"]
            self.assertEqual(layout["previewGuid"], record["offlineInputs"]["previewGuid"])
            self.assertEqual([x["name"] for x in record["textures"] if x["p"] != x["q"]], [changed])
            for index, slot in enumerate(record["textures"]):
                self.assertEqual(slot["slot"], index)
                self.assertEqual(slot["guid"], f"{int(layout['firstGuid'], 16) + index:016x}")
                for theme in ("p", "q"):
                    path = root / "Assets" / theme / (slot["name"] + ".png")
                    data = path.read_bytes()
                    self.assertEqual(sha256(data).hexdigest(), slot[theme]["pngSha256"])
                    w, h = slot["size"]
                    self.assertEqual(data[16:29], struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
                    chunks = []
                    pos = 8
                    while pos < len(data):
                        size, kind = struct.unpack_from(">I4s", data, pos)
                        if kind == b"IDAT":
                            chunks.append(data[pos + 8:pos + 8 + size])
                        pos += 12 + size
                    rows = zlib.decompress(b"".join(chunks))
                    stride = 4 * w + 1
                    self.assertEqual(len(rows), h * stride)
                    self.assertEqual(rows[::stride], bytes(h))
                    pixels = b"".join(rows[i + 1:i + stride] for i in range(0, len(rows), stride))
                    self.assertEqual(sha256(pixels).hexdigest(), slot[theme]["rgbaSha256"], path)

    def test_renamed_shop_and_disguised_entry(self):
        for name in ("Starfall", "Starport"):
            raw = self.copy(name, "renamed-" + name, SHOP)
            renamed = raw.rename(raw.parent / name)
            self.run_check(name, renamed, "unexpected_input")
            shell = self.copy(name, "shell-" + name)
            shutil.copyfile(SHOP / "Program.cs", shell / "Scripts/Game.cs")
            self.assertIn("Scripts/Game.cs", self.run_check(name, shell, "text_mismatch"))
            self.run_check(name, self.copy(name, "fixed-" + name))

    def test_borrowed_files_and_theme_swap(self):
        for name, other, target, alien in (("Starfall", "Starport", "sky", "04"),
                                          ("Starport", "Starfall", "15", "ship")):
            cases = (("Scripts/Game.cs", "text_mismatch", other, "Scripts/Game.cs"),
                     (f"Assets/p/{target}.png", "image_mismatch", other, f"Assets/p/{alien}.png"),
                     (f"Assets/q/{target}.png", "image_mismatch", name, f"Assets/p/{target}.png"))
            for i, (file, code, source, replacement) in enumerate(cases):
                with self.subTest(game=name, file=file):
                    project = self.copy(name, f"{name}-{i}")
                    shutil.copyfile(GAMES / source / replacement, project / file)
                    self.assertIn(file, self.run_check(name, project, code))
                    self.run_check(name, self.copy(name, f"new-{name}-{i}"))

    def test_missing_or_rewritten_provenance(self):
        for field in ("scope", "basis", "artworkBasis", "externalDistribution"):
            project = self.copy("Starport", field)
            path = project.parent / "starport.json"
            record = json.loads(path.read_bytes())
            del record["permission"][field]
            path.write_text(json.dumps(record), encoding="utf-8")
            self.assertIn(field, self.run_check("starport", project, "permission_missing"))
        for key in ("permission", "origin", "sourceLfSha256"):
            project = self.copy("Starfall", "modified-" + key)
            path = project.parent / "starfall.json"
            record = json.loads(path.read_bytes())
            record[key][next(iter(record[key]))] = "changed"
            path.write_text(json.dumps(record), encoding="utf-8")
            self.run_check("Starfall", project, "fixture_mismatch")
        project = self.copy("Starport", "swapped")
        shutil.copyfile(HERE / "starfall.json", project.parent / "starport.json")
        self.run_check("Starport", project, "fixture_mismatch")
        for game in ("Starfall", "Starport"):
            self.run_check(game, self.copy(game, "recovered-" + game))

    def test_wrong_manifest_and_source_set(self):
        for code in ("wrong_game", "wrong_orientation", "slot_order", "text_mismatch"):
            project = self.copy("Starfall", code)
            path = project / "nova.project.json"
            doc = json.loads(path.read_bytes())
            if code == "wrong_game":
                doc["namespace"] = "starport"
            elif code == "wrong_orientation":
                doc["application"]["orientation"] = "portrait"
            elif code == "slot_order":
                doc["textures"]["slots"][1:3] = ["gem", "ship"]
            else:
                doc["application"]["entry"] = "../Starport/Scripts/Game.cs"
            path.write_text(json.dumps(doc), encoding="utf-8")
            self.run_check("Starfall", project, code)
        project = self.copy("Starfall", "extra")
        shutil.copyfile(project / "Assets/StarArt.cs", project / "Scripts/StarArt.cs")
        self.run_check("Starfall", project, "unexpected_input")
        project = self.copy("Starport", "missing")
        (project / "Assets/p/04.png").unlink()
        self.run_check("Starport", project, "missing_input")
        self.run_check("Starfall", self.copy("Starfall", "clean"))
        self.run_check("Starport", self.copy("Starport", "new"))

    def test_record_raw_bytes_after_crlf_checkout(self):
        project = self.copy("Starport", "lines")
        original = self.run_check("Starport", project)
        source = project / "Scripts/Game.cs"
        lf = source.read_bytes().replace(b"\r\n", b"\n")
        source.write_bytes(lf if source.read_bytes() != lf else lf.replace(b"\n", b"\r\n"))
        changed = self.run_check("Starport", project)
        self.assertEqual(original["fixtureSha256"], changed["fixtureSha256"])
        self.assertNotEqual(original["sourceSha256"], changed["sourceSha256"])
        self.assertNotEqual(original["projectSha256"], changed["projectSha256"])

    def test_shared_file_is_not_an_independent_copy(self):
        project = self.copy("Starfall", "linked")
        source = project / "Scripts/Game.cs"
        (project.parent / "linked.cs").hardlink_to(source)
        self.assertIn("Game.cs", self.run_check("Starfall", project, "linked_or_special_input"))
        self.run_check("Starfall", self.copy("Starfall", "private"))

    def test_arguments_and_pins(self):
        project = self.copy("Starport", "bad")
        self.run_check("unknown", project, "arguments")
        self.run_check("Starport", project, "arguments", "--project", project.name)
        self.run_check("Starport", project, "arguments", "--game", "Starport")
        self.run_check("Starport", project, "arguments", "--package", "package")
        self.run_check("Starport", project, "arguments", "--pin", "0" * 64)
        self.run_check("Starport", project, "arguments", "--kit-pin", "not-a-pin", "--package", ".",
                       "--pin", "0" * 64)
        (project.parent / "receipt.json").write_bytes(b"{}")
        self.run_check("Starport", project, "receipt_mismatch", "--package", ".", "--pin", "0" * 64,
                       "--kit-pin", "1" * 64)
        self.run_check("Starport", self.copy("Starport", "valid"))


if __name__ == "__main__":
    unittest.main()
