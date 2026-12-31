"""No-device tests. All files are fabricated inside one disposable directory per test."""
import contextlib
import copy
import hashlib
import io
import json
from pathlib import Path
import stat
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

if __package__:
    from . import transfer
else:
    import transfer


def sha(data):
    return hashlib.sha256(data).hexdigest()


def encode(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":")).encode()


class TransferTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())).resolve()
        self.prepare("host")

    def prepare(self, mode):
        # These are synthetic bytes. No business DLLs or signing credentials are required.
        self.mode = mode
        self.folder = self.root / mode / "Candidates"
        self.plan = self.folder.parent / "expected.json"
        self.folder.mkdir(parents=True)
        mac = mode == "mac"
        modules = {"A": sha(b"release A"), "B": sha(b"release B")}
        fields = dict(format="nova-reward/1", app="reward", entry="Business.Reward",
                      requiredFields="points:int32", target="ios-arm64" if mac else "win-x64",
                      host=sha(b"host"), binding=sha(b"binding"), content=sha(b"scores"),
                      runtime="11.0.1", eligibility=sha(b"private dependency"), module=modules["B"])
        for group in ("Trial", "B", "BadSignature", "Missing"):
            directory = self.folder / group
            directory.mkdir()
            version = "Trial" if group == "Trial" else "B"
            marker = {"Trial": 1, "B": 2, "Missing": 2, "BadSignature": 0}[group]
            (directory / "manifest.json").write_bytes(encode(fields | {"version": version}))
            (directory / "manifest.sig").write_bytes(bytes([marker]) * 64)
            (directory / "Rule.dll").write_bytes(b"release B")
            if group != "Missing":
                (directory / "Eligibility.dll").write_bytes(b"private dependency")
        packages = {name: sha(data) for name, data in self.snapshot().items()}
        self.expected = {key: fields[key] for key in ("target", "runtime", "host", "binding", "content")}
        self.expected.update(mode=mode, app="org.test.probe" if mac else "host", signed=mac,
                             sdkBuildId=sha(b"sdk"), modules=modules, packages=packages,
                             manifests={name: packages[name + "/manifest.json"] for name in ("Trial", "B")})
        self.plan.write_bytes(encode(self.expected))
        self.pin = sha(self.plan.read_bytes())

    def snapshot(self):
        return {f.relative_to(self.folder).as_posix(): f.read_bytes()
                for f in self.folder.rglob("*") if f.is_file()}

    def check(self):
        return transfer.verify(self.plan, self.pin, self.folder, self.mode)

    def reject_plan(self, change, error):
        other = self.root / "other.json"
        other.write_bytes(encode(change))
        with self.assertRaisesRegex(transfer.TransferError, error):
            transfer.verify(other, sha(other.read_bytes()), self.folder, self.mode)

    def test_host_and_synthetic_mac_never_become_device_evidence(self):
        for mode in ("host", "mac"):
            if mode == "mac":
                self.prepare(mode)
            before = self.snapshot()
            report = self.check()
            self.assertEqual(self.snapshot(), before)
            self.assertEqual(report["status"], "matched_files_offline_only")
            self.assertEqual(report["fileCount"], 15)
            self.assertEqual(report["packages"], self.expected["packages"])
            self.assertEqual(report["deviceExecution"], "not_run")
            self.assertEqual(report["interpreterExecution"], "not_run")
            self.assertIs(report["distributionApproved"], False)
            self.assertIs(report["signatureVerified"], False)
            for wrong in ("iPhone", "iPad", "mac" if mode == "host" else "host"):
                with self.assertRaises(transfer.TransferError):
                    transfer.verify(self.plan, self.pin, self.folder, wrong)

    def test_omission_and_recovery_for_every_file(self):
        for name, data in self.snapshot().items():
            with self.subTest(name=name):
                file = self.folder / name
                file.unlink()
                with self.assertRaisesRegex(transfer.TransferError, "missing " + file.name):
                    self.check()
                self.assertFalse(file.exists())
                file.write_bytes(data)
                self.assertEqual(self.check()["planPin"], self.pin)

    def test_same_length_substitution_and_recovery_for_every_file(self):
        for name, data in self.snapshot().items():
            with self.subTest(name=name):
                file = self.folder / name
                file.write_bytes(bytes([data[0] ^ 1]) + data[1:])
                with self.assertRaisesRegex(transfer.TransferError, name + ": digest mismatch"):
                    self.check()
                file.write_bytes(data)
                self.assertEqual(self.check()["packages"][name], sha(data))

    def test_wrong_depth_case_directory_and_hidden_extras(self):
        with self.assertRaisesRegex(transfer.TransferError, "exact Candidates"):
            transfer.verify(self.plan, self.pin, self.folder.parent, "host")
        for extra in ("Candidates", "B/empty", "trial-copy"):
            directory = self.folder / extra
            directory.mkdir()
            with self.assertRaisesRegex(transfer.TransferError, "unexpected"):
                self.check()
            directory.rmdir()
        for extra in (".DS_Store", "Trial/notes", "Missing/Eligibility.dll"):
            file = self.folder / extra
            file.write_bytes(b"extra")
            with self.assertRaisesRegex(transfer.TransferError, "unexpected"):
                self.check()
            file.unlink()
        path = self.folder / "Trial/Rule.dll"
        old = path.read_bytes()
        path.unlink()
        path.mkdir()
        with self.assertRaisesRegex(transfer.TransferError, "standalone file"):
            self.check()
        path.rmdir()
        lower = path.with_name("rule.dll")
        lower.write_bytes(old)
        with self.assertRaisesRegex(transfer.TransferError, "missing Rule.dll"):
            self.check()
        lower.unlink()
        path.write_bytes(old)
        self.check()

    def test_pins_must_be_independent_and_complete(self):
        for bad in ("", self.pin.upper(), self.pin[:12], "0" * 64):
            with self.assertRaises(transfer.TransferError):
                transfer.verify(self.plan, bad, self.folder, self.mode)
        bad = copy.deepcopy(self.expected)
        del bad["packages"]["Trial/Eligibility.dll"]
        self.reject_plan(bad, "unexpected plan packages")
        bad["packages"]["../Eligibility.dll"] = "0" * 64
        self.reject_plan(bad, "unexpected plan packages")
        self.reject_plan(self.expected | {"sdkBuildId": "invalid"}, "invalid identity")
        self.reject_plan(self.expected | {"modules": {"A": "0" * 64, "B": "0" * 64}}, "collide")
        self.reject_plan(self.expected | {"deviceExecution": "passed"}, "unexpected plan fields")
        self.plan.write_bytes(encode(self.expected) + b"\n")
        with self.assertRaisesRegex(transfer.TransferError, "pin mismatch"):
            self.check()
        self.plan.write_bytes(encode(self.expected))
        self.check()

    def test_same_bytes_with_relabelled_plan_are_not_an_ios_build(self):
        self.reject_plan(self.expected | {"target": "ios-arm64"}, "Windows")
        self.reject_plan(self.expected | {"signed": 0}, "Windows")
        self.mode = "mac"
        forged = self.expected | dict(mode="mac", signed=True, app="org.test.probe", target="ios-arm64")
        self.reject_plan(forged, "manifest does not match")
        self.prepare("mac")
        for flag in (False, 1, "true"):
            self.reject_plan(self.expected | {"signed": flag}, "signed iOS plan required")
        self.reject_plan(self.expected | {"app": "host"}, "bundle ID")
        self.reject_plan(self.expected | {"runtime": "11.2.0"}, "runtime")
        self.reject_plan(self.expected | {"runtime": "11.0.2"}, "manifest does not match")

    def test_fixture_roles_hold_even_if_bad_data_rehashed(self):
        for name, wrong, error in (
            ("BadSignature/manifest.sig", b"x" * 64, "unexpected signature fixture"),
            ("Trial/manifest.sig", bytes([2]) * 64, "wrong signature fixtures"),
            ("Missing/manifest.sig", b"x" * 64, "wrong signature fixtures"),
            ("Trial/Eligibility.dll", b"other dependency", "wrong dependency"),
            ("B/Rule.dll", b"other module", "wrong rule"),
        ):
            path = self.folder / name
            original = path.read_bytes()
            path.write_bytes(wrong)
            expected = copy.deepcopy(self.expected)
            expected["packages"][name] = sha(wrong)
            self.reject_plan(expected, error)
            path.write_bytes(original)
        self.check()

    def test_invalid_json_duplicate_keys_and_relabelled_manifests(self):
        for raw in (b'{"a":1,"a":2}', b"[]", b"\xff"):
            self.plan.write_bytes(raw)
            with self.assertRaises(transfer.TransferError):
                transfer.verify(self.plan, sha(raw), self.folder, self.mode)
        self.plan.write_bytes(encode(self.expected))
        path = self.folder / "Trial/manifest.json"
        original = path.read_bytes()
        for wrong in (b'{"version":"Trial",' + original[1:],
                      original.replace(b"points:int32", b"points:int64"),
                      original.replace(b"Trial", b"B")):
            path.write_bytes(wrong)
            changed = copy.deepcopy(self.expected)
            changed["manifests"]["Trial"] = changed["packages"]["Trial/manifest.json"] = sha(wrong)
            self.reject_plan(changed, "duplicate|does not match|collide")
        path.write_bytes(original)
        self.check()

    def test_reparse_points_and_multiple_links_fail_closed(self):
        original = Path.lstat
        for target in (self.plan, self.folder, self.folder / "B", self.folder / "Trial/Rule.dll"):
            def lstat(path):
                if path == target:
                    return SimpleNamespace(st_mode=stat.S_IFREG, st_file_attributes=stat.FILE_ATTRIBUTE_REPARSE_POINT)
                return original(path)
            with patch.object(Path, "lstat", lstat), self.assertRaisesRegex(transfer.TransferError, "reparse"):
                self.check()
        copy = self.root / "outside.dat"
        copy.hardlink_to(self.folder / "B/Rule.dll")
        with self.assertRaisesRegex(transfer.TransferError, "standalone"):
            self.check()
        copy.unlink()
        self.check()

    def test_in_place_change_during_read_fails(self):
        first = self.folder / "B/Rule.dll"
        before = first.read_bytes()
        read = transfer._read

        def changed(path, label, limit):
            if label == "Trial/manifest.sig":
                first.write_bytes(b"replacement")
            return read(path, label, limit)

        with patch.object(transfer, "_read", changed), self.assertRaisesRegex(transfer.TransferError, "changed"):
            self.check()
        first.write_bytes(before)
        self.check()

    def test_cli_reports_only_matches_and_never_repairs_the_source(self):
        args = ["--mode", "host", "--plan", str(self.plan), self.pin, "--candidates", str(self.folder)]
        file = self.folder / "Trial/Eligibility.dll"
        saved = file.read_bytes()
        file.unlink()
        with contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(transfer.main(args), 1)
            self.assertFalse(out.getvalue())
            self.assertIn("Trial: missing Eligibility.dll", err.getvalue())
        self.assertFalse(file.exists())
        file.write_bytes(saved)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertEqual(transfer.main(args), 0)
            self.assertEqual(json.loads(out.getvalue()), self.check())


if __name__ == "__main__":
    unittest.main()
