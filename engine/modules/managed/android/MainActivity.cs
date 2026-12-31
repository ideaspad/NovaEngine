using System;
using System.IO;
using System.Runtime.InteropServices;
using Android.App;
using Android.Content.PM;
using Android.Content.Res;
using Android.Graphics;
using Android.OS;
using Android.Util;
using Android.Views;
using Desktop;
using Nova.Language;

namespace Nova.AndroidHost;

[Activity(Name = "org.novaengine.library.MainActivity", MainLauncher = true,
          LaunchMode = LaunchMode.SingleTask, Exported = true,
#if NOVA_GAME_LANDSCAPE && NOVA_GAME_PORTRAIT
#error Game.Landscape.cs and Game.Portrait.cs are mutually exclusive
#elif NOVA_GAME_LANDSCAPE
          ScreenOrientation = ScreenOrientation.SensorLandscape,
#elif NOVA_GAME_PORTRAIT
          ScreenOrientation = ScreenOrientation.SensorPortrait,
#endif
#if NOVA_GAME_LANDSCAPE || NOVA_GAME_PORTRAIT
          Theme = "@android:style/Theme.Material.NoActionBar.Fullscreen",
#endif
          ConfigurationChanges = ConfigChanges.Orientation | ConfigChanges.ScreenSize | ConfigChanges.ScreenLayout | ConfigChanges.KeyboardHidden)]
public sealed unsafe class MainActivity : Activity, ISurfaceHolderCallback, Choreographer.IFrameCallback
{
    private const string HostLib = "nova_android_host";
    private const int FlagFocus = 1;
    private const int FlagVisible = 2;
    private const int FlagLost = 4;
    private const int FlagSized = 8;
    private const int FlagCancel = 16;
    private const int KindCapture = 2;
    private const int KindUncapture = 3;
    private const int Pending = 1;
    private const int Capacity = 6;
    private const int Cancelled = 8;

    // The project bridge is linked into this APK's host. Register once per
    // assembly, including when Android recreates the activity in the same VM.
    static MainActivity()
    {
        NativeLibrary.SetDllImportResolver(typeof(Game).Assembly,
            static (name, _, _) => name == "nova_web_bridge" ? GameBridge.Handle : 0);
    }

    private static class GameBridge
    {
        internal static readonly nint Handle;

        static GameBridge()
        {
            nint host = NativeLibrary.Load(HostLib, typeof(Game).Assembly, null);
            if (!NativeLibrary.TryGetExport(host, "NovaGameInput", out _) ||
                !NativeLibrary.TryGetExport(host, "NovaGameDraw", out _))
            {
                NativeLibrary.Free(host);
                throw new EntryPointNotFoundException("Incomplete Android game bridge");
            }
            Handle = host;
        }
    }

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaAndroidStart(nint entry, nint nativeWindow,
                                               [MarshalAs(UnmanagedType.LPUTF8Str)] string contentRoot,
                                               int width, int height);

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaAndroidState(int flags, nint nativeWindow, int width, int height);

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaAndroidInput(int kind, int code, int x, int y);

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaAndroidTick();

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaAndroidStop();

    [DllImport("android", CallingConvention = CallingConvention.Cdecl)]
    private static extern nint ANativeWindow_fromSurface(nint env, nint surface);

    [DllImport("android", CallingConvention = CallingConvention.Cdecl)]
    private static extern void ANativeWindow_release(nint window);

    private SurfaceView? _view;
    private readonly int[] _surfaceOrigin = new int[2];
    private nint _window;
    private int _width;
    private int _height;
    private bool _started;
    private bool _visible;
    private bool _focused;
    private bool _framePosted;
    private bool _finishing;
    private bool _retryState;
    private bool _retryCancel;
    private bool _pointerDown;
    private bool _releasePending;
    private int _releaseX;
    private int _releaseY;
    private int _pointerId = -1;

    // A destroyed Activity must never be retained by the stop callback. The
    // host owns a separate window reference until cleanup reaches a terminal state.
    private sealed class StopCallback : Java.Lang.Object, Choreographer.IFrameCallback
    {
        public void DoFrame(long frameTimeNanos) => PumpStop();
    }

    private static readonly StopCallback StopFrame = new();
    private static MainActivity? _waiting;
    private static bool _stopPending;
    private static bool _stopPosted;

    private static void PumpStop()
    {
        int status = NovaAndroidStop();
        _stopPending = status == Pending;
        _stopPosted = false;
        if (_stopPending)
        {
            if (Choreographer.Instance is { } scheduler)
            {
                _stopPosted = true;
                scheduler.PostFrameCallback(StopFrame);
            }
            else Log.Error("NovaAndroid", "Stop pending without Choreographer");
            return;
        }
        if (status != 0) Log.Error("NovaAndroid", $"NovaAndroidStop failed status={status}");
        MainActivity? next = _waiting;
        _waiting = null;
        next?.StartHost();
    }

    private string ExtractAssets()
    {
        string path = FilesDir?.AbsolutePath ?? throw new IOException("Missing application files directory");
        AssetManager assets = Assets ?? throw new IOException("Missing application assets");
        string root = System.IO.Path.Combine(path, "nova_content");
        void Extract(string dir, string file)
        {
            using Stream src = assets.Open($"{dir}/{file}");
            using FileStream dst = File.Create(System.IO.Path.Combine(root, dir, file));
            src.CopyTo(dst);
        }
        void ExtractStartup(string dir)
        {
            Directory.CreateDirectory(System.IO.Path.Combine(root, dir));
            Extract(dir, "delivery.json");
            Extract(dir, "catalog.json");
            Extract(dir, "startup.pack");
        }
        ExtractStartup("p");
#if NOVA_ANDROID_DEMAND_P
        Extract("p", "onDemand.pack");
#endif
#if NOVA_ANDROID_Q
        ExtractStartup("q");
#if NOVA_ANDROID_DEMAND_Q
        Extract("q", "onDemand.pack");
#endif
#endif
        return root;
    }

    private bool Active => _started && !_finishing && _focused && _visible && _window != 0 &&
                           _width > 0 && _height > 0;

    private void ResetPointer()
    {
        _pointerDown = false;
        _pointerId = -1;
        _releasePending = false;
    }

    private void CancelFrame()
    {
        if (!_framePosted) return;
        _framePosted = false;
        Choreographer.Instance?.RemoveFrameCallback(this);
    }

    private void Fail(string operation, int status)
    {
        if (_finishing) return;
        _finishing = true;
        CancelFrame();
        Log.Error("NovaAndroid", $"{operation} failed status={status}");
        Finish();
    }

    private void Schedule()
    {
        if (!Active)
        {
            CancelFrame();
            return;
        }
        if (_framePosted) return;
        Choreographer? scheduler = Choreographer.Instance;
        if (scheduler == null)
        {
            Fail("Choreographer", -1);
            return;
        }
        _framePosted = true;
        scheduler.PostFrameCallback(this);
    }

    private void Sync(bool lost = false, bool cancel = false)
    {
        cancel |= _retryCancel;
        if (cancel || lost) ResetPointer();
        if (!_started || _finishing) return;
        int flags = (_focused ? FlagFocus : 0) | (_visible ? FlagVisible : 0) |
                    (lost ? FlagLost : 0) | (_window != 0 && _width > 0 && _height > 0 ? FlagSized : 0) |
                    (cancel ? FlagCancel : 0);
        int status = NovaAndroidState(flags, _window, _width, _height);
        _retryState = status == Pending;
        _retryCancel = cancel && _retryState;
        if (status != 0 && !_retryState) Fail("NovaAndroidState", status);
        Schedule();
    }

    protected override void OnCreate(Bundle? savedInstanceState)
    {
        base.OnCreate(savedInstanceState);
#if NOVA_GAME_TOUCH_TRACE
        Log.Info("NovaAndroid", "NOVA_TOUCH enabled");
#endif
        _view = new SurfaceView(this);
        _view.Holder!.AddCallback(this);
        SetContentView(_view);
    }

    public void SurfaceCreated(ISurfaceHolder holder)
    {
        if (_finishing) return;
        Surface? surface = holder.Surface;
        if (surface == null || holder.SurfaceFrame is not Rect frame)
        {
            Fail("SurfaceCreated", -1);
            return;
        }
        if (_window != 0) SurfaceDestroyed(holder);
        if (_finishing) return;
        _window = ANativeWindow_fromSurface(Android.Runtime.JNIEnv.Handle, surface.Handle);
        if (_window == 0)
        {
            Fail("ANativeWindow_fromSurface", -1);
            return;
        }
        _width = Math.Max(1, frame.Width());
        _height = Math.Max(1, frame.Height());
        StartHost();
    }

    private void StartHost()
    {
        if (_finishing || _window == 0) return;
        if (!_started)
        {
            if (_stopPending)
            {
                _waiting = this;
                if (!_stopPosted)
                {
                    PumpStop();
                    if (_stopPending && !_stopPosted) Fail("Stop scheduler", -1);
                }
                return;
            }
            string contentRoot;
            try
            {
                contentRoot = ExtractAssets();
            }
            catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or Java.Lang.Exception)
            {
                Log.Error("NovaAndroid", ex.Message);
                Fail("ExtractAssets", -1);
                return;
            }
            delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;
            int status = NovaAndroidStart((nint)entry, _window, contentRoot, _width, _height);
            if (status != 0)
            {
                Fail("NovaAndroidStart", status);
                return;
            }
            _started = true;
        }
        Sync();
    }

    public void SurfaceChanged(ISurfaceHolder holder, Format format, int width, int height)
    {
        if (width != _width || height != _height) ResetPointer();
        _width = width;
        _height = height;
        Sync();
    }

    public void SurfaceDestroyed(ISurfaceHolder holder)
    {
        if (_waiting == this) _waiting = null;
        nint old = _window;
        _window = 0;
        _width = 0;
        _height = 0;
        Sync(lost: true, cancel: true);
        if (old != 0) ANativeWindow_release(old);
    }

    public override void OnWindowFocusChanged(bool hasFocus)
    {
        base.OnWindowFocusChanged(hasFocus);
#if NOVA_GAME_LANDSCAPE || NOVA_GAME_PORTRAIT
        if (hasFocus && Window is { } window)
        {
            if (OperatingSystem.IsAndroidVersionAtLeast(30))
            {
                if (window.InsetsController is { } bars)
                {
                    bars.SystemBarsBehavior = (int)WindowInsetsControllerBehavior.ShowTransientBarsBySwipe;
                    bars.Hide(WindowInsets.Type.SystemBars());
                }
            }
            else
            {
                // API 29 predates WindowInsetsController.
                window.DecorView.SystemUiFlags =
                    SystemUiFlags.Fullscreen | SystemUiFlags.HideNavigation | SystemUiFlags.ImmersiveSticky;
            }
        }
#endif
        _focused = hasFocus;
        Sync(cancel: !hasFocus);
    }

    protected override void OnResume()
    {
        base.OnResume();
        _visible = true;
        Sync();
    }

    protected override void OnPause()
    {
        _visible = false;
        Sync(cancel: true);
        base.OnPause();
    }

    private void ReleasePointer(int x, int y)
    {
        ResetPointer();
        int status = NovaAndroidInput(KindUncapture, 1, x, y);
#if NOVA_GAME_TOUCH_TRACE
        Log.Info("NovaAndroid", $"NOVA_TOUCH release status={status}");
#endif
        if (status == Capacity)
        {
            _releasePending = true;
            _releaseX = x;
            _releaseY = y;
        }
        else if (status != 0) Fail("NovaAndroidInput", status);
    }

#if NOVA_GAME_TOUCH_TRACE
    // Diagnose routing without retaining events, coordinates or pointer identifiers.
    private static bool TraceEdge(MotionEvent? e) =>
        e?.ActionMasked is MotionEventActions.Down or MotionEventActions.Up
            or MotionEventActions.PointerUp or MotionEventActions.Cancel;

    public override bool DispatchTouchEvent(MotionEvent? e)
    {
        if (!TraceEdge(e)) return base.DispatchTouchEvent(e);
        var action = e!.ActionMasked;
        Log.Info("NovaAndroid", $"NOVA_TOUCH dispatch action={action}");
        bool handled = base.DispatchTouchEvent(e);
        Log.Info("NovaAndroid", $"NOVA_TOUCH return action={action} handled={handled}");
        return handled;
    }
#endif

    public override bool OnTouchEvent(MotionEvent? e)
    {
#if NOVA_GAME_TOUCH_TRACE
        if (TraceEdge(e))
        {
            Log.Info("NovaAndroid", $"NOVA_TOUCH callback action={e!.ActionMasked}");
            if (!Active || _view == null)
            {
                string reason = !_started ? "not-started" : _finishing ? "finishing" : !_focused ? "unfocused"
                    : !_visible ? "hidden" : _window == 0 ? "no-window" : _view == null ? "no-view" : "no-size";
                Log.Info("NovaAndroid", $"NOVA_TOUCH reject reason={reason}");
            }
        }
#endif
        if (!Active || e == null || _view == null) return base.OnTouchEvent(e);
        int index = e.ActionIndex;
        int pid = e.GetPointerId(index);
        // Activity events use window coordinates. Insets can change after
        // rotation, focus changes or a system bar gesture.
        _view.GetLocationInWindow(_surfaceOrigin);
        int x = (int)MathF.Floor(e.GetX(index) - _surfaceOrigin[0]);
        int y = (int)MathF.Floor(e.GetY(index) - _surfaceOrigin[1]);
        switch (e.ActionMasked)
        {
            case MotionEventActions.Down when !_pointerDown && !_releasePending && !_retryState &&
                                               x >= 0 && y >= 0 && x < _width && y < _height:
                int capture = NovaAndroidInput(KindCapture, 1, x, y);
#if NOVA_GAME_TOUCH_TRACE
                Log.Info("NovaAndroid", $"NOVA_TOUCH capture status={capture}");
#endif
                if (capture == Capacity) return false;
                if (capture != 0)
                {
                    Fail("NovaAndroidInput", capture);
                    return false;
                }
                _pointerDown = true;
                _pointerId = pid;
                return true;
            case MotionEventActions.Up or MotionEventActions.PointerUp when _pointerDown && pid == _pointerId:
                ReleasePointer(x, y);
                return true;
            case MotionEventActions.Cancel when _pointerDown || _releasePending:
                Sync(cancel: true);
                return true;
        }
#if NOVA_GAME_TOUCH_TRACE
        if (TraceEdge(e))
        {
            string reason = e.ActionMasked == MotionEventActions.Down
                ? _pointerDown ? "captured" : _releasePending ? "release-pending" : _retryState ? "state-pending" : "outside"
                : _pointerDown ? "other-pointer" : "no-capture";
            Log.Info("NovaAndroid", $"NOVA_TOUCH reject reason={reason}");
        }
#endif
        return base.OnTouchEvent(e);
    }

    public void DoFrame(long frameTimeNanos)
    {
        if (!_framePosted) return;
        _framePosted = false;
        if (!Active) return;
        if (_retryState)
        {
            Sync();
            if (_retryState || !Active) return;
        }
        int status = NovaAndroidTick();
        if (status is Pending or Cancelled)
        {
            // A lost device cancels the host capture before the next state sync.
            if (status == Cancelled) ResetPointer();
            _retryState = true;
        }
        else if (status != 0) Fail("NovaAndroidTick", status);
        else if (_releasePending) ReleasePointer(_releaseX, _releaseY);
        Schedule();
    }

    protected override void OnDestroy()
    {
        _finishing = true;
        CancelFrame();
        if (_waiting == this) _waiting = null;
        if (!_stopPosted) PumpStop();
        if (_window != 0)
        {
            ANativeWindow_release(_window);
            _window = 0;
        }
        base.OnDestroy();
    }
}
