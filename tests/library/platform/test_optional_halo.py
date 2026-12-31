"""Exercise sample-free platform exports, archive resolution and Web map checks."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import check_matrix
from nova_builder import platform, platform_ios, platform_web, platform_windows
from test_desktop_resources import archives, BUILD_ID, installed


ROOT = Path(__file__).resolve().parents[3]
MANIFEST = "language/share/NovaLanguage/manifest.json"


class OptionalHaloTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name).resolve()

    def test_generic_transport_exports_world_header_on_all_targets(self):
        for target in ("android", "windows", "web", "ios"):
            with self.subTest(target=target):
                root = self.root / target
                sdk = root / "sdk"
                language = (sdk / MANIFEST).parent
                subprocess.run([sys.executable, "-B", str(ROOT / "sdk/csharp/generate.py"),
                                "--no-halo", "--platform", target, "--build-id", BUILD_ID,
                                "--out", str(language)], check=True)
                self.assertFalse(platform._has_halo(json.loads((sdk / MANIFEST).read_bytes())))
                for name in ("Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs"):
                    (language / name).write_text("// " + name, encoding="utf-8")
                pin = platform._publish(root / "sdk.json", platform._files(sdk))
                kit = root / "kit"
                result = platform.export(sdk=sdk, sdk_pin=pin, target=target, out=kit)
                moved = kit.rename(root / "relocated kit")
                files = platform._read(moved / "kit.json", result["kit"])["files"]
                self.assertEqual(files["src/shared/world_objects.hpp"],
                                 platform._sha(ROOT / "templates/library/shared/world_objects.hpp"))
                if target in ("windows", "web"):
                    check_matrix.kit_input(moved, result["kit"])
                staged = root / "sources"
                staged.mkdir()
                platform._stage_managed_sdk(moved / "sdk", staged)
                self.assertEqual(set(platform._files(staged)),
                                 {"Nova.Language.cs", "Nova.Language.g.cs", "Nova.UI.cs", "Nova.Vfx.cs", "Nova.Spatial.cs"})
                sample = "ship/lib/nova_halo.lib" if target == "windows" else "ship/lib/libnova_halo.a"
                (sdk / sample).parent.mkdir(parents=True)
                (sdk / sample).write_bytes(b"obsolete archive")
                with self.assertRaisesRegex(ValueError, "Halo archive"):
                    platform._language(sdk, target, platform._files(sdk))

    def test_archive_resolution_rejects_a_link_against_the_other_profile(self):
        for target in ("windows", "web", "ios"):
            with self.subTest(target=target):
                sdk = self.root / target
                metadata = dict(platform=target, callConvention="cdecl", buildId=BUILD_ID,
                                functions={"Api": {"postCompletion": ["u32"]}})
                (sdk / MANIFEST).parent.mkdir(parents=True)
                (sdk / MANIFEST).write_text(json.dumps(metadata), encoding="utf-8")
                links = archives(target, True, managed=True)
                for role, name in links.items():
                    path = sdk / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(role.encode())
                    if target == "windows" and role not in ("halo", "world_resources"):
                        package = "Nova" + ("CoreClr" if role == "coreclr" else role.title())
                        directory = path.parent / "cmake" / package
                        directory.mkdir(parents=True)
                        (directory / f"{package}Config.cmake").touch()
                for sample in (False, True):
                    paths = [sdk / v for k, v in links.items() if sample or k != "halo"]
                    (self.root / "packages.txt").write_text("\n".join([BUILD_ID, *map(str, paths)]),
                                                            encoding="utf-8")

                    def resolve():
                        if target == "windows":
                            flags, selected = platform_windows._package_paths(sdk, True, True)
                            self.assertFalse(any("Halo" in option for option in flags))
                            platform_windows._verify_packages(sdk, self.root, selected)
                            return {p.relative_to(sdk).as_posix(): platform._sha(p) for p in selected}
                        module = platform_ios if target == "ios" else platform_web
                        return module._packages(sdk, self.root, metadata, True)

                    if sample:
                        error = "incompatible Windows language SDK" if target == "windows" else "link inputs"
                        with self.assertRaisesRegex(ValueError, error):
                            resolve()
                    else:
                        actual = resolve()
                        self.assertEqual(set(actual), set(links.values()) - {links["halo"]})
                        if target != "ios":
                            check_matrix.check_libraries(target, "development", "managed", actual,
                                                         installed(sdk), halo=False)

    def test_web_map_rejects_unexpected_sample_or_missing_world(self):
        linkmap = self.root / "nova.map"
        sample = " - a 10 libnova_halo.a(halo.o):(func)\n"
        symbols = "".join(f" - a 10 {name}\n" for name in
                          ("NovaWebStart", "NovaWebState", "NovaWebInput", "NovaWebTick", "NovaWebStop", "NovaLangBind"))
        core = "".join(f" - a 10 libnova_{name}.a(file.o):(func)\n" for name in
                       ("runtime", "language", "graphics", "resources", "world", "world_resources"))
        for managed in (False, True):
            game = core + symbols
            if managed:
                game += " - b 11 mono_wasm_invoke\n - c 12 nova_web_bridge.a(host.o):(func)\n"
            linkmap.write_text(game, encoding="utf-8")
            platform_web._link(linkmap, managed, halo=False)
            with self.assertRaises(ValueError):
                platform_web._link(linkmap, managed)
            for wrong in (game + sample, game.replace("libnova_world.a", "libother_world.a")):
                linkmap.write_text(wrong, encoding="utf-8")
                with self.assertRaises(ValueError):
                    platform_web._link(linkmap, managed, halo=False)

    def test_inconsistent_transport_rejected(self):
        for manifest in ({"functions": {"Api": {"haloCreate": []}}},
                         {"haloVersion": 1, "functions": {"Api": {"postCompletion": []}}},
                         {"functions": {}}):
            with self.assertRaises(ValueError):
                platform._has_halo(manifest)
