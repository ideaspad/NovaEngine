"""Check desktop resource selection at SDK resolution and matrix review, without compiling."""
from hashlib import sha256
from itertools import product
import json
from pathlib import Path
import tempfile
import unittest

from check_matrix import check_libraries
from nova_builder import platform_web as web, platform_windows as windows


TARGETS = ("windows", "web")
ROLES = ("resources", "world_resources")
BUILD_ID = "a" * 64


def archives(target, development, managed=False):
    # Order matches the imported targets emitted in each host's packages.txt.
    if target == "windows":
        order = ["graphics", "world_resources", "world", "resources", "runtime", "halo", "language"]
        if managed:
            order.append("coreclr")
        pattern = "nova_{}.lib"
    else:
        order = ["graphics", "language", "halo", "world_resources", "world", "resources", "runtime"]
        pattern = "libnova_{}.a"
    folders = dict.fromkeys(ROLES, "resources" if development else "resources/ship")
    folders.update(halo="ship", graphics="graphics/dev" if development else "graphics/ship")
    return {role: f"{folders.get(role, role)}/lib/{pattern.format(role)}" for role in order}


def hashes(sdk, links):
    return {name: sha256((sdk / name).read_bytes()).hexdigest() for name in links.values()}


def installed(sdk):
    return {"sdk/" + p.relative_to(sdk).as_posix(): sha256(p.read_bytes()).hexdigest()
            for p in sdk.rglob("*") if p.is_file()}


class DesktopResources(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()

    def sdk(self, target, split=True):
        sdk = self.root / (target + " SDK")
        for dev in (True, False):
            for role, name in archives(target, dev, managed=True).items():
                if not split and not dev and role in ROLES:
                    continue
                path = sdk / name
                path.parent.mkdir(parents=True, exist_ok=True)
                # WorldResources is allowed to be byte-identical across profiles.
                path.write_bytes((name if role in ("resources", "graphics") else role).encode())
                if target == "windows" and role != "world_resources":
                    package = "Nova" + {"coreclr": "CoreClr"}.get(role, role.title())
                    directory = path.parent / "cmake" / package
                    directory.mkdir(parents=True, exist_ok=True)
                    (directory / f"{package}Config.cmake").touch()
        manifest = sdk / "language/share/NovaLanguage/manifest.json"
        manifest.parent.mkdir(parents=True)
        metadata = dict(platform=target, callConvention="cdecl", buildId=BUILD_ID)
        manifest.write_text(json.dumps(metadata), "utf-8")
        return sdk

    def resolve(self, target, sdk, dev, links):
        selected = [sdk / name for name in links.values()]
        (self.root / "packages.txt").write_text("\n".join([BUILD_ID, *map(str, selected)]), "utf-8")
        if target == "web":
            return web._packages(sdk, self.root, {"buildId": BUILD_ID}, dev)
        _, expected = windows._package_paths(sdk, "coreclr" in links, dev)
        self.assertEqual(windows._verify_packages(sdk, self.root, expected), BUILD_ID)
        return hashes(sdk, links)

    def test_matching_profiles_and_languages(self):
        for target in TARGETS:
            sdk = self.sdk(target)
            for dev, managed in product((True, False), repeat=2):
                with self.subTest(target=target, development=dev, managed=managed):
                    links = archives(target, dev, managed)
                    libraries = hashes(sdk, links)
                    self.assertEqual(self.resolve(target, sdk, dev, links), libraries)
                    check_libraries(target, "development" if dev else "shipping",
                                    "managed" if managed else "native", libraries, installed(sdk))

    def test_windows_config_and_archives_select_same_prefix(self):
        sdk = self.sdk("windows")
        for dev, prefix in ((True, "resources"), (False, "resources/ship")):
            with self.subTest(development=dev):
                flags, paths = windows._package_paths(sdk, False, dev)
                expected = sdk / prefix / "lib/cmake/NovaResources"
                self.assertIn("-DNovaResources_DIR:PATH=" + expected.as_posix(), flags)
                self.assertEqual(paths, [sdk / name for name in archives("windows", dev).values()])

    def reject(self, target, sdk, dev, links):
        with self.subTest(check="builder"), self.assertRaises(ValueError):
            self.resolve(target, sdk, dev, links)
        with self.subTest(check="matrix"), self.assertRaises(ValueError):
            check_libraries(target, "development" if dev else "shipping", "native",
                            hashes(sdk, links), installed(sdk))

    def test_mixed_paths_rejected_even_when_every_digest_matches_its_file(self):
        for target in TARGETS:
            sdk = self.sdk(target)
            for dev, swapped in product((True, False), ((ROLES[0],), (ROLES[1],), ROLES)):
                with self.subTest(target=target, development=dev, swapped=swapped):
                    wrong = archives(target, dev)
                    other = archives(target, not dev)
                    wrong.update({role: other[role] for role in swapped})
                    self.reject(target, sdk, dev, wrong)

    def test_single_prefix_is_development_only(self):
        for target in TARGETS:
            sdk = self.sdk(target, split=False)
            with self.subTest(target=target):
                dev = archives(target, True)
                files = self.resolve(target, sdk, True, dev)
                check_libraries(target, "development", "native", files, installed(sdk))
                fallback = archives(target, False)
                fallback.update({role: dev[role] for role in ROLES})
                self.reject(target, sdk, False, fallback)

    def test_each_shipping_archive_is_required(self):
        for target in TARGETS:
            sdk = self.sdk(target)
            ship, dev = archives(target, False), archives(target, True)
            files = hashes(sdk, ship)
            for role in ROLES:
                path = sdk / ship[role]
                data = path.read_bytes()
                path.unlink()
                with self.subTest(target=target, missing=role, check="builder"), self.assertRaises(ValueError):
                    if target == "windows":
                        windows._package_paths(sdk, False, False)
                    else:
                        self.resolve(target, sdk, False, ship | {role: dev[role]})
                with self.subTest(target=target, missing=role, check="matrix"), self.assertRaises(ValueError):
                    check_libraries(target, "shipping", "native", files, installed(sdk))
                path.write_bytes(data)

    def test_shipping_requires_a_distinct_core_archive(self):
        for target in TARGETS:
            sdk = self.sdk(target)
            dev = sdk / archives(target, True)["resources"]
            ship = archives(target, False)
            archive = sdk / ship["resources"]
            original = archive.read_bytes()
            with self.subTest(target=target, error="repackaged development core"):
                archive.write_bytes(dev.read_bytes())
                self.reject(target, sdk, False, ship)
            with self.subTest(target=target, error="missing development reference"):
                archive.write_bytes(original)
                dev.unlink()
                self.reject(target, sdk, False, ship)


if __name__ == "__main__":
    unittest.main()
