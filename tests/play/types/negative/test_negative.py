"""Controls for the verifier. These checks do not replace the project build and C# run."""
import importlib.util
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest


spec = importlib.util.spec_from_file_location("project_negative", Path(__file__).with_name("run.py"))
qa = importlib.util.module_from_spec(spec)
spec.loader.exec_module(qa)


class DiagnosticTests(unittest.TestCase):
    def test_refusal_requires_exit_code_and_matching_error(self):
        issue = dict(code="unknown_type", reason="required type removed")
        result = json.dumps(dict(ok=False, error=issue))
        self.assertEqual(qa.response(result, 2, "unknown_type"), issue)
        for status, code in ((0, "unknown_type"), (1, "unknown_type"), (2, "catalog_failed"), (2, None)):
            with self.subTest(status=status, code=code), self.assertRaises(ValueError):
                qa.response(result, status, code)
        with self.assertRaises(ValueError):
            qa.response(json.dumps(dict(ok=True, error=issue)), 2, "unknown_type")

    def test_absent_class_points_to_the_exact_utf8_token(self):
        for game, (name, _, asset, _) in qa.GAMES.items():
            project = qa.PROJECTS / game
            offset = (project / asset).read_bytes().index(f'"{name}"'.encode())
            issue = dict(reason="unknown type", file=asset, offset=offset,
                         path=["children", 0, "components", 0, "type"])
            qa.verify_fault(issue, "absent", game, project)
            for change in (dict(offset=offset + 1), dict(file="nova.project.json"), dict(path=["type"])):
                with self.subTest(game=game, change=change), self.assertRaises(ValueError):
                    qa.verify_fault(issue | change, "absent", game, project)

    def test_unrelated_compiler_or_catalog_errors_are_not_evidence(self):
        for category, reason in (("factory", "missing scene factory"),
                                 ("constructor", "CS0310: 'Thruster' in Game.Types.cs"),
                                 ("conflict", "duplicate type GUID f211000000000001")):
            with self.subTest(category=category), self.assertRaises(ValueError):
                qa.verify_fault(dict(reason=reason), category, "Starfall", qa.PROJECTS / "Starfall")

    def test_same_guid_wrong_rights_must_fail_before_first_frame(self):
        failure = dict(ok=False, code="types_digest_mismatch", file="Game.Types.dll", path="/Catalog/Digest",
                       active=False, instance=None, items=[], generation=0, frame=0)
        qa.verify_mixed_client(failure, "Game.Types.dll")
        for change in (dict(file="Nova.Assets.dll"), dict(path="/declarations/sha256"), dict(instance=1),
                       dict(active=True), dict(generation=1), dict(frame=1), dict(items=[{}])):
            with self.subTest(change=change), self.assertRaises(ValueError):
                qa.verify_mixed_client(failure | change, "Game.Types.dll")

    def test_delivery_id_binds_the_installed_factory_to_the_verified_receipt(self):
        with TemporaryDirectory() as folder:
            build = Path(folder)
            app = build / "client"
            app.mkdir()
            (build / "bin").mkdir()
            factory = build / "bin/Game.Factory.dll"
            installed = app / factory.name
            factory.write_bytes(b"game")
            installed.write_bytes(factory.read_bytes())
            receipt = build / "build.json"
            receipt.write_bytes(json.dumps(dict(profile="pack", files={"bin/Game.Factory.dll": qa.digest(factory)}))
                                .encode())
            result = dict(out=str(build), profile="pack", pin=qa.digest(receipt))
            self.assertEqual(qa.factory_id(result, app), qa.digest(installed))
            self.assertNotEqual(qa.factory_id(result, app), result["pin"])
            for file in (factory, installed, receipt):
                original = file.read_bytes()
                file.write_bytes(original + b" ")
                with self.subTest(changed=file), self.assertRaises(ValueError):
                    qa.factory_id(result, app)
                file.write_bytes(original)


class SceneTests(unittest.TestCase):
    def setUp(self):
        self.view = dict(ok=True, active=True, catalog="expected", items=[
            dict(placement=key, node="9", component="11", typeGuid="f211000000000001", field="1",
                 file="Assets/ship.json", assetGuid="c211000000000002", value=40, dx=20, layers=[dict(value=15)])
            for key in ("17", "16")])

    def check(self, profile="preview"):
        qa.verify_scene(self.view, "Starfall", "expected", profile)

    def test_repaired_profile_must_match_file_identity(self):
        self.check()
        with self.assertRaises(ValueError):
            self.check("pack")
        for item in self.view["items"]:
            item["file"] = "assets/c211000000000002.json"
        self.check("pack")
        with self.assertRaises(ValueError):
            self.check()

    def test_stale_world_or_catalog_is_not_recovery(self):
        for change in (dict(active=False), dict(ok=False), dict(catalog="other")):
            with self.subTest(change=change), self.assertRaises(ValueError):
                qa.verify_scene(self.view | change, "Starfall", "expected", "preview")

    def test_recovery_requires_both_moving_components(self):
        first, second = self.view["items"]
        for change in (dict(placement="16"), dict(typeGuid="f222000000000001"), dict(dx=0), dict(value=15)):
            self.view["items"] = [first | change, second]
            with self.subTest(change=change), self.assertRaises(ValueError):
                self.check()


if __name__ == "__main__":
    unittest.main()
