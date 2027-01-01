"""Authoring command boundaries. The full build/run matrix lives in edit/authoring."""
from hashlib import sha256
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[4]
ENTRY = ROOT / "sdk/packaging/authoring/nova.py"


def module():
    spec = importlib.util.spec_from_file_location("nova_author", ENTRY)
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


nova = module()


class Arguments(unittest.TestCase):
    def test_reject_incomplete_duplicate_and_abbreviated_arguments(self):
        for argv in ("doctor --dotnet cli", "--install-pin A --install-pin B doctor",
                     "read --session s --key k --dotnet cli",
                     "open --dotnet a --project f --out p --dotnet b",
                     "export --project a --dotnet b --out c --out d",
                     "open --pro a --dotnet b --out c"):
            with self.subTest(args=argv), self.assertRaises(nova.Problem) as cm:
                nova.arguments(argv.split())
            self.assertEqual(cm.exception.code, "invalid_arguments")

    def test_editor_owns_request_arguments(self):
        for verb in nova.EDIT:
            rest = ["--project", "a b", "--request", "-", "--if-snapshot", "pin"]
            parsed = nova.arguments(["--install-pin", "1", verb, *rest])
            self.assertEqual((parsed.install_pin, parsed.extra), ("1", rest))

    def test_reject_existing_and_nested_destinations(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d).resolve()
            sdk, source, exe = root / "kit", root / "game", root / "net/dotnet.exe"
            with patch.object(nova, "ROOT", sdk):
                for name in ("build.json", "authoring.json", "nova.project.json", "session.json"):
                    marker = root / name
                    marker.touch()
                    with self.subTest(marker=name), self.assertRaisesRegex(nova.Problem, ".*"):
                        nova._destination(root / "new", source, exe)
                    marker.unlink()
                for path in (root, source / "work", sdk / "other", exe.parent / "pack"):
                    with self.subTest(path=path), self.assertRaises(nova.Problem) as cm:
                        nova._destination(path, source, exe)
                    self.assertEqual(cm.exception.code, "output_exists" if path == root else "output_overlap")
                out = root / "valid"
                self.assertEqual(nova._destination(out, source, exe), out)
                self.assertFalse(out.exists())


class Session(unittest.TestCase):
    def setUp(self):
        import_path = [str(ROOT / "tools" / x) for x in ("binding_generator", "asset_baker")]
        with patch.object(sys, "path", import_path + sys.path):
            import project_types
        self.types = project_types
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve()
        self.install = {"installPin": "d" * 64}
        self.project = self.root / "project"
        self.script = self.project / "Types/Drive.cs"
        self.dll = self.root / "client/SceneClient.dll"
        self.catalog = self.project / "types.json"
        for path in (self.script, self.dll, self.catalog, self.project / "Assets/ship.json"):
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(b"sample")
        self.manifest = self.root / "session.json"
        self.manifest.touch()
        self.record = dict(schema=nova.SCHEMA, profile="preview", files=nova._inputs(self.root, "preview"),
                           digest=project_types._hash(self.catalog), **self.install)
        self.seal()

    def seal(self):
        raw = json.dumps(self.record).encode()
        self.pin = sha256(raw).hexdigest()
        self.manifest.write_bytes(raw)

    def verify(self):
        return nova._check_session(self.root, self.pin, self.install)

    def rejection(self, code):
        with self.assertRaises((nova.Problem, self.types.Failure)) as cm:
            self.verify()
        self.assertEqual(cm.exception.code, code)

    def test_content_changes_do_not_rebuild_but_source_and_client_changes_do(self):
        self.assertEqual(self.verify(), self.record)
        (self.project / "Assets/ship.json").write_bytes(b"updated")
        self.assertEqual(self.verify(), self.record)
        for path, code in ((self.script, "rebuild_required"), (self.dll, "session_file_mismatch"),
                           (self.catalog, "catalog_digest_mismatch")):
            with self.subTest(path=path):
                path.write_bytes(b"other")
                self.rejection(code)
                path.write_bytes(b"sample")
                self.assertEqual(self.verify(), self.record)
        (self.script.parent / "New.cs").touch()
        self.rejection("rebuild_required")

    def test_journals_only_as_directories_for_preview(self):
        name = ".nova-edit-" + "1" * 64
        journal = self.root / name
        journal.touch()
        self.rejection("invalid_path")
        journal.unlink()
        journal.mkdir()
        self.assertEqual(self.verify(), self.record)
        journal.rename(self.root / (name + "0"))
        self.rejection("session_layout")

    def test_invalid_session_and_failed_replacement(self):
        self.manifest.write_bytes(b"other")
        self.rejection("session_pin_mismatch")
        self.record["installPin"] = "another"
        self.seal()
        self.rejection("session_mismatch")

    def test_delivery_is_sealed(self):
        delivery = self.root / "delivery"
        self.project.rename(delivery)
        self.record.update(profile="pack", files=nova._inputs(self.root, "pack"))
        self.seal()
        self.assertEqual(self.verify(), self.record)
        (delivery / "Assets/ship.json").unlink()
        self.rejection("session_file_mismatch")

    def test_child_requires_matching_success_identity(self):
        args = nova.arguments(["read", "--dotnet", sys.executable, "--session", str(self.root), "--pin", self.pin,
                               "--key", "demo:ship"])
        reply = dict(ok=True, profile="preview", key=args.key, catalog=self.record["digest"])
        for invalid, rc in (([], 0), ({}, 0), ({"ok": False}, 0), (reply, 2), (reply, 11),
                            (dict(reply, key="wrong"), 0), (dict(reply, profile="pack"), 0),
                            (dict(reply, catalog="wrong"), 0)):
            child = subprocess.CompletedProcess([], rc, stdout=json.dumps(invalid).encode())
            with self.subTest(reply=invalid, rc=rc), patch.object(subprocess, "run", return_value=child), \
                    self.assertRaises(nova.Problem):
                nova.read(args, self.install)
        for data, rc in ((reply, 0), ({"ok": False, "code": "bad_scene"}, 2)):
            child = subprocess.CompletedProcess([], rc, stdout=json.dumps(data).encode())
            with patch.object(subprocess, "run", return_value=child):
                self.assertEqual(nova.read(args, self.install), data)

    def test_recheck_after_child_exit(self):
        args = nova.arguments(["read", "--dotnet", sys.executable, "--session", str(self.root), "--pin", self.pin,
                               "--key", "demo:ship"])

        def changed(*_args, **_kwargs):
            self.script.write_bytes(b"edited")
            reply = dict(ok=True, profile="preview", key=args.key, catalog=self.record["digest"])
            return subprocess.CompletedProcess([], 0, stdout=json.dumps(reply).encode())

        with patch.object(subprocess, "run", side_effect=changed), self.assertRaises(self.types.Failure) as cm:
            nova.read(args, self.install)
        self.assertEqual(cm.exception.code, "rebuild_required")


if __name__ == "__main__":
    unittest.main()
