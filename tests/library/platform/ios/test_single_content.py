"""Real iOS content, packaging and verification with an offline Mach-O fixture."""
from hashlib import sha256
from pathlib import Path
import shutil
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]
sys.path[:0] = [str(ROOT / "tools/project_builder"), str(ROOT / "tests/library/assets")]
from nova_builder import platform as driver, platform_ios as ios
import startup_project
from test_ios_platform import _fake_arm64_macho, _make_info_plist
import verify_ipa


class SingleContentTest(unittest.TestCase):
    def test_one_texture_survives_ipa_and_receipt_checks_without_filler_packs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            startup_project.generators(root / "tools")
            startup_project.create_project(root / "project")
            for profile in ("shipping", "development"):
                cooked, pin = startup_project.cook_project(
                    root / "project", root / "tools", root / profile, "ios", profile)
                for language in ("native", "managed"):
                    with self.subTest(profile=profile, language=language):
                        self.check_package(root / (profile + language), cooked, pin, profile, language)

    def check_package(self, folder, cooked, pin, profile, language):
        app = folder / "app"
        shutil.copytree(cooked, app / "p")
        content = driver._pair(app / "p", pin, None, None, "ios", profile)
        self.assertEqual(set(content), {"p"})
        dev = profile == "development"
        managed = language == "managed"
        sdk = sha256(b"offline SDK fixture").hexdigest()
        inputs = dict(project={}, sources={}, tools={"backend": "metal"}, target="ios", language=language,
                      languageBuildId=sdk, profile=profile, abi=1 if dev else 3, content=content)
        build = sha256(driver._canonical(inputs)).hexdigest()
        bundle = folder / "stage/NovaGame.app"
        ios._stage_content(app, bundle)
        self.assertEqual(set(driver._files(bundle)), {"p/delivery.json", "p/catalog.json", "p/startup.pack"})
        markers = [build.encode(), pin.encode()]
        if managed:
            markers.append(b"Desktop.Game.Enter")
        (bundle / "NovaGame").write_bytes(_fake_arm64_macho(markers))
        (bundle / "Info.plist").write_bytes(_make_info_plist(build_id=build))
        ipa = app / "NovaGame.ipa"

        def package():
            ios._zip_ipa(bundle, ipa)
            receipt = dict(schema="nova.platform.app.v1", target="ios", profile=profile, language=language,
                           linked=True, entry=ipa.name, backend="metal", files=driver._files(app), content=content,
                           buildId=build, languageBuildId=sdk, sdkBuildId=sdk, inputs=inputs)
            return driver._publish(folder / "receipt.json", receipt)

        def inspect():
            return ios.check_ipa_archive(ipa, build_id=build, content_dir=app, development=dev, managed=managed)

        receipt_pin = package()
        self.assertEqual(inspect()["entryCount"], 5)
        self.assertEqual(driver.verify(package=folder, pin=receipt_pin)["buildId"], build)
        self.assertEqual(verify_ipa.verify_package(folder, receipt_pin)["package"]["contentLayout"], "p")

        # Even a fresh ZIP digest must not authorize an undeclared extra resource.
        (folder / "receipt.json").unlink()
        (bundle / "p/onDemand.pack").write_bytes(b"NPK1")
        stale = package()
        with self.assertRaisesRegex(ValueError, "unexpected IPA content"):
            inspect()
        with self.assertRaisesRegex(ValueError, "unexpected IPA asset"):
            driver.verify(package=folder, pin=stale)
        with self.assertRaisesRegex(verify_ipa.IosVerifyError, "unexpected embedded content"):
            verify_ipa.verify_package(folder, stale)
