"""Source kit controls and opt-in readback tests for --replay code."""
import copy
from hashlib import sha256
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import zipfile

import replay


def fake_sessions():
    dlls = {k: sha256(k.encode()).hexdigest() for k in replay.export.DLLS}
    sources = {"sdk/" + k: v for k, v in dlls.items()}
    files = dlls | {k: "a" for k in replay.CLIENT}
    generated = {}
    for i, name in enumerate(replay.NAMES):
        counter = {"gated": "b", "sequence": "c"}.get(name, "a")
        generated[name] = dict(sources=sources.copy(), binary=files | {"Counter.dll": counter},
                               build=None if name == "play-b" else replay.BUILD,
                               times={k: 100 if i == 0 else 100 * i for k in files})
    return generated


class Controls(unittest.TestCase):
    def test_require_the_same_unmodified_dependencies_and_restored_application(self):
        original = fake_sessions()
        replay.check_sessions(original)
        for stage, name, value in (("play", "Counter.dll", "another-client"),
                                   ("sequence", "Counter.dll", "b"),
                                   ("gated", "Counter.dll", "a"),
                                   ("play-b", "Counter.deps.json", "other"),
                                   ("restored", "Counter.runtimeconfig.json", "different"),
                                   ("sequence", "Nova.Scene.dll", "not-from-sdk"),
                                   ("play", "extra.dll", "unexpected")):
            trial = copy.deepcopy(original)
            trial[stage]["binary"][name] = value
            with self.subTest(stage=stage, path=name), self.assertRaises(ValueError):
                replay.check_sessions(trial)

    def test_reject_touch_or_rebuild_even_if_file_contents_match(self):
        for fault in ("time", "missing", "rebuilt", "unexpected"):
            trial = fake_sessions()
            state = trial["play-b"]
            if fault == "time":
                state["times"]["Counter.dll"] += 1
            if fault == "missing":
                del state["times"]["Nova.Scene.dll"]
            if fault == "rebuilt":
                state["build"] = replay.BUILD
            if fault == "unexpected":
                trial["gated"]["build"] = None
            with self.subTest(fault=fault), self.assertRaises(ValueError):
                replay.check_sessions(trial)

    def test_check_files_before_extraction(self):
        with tempfile.TemporaryDirectory() as tmp, patch.object(replay.export, "names", return_value={"Shop.cs"}):
            archive = Path(tmp) / "StarlightCode.zip"
            digest = sha256(b"source").hexdigest()
            for fault in ("", "content", "extra", "name", "pin"):
                with zipfile.ZipFile(archive, "w") as package:
                    package.writestr("StarlightCode/Shop.cs", b"other" if fault == "content" else b"source")
                    if fault == "extra":
                        package.writestr("StarlightCode/Counter.dll", b"extra")
                proof = dict(schema=1, task="RFFLOW-01-CS", archive=archive.name,
                             bytes=archive.stat().st_size, sha256=replay.base.digest(archive),
                             files={"Shop.cs": digest})
                if fault == "name":
                    proof["files"] = {"unapproved": digest}
                if fault == "pin":
                    proof["sha256"] = "0" * 64
                if not fault:
                    replay.checked_zip(archive, proof)
                    continue
                with self.subTest(fault=fault), self.assertRaises(ValueError):
                    replay.checked_zip(archive, proof)


class SameInstallation(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        root = Path(os.environ["NOVA_REF_CODE_ROOT"]).resolve()
        cls.report = replay.base.pinned(root / "summary.json", os.environ["NOVA_REF_CODE_PIN"])

    def related(self, name):
        key = "NOVA_REF_" + name
        other = replay.base.pinned(Path(os.environ[key + "_ROOT"]) / "summary.json", os.environ[key + "_PIN"])
        self.assertEqual(self.report["buildPin"], other["buildPin"])
        return other

    def test_playable_uses_the_same_13_dependencies_and_11_assets(self):
        other = self.related("KIT")
        for profile in ("offline", "slim"):
            files = other[profile]["files"]
            for name in sorted(replay.export.DLLS):
                self.assertEqual(files["app/" + name], self.report["files"]["StarlightCode/sdk/" + name])
            for name in sorted(replay.base.PROJECT):
                key = "project/" + name
                self.assertEqual(files[key], self.report["files"]["StarlightCode/" + key])

    def test_rebuilt_source_and_byte_preserving_game_captures(self):
        original = self.related("FLOW")
        for directory in ("play", "play-b"):
            for name in replay.base.PLAY_FRAMES:
                key = f"{directory}/evidence/{name}.rgba"
                self.assertEqual(original["files"][key], self.report["files"][key])

class Recorded(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.root = Path(os.environ["NOVA_REF_CODE_ROOT"]).resolve()
        cls.pin = os.environ["NOVA_REF_CODE_PIN"]

    def test_original_asset_only_rule_order_and_restored(self):
        result = replay.verify(self.root, self.pin)
        self.assertEqual(set(result["counter"]), set(replay.NAMES))
        self.assertEqual(len(set(result["counter"].values())), 3)

    def test_missing_kit_or_false_start_order_is_rejected(self):
        # Change only the values returned to our audit. Never edit the original.
        data = replay.base.pinned(self.root / "summary.json", self.pin)
        with self.assertRaisesRegex(ValueError, "wrong pin"):
            replay.audit(self.root, "0" * 64)
        decode = replay.base.decode
        for field in ("cwd", "argv", "startedNs"):
            def edited(raw):
                doc = decode(raw)
                if "argv" in doc and "frequency" in doc and "startedNs" in doc:
                    doc[field] = {"cwd": "C:/other", "argv": [], "startedNs": 0}[field]
                return doc
            with self.subTest(change=field), patch.object(replay.base, "decode", side_effect=edited), \
                    self.assertRaisesRegex(ValueError, "unexpected command|process overlap"):
                replay.audit(self.root, data["kitPin"])
