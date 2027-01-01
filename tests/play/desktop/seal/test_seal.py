"""Offline structural regression only. These synthetic fixtures cannot launch a game."""
from __future__ import annotations

import copy
from contextlib import contextmanager
import io
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
import zipfile

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parents[3] / "tools/cli/verify/seal")]
from fixtures import encode, fixtures, hash_of, write
import seal


def contents(path):
    return json.loads(Path(path).read_bytes())


@contextmanager
def changed(path, raw):
    path = Path(path)
    previous = path.read_bytes() if path.exists() else None
    times = path.stat() if previous is not None else None
    try:
        if raw is None:
            path.unlink()
        else:
            write(path, raw)
        yield
    finally:
        if previous is None:
            path.unlink()
        else:
            path.write_bytes(previous)
            os.utime(path, ns=(times.st_atime_ns, times.st_mtime_ns))


@unittest.skipUnless(sys.platform == "win32" and shutil.which("pwsh"), "needs Windows CNG and test-only PowerShell 7")
class Seals(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        location = tempfile.TemporaryDirectory(prefix="验证四套档案 ")
        cls.addClassCleanup(location.cleanup)
        cls.root = Path(location.name)
        cls.data = fixtures(cls.root)
        cls.receipt = cls.root / "封存"
        cls.input = cls.root / "inputs.json"
        cls.index_pin = write(cls.input, encode(cls.data))
        cls.args = ["--index", str(cls.input), "--pin", cls.index_pin]
        result = seal.main(["create", *cls.args, "--out", str(cls.receipt)])
        cls.result_pin = result["pin"]
        cls.output = ["--receipt", str(cls.receipt), "--receipt-pin", cls.result_pin]

    def setUp(self):
        self.config = copy.deepcopy(self.data)
        self.preview, self.pack = self.config["entries"][:2]

    def rejected(self, reason):
        path = self.root / "negative.json"
        current = write(path, encode(self.config))
        with self.assertRaisesRegex((ValueError, KeyError), reason):
            seal.collect(path, current)

    def test_three_modes_and_paths(self):
        before = (self.receipt / "receipt.json").read_bytes()
        local = seal.main(["verify", *self.args, *self.output])
        offline = seal.main(["check", "--archives", str(self.root / "archives"), *self.output])
        self.assertEqual(local["pin"], offline["pin"])
        self.assertTrue(local["checkedLiveInputs"])
        self.assertFalse(offline["checkedLiveInputs"])
        self.assertEqual(local["pictures"], 8)
        self.assertNotIn(b":\\", before)
        self.assertNotIn(b":/", before)
        self.assertNotIn(b"private", before)
        with self.assertRaisesRegex(ValueError, "new output"):
            seal.main(["create", *self.args, "--out", str(self.receipt)])
        self.assertEqual(before, (self.receipt / "receipt.json").read_bytes())

    def test_bad_pins_and_cross_profile(self):
        for name in ("trustPin", "sdkPin", "oraclePin", "actionsPin"):
            with self.subTest(name=name):
                self.config[name] = "0" * 64
                self.rejected("issuer|combination|changed")
                self.config[name] = self.data[name]
        self.preview["buildPin"] = self.pack["buildPin"]
        self.rejected("changed")

    def test_missing_and_duplicate(self):
        self.config["entries"].pop()
        self.rejected("four")
        self.config["entries"].append(self.preview)
        self.rejected("matrix")

    def test_changed_declaration_or_missing_business_then_recovery(self):
        root = Path(self.pack["install"])
        for name, data in (("declarations/application.json", b"{}"), ("business/Game.Business.dll", None),
                           ("business/manifest.sig", None), ("outside.cs", b"not part of the app")):
            with self.subTest(name=name), changed(root / name, data):
                self.rejected("installation differs")
            self.assertTrue(seal.main(["verify", *self.args, *self.output])["ok"])

    def test_linked_copy_not_an_installation(self):
        real = Path(self.preview["install"]) / "Nova.Desktop.dll"
        alias = self.root / "shared.dll"
        try:
            os.link(real, alias)
            self.rejected("independent regular")
        finally:
            alias.unlink(missing_ok=True)

    def test_mixed_archives_and_invalid_signature_even_when_rehashed(self):
        path = Path(self.pack["build"])
        original = contents(path)
        archive = path.parent / original["archive"]["file"]
        with zipfile.ZipFile(archive) as zipped:
            table = {name: zipped.read(name) for name in zipped.namelist()}
        for key, reason in (("business/manifest.sig", "invalid manifest signature"),
                            ("business/manifest.json", "invalid manifest signature"),
                            ("declarations/nova.project.json", "dependency closure"),
                            ("business/Game.Business.dll", "business A"), ("../outside", "invalid ZIP")):
            updated = table.copy()
            member = original["name"] + "/" + key
            if key.endswith("manifest.sig"):
                updated[member] = bytes(64)
            elif key.endswith("manifest.json"):
                updated[member] += b" "
            else:
                updated[member] = b"unexpected"
            data = io.BytesIO()
            with zipfile.ZipFile(data, "w") as pack:
                for k, v in updated.items():
                    pack.writestr(k, v)
            altered = copy.deepcopy(original)
            altered["archive"].update(pin=hash_of(data.getvalue()), bytes=len(data.getvalue()), files=len(updated))
            altered["files"][key] = hash_of(updated[member])
            self.pack["buildPin"] = hash_of(encode(altered))
            with self.subTest(key=key), changed(archive, data.getvalue()), changed(path, encode(altered)):
                self.rejected(reason)

    def test_changed_player_process_and_misleading_report(self):
        entry = self.pack
        for name, patch, expected in (
            ("arguments", lambda d: d["argv"].append("tool"), "zero-argument"),
            ("pid", lambda d: d.update(pid=99), "health record"),
            ("end", lambda d: d.update(endedUtc="2020-01-01T00:00:00Z"), "timeline"),
            ("probe", lambda d: d["observations"][0]["modulePins"].update({"coreclr.dll": "0" * 64}),
             "module mismatch"),
            ("other installation", lambda d: d.update(app=self.preview["install"]), "unrelated launch"),
            ("stale picture", lambda d: d["steps"][-1].update(sha256=d["steps"][0]["sha256"]), "visible change"),
            ("missing release", lambda d: d["steps"].pop(2), "missing real input"),
        ):
            capture = contents(entry["capture"])
            report = contents(entry["report"])
            patch(capture)
            report["cases"]["case"]["capturePin"] = hash_of(encode(capture))
            with self.subTest(name=name), changed(entry["capture"], encode(capture)), changed(entry["report"], encode(report)):
                self.rejected(expected)
        self.pack["report"] = self.preview["report"]
        self.rejected("successful report")

    def test_same_process_health_and_frame_required(self):
        root = Path(self.preview["capture"]).parent
        with changed(root / "health.json", b"{}"):
            self.rejected("health.json")
        with changed(root / "result.ppm", b"other"):
            self.rejected("result.ppm")
        with changed(root / "output/result.rgba", b"other"):
            self.rejected("result.rgba")
        self.preview["valid"] = "before"
        self.rejected("visible change")

    def test_mismatched_client_pixels_even_with_a_new_file_hash(self):
        folder = Path(self.preview["capture"]).parent
        frame_path = folder / "output/result.rgba"
        frame = b"\x09" * 16
        capture = contents(self.preview["capture"])
        report = contents(self.preview["report"])
        capture["frames"][1]["sha256"] = hash_of(frame)
        report["cases"]["case"]["capturePin"] = hash_of(encode(capture))
        with (changed(frame_path, frame), changed(self.preview["capture"], encode(capture)),
              changed(self.preview["report"], encode(report))):
            self.rejected("window differs")

    def test_source_and_criteria_must_match_even_with_refreshed_index(self):
        receipt = contents(self.preview["build"])
        receipt["inputs"]["Assets/q/1.png"] = "0" * 64
        self.preview["buildPin"] = hash_of(encode(receipt))
        with changed(self.preview["build"], encode(receipt)):
            self.rejected("source declarations")
        self.preview["buildPin"] = self.data["entries"][0]["buildPin"]
        report = contents(self.preview["report"])
        report["oracle"]["actions.json"] = "0" * 64
        with changed(self.preview["report"], encode(report)):
            self.rejected("successful report")
        self.preview["capturePin"] = "0" * 64
        self.rejected("changed")

    def test_verify_disallows_creating_evidence_in_the_app(self):
        destination = Path(self.preview["install"]) / "output"
        with self.assertRaisesRegex(ValueError, "do not modify"):
            seal.main(["create", *self.args, "--out", str(destination)])
        self.assertFalse(destination.exists())

    def test_approval_order(self):
        with self.assertRaisesRegex(ValueError, "in order"):
            seal.collect(self.input, self.index_pin, sealed="2020-01-01T00:00:00+00:00")

    def test_receipt_cannot_acquire_extra_members(self):
        with changed(self.receipt / "external.txt", b"not part of the record"):
            with self.assertRaisesRegex(ValueError, "altered receipt"):
                seal.main(["verify", *self.args, *self.output])
        with changed(self.receipt / "receipt.json", b"{}"):
            with self.assertRaisesRegex(ValueError, "changed"):
                seal.main(["check", "--archives", str(self.root / "archives"), *self.output])

    def test_duplicate_json_field(self):
        with self.assertRaisesRegex(ValueError, "duplicate JSON"):
            seal.parse(b'{"first":1,"first":2}')


if __name__ == "__main__":
    unittest.main()
