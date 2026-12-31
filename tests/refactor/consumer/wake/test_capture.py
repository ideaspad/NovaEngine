"""Read the recorded test copy and its real hidden-window evidence without running binaries."""

from hashlib import sha256
import os
from pathlib import Path
import unittest

import graphics
import test_recovery as timing

base = timing.base
export = timing.export
replay = timing.replay


def recorded(kind):
    location = Path(os.environ[f"NOVA_REF_{kind}_ROOT"]).resolve()
    return location, base.pinned(location / "summary.json", os.environ[f"NOVA_REF_{kind}_PIN"])


def original_sources(trial):
    """Only the display adapter may differ from the actual source export."""
    expected = dict(trial)
    original = (export.GAME / "Display.cs").read_bytes()
    adapter = original.replace(b"class Display :", b"class WindowDisplay :").replace(
        b"internal Display(bool visible,", b"internal WindowDisplay(bool visible,")
    combined = adapter + b"\n" + (timing.HERE / "recovery.cs").read_bytes()
    base.require(trial["Display.cs"] == sha256(combined).hexdigest(), "wrong test display")
    expected["Display.cs"] = sha256(original).hexdigest()
    for path in export.GAME.iterdir():
        base.require(expected[path.name] == base.digest(path), "wrong game source: " + path.name)
    return expected


class Recorded(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root, cls.archive = recorded("WAKE")
        cls.app = cls.root / "scripted-window"

    def test_driver_and_outcomes(self):
        doc = self.archive
        self.assertTrue(base.matching(doc, task="RFFLOW-02-WAKE", schema=2, display="hidden-with-scripted-errors"))
        self.assertRegex(doc["pin"], r"^[a-f0-9]{64}$")
        self.assertRegex(doc["sdk"], r"^10\.[0-9]+\.[0-9]+$")
        self.assertEqual(doc["tools"], replay.tools() |
                         {key: base.digest(timing.HERE / key) for key in ("test_recovery.py", "recovery.cs")})
        for key in ("stdout", "stderr"):
            self.assertEqual(base.digest(self.root / ("cases." + key)), doc[key])
        self.assertEqual(timing.results((self.root / "cases.stdout").read_bytes()), doc["cases"])
        self.assertTrue(base.matching(doc["cases"]["late-f6"], grants=0, retries=1))
        self.assertTrue(base.matching(doc["cases"]["fresh-click"], grants=1, retries=1))

    def test_copy_uses_the_actual_game_and_installed_sdk(self):
        sources = replay.inputs(self.app)
        self.assertEqual(sources, self.archive["sources"])
        self.assertEqual(original_sources(sources).keys(), export.names())
        compiled = base.inventory(self.app / replay.BIN)
        self.assertEqual(compiled, self.archive["compiled"])
        self.assertEqual(compiled.keys(), replay.CLIENT | export.DLLS)
        for dependency in export.DLLS:
            self.assertEqual(compiled[dependency], sources["sdk/" + dependency])

    def test_real_messages_receipts_and_rgba(self):
        images = self.root / "graphics"
        self.assertEqual(self.archive["captures"], base.inventory(images))
        report = graphics.verify(images)
        self.assertEqual((report["cases"], report["inputs"], report["frames"]), (24, 61, 33))
        self.assertEqual(self.archive["captures"], base.inventory(images))


class SameBuild(unittest.TestCase):
    def test_original_game_and_the_source_export_match(self):
        _, case = recorded("WAKE")
        _, game = recorded("CODE")
        self.assertEqual(case["pin"], game["buildPin"])
        pristine = {key.removeprefix("StarlightCode/"): pin for key, pin in game["files"].items()
                    if key.startswith("StarlightCode/")}
        self.assertEqual(pristine, original_sources(case["sources"]))
        self.assertNotEqual(case["compiled"]["Counter.dll"], game["counter"]["play"])

    def _installed_files(self, case, files):
        for src, dst in (("project/", "project/"), ("sdk/", "app/")):
            for name, pin in case["sources"].items():
                if name.startswith(src):
                    self.assertEqual(pin, files[dst + name.removeprefix(src)])

    def test_portable_installed_game(self):
        _, case = recorded("WAKE")
        _, kit = recorded("KIT")
        self.assertEqual(case["pin"], kit["buildPin"])
        for profile in ("offline", "slim"):
            self._installed_files(case, kit[profile]["files"])

    def test_asset_exercise_and_window_use_identical_sources_and_frames(self):
        _, case = recorded("WAKE")
        _, opened = recorded("REOPEN")
        self.assertEqual(case["pin"], opened["buildPin"])
        self._installed_files(case, {name.removeprefix("StarlightShop/"): pin
                                    for name, pin in opened["files"].items() if name.startswith("StarlightShop/")})
        for shot, path in (("startup-1", "initial"), ("late-open-1", "initial"), ("late-f6-2", "restored")):
            self.assertEqual(case["captures"][shot + ".rgba"], opened["files"]["evidence/" + path + ".rgba"])
