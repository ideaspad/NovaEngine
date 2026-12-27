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

    private void Sync(bool lost = false, bool cancel = false)
    {
        if (!_started) return;
        int flags = (_focused ? FlagFocus : 0) | (_visible ? FlagVisible : 0) |
                    (lost ? FlagLost : 0) | (_window != 0 && _width > 0 && _height > 0 ? FlagSized : 0) |
                    (cancel ? FlagCancel : 0);
        NovaAndroidState(flags, _window, _width, _height);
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
        if (surface == null) return;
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
        Choreographer.Instance?.PostFrameCallback(this);
    }

    public void SurfaceChanged(ISurfaceHolder holder, Format format, int width, int height)
    {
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
        Choreographer.Instance?.PostFrameCallback(this);
    }

    protected override void OnPause()
    {
        _visible = false;
        _pointerDown = false;
        Choreographer.Instance?.RemoveFrameCallback(this);
        Sync(cancel: true);
        base.OnPause();
    }

    public override bool OnTouchEvent(MotionEvent? e)
    {
        if (!_started || e == null) return base.OnTouchEvent(e);
        int index = e.ActionIndex;
        int pid = e.GetPointerId(index);
        int x = (int)e.GetX(index);
        int y = (int)e.GetY(index);
        switch (e.ActionMasked)
        {
            case MotionEventActions.Down when !_pointerDown:
                _pointerDown = true;
                _pointerId = pid;
                NovaAndroidInput(KindCapture, 1, x, y);
                return true;
            case MotionEventActions.Up or MotionEventActions.PointerUp when _pointerDown && pid == _pointerId:
                _pointerDown = false;
                _pointerId = -1;
                NovaAndroidInput(KindUncapture, 1, x, y);
                return true;
            case MotionEventActions.Cancel when _pointerDown:
                _pointerDown = false;
                _pointerId = -1;
                Sync(cancel: true);
                return true;
        }
        return base.OnTouchEvent(e);
    }

    public void DoFrame(long frameTimeNanos)
    {
        if (!_started || !_visible) return;
        NovaAndroidTick();
        Choreographer.Instance?.PostFrameCallback(this);
    }

    protected override void OnDestroy()
    {
        Choreographer.Instance?.RemoveFrameCallback(this);
        while (NovaAndroidStop() == 1) { }
        if (_window != 0)
        {
            ANativeWindow_release(_window);
            _window = 0;
        }
        base.OnDestroy();
    }
}
