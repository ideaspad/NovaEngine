"""Managed scene and host reference-pack regressions. No Apple runtime required."""
from pathlib import Path
import re
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_managed_refs as refs


class ManagedSceneTests(unittest.TestCase):
    def setUp(self):
        self.source = (refs.ROOT / "engine/modules/managed/ios/AppDelegate.cs").read_text("utf-8")

    def method(self, name, following):
        start = self.source.index(name)
        return self.source[start:self.source.index(following, start + len(name))]

    def ordered(self, text, *markers):
        start = 0
        for marker in markers:
            where = text.find(marker, start)
            self.assertGreaterEqual(where, start, marker)
            start = where + len(marker)

    def test_scene_uses_its_window_and_retains_lifecycle_roots(self):
        for name in ("AppDelegate", "NovaSceneDelegate", "NovaMetalView", "NovaMetalViewController"):
            self.assertIn(f"DynamicallyAccessedMemberTypes.All, typeof({name})", self.source)
        self.ordered(self.source, "class NovaSceneDelegate : UIWindowSceneDelegate", "void WillConnect(",
                     "new UIWindow(windowScene)", "Window.MakeKeyAndVisible()", "void WillResignActive(",
                     "void DidEnterBackground(", "void WillEnterForeground(", "void DidBecomeActive(",
                     "void DidDisconnect(UIScene scene) => Shutdown();", "_controller?.Shutdown();",
                     "Window = null;")
        self.assertIn("container.SafeAreaLayoutGuide", self.source)
        self.assertNotIn("UIScreen.MainScreen", self.source)

    def test_bundle_location_requires_startup_without_an_alternate_or_on_demand(self):
        lookup = self.method("private static bool HasRequiredPackages", "private static string ResolveContentRoot")
        for name in ("delivery.json", "catalog.json", "startup.pack"):
            self.assertIn(f'File.Exists(Path.Combine(slot, "{name}"))', lookup)
        self.assertIn('HasStartup(Path.Combine(root, "p"))', lookup)
        self.assertIn("!Directory.Exists(alternate) || HasStartup(alternate)", lookup)
        self.assertNotIn("onDemand.pack", lookup)

    def test_background_detaches_only_after_suspension_and_active_replaces_it(self):
        self.ordered(self.method("public void OnDidEnterBackground()", "public void OnWillEnterForeground()"),
                     "_visible = false;", "ClearActiveTouch()", "PauseDisplayLink()", "Sync(cancel: true);",
                     "SetAudioActive(false);", "DetachLayer();")
        self.ordered(self.method("private void DetachLayer()", "private bool ClearActiveTouch()"),
                     "RemoveFromSuperLayer()", "_metalLayer = null;", "if (!_visible || !_focused",
                     "_metalLayer = new CAMetalLayer()", "AddSublayer(_metalLayer)", "layer.Frame = _metalView.Bounds",
                     "layerChanged = nextLayer != _layerHandle", "Sync(lost: true, cancel: true);",
                     "Sync(cancel: cancelled || forceCancel);", "_focused && !lost", "sized ? _layerHandle : nint.Zero",
                     "_statePending = status == StatusPending")
        self.assertIn("UpdateLayoutAndSync(forceCancel: false);",
                      self.method("private void OnWindowBecomeKey(", "private NFloat DrawableScale()"))

    def test_warming_preserves_touch_and_session_can_stop_without_killing_process(self):
        self.ordered(self.method("private void OnDisplayLink(", "private static void RemoveObserver("),
                     "if (_statePending)", "Sync();", "return;", "NovaIosTick();", "if (status == StatusPending)",
                     "Sync();", "else if (status == StatusCancelled)", "ClearActiveTouch();", "Sync(cancel: true);")
        self.ordered(self.source, "new UILongPressGestureRecognizer(", "UIGestureRecognizerState.Began",
                     "Shutdown();", "NumberOfTouchesRequired = 3", "MinimumPressDuration = 1.5",
                     "RemoveGestureRecognizer(_finishSession)", "_displayLink.Invalidate()", "NovaIosStop()",
                     "DetachLayer()")

    def test_shipping_excludes_finish_gesture_and_keeps_lifecycle_and_signed_touch(self):
        shipping = re.sub(r"^#if NOVA_LIBRARY_DEVELOPMENT\s*\n.*?^#endif\b", "", self.source, flags=re.M | re.S)
        self.assertNotRegex(shipping, r"_finishSession|GestureRecognizer")
        self.ordered(shipping, "void DidDisconnect(UIScene scene) => Shutdown();", "_controller?.Shutdown();",
                     "Math.Floor((double)point * pixels / (double)extent)", "TryPixel(point.X, bounds.Width, _width",
                     "TryPixel(point.Y, bounds.Height, _height", "NovaIosInput(KindCapture, 1, x, y)",
                     "if (!TryMapTouchPoint(touch, out int x, out int y) ||", "NovaIosInput(KindUncapture, 1, x, y)",
                     "Sync(cancel: true);", "_displayLink.Invalidate()", "NovaIosStop()")

    def test_real_interruptions_and_stale_suspension_notifications_are_distinct(self):
        self.ordered(self.source, "AVAudioSessionCategory.Ambient", "session.SetActive(",
                     "AVAudioSessionInterruptionReason.AppWasSuspended", "return;", "InvokeOnMainThread(",
                     "private void ApplyInterruption(", "_interrupted = true;", "interrupted: true",
                     "AVAudioSessionInterruptionType.Ended", "SetAudioActive(true);")

    def test_reference_packages_are_pinned_before_reading_and_only_refs_are_copied(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            refs_dir = root / "refs"
            refs_dir.mkdir()
            pack = root / "test.nupkg"
            pack.write_bytes(b"invalid zip")
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                refs.unpack_refs(pack, refs.NET_PIN, refs_dir, "test", 10)
            with zipfile.ZipFile(pack, "w") as z:
                z.writestr("test.nuspec", "<package><metadata><id>Test</id><version>10.0.1</version>"
                           "</metadata></package>")
                for item in ("ref/net10.0/Test.dll", "ref/net10.0/../wrong.dll", "tools/unused.exe",
                             "lib/net10.0/Other.dll", "build/Test.targets", "ref/net11.0/New.dll"):
                    z.writestr(item, b"test")
            pin = refs.digest(pack)
            for identity, major in (("other", 10), ("test", 11)):
                with self.assertRaisesRegex(ValueError, "expected"):
                    refs.unpack_refs(pack, pin, refs_dir, identity, major)
            self.assertEqual(list(refs_dir.iterdir()), [])
            self.assertEqual(refs.unpack_refs(pack, pin, refs_dir, "test", 10)["references"], 1)
            self.assertEqual(list(refs_dir.iterdir()), [refs_dir / "Test.dll"])
            with self.assertRaises(FileExistsError):
                refs.unpack_refs(pack, pin, refs_dir, "test", 10)
            self.assertFalse((root / "wrong.dll").exists())


if __name__ == "__main__":
    unittest.main()
