// Host-only callbacks for the production Android Activity. No Android runtime is loaded.
using System;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Android.Views;
using Nova.AndroidHost;

namespace Nova.Language { public struct NovaLangGame { } }
namespace Desktop
{
    public static unsafe class Game
    {
        [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
        public static uint Enter(nint entry, Nova.Language.NovaLangGame* game) => 0;
    }
}
namespace Java.Lang
{
    public class Object { }
    public class Exception : System.Exception { }
}
namespace Android.Content.PM
{
    public enum LaunchMode { SingleTask }
    public enum ScreenOrientation { Unspecified, SensorPortrait, SensorLandscape }
    public enum ConfigChanges { Orientation = 1, ScreenSize = 2, ScreenLayout = 4, KeyboardHidden = 8 }
}
namespace Android.Content.Res
{
    public class AssetManager
    {
        public Stream Open(string path) => MockHost.NoAssets ? throw new IOException(path) : new MemoryStream();
    }
}
namespace Android.Runtime { public static class JNIEnv { public static nint Handle => 1; } }
namespace Android.Graphics
{
    public enum Format { }
    public class Rect { public int Width() => 640; public int Height() => 480; }
}
namespace Android.OS { public class Bundle { } }
namespace Android.Util
{
    public static class Log
    {
        public static void Error(string tag, string message) => Console.WriteLine(message);
        public static void Info(string tag, string message) => Console.WriteLine(message);
    }
}
namespace Android.App
{
    public class ActivityAttribute : Attribute
    {
        public string Name = "";
        public string Theme = "";
        public Content.PM.ScreenOrientation ScreenOrientation;
        public bool MainLauncher, Exported;
        public Content.PM.LaunchMode LaunchMode;
        public Content.PM.ConfigChanges ConfigurationChanges;
    }
    public class Activity
    {
        public Window Window { get; } = new();
        public string AbsolutePath => Environment.CurrentDirectory;
        public Activity FilesDir => this;
        public Content.Res.AssetManager Assets { get; } = new();
        public int Finishes { get; private set; }
        public void Finish() => Finishes++;
        public void SetContentView(SurfaceView view) { }
        protected virtual void OnCreate(OS.Bundle? state) { }
        protected virtual void OnResume() { }
        protected virtual void OnPause() { }
        protected virtual void OnDestroy() { }
        public virtual void OnWindowFocusChanged(bool focus) { }
        public bool Intercept { get; set; }
        public virtual bool DispatchTouchEvent(MotionEvent? e) => Intercept || OnTouchEvent(e);
        public virtual bool OnTouchEvent(MotionEvent? e) => false;
        public void Create() { OnCreate(null); OnResume(); OnWindowFocusChanged(true); }
        public void Destroy() { OnPause(); OnDestroy(); }
    }
}
namespace Android.Views
{
    public enum WindowInsetsControllerBehavior { ShowTransientBarsBySwipe = 2 }
    public enum SystemUiFlags { Fullscreen = 1, HideNavigation = 2, ImmersiveSticky = 4 }
    public static class WindowInsets
    {
        public static class Type { public static int SystemBars() => 7; }
    }
    public class Window
    {
        public Window DecorView => this;
        public Window InsetsController => this;
        public SystemUiFlags SystemUiFlags;
        public int SystemBarsBehavior;
        public void Hide(int bars) { SystemUiFlags = (SystemUiFlags)bars; }
    }
    public interface ISurfaceHolderCallback { }
    public class Surface { public nint Handle => 2; }
    public class ISurfaceHolder
    {
        public Surface Surface => new();
        public Graphics.Rect SurfaceFrame => new();
        public void AddCallback(ISurfaceHolderCallback owner) { }
    }
    public class SurfaceView
    {
        public SurfaceView(App.Activity owner) { }
        public ISurfaceHolder Holder => new();
        public void GetLocationInWindow(int[] xy)
        {
            xy[0] = 9;
            xy[1] = 52;
        }
    }
    public enum MotionEventActions { Down, Up, PointerUp, Cancel }
    public class MotionEvent(MotionEventActions action, float x = 43.5f, float y = 108.5f)
    {
        public int ActionIndex => 0;
        public int GetPointerId(int index) => 11;
        public float GetX(int index) => x;
        public float GetY(int index) => y;
        public MotionEventActions ActionMasked => action;
    }
    public class Choreographer
    {
        public interface IFrameCallback { void DoFrame(long nanos); }
        public static Choreographer Instance { get; } = new();
        public IFrameCallback? Posted { get; private set; }
        public void RemoveFrameCallback(IFrameCallback cb) { if (Posted == cb) Posted = null; }
        public void PostFrameCallback(IFrameCallback cb)
        {
            if (Posted != null) throw new InvalidOperationException("duplicate frame");
            Posted = cb;
        }
        public void Frame()
        {
            var frame = Posted ?? throw new InvalidOperationException("missing frame");
            Posted = null;
            frame.DoFrame(0);
        }
    }
}

internal static class MockHost
{
    public static bool NoAssets;
    private static (int X, int Y) expectedPosition = (34, 56);
    private static int starts, stops, ticks, inputs, windows, flags, lastKind;
    private static int startStatus, stopStatus, inputStatus, stateStatus;

    public static nint ANativeWindow_fromSurface(nint env, nint surface) { windows++; return surface; }
    public static void ANativeWindow_release(nint window) => windows--;
    public static int NovaAndroidStart(nint entry, nint window, string root, int width, int height)
    {
        starts++;
        return startStatus;
    }
    public static int NovaAndroidState(int state, nint window, int width, int height)
    {
        flags = state;
        return stateStatus;
    }
    public static int NovaAndroidInput(int kind, int code, int x, int y)
    {
        Check((x, y) == expectedPosition && code == 1);
        lastKind = kind;
        inputs++;
        return inputStatus;
    }
    public static int NovaAndroidTick() { ticks++; return 0; }
    public static int NovaAndroidStop() { stops++; return stopStatus; }

    private static void Check(bool condition, [CallerLineNumber] int line = 0)
    {
        if (!condition) throw new InvalidOperationException($"managed activity assertion at {line}");
    }

    public static void Main()
    {
        var attr = (Android.App.ActivityAttribute)Attribute.GetCustomAttribute(
            typeof(MainActivity), typeof(Android.App.ActivityAttribute))!;
        Console.WriteLine($"orientation={attr.ScreenOrientation}");
        bool fullscreen = attr.ScreenOrientation != Android.Content.PM.ScreenOrientation.Unspecified;
        Check(attr.Theme == (fullscreen ? "@android:style/Theme.Material.NoActionBar.Fullscreen" : ""));
        ISurfaceHolder holder = new();
        var frames = Choreographer.Instance;
        MainActivity Start()
        {
            MainActivity next = new();
            next.Create();
            Check((int)next.Window.DecorView.SystemUiFlags == (fullscreen ? 7 : 0));
            next.SurfaceCreated(holder);
            return next;
        }
        NoAssets = true;
        var bad = Start();
        Check(bad.Finishes == 1 && starts == 0);
        bad.Destroy();
        NoAssets = false;
        startStatus = 9;
        var failed = Start();
        failed.SurfaceCreated(holder);
        Check(failed.Finishes == 1 && starts == 1 && frames.Posted == null);
        stopStatus = 1;
        failed.Destroy();
        Check(stops == 2 && windows == 0);
        startStatus = 0;
        var abandoned = Start();
        abandoned.Destroy();
        var live = Start();
        for (int i = 0; i < 1025; i++)
        {
            frames.Frame();
            Check(stops == 3 + i && starts == 1 && ticks == 0 && windows == 1);
        }
        stopStatus = 0;
        frames.Frame();
        Check(starts == 2 && ticks == 0 && frames.Posted == live);
        frames.Frame();
        Check(ticks == 1);
        MotionEvent down = new(MotionEventActions.Down), up = new(MotionEventActions.Up);
        Check(!live.OnTouchEvent(new(MotionEventActions.Down, 8.75f, 108)) && inputs == 0);
        Check(!live.OnTouchEvent(new(MotionEventActions.Down, 43, 51.75f)) && inputs == 0);
        inputStatus = 6;
        Check(!live.OnTouchEvent(down) && !live.OnTouchEvent(up) && inputs == 1);
        inputStatus = 0;
        Check(live.OnTouchEvent(down));
        inputStatus = 6;
        Check(live.OnTouchEvent(up) && !live.OnTouchEvent(down));
        frames.Frame();
        Check(inputs == 4 && lastKind == 3);
        inputStatus = 0;
        frames.Frame();
        frames.Frame();
        Check(inputs == 5 && live.Finishes == 0);
        Check(live.OnTouchEvent(down));
        inputStatus = 6;
        Check(live.OnTouchEvent(up));
        stateStatus = 1;
        live.OnWindowFocusChanged(false);
        Check(frames.Posted == null);
        stateStatus = 0;
        live.OnWindowFocusChanged(true);
        Check(flags == (1 | 2 | 8 | 16));
        frames.Frame();
        Check(inputs == 7 && live.Finishes == 0);
        inputStatus = 9;
        Check(!live.OnTouchEvent(down) && live.Finishes == 1);
        live.SurfaceDestroyed(holder);
        live.Destroy();
        Check(windows == 0 && frames.Posted == null);
        // Replay the two surface sizes reported during landscape startup. A
        // same-frame down/up must reach the native boundary on the first tap.
        inputStatus = 0;
        expectedPosition = (1180, 732);
        var first = Start();
        first.SurfaceChanged(holder, default, 2360, 1036);
        first.SurfaceChanged(holder, default, 2360, 1080);
        frames.Frame();
        int before = inputs;
        first.Intercept = true;
        Check(first.DispatchTouchEvent(new(MotionEventActions.Down, 1189, 784)) && inputs == before);
        first.Intercept = false;
        Check(first.DispatchTouchEvent(new(MotionEventActions.Down, 1189, 784)));
        Check(inputs == before + 1 && lastKind == 2);
        Check(first.DispatchTouchEvent(new(MotionEventActions.Up, 1189, 784)));
        Check(inputs == before + 2 && lastKind == 3);
        first.SurfaceDestroyed(holder);
        first.Destroy();
        Check(windows == 0 && frames.Posted == null);
        Console.WriteLine("PASS managed activity");
    }
}
