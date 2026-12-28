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
    private nint _window;
    private int _width;
    private int _height;
    private bool _started;
    private bool _visible;
    private bool _focused;
    private bool _framePosted;
    private bool _finishing;
    private bool _retryState;
    private bool _pointerDown;
    private int _pointerId = -1;
    private string _contentRoot = "";

    private string ExtractAssets()
    {
        string root = System.IO.Path.Combine(FilesDir!.AbsolutePath, "nova_content");
        string[] dirs = { "p", "q" };
        string[] files = { "delivery.json", "catalog.json", "startup.pack", "onDemand.pack" };
        foreach (string dir in dirs)
        {
            string dstDir = System.IO.Path.Combine(root, dir);
            Directory.CreateDirectory(dstDir);
            foreach (string file in files)
            {
                using Stream src = Assets!.Open($"{dir}/{file}");
                using FileStream dst = File.Create(System.IO.Path.Combine(dstDir, file));
                src.CopyTo(dst);
            }
        }
        return root;
    }

    private bool Active => _started && !_finishing && _focused && _visible && _window != 0 &&
                           _width > 0 && _height > 0;

    private void ResetPointer()
    {
        _pointerDown = false;
        _pointerId = -1;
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
        if (cancel || lost) ResetPointer();
        if (!_started || _finishing) return;
        int flags = (_focused ? FlagFocus : 0) | (_visible ? FlagVisible : 0) |
                    (lost ? FlagLost : 0) | (_window != 0 && _width > 0 && _height > 0 ? FlagSized : 0) |
                    (cancel ? FlagCancel : 0);
        int status = NovaAndroidState(flags, _window, _width, _height);
        _retryState = status == Pending;
        if (status != 0 && !_retryState) Fail("NovaAndroidState", status);
        Schedule();
    }

    protected override void OnCreate(Bundle? savedInstanceState)
    {
        base.OnCreate(savedInstanceState);
        _contentRoot = ExtractAssets();
        _view = new SurfaceView(this);
        _view.Holder!.AddCallback(this);
        SetContentView(_view);
    }

    public void SurfaceCreated(ISurfaceHolder holder)
    {
        Surface? surface = holder.Surface;
        if (surface == null || _finishing) return;
        _window = ANativeWindow_fromSurface(Android.Runtime.JNIEnv.Handle, surface.Handle);
        Rect frame = holder.SurfaceFrame!;
        _width = Math.Max(1, frame.Width());
        _height = Math.Max(1, frame.Height());
        if (!_started)
        {
            delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;
            int status = NovaAndroidStart((nint)entry, _window, _contentRoot, _width, _height);
            if (status == 0) _started = true;
            else Log.Error("NovaAndroid", $"NovaAndroidStart failed status={status}");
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

    public override bool OnTouchEvent(MotionEvent? e)
    {
        if (!Active || e == null) return base.OnTouchEvent(e);
        int index = e.ActionIndex;
        int pid = e.GetPointerId(index);
        int x = (int)e.GetX(index);
        int y = (int)e.GetY(index);
        switch (e.ActionMasked)
        {
            case MotionEventActions.Down when !_pointerDown && !_retryState &&
                                               x >= 0 && y >= 0 && x < _width && y < _height:
                int capture = NovaAndroidInput(KindCapture, 1, x, y);
                if (capture != 0)
                {
                    Fail("NovaAndroidInput", capture);
                    return false;
                }
                _pointerDown = true;
                _pointerId = pid;
                return true;
            case MotionEventActions.Up or MotionEventActions.PointerUp when _pointerDown && pid == _pointerId:
                ResetPointer();
                int uncapture = NovaAndroidInput(KindUncapture, 1, x, y);
                if (uncapture != 0) Fail("NovaAndroidInput", uncapture);
                return true;
            case MotionEventActions.Cancel when _pointerDown:
                Sync(cancel: true);
                return true;
        }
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
        Schedule();
    }

    protected override void OnDestroy()
    {
        _finishing = true;
        CancelFrame();
        while (NovaAndroidStop() == 1) System.Threading.Thread.Yield();
        if (_window != 0)
        {
            ANativeWindow_release(_window);
            _window = 0;
        }
        base.OnDestroy();
    }
}
