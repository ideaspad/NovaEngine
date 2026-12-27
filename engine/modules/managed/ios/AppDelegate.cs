// HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED: compiled and executed on macOS + Xcode 27+ + iPhoneOS arm64.
using System;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Versioning;
using System.Threading;
using AVFoundation;
using CoreAnimation;
using CoreGraphics;
using Desktop;
using Foundation;
using Nova.Language;
using ObjCRuntime;
using UIKit;

[assembly: SupportedOSPlatform("ios15.0")]

namespace Nova.IosHost;

public static class Program
{
    [DynamicDependency(DynamicallyAccessedMemberTypes.PublicMethods | DynamicallyAccessedMemberTypes.NonPublicMethods, typeof(Game))]
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(AppDelegate))]
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(NovaMetalView))]
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(NovaMetalViewController))]
    public static void Main(string[] args)
    {
        UIApplication.Main(args, null, typeof(AppDelegate));
    }
}

[Register("AppDelegate")]
public sealed class AppDelegate : UIApplicationDelegate
{
    private NovaMetalViewController? _controller;

    public override UIWindow? Window { get; set; }

    public override bool FinishedLaunching(UIApplication application, NSDictionary? launchOptions)
    {
        _controller = new NovaMetalViewController();
        Window = new UIWindow(UIScreen.MainScreen.Bounds)
        {
            RootViewController = _controller
        };
        Window.MakeKeyAndVisible();
        if (application.ApplicationState == UIApplicationState.Active)
        {
            _controller.OnDidBecomeActive();
        }
        return true;
    }

    public override void OnResignActive(UIApplication application)
    {
        _controller?.OnWillResignActive();
    }

    public override void DidEnterBackground(UIApplication application)
    {
        _controller?.OnDidEnterBackground();
    }

    public override void WillEnterForeground(UIApplication application)
    {
        _controller?.OnWillEnterForeground();
    }

    public override void OnActivated(UIApplication application)
    {
        _controller?.OnDidBecomeActive();
    }

    public override void WillTerminate(UIApplication application)
    {
        _controller?.Shutdown();
    }

    public override void ReceiveMemoryWarning(UIApplication application)
    {
        _controller?.OnMemoryWarning();
    }
}

[Register("NovaMetalView")]
internal sealed class NovaMetalView : UIView
{
    private readonly NovaMetalViewController _owner;

    public NovaMetalView(CGRect frame, NovaMetalViewController owner) : base(frame)
    {
        _owner = owner;
        MultipleTouchEnabled = true;
        UserInteractionEnabled = true;
        Opaque = true;
        BackgroundColor = UIColor.Black;
        ContentMode = UIViewContentMode.ScaleToFill;
        AutoresizingMask = UIViewAutoresizing.FlexibleWidth | UIViewAutoresizing.FlexibleHeight;
    }

    [Export("layerClass")]
    public static Class LayerClass() => new Class(typeof(CAMetalLayer));

    public CAMetalLayer MetalLayer => (CAMetalLayer)Layer;

    public override void TouchesBegan(NSSet touches, UIEvent? evt)
    {
        if (!_owner.HandleTouchesBegan(touches))
        {
            base.TouchesBegan(touches, evt);
        }
    }

    public override void TouchesEnded(NSSet touches, UIEvent? evt)
    {
        if (!_owner.HandleTouchesEnded(touches))
        {
            base.TouchesEnded(touches, evt);
        }
    }

    public override void TouchesCancelled(NSSet touches, UIEvent? evt)
    {
        if (!_owner.HandleTouchesCancelled(touches))
        {
            base.TouchesCancelled(touches, evt);
        }
    }
}

[Register("NovaMetalViewController")]
internal sealed unsafe class NovaMetalViewController : UIViewController
{
    private const string HostLib = "__Internal";
    private const string BridgeLib = "nova_web_bridge";

    private const int FlagFocus = 1;
    private const int FlagVisible = 2;
    private const int FlagLost = 4;
    private const int FlagSized = 8;
    private const int FlagCancel = 16;
    private const int FlagInterrupted = 32;

    private const int KindCapture = 2;
    private const int KindUncapture = 3;

    private const int StatusOk = 0;
    private const int StatusPending = 1;
    private const int StatusCancelled = 8;

    private static int _resolverInstalled;

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern nint NovaIosBackendName();

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaIosStart(nint entry, nint metalLayer,
                                           [MarshalAs(UnmanagedType.LPUTF8Str)] string contentRoot,
                                           int width, int height);

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaIosState(int flags, nint metalLayer, int width, int height);

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaIosInput(int kind, int code, int x, int y);

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaIosTick();

    [DllImport(HostLib, CallingConvention = CallingConvention.Cdecl)]
    private static extern int NovaIosStop();

    private NovaMetalView? _metalView;
    private CADisplayLink? _displayLink;
    private NSObject? _interruptionObserver;
    private NSObject? _resignKeyObserver;
    private NSObject? _becomeKeyObserver;
    private UITouch? _activeTouch;

    private nint _layerHandle;
    private int _width;
    private int _height;
    private bool _started;
    private bool _stopping;
    private bool _visible;
    private bool _focused;
    private bool _interrupted;
    private bool _pointerDown;
    private string _contentRoot = "";

    private bool IsActive => _started && !_stopping && _visible && _focused && !_interrupted &&
                             _layerHandle != nint.Zero && _width > 0 && _height > 0;

    // Preserves Desktop.Game.Enter ([UnmanagedCallersOnly]) across IL trimming and NativeAOT.
    [DynamicDependency(DynamicallyAccessedMemberTypes.PublicMethods | DynamicallyAccessedMemberTypes.NonPublicMethods, typeof(Game))]
    [DynamicDependency(nameof(Game.Enter), typeof(Game))]
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static nint ResolveGameEntry()
    {
        delegate* unmanaged[Cdecl]<nint, NovaLangGame*, uint> entry = &Game.Enter;
        return (nint)entry;
    }

    private static void EnsureDllImportResolver()
    {
        if (Interlocked.Exchange(ref _resolverInstalled, 1) != 0)
        {
            return;
        }
        // Game.cs binds NovaGameInput/NovaGameDraw under "nova_web_bridge" and only installs a
        // resolver on Windows. On iOS all host and project symbols are statically linked into
        // the main executable (App Store static-only compliance).
        NativeLibrary.SetDllImportResolver(typeof(Game).Assembly, static (name, _, _) =>
            name == BridgeLib || name == HostLib ? NativeLibrary.GetMainProgramHandle() : nint.Zero);
    }

    private static bool HasRequiredPackages(string root)
    {
        string[] dirs = { "p", "q" };
        string[] files = { "delivery.json", "catalog.json", "startup.pack", "onDemand.pack" };
        foreach (string dir in dirs)
        {
            foreach (string file in files)
            {
                if (!File.Exists(Path.Combine(root, dir, file)))
                {
                    return false;
                }
            }
        }
        return true;
    }

    private static string ResolveContentRoot()
    {
        string bundleRoot = NSBundle.MainBundle.ResourcePath ?? NSBundle.MainBundle.BundlePath;
        if (!string.IsNullOrEmpty(bundleRoot))
        {
            if (HasRequiredPackages(bundleRoot))
            {
                return bundleRoot;
            }
            string nested = Path.Combine(bundleRoot, "nova_content");
            if (HasRequiredPackages(nested))
            {
                return nested;
            }
        }
        return "";
    }

    public override bool PrefersStatusBarHidden() => true;

    public override UIInterfaceOrientationMask GetSupportedInterfaceOrientations() => UIInterfaceOrientationMask.All;

    public override void LoadView()
    {
        _metalView = new NovaMetalView(UIScreen.MainScreen.Bounds, this);
        View = _metalView;
    }

    public override void ViewDidLoad()
    {
        base.ViewDidLoad();
        _contentRoot = ResolveContentRoot();
        if (string.IsNullOrEmpty(_contentRoot))
        {
            Console.Error.WriteLine("NovaIos: bundled p/ and q/ content packages were not found in NSBundle.MainBundle.");
        }

        _interruptionObserver = NSNotificationCenter.DefaultCenter.AddObserver(
            AVAudioSession.InterruptionNotification,
            OnAudioSessionInterruption);
        _resignKeyObserver = NSNotificationCenter.DefaultCenter.AddObserver(
            UIWindow.DidResignKeyNotification,
            OnWindowResignKey);
        _becomeKeyObserver = NSNotificationCenter.DefaultCenter.AddObserver(
            UIWindow.DidBecomeKeyNotification,
            OnWindowBecomeKey);
    }

    public override void ViewDidAppear(bool animated)
    {
        base.ViewDidAppear(animated);
        _visible = true;
        UpdateLayoutAndSync(forceCancel: false);
        UpdateDisplayLinkState();
    }

    public override void ViewDidDisappear(bool animated)
    {
        _visible = false;
        ClearActiveTouch();
        PauseDisplayLink();
        Sync(cancel: true);
        base.ViewDidDisappear(animated);
    }

    public override void ViewDidLayoutSubviews()
    {
        base.ViewDidLayoutSubviews();
        UpdateLayoutAndSync(forceCancel: false);
    }

    public override void ViewWillTransitionToSize(CGSize toSize, IUIViewControllerTransitionCoordinator coordinator)
    {
        base.ViewWillTransitionToSize(toSize, coordinator);
        ClearActiveTouch();
        Sync(cancel: true);
        coordinator.AnimateAlongsideTransition(
            null,
            _ => UpdateLayoutAndSync(forceCancel: true));
    }

    public override void TraitCollectionDidChange(UITraitCollection? previousTraitCollection)
    {
        base.TraitCollectionDidChange(previousTraitCollection);
        if (previousTraitCollection == null || previousTraitCollection.DisplayScale != TraitCollection.DisplayScale)
        {
            UpdateLayoutAndSync(forceCancel: false);
        }
    }

    public void OnWillResignActive()
    {
        _focused = false;
        ClearActiveTouch();
        PauseDisplayLink();
        Sync(cancel: true);
    }

    public void OnDidEnterBackground()
    {
        _focused = false;
        _visible = false;
        ClearActiveTouch();
        PauseDisplayLink();
        Sync(cancel: true);
    }

    public void OnWillEnterForeground()
    {
        _visible = true;
        UpdateLayoutAndSync(forceCancel: false);
    }

    public void OnDidBecomeActive()
    {
        _visible = true;
        _focused = true;
        _interrupted = false;
        UpdateLayoutAndSync(forceCancel: false);
        UpdateDisplayLinkState();
    }

    public void OnMemoryWarning()
    {
        if (_started && !_stopping)
        {
            GC.Collect(GC.MaxGeneration, GCCollectionMode.Optimized, blocking: false);
        }
    }

    private void OnAudioSessionInterruption(NSNotification notification)
    {
        NSDictionary? info = notification.UserInfo;
        if (info == null || !info.TryGetValue(AVAudioSession.InterruptionTypeKey, out NSObject? raw) || raw is not NSNumber typeNumber)
        {
            return;
        }
        var kind = (AVAudioSessionInterruptionType)typeNumber.UInt64Value;
        if (kind == AVAudioSessionInterruptionType.Began)
        {
            _interrupted = true;
            _focused = false;
            ClearActiveTouch();
            PauseDisplayLink();
            Sync(cancel: true, interrupted: true);
        }
        else if (kind == AVAudioSessionInterruptionType.Ended)
        {
            _interrupted = false;
            if (UIApplication.SharedApplication.ApplicationState == UIApplicationState.Active)
            {
                _visible = true;
                _focused = true;
            }
            Sync();
            UpdateDisplayLinkState();
        }
    }

    private void OnWindowResignKey(NSNotification notification)
    {
        if (notification.Object == View?.Window)
        {
            _focused = false;
            ClearActiveTouch();
            PauseDisplayLink();
            Sync(cancel: true);
        }
    }

    private void OnWindowBecomeKey(NSNotification notification)
    {
        if (notification.Object == View?.Window && !_interrupted &&
            UIApplication.SharedApplication.ApplicationState == UIApplicationState.Active)
        {
            _visible = true;
            _focused = true;
            Sync();
            UpdateDisplayLinkState();
        }
    }

    private NFloat DrawableScale()
    {
        NFloat scale = View?.Window?.WindowScene?.Screen?.NativeScale ?? 0;
        if (scale <= 0)
        {
            scale = View?.TraitCollection?.DisplayScale ?? 0;
        }
        if (scale <= 0)
        {
            scale = UIScreen.MainScreen.NativeScale;
        }
        return scale > 0 ? scale : 1;
    }

    private void StartHost(CAMetalLayer layer, int width, int height)
    {
        if (_started || _stopping || string.IsNullOrEmpty(_contentRoot))
        {
            return;
        }
        EnsureDllImportResolver();
        string? backend = Marshal.PtrToStringUTF8(NovaIosBackendName());
        if (!string.Equals(backend, "metal", StringComparison.Ordinal))
        {
            Console.Error.WriteLine($"NovaIos: unexpected native backend '{backend ?? "<null>"}', expected 'metal'.");
            return;
        }
        nint entry = ResolveGameEntry();
        if (entry == nint.Zero)
        {
            Console.Error.WriteLine("NovaIos: Desktop.Game.Enter pointer is null.");
            return;
        }
        nint layerHandle = layer.Handle;
        int status = NovaIosStart(entry, layerHandle, _contentRoot, width, height);
        if (status == StatusOk)
        {
            _layerHandle = layerHandle;
            _width = width;
            _height = height;
            _started = true;
            EnsureDisplayLink();
        }
        else
        {
            Console.Error.WriteLine($"NovaIos: NovaIosStart failed status={status}");
        }
    }

    private void UpdateLayoutAndSync(bool forceCancel)
    {
        if (_stopping || _metalView == null)
        {
            return;
        }
        NFloat scale = DrawableScale();
        CGSize bounds = _metalView.Bounds.Size;
        int width = bounds.Width > 0 ? (int)Math.Round((double)(bounds.Width * scale)) : 0;
        int height = bounds.Height > 0 ? (int)Math.Round((double)(bounds.Height * scale)) : 0;
        if (width <= 0 || height <= 0)
        {
            _width = 0;
            _height = 0;
            ClearActiveTouch();
            PauseDisplayLink();
            Sync(cancel: true);
            return;
        }

        if (_metalView.ContentScaleFactor != scale)
        {
            _metalView.ContentScaleFactor = scale;
        }
        CAMetalLayer layer = _metalView.MetalLayer;
        if (layer.ContentsScale != scale)
        {
            layer.ContentsScale = scale;
        }
        var drawableSize = new CGSize(width, height);
        if (layer.DrawableSize != drawableSize)
        {
            layer.DrawableSize = drawableSize;
        }

        if (!_started)
        {
            StartHost(layer, width, height);
            Sync(cancel: forceCancel);
            UpdateDisplayLinkState();
            return;
        }

        nint nextLayer = layer.Handle;
        bool layerChanged = nextLayer != _layerHandle;
        bool resized = width != _width || height != _height;
        if (layerChanged || resized || forceCancel)
        {
            _layerHandle = nextLayer;
            _width = width;
            _height = height;
            bool cancelled = ClearActiveTouch();
            Sync(lost: layerChanged, cancel: cancelled || forceCancel);
        }
        else
        {
            Sync();
        }
        UpdateDisplayLinkState();
    }

    private void Sync(bool lost = false, bool cancel = false, bool interrupted = false)
    {
        if (!_started || _stopping)
        {
            return;
        }
        bool sized = _layerHandle != nint.Zero && _width > 0 && _height > 0;
        int flags = (_focused ? FlagFocus : 0) |
                    (_visible ? FlagVisible : 0) |
                    (lost ? FlagLost : 0) |
                    (sized ? FlagSized : 0) |
                    (cancel ? FlagCancel : 0) |
                    ((_interrupted || interrupted) ? FlagInterrupted : 0);
        NovaIosState(flags, _layerHandle, _width, _height);
    }

    private bool ClearActiveTouch()
    {
        bool hadTouch = _pointerDown || _activeTouch != null;
        _pointerDown = false;
        _activeTouch = null;
        return hadTouch;
    }

    private bool TryMapTouchPoint(UITouch touch, out int x, out int y)
    {
        x = 0;
        y = 0;
        if (_metalView == null || _width <= 0 || _height <= 0)
        {
            return false;
        }
        CGPoint point = touch.LocationInView(_metalView);
        CGSize bounds = _metalView.Bounds.Size;
        if (point.X < 0 || point.Y < 0 || point.X > bounds.Width || point.Y > bounds.Height)
        {
            return false;
        }
        NFloat scale = DrawableScale();
        x = Math.Clamp((int)Math.Round((double)(point.X * scale)), 0, _width - 1);
        y = Math.Clamp((int)Math.Round((double)(point.Y * scale)), 0, _height - 1);
        return true;
    }

    internal bool HandleTouchesBegan(NSSet touches)
    {
        if (!IsActive || _pointerDown)
        {
            return false;
        }
        if (touches.AnyObject is not UITouch touch || !TryMapTouchPoint(touch, out int x, out int y))
        {
            return false;
        }
        _activeTouch = touch;
        _pointerDown = true;
        NovaIosInput(KindCapture, 1, x, y);
        return true;
    }

    internal bool HandleTouchesEnded(NSSet touches)
    {
        if (!_started || !_pointerDown || _activeTouch == null || !touches.Contains(_activeTouch))
        {
            return false;
        }
        UITouch touch = _activeTouch;
        _activeTouch = null;
        _pointerDown = false;
        if (!TryMapTouchPoint(touch, out int x, out int y))
        {
            x = Math.Clamp(_width / 2, 0, Math.Max(0, _width - 1));
            y = Math.Clamp(_height / 2, 0, Math.Max(0, _height - 1));
        }
        NovaIosInput(KindUncapture, 1, x, y);
        return true;
    }

    internal bool HandleTouchesCancelled(NSSet touches)
    {
        if (!_pointerDown || (_activeTouch != null && !touches.Contains(_activeTouch)))
        {
            return false;
        }
        ClearActiveTouch();
        Sync(cancel: true);
        return true;
    }

    private void EnsureDisplayLink()
    {
        if (_displayLink != null)
        {
            return;
        }
        _displayLink = CADisplayLink.Create(this, new Selector("onDisplayLink:"));
        _displayLink.AddToRunLoop(NSRunLoop.Main, NSRunLoopMode.Common);
        _displayLink.Paused = !IsActive;
    }

    private void PauseDisplayLink()
    {
        if (_displayLink != null)
        {
            _displayLink.Paused = true;
        }
    }

    private void UpdateDisplayLinkState()
    {
        if (_displayLink != null)
        {
            _displayLink.Paused = !IsActive;
        }
    }

    [Export("onDisplayLink:")]
    private void OnDisplayLink(CADisplayLink link)
    {
        if (!IsActive)
        {
            return;
        }
        int status = NovaIosTick();
        if (status != StatusOk && status != StatusPending && status != StatusCancelled)
        {
            Console.Error.WriteLine($"NovaIos: NovaIosTick failed status={status}");
        }
    }

    private static void RemoveObserver(ref NSObject? observer)
    {
        if (observer != null)
        {
            NSNotificationCenter.DefaultCenter.RemoveObserver(observer);
            observer.Dispose();
            observer = null;
        }
    }

    public void Shutdown()
    {
        if (_stopping)
        {
            return;
        }
        _stopping = true;
        _visible = false;
        _focused = false;
        ClearActiveTouch();

        RemoveObserver(ref _interruptionObserver);
        RemoveObserver(ref _resignKeyObserver);
        RemoveObserver(ref _becomeKeyObserver);

        if (_displayLink != null)
        {
            _displayLink.Invalidate();
            _displayLink.Dispose();
            _displayLink = null;
        }

        if (_started)
        {
            while (NovaIosStop() == StatusPending)
            {
            }
            _started = false;
        }

        _layerHandle = nint.Zero;
        _width = 0;
        _height = 0;
    }

    protected override void Dispose(bool disposing)
    {
        if (disposing)
        {
            Shutdown();
        }
        base.Dispose(disposing);
    }
}
