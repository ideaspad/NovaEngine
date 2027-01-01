"""PLFIRST unit fixtures. Synthetic pixel masks are never player evidence."""

from hashlib import sha256
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import frames


class Mask:
    """An RGB test surface with only the features needed by each assertion."""

    def __init__(self, width, height):
        self.width = width
        self.header = f"P6\n{width} {height}\n255\n".encode()
        self.rgb = bytearray(width * height * 3)

    def rect(self, x, y, w, h, color):
        for row in range(y, y+h):
            offset = (row*self.width+x)*3
            self.rgb[offset:offset+3*w] = bytes(color)*w

    def ink(self, n, x, y, w, h, color):
        """Distribute n ink pixels over the requested extent."""
        for i in range(n):
            row, col = divmod(i*(w*h-1)//(n-1), w)
            self.rect(x+col, y+row, 1, 1, color)


def fall(name, changed):
    m = Mask(960, 540)
    mint, gold = (83, 229, 219), (255, 209, 107)
    if name in ("title", "paused", "frozen", "won"):
        if name == "title":
            accent, n = (255, 122, 69) if changed else mint, 0
            text, button = (6549, 303, 352), (694, 439, 106)
        elif name == "won":
            accent, n = (140, 252, 159), 8
            text, button = (5675, 335, 300), (993, 413, 158)
        else:
            accent, n = gold, 1
            text, button = (5814, 341, 278), (874, 439, 109)
        m.ink(text[0], text[1], 137, text[2], 50, (241, 252, 255))
        m.ink(button[0], button[1], 352, button[2], 18, (6, 36, 58))
        m.rect(424, 308, 112, 6, accent)
        if name != "title":
            m.rect(192, 301, 576, 1, accent)  # shared border is not star ink
        if name in ("title", "won"):
            m.rect(465, 430, 20, 40, (249, 253, 255))
            m.rect(870, 120, 17, 20, (45, 80, 129))
        for x in (399, 553):
            m.rect(x, 307, 8, 8, accent)
    else:
        n = int(name[4:])-1 if name.startswith("wave") else {
            "left": 0, "right": 1, "resumed": 1, "collected": 8, "replay": 0}[name]
        x = 624 if n in (1, 3, 5, 7, 8) else 336
        m.ink(550, x-13, 415, 27, 51, (249, 253, 255))
        m.rect(x-25, 440, 10, 14, (255, 214, 101))
        m.rect(894, 35, 16, 20, (169, 255, 242))
        m.rect(364, 23, 232, 6, mint)
        for x in (34, 73, 112):
            m.rect(x, 31, 23, 23, (255, 88, 132))
        m.rect(162, 32, 26, 26, mint)
        seconds = {"left": 1, "resumed": 4, "collected": 24}.get(name, n*3+.5)
        m.rect(round(270+412*seconds/25), 511, 8, 8, (255, 255, 255))
    for i in range(6 if name != "title" else 0):
        m.rect(379+38*i, 42, 11, 10, (0, 255, 218) if i < n else (3, 97, 115))
    for i in range(n-6):
        m.rect(607+22*i, 46, 9, 9, gold)
    return m


def port(name, changed):
    m = Mask(432, 720)
    airborne = name in ("air_en", "air_zh", "relaunch")
    m.rect(36, 590, 144, 44, (98, 84, 204))
    m.rect(252, 590, 144, 44, (76, 228, 202))
    m.rect(58, 226, 30, 30, (255, 160, 124))
    m.rect(116, 479, 200, 10, (159, 131, 172))
    if name.endswith("_zh"):
        m.ink(2490, 164, 61, 104, 49, (255, 237, 172))
        m.ink(369, 90, 598, 36, 23, (255, 255, 255))
        m.ink(943 if airborne else 710, 293, 595, 62, 29, (16, 43, 74))
    else:
        m.ink(3619, 86, 67, 260, 38, (255, 237, 172))
        m.ink(595, 77, 595, 62, 29, (255, 255, 255))
        m.ink(717 if airborne else 1024, 286 if airborne else 266, 598,
              76 if airborne else 116, 23, (16, 43, 74))
    y = (238 if changed else 223) if airborne else (260 if name == "descending" else 367)
    if name.endswith("_zh"):
        y += 1
    m.rect(194, y-41, 44, 18, (230, 78, 94))
    m.rect(196, y+12, 40, 22, (255, 243, 217))
    m.rect(204, y-12, 24, 24, (66, 222, 221))
    for corner in (204, 222):
        for top in (y-12, y+7):
            m.rect(corner, top, 6, 5, (0, 0, 0))
    if airborne:
        m.rect(211, y+64, 10, 20, (255, 136, 73))
    return m


def save(folder, report):
    steps = []
    ordered = sorted([*report["inputs"], *report["frames"].values()], key=lambda r: r["atNs"])
    for item in ordered:
        step = dict(item, action="capture" if "file" in item else "click")
        for clock in ("observedNs", "downNs", "upNs"):
            if clock in item:
                step[clock] += report["originNs"]
        steps.append(step)
    raw = json.dumps(dict(pid=report["pid"], size=report["size"], steps=steps)).encode()
    (folder / "trace.json").write_bytes(raw)
    report["host"]["trace"] = sha256(raw).hexdigest()
    (folder / "play.json").write_text(json.dumps(report), encoding="utf8")


def snapshot(folder, report, name, mask):
    data = mask.header + mask.rgb
    (folder / (name+".ppm")).write_bytes(data)
    report["frames"][name]["sha256"] = sha256(data).hexdigest()
    save(folder, report)


def record(folder, game, changed=False, quick=False):
    folder.mkdir()
    report = dict(game=game, pid=71, originNs=5500, pin="d"*64, postVerified=True, returncode=0, host={"theme": "p"},
                  profile="shipping", variant="changed" if changed else "original",
                  quick=quick, ok=True, size=frames.SIZES[game], frames={}, inputs=[])
    for i, event in enumerate(frames.steps(game, quick)):
        item = dict(atNs=i*600_000_000, endNs=i*600_000_000+1)
        if isinstance(event, str):
            report["frames"][event] = dict(item, file=event+".ppm", expected="ignored",
                                           observedNs=item["atNs"])
            snapshot(folder, report, event, (fall if game == "Starfall" else port)(event, changed))
        else:
            report["inputs"].append(dict(item, name=event[0], x=event[1], y=event[2],
                                         downNs=item["atNs"], upNs=item["endNs"]))
    return report


class FrameTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = Path(tmp.name) / "原版"
        self.run_dir = Path(tmp.name) / "异地 复验"

    def test_full_win_replay_and_title_only_change(self):
        record(self.base, "Starfall")
        record(self.run_dir, "Starfall", True)
        result = frames.verify(self.run_dir, self.base)
        observed = result["frames"]
        self.assertEqual(result["comparison"]["originalAccentRgb"], (83, 229, 219))
        self.assertEqual(observed["title"]["accentRgb"], (255, 122, 69))
        self.assertEqual(observed["paused"]["accentRgb"], (255, 209, 107))
        self.assertEqual(observed["won"]["crystals"], 8)
        self.assertEqual(observed["replay"]["crystals"], 0)

    def test_rehashed_wrong_frame_and_wrong_variant(self):
        r = record(self.run_dir, "Starfall", True, quick=True)
        for name, substitute in [("paused", "title"), ("right", "left"),
                                 ("resumed", "right"), ("title", "title")]:
            with self.subTest(name=name):
                snapshot(self.run_dir, r, name, fall(substitute, False))
                with self.assertRaisesRegex(ValueError, name):
                    frames.verify(self.run_dir)
                snapshot(self.run_dir, r, name, fall(name, True))
        self.assertTrue(frames.verify(self.run_dir)["quick"])

    def test_pause_drift_and_unrelated_title_edit(self):
        record(self.base, "Starfall", quick=True)
        r = record(self.run_dir, "Starfall", True, quick=True)
        for name in ("frozen", "title"):
            mask = fall(name, True)
            mask.rect(402, 80, 2, 2, (120, 120, 160))
            snapshot(self.run_dir, r, name, mask)
            with self.assertRaisesRegex(ValueError, name):
                frames.verify(self.run_dir, self.base)
            snapshot(self.run_dir, r, name, fall(name, True))

    def test_unlit_sockets_and_pause_accent_are_visible(self):
        r = record(self.run_dir, "Starfall", True)
        retry = fall("replay", True)
        retry.rect(368, 33, 34, 34, (0, 0, 0))
        snapshot(self.run_dir, r, "replay", retry)
        with self.assertRaisesRegex(ValueError, "replay: missing dim socket"):
            frames.verify(self.run_dir)
        snapshot(self.run_dir, r, "replay", fall("replay", True))
        pause = fall("paused", True)
        pause.rect(424, 308, 112, 6, (255, 122, 69))
        for name in ("paused", "frozen"):
            snapshot(self.run_dir, r, name, pause)
        with self.assertRaisesRegex(ValueError, "paused: accent"):
            frames.verify(self.run_dir)

    def test_chinese_action_and_cockpit_are_separate(self):
        r = record(self.run_dir, "Starport", True)
        ground = port("ground_zh", True)
        ground.rect(252, 590, 144, 44, (76, 228, 202))
        ground.ink(943, 293, 595, 62, 29, (16, 43, 74))  # 降落 instead of 升空
        snapshot(self.run_dir, r, "ground_zh", ground)
        with self.assertRaisesRegex(ValueError, "ground_zh: 升空"):
            frames.verify(self.run_dir)
        snapshot(self.run_dir, r, "ground_zh", port("ground_zh", True))
        air = port("air_en", True)
        air.rect(216, 236, 1, 4, (0, 0, 0))
        snapshot(self.run_dir, r, "air_en", air)
        with self.assertRaisesRegex(ValueError, "split cockpit"):
            frames.verify(self.run_dir)

    def test_height_descent_and_label(self):
        r = record(self.run_dir, "Starport", True)
        for name, source, changed in (("air_zh", "air_zh", False), ("descending", "landed", True),
                                      ("landed", "descending", True), ("ground_zh", "ground_en", True),
                                      ("relaunch", "ground_en", True)):
            with self.subTest(name=name):
                snapshot(self.run_dir, r, name, port(source, changed))
                with self.assertRaisesRegex(ValueError, name):
                    frames.verify(self.run_dir)
                snapshot(self.run_dir, r, name, port(name, True))
        mask = port("landed", True)
        mask.rect(183, 448, 3, 3, (255, 145, 70))
        snapshot(self.run_dir, r, "landed", mask)
        with self.assertRaisesRegex(ValueError, "residual exhaust"):
            frames.verify(self.run_dir)

    def test_order_input_and_reference(self):
        r = record(self.run_dir, "Starport", True)
        r["inputs"][0]["x"] = 324
        save(self.run_dir, r)
        with self.assertRaisesRegex(ValueError, "click"):
            frames.verify(self.run_dir)
        r["inputs"][0]["x"] = 108
        r["frames"]["landed"]["observedNs"] = 1
        save(self.run_dir, r)
        with self.assertRaisesRegex(ValueError, "time"):
            frames.verify(self.run_dir)
        r["frames"]["landed"]["observedNs"] = r["frames"]["landed"]["atNs"]
        save(self.run_dir, r)
        with self.assertRaisesRegex(ValueError, "original"):
            frames.verify(self.run_dir, self.run_dir)

    def test_initial_drift_never_hides_one_level_of_residual_exhaust(self):
        record(self.base, "Starport")
        r = record(self.run_dir, "Starport", True)
        first = port("ground_en", True)
        first.rgb[:] = first.rgb.translate(bytes.maketrans(b"\x00", b"\x01"))
        snapshot(self.run_dir, r, "ground_en", first)
        checked = frames.verify(self.run_dir, self.base)
        drift = checked["frames"]["ground_en"]["colorDrift"]
        self.assertEqual(drift["maxChannelDelta"], 1)
        self.assertEqual(drift["corroboratedSkyPairs"], 1)
        self.assertEqual(checked["comparison"]["initialColorDrift"]["run"], drift)
        self.assertNotIn("ground_en", checked["comparison"]["matched"])
        self.assertIn("landed", checked["comparison"]["matched"])
        landed = port("landed", True)
        landed.rect(183, 448, 1, 1, (1, 0, 0))
        snapshot(self.run_dir, r, "landed", landed)
        with self.assertRaisesRegex(ValueError, "landed: residual exhaust"):
            frames.verify(self.run_dir)

    def test_initial_drift_requires_independent_controls(self):
        r = record(self.run_dir, "Starport")
        first = port("ground_en", False)
        first.rect(183, 448, 1, 1, (1, 0, 0))
        snapshot(self.run_dir, r, "ground_en", first)
        with self.assertRaisesRegex(ValueError, "localized"):
            frames.verify(self.run_dir)
        # Both sides shift, but the colour transition under the nozzle
        # appears on only one side. A global tolerance would hide this.
        first.rgb[:] = first.rgb.translate(bytes.maketrans(b"\x00", b"\x01"))
        first.rect(183, 448, 1, 1, (2, 1, 1))
        # The same shifts at planet and pad edges cannot justify changing
        # a single flat pixel beneath the nozzle.
        first.rect(65, 256, 1, 1, (2, 1, 1))
        first.rect(305, 489, 1, 1, (2, 1, 1))
        snapshot(self.run_dir, r, "ground_en", first)
        with self.assertRaisesRegex(ValueError, "below nozzle"):
            frames.verify(self.run_dir)
        first.rect(15, 448, 1, 1, (2, 1, 1))
        snapshot(self.run_dir, r, "ground_en", first)
        with self.assertRaisesRegex(ValueError, "below nozzle"):
            frames.verify(self.run_dir)
        first.rect(400, 448, 1, 1, (2, 1, 1))
        first.rect(331, 441, 1, 1, (3, 0, 0))
        snapshot(self.run_dir, r, "ground_en", first)
        with self.assertRaisesRegex(ValueError, "exceeds RGB"):
            frames.verify(self.run_dir)

    def test_static_looking_replacement_does_not_match_trace(self):
        r = record(self.run_dir, "Starport")
        replacement = port("ground_en", False)
        replacement.rect(214, 417, 4, 3, (255, 136, 73))
        snapshot(self.run_dir, r, "ground_en", replacement)
        self.assertEqual(frames.verify(self.run_dir)["frames"]["ground_en"]["action"], "LAUNCH")
        shutil.copyfile(self.run_dir / "ground_en.ppm", self.run_dir / "landed.ppm")
        r["frames"]["landed"]["sha256"] = r["frames"]["ground_en"]["sha256"]
        (self.run_dir / "play.json").write_text(json.dumps(r), encoding="utf8")
        with self.assertRaisesRegex(ValueError, "trace mismatch at landed"):
            frames.verify(self.run_dir)

    def test_standalone_cli_and_invalid_ppm(self):
        record(self.base, "Starport")
        r = record(self.run_dir, "Starport", True)
        script = shutil.copy(HERE / "frames.py", self.run_dir.parent)
        cmd = [sys.executable, "-I", "-B", "-S", "-X", "utf8", script,
               "--run", self.run_dir, "--reference", self.base]

        def invoke(code):
            p = subprocess.run(cmd, cwd=self.run_dir.parent, capture_output=True, encoding="utf8")
            self.assertEqual(p.returncode, code, p.stderr + p.stdout)
            return json.loads(p.stdout)

        result = invoke(0)["result"]
        self.assertEqual(result["comparison"]["windowDeltaPx"]["air_en"], 15)
        path = self.run_dir / "air_en.ppm"
        raw = path.read_bytes()
        path.write_bytes(raw[:-1] + b"x")
        self.assertIn("digest", invoke(2)["error"]["reason"])
        path.write_bytes(raw[:-1])
        r["frames"]["air_en"]["sha256"] = sha256(raw[:-1]).hexdigest()
        save(self.run_dir, r)
        self.assertIn("PPM", invoke(2)["error"]["reason"])


if __name__ == "__main__":
    unittest.main()
