"""LBSHIP-02 native entry, scene packaging and negative offline contracts."""
from pathlib import Path
import plistlib
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_native_entry as entry
from nova_builder import platform, platform_ios as ios


class NativeEntryTests(unittest.TestCase):
    def test_kit_exports_only_one_native_main(self):
        source = entry.SOURCE.read_text(encoding="utf-8")
        cmake = entry.SOURCE.with_name("CMakeLists.txt").read_text(encoding="utf-8")
        self.assertEqual(dict(platform._templates("ios"))["src/ios/native_main.mm"], entry.SOURCE)
        entry.contracts(source, cmake)
        for before, after in (("UIApplicationMain(", "WrongMain("),
                              ("NovaIosStart(nullptr,", "NovaIosStart(callback,"),
                              ("safeAreaLayoutGuide", "layoutMarginsGuide"),
                              ("setVisible:NO focused:NO", "setVisible:YES focused:YES"),
                              ("NOVA_IOS_INPUT_UNCAPTURE", "NOVA_IOS_INPUT_RELEASE"),
                              ("NOVA_IOS_FLAG_CANCEL", "NOVA_IOS_FLAG_ACTIVE")):
            with self.subTest(before=before), self.assertRaises(ValueError):
                entry.contracts(source.replace(before, after), cmake)
        for invalid in (cmake.replace("native_main.mm", ""),
                        cmake.replace("STATIC ${common})", "STATIC ${common} native_main.mm)")):
            with self.assertRaisesRegex(ValueError, "exclusive"):
                entry.contracts(source, invalid)

    def test_disallow_synthetic_game_and_entry_definitions(self):
        self.assertIn("_UIApplicationMain", entry._synthetic_system({"_UIApplicationMain"}))
        for name in ("_main", "_NovaIosStart", "_NovaGameDraw", "_OBJC_CLASS_$_NovaSceneDelegate"):
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, "synthetic imports"):
                entry._synthetic_system({name})

    def test_scene_recovery_and_session_end_reject_broken_sequences(self):
        source = entry.SOURCE.read_text(encoding="utf-8")
        cmake = entry.SOURCE.with_name("CMakeLists.txt").read_text(encoding="utf-8")
        for before, after in (
            ("if (!visible || focused)", "if (focused)"),
            ("if (resized && _touch)", "if (!resized && _touch)"),
            ("[_metal removeFromSuperlayer]", ""),
            ("_metal = nil;", ""),
            ("NovaIosState(flags, nullptr, 0, 0)", "NovaIosState(flags, _metal, width, height)"),
            ("replacing = _started && !_metal", "replacing = _started"),
            ("[CAMetalLayer layer]", "self.layer"),
            ("[self.layer addSublayer:_metal]", ""),
            ("(__bridge void*)_metal", "(__bridge void*)self.layer"),
            ("NOVA_IOS_FLAG_LOST | NOVA_IOS_FLAG_CANCEL", "NOVA_IOS_FLAG_CANCEL"),
            ("NovaIosState(lost, layer, width, height)", "NovaIosState(lost, nullptr, 0, 0)"),
            ("_statePending = status == kPending", "_statePending = NO"),
            ("if (result == kPending)", "if (result == kCancelled)"),
            ("[self sync:NO]", "[self sync:YES]"),
            ("AVAudioSessionCategoryAmbient", "AVAudioSessionCategorySoloAmbient"),
            ("|| delayed", ""),
            ("[self setAudioActive:NO]", ""),
            ("#if NOVA_LIBRARY_DEVELOPMENT", "#ifdef NOVA_LIBRARY_DEVELOPMENT"),
            ("#if NOVA_LIBRARY_DEVELOPMENT", "#if 1"),
            ("[self.surface shutdown]", ""),
            ("NovaIosInput(kind, 1, x, y)", "NovaIosInput(kind, 1, 0, 0)"),
            ("Pixel(point.y, size.height, _height, y)", "Pixel(point.x, size.height, _height, y)"),
            ("finish.numberOfTouchesRequired = 3;", "finish.numberOfTouchesRequired = 1;"),
            ("finish.minimumPressDuration = 1.5;", "finish.minimumPressDuration = 0.5;"),
            ("[surface addGestureRecognizer:finish]", ""),
            ("UIGestureRecognizerStateBegan", "UIGestureRecognizerStateEnded"),
            ("while (NovaIosStop() == kPending)", "if (NovaIosStop() == kPending)"),
            ("[self shutdown];", "[self shutdown]; exit(0);"),
        ):
            with self.subTest(before=before):
                self.assertIn(before, source)
                with self.assertRaises(ValueError):
                    entry.contracts(source.replace(before, after), cmake)

    def test_managed_and_native_scene_registration_matches_the_bundle(self):
        files = dict(platform._templates("ios"))
        native = files["src/ios/native_main.mm"].read_text(encoding="utf-8")
        managed = files["src/managed/AppDelegate.cs"].read_text(encoding="utf-8")
        roles = ios._scene_manifest()["UISceneConfigurations"]
        name = roles["UIWindowSceneSessionRoleApplication"][0]["UISceneDelegateClassName"]
        self.assertIn(f"@interface {name} : UIResponder <UIWindowSceneDelegate>", native)
        self.assertIn(f'[Register("{name}")]', managed)
        self.assertIn(f"DynamicallyAccessedMemberTypes.All, typeof({name})", managed)
        self.assertIn("UIApplication.Main(", managed)

    def test_scene_configuration_on_all_plist_routes(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for managed in (False, True):
                work = root / str(managed)
                work.mkdir()
                options = dict(build_id="d" * 64, bundle_id=ios.DEFAULT_BUNDLE_ID, app_version="1.0",
                               build_number="1", development=True, managed=managed)
                for route in ("fallback", "template", "configured"):
                    with self.subTest(managed=managed, route=route):
                        src = work if route == "fallback" else entry.SOURCE.parents[1]
                        raw = ios._render_info_plist(src, work, **options)
                        info = plistlib.loads(raw)
                        ios._check_scene_manifest(info)
                        self.assertEqual(info["NovaBuildId"], options["build_id"])
                        scene = info.pop("UIApplicationSceneManifest")
                        self.assertIs(scene["UIApplicationSupportsMultipleScenes"], False)
                        if route == "template":
                            (work / "Info.plist").write_bytes(plistlib.dumps(info))
                        with self.assertRaisesRegex(ValueError, "single iOS scene"):
                            ios._check_scene_manifest(info)
                        info["UIApplicationSceneManifest"] = scene
                        configs = scene["UISceneConfigurations"]["UIWindowSceneSessionRoleApplication"]
                        configs[0]["UISceneDelegateClassName"] = "AppDelegate"
                        with self.assertRaisesRegex(ValueError, "NovaSceneDelegate"):
                            ios._check_scene_manifest(info)
                        scene["UIApplicationSupportsMultipleScenes"] = True
                        with self.assertRaisesRegex(ValueError, "single iOS scene"):
                            ios._check_scene_manifest(info)

    def test_archive_and_final_entry_counts(self):
        def scan(managed, count, executable=False):
            syms = "".join(f"00002000 T _{s}\n" for s in ios.REQUIRED_IOS_SYMBOLS)
            syms += "00004000 T _main\n" * count
            with mock.patch.object(ios, "_invoke", side_effect=[syms, "NovaGame:\n"]):
                return ios._check_host_symbols(Path("nm"), Path("otool"), Path("fixture"),
                                               is_executable=executable, managed=managed, development=False,
                                               work=Path(), env={})

        scan(True, 0)
        scan(False, 1)
        scan(False, 1, True)
        for managed, count, exe in ((True, 1, False), (False, 0, False), (False, 2, False), (False, 0, True)):
            with self.subTest(managed=managed, count=count, exe=exe), self.assertRaisesRegex(ValueError, "main"):
                scan(managed, count, exe)

    def test_native_linker_loads_static_host_and_apple_frameworks(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder) / "SDK,中文 目录"
            root.mkdir()
            archive = root / "libnova_ios_host.a"
            tools = {"tools": {"clang++": "clang++"}, "sdkPath": root}

            def invoke(work, env, label, args, **options):
                self.assertEqual(label, "link-native-ios")
                pos = args.index("-map")
                self.assertEqual(args[pos - 1:pos + 3],
                                 ["-Xlinker", "-map", "-Xlinker", str(root / "nova_ios_host.map")])
                self.assertEqual(args[args.index("-Wl,-force_load") + 1], str(archive))
                self.assertEqual(args[args.index("-target") + 1], "arm64-apple-ios15.0")
                frameworks = {args[i + 1] for i, arg in enumerate(args) if arg == "-framework"}
                self.assertTrue({"UIKit", "Metal", "QuartzCore", "CoreGraphics", "AVFAudio"} <= frameworks)
                (root / "NovaGame").touch()
                (root / "nova_ios_host.map").write_text("_main")

            with mock.patch.object(ios, "_invoke", side_effect=invoke) as link:
                ios._link_native_executable(root, archive, [], tools, True, root, {})
                link.assert_called_once()


if __name__ == "__main__":
    unittest.main()
