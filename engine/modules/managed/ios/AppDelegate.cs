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
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(NovaSceneDelegate))]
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
    public override void WillTerminate(UIApplication application)
    {
        foreach (UIScene scene in application.ConnectedScenes)
        {
            if (scene.Delegate is NovaSceneDelegate owner)
            {
                owner.Shutdown();
            }
        }
    }
}

[Register("NovaSceneDelegate")]
public sealed class NovaSceneDelegate : UIWindowSceneDelegate
{
    private NovaMetalViewController? _controller;

    public override UIWindow? Window { get; set; }

    public override void WillConnect(UIScene scene, UISceneSession session, UISceneConnectionOptions options)
    {
        if (scene is not UIWindowScene windowScene || Window != null)
        {
            return;
        }
        _controller = new NovaMetalViewController();
        Window = new UIWindow(windowScene) { RootViewController = _controller };
        Window.MakeKeyAndVisible();
        if (scene.ActivationState == UISceneActivationState.ForegroundActive)
        {
            _controller.OnDidBecomeActive();
        }
    }

    public override void WillResignActive(UIScene scene) => _controller?.OnWillResignActive();
    public override void DidEnterBackground(UIScene scene) => _controller?.OnDidEnterBackground();
    public override void WillEnterForeground(UIScene scene) => _controller?.OnWillEnterForeground();
    public override void DidBecomeActive(UIScene scene) => _controller?.OnDidBecomeActive();
    public override void DidDisconnect(UIScene scene) => Shutdown();

    internal void Shutdown()
    {
        _controller?.Shutdown();
        _controller = null;
        Window = null;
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
        TranslatesAutoresizingMaskIntoConstraints = false;
    }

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
    private CAMetalLayer? _metalLayer;
#if NOVA_LIBRARY_DEVELOPMENT
    private UILongPressGestureRecognizer? _finishSession;
#endif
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
    private bool _audioActive;
    private bool _statePending;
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
        // Locate the startup package. The native host mounts the revisions in
        // packages.hpp and validates each delivery's own pack list.
        static bool HasStartup(string slot) =>
            File.Exists(Path.Combine(slot, "delivery.json")) &&
            File.Exists(Path.Combine(slot, "catalog.json")) &&
            File.Exists(Path.Combine(slot, "startup.pack"));

        string alternate = Path.Combine(root, "q");
        return HasStartup(Path.Combine(root, "p")) &&
               (!Directory.Exists(alternate) || HasStartup(alternate));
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
        var container = new UIView { BackgroundColor = UIColor.Black };
        _metalView = new NovaMetalView(CGRect.Empty, this);
#if NOVA_LIBRARY_DEVELOPMENT
        // The sample can close cleanly without relying on iOS delivering
        // WillTerminate when a background process is killed.
        _finishSession = new UILongPressGestureRecognizer(gesture =>
        {
            if (gesture.State == UIGestureRecognizerState.Began)
            {
                Shutdown();
            }
        }) { NumberOfTouchesRequired = 3, MinimumPressDuration = 1.5 };
        _metalView.AddGestureRecognizer(_finishSession);
#endif
        container.AddSubview(_metalView);
        UILayoutGuide safe = container.SafeAreaLayoutGuide;
        NSLayoutConstraint.ActivateConstraints(new[] {
            _metalView.LeadingAnchor.ConstraintEqualTo(safe.LeadingAnchor),
            _metalView.TrailingAnchor.ConstraintEqualTo(safe.TrailingAnchor),
            _metalView.TopAnchor.ConstraintEqualTo(safe.TopAnchor),
            _metalView.BottomAnchor.ConstraintEqualTo(safe.BottomAnchor),
        });
        View = container;
    }

    public override void ViewDidLoad()
    {
        base.ViewDidLoad();
        _contentRoot = ResolveContentRoot();
        if (string.IsNullOrEmpty(_contentRoot))
        {
            Console.Error.WriteLine("NovaIos: missing bundled startup content in NSBundle.MainBundle.");
        }

        _interruptionObserver = AVAudioSession.Notifications.ObserveInterruption(OnAudioSessionInterruption);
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
            static _ => { },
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
        _interrupted = false;
        ClearActiveTouch();
        PauseDisplayLink();
        Sync(cancel: true);
        SetAudioActive(false);
        // The native host retains its old surface until Recover retires it.
        DetachLayer();
    }

    public void OnWillEnterForeground()
    {
        _visible = true;
        UpdateLayoutAndSync(forceCancel: false);
    }

    public void OnDidBecomeActive()
    {
        if (_stopping)
        {
            return;
        }
        _visible = true;
        _focused = View?.Window?.IsKeyWindow == true;
        _interrupted = false;
        SetAudioActive(true);
        UpdateLayoutAndSync(forceCancel: false);
        UpdateDisplayLinkState();
    }

    public override void DidReceiveMemoryWarning()
    {
        base.DidReceiveMemoryWarning();
        if (_started && !_stopping)
        {
            GC.Collect(GC.MaxGeneration, GCCollectionMode.Optimized, blocking: false);
        }
    }

    private void SetAudioActive(bool active)
    {
        if (_audioActive == active)
        {
            return;
        }
        var session = AVAudioSession.SharedInstance();
        NSError? error = active ? session.SetCategory(AVAudioSessionCategory.Ambient) : null;
        if (error == null && session.SetActive(active, out error))
        {
            _audioActive = active;
        }
        else
        {
            Console.Error.WriteLine($"NovaIos: audio session active={active} failed: {error}");
        }
    }

    private void OnAudioSessionInterruption(object? sender, AVAudioSessionInterruptionEventArgs args)
    {
        var kind = args.InterruptionType;
        // Older deployments may deliver a delayed background suspension
        // after returning to the foreground. It is not a new interruption.
        if (kind == AVAudioSessionInterruptionType.Began &&
            args.Reason == AVAudioSessionInterruptionReason.AppWasSuspended)
        {
            return;
        }
        InvokeOnMainThread(() => ApplyInterruption(kind));
    }

    private void ApplyInterruption(AVAudioSessionInterruptionType kind)
    {
        if (_stopping)
        {
            return;
        }
        if (kind == AVAudioSessionInterruptionType.Began)
        {
            _audioActive = false;
            _interrupted = true;
            _focused = false;
            ClearActiveTouch();
            PauseDisplayLink();
            Sync(cancel: true, interrupted: true);
        }
        else if (kind == AVAudioSessionInterruptionType.Ended)
        {
            _interrupted = false;
            if (View?.Window?.IsKeyWindow == true &&
                View.Window.WindowScene?.ActivationState == UISceneActivationState.ForegroundActive)
            {
                _visible = true;
                _focused = true;
                SetAudioActive(true);
            }
            UpdateLayoutAndSync(forceCancel: false);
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
            View?.Window?.WindowScene?.ActivationState == UISceneActivationState.ForegroundActive)
        {
            _visible = true;
            _focused = true;
            UpdateLayoutAndSync(forceCancel: false);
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
            // A partially opened runtime can still own resources to drain.
            while (NovaIosStop() == StatusPending) { }
            Shutdown();
        }
    }

    private void DetachLayer()
    {
        _metalLayer?.RemoveFromSuperLayer();
        _metalLayer?.Dispose();
        _metalLayer = null;
    }

    private void UpdateLayoutAndSync(bool forceCancel)
    {
        if (_stopping || _metalView == null)
        {
            return;
        }
        if (!_visible || !_focused || _interrupted || _metalView.Window == null)
        {
            PauseDisplayLink();
            Sync(cancel: ClearActiveTouch() || forceCancel);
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
        if (_metalLayer == null)
        {
            _metalLayer = new CAMetalLayer();
            _metalView.Layer.AddSublayer(_metalLayer);
        }
        CAMetalLayer layer = _metalLayer;
        CATransaction.Begin();
        CATransaction.DisableActions = true;
        layer.Frame = _metalView.Bounds;
        if (layer.ContentsScale != scale)
        {
            layer.ContentsScale = scale;
        }
        var drawableSize = new CGSize(width, height);
        if (layer.DrawableSize != drawableSize)
        {
            layer.DrawableSize = drawableSize;
        }
        CATransaction.Commit();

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
            if (layerChanged)
            {
                Sync(lost: true, cancel: true);
            }
            Sync(cancel: cancelled || forceCancel);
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
        bool sized = IsActive && _metalLayer != null;
        int flags = (_focused && !lost ? FlagFocus : 0) |
                    (_visible ? FlagVisible : 0) |
                    (lost ? FlagLost : 0) |
                    (sized ? FlagSized : 0) |
                    (cancel ? FlagCancel : 0) |
                    ((_interrupted || interrupted) ? FlagInterrupted : 0);
        int status = NovaIosState(flags, sized ? _layerHandle : nint.Zero, _width, _height);
        _statePending = status == StatusPending;
        if (status != StatusOk && !_statePending)
        {
            Console.Error.WriteLine($"NovaIos: NovaIosState failed status={status}");
            Shutdown();
        }
    }

    private bool ClearActiveTouch()
    {
        bool hadTouch = _pointerDown || _activeTouch != null;
        _pointerDown = false;
        _activeTouch = null;
        return hadTouch;
    }

    // Match the native entry, including releases outside the view.
    private static bool TryPixel(NFloat point, NFloat extent, int pixels, out int result)
    {
        result = 0;
        if (!(extent > 0) || pixels <= 0)
        {
            return false;
        }
        double scaled = Math.Floor((double)point * pixels / (double)extent);
        if (!(scaled >= int.MinValue && scaled <= int.MaxValue))
        {
            return false;
        }
        result = (int)scaled;
        return true;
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
        return TryPixel(point.X, bounds.Width, _width, out x) &&
               TryPixel(point.Y, bounds.Height, _height, out y);
    }

    internal bool HandleTouchesBegan(NSSet touches)
    {
        if (!IsActive || _statePending || _pointerDown)
        {
            return false;
        }
        if (touches.AnyObject is not UITouch touch || !TryMapTouchPoint(touch, out int x, out int y))
        {
            return false;
        }
        if (NovaIosInput(KindCapture, 1, x, y) != StatusOk)
        {
            return false;
        }
        _activeTouch = touch;
        _pointerDown = true;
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
        if (!TryMapTouchPoint(touch, out int x, out int y) ||
            NovaIosInput(KindUncapture, 1, x, y) != StatusOk)
        {
            Sync(cancel: true);
        }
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
        if (_statePending)
        {
            Sync();
            return;
        }
        int status = NovaIosTick();
        if (status == StatusPending)
        {
            // Resource warm-up does not cancel or advance the input generation.
            Sync();
        }
        else if (status == StatusCancelled)
        {
            ClearActiveTouch();
            Sync(cancel: true);
        }
        else if (status != StatusOk)
        {
            Console.Error.WriteLine($"NovaIos: NovaIosTick failed status={status}");
            Shutdown();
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
        SetAudioActive(false);
        RemoveObserver(ref _resignKeyObserver);
        RemoveObserver(ref _becomeKeyObserver);
#if NOVA_LIBRARY_DEVELOPMENT
        if (_finishSession != null)
        {
            _metalView?.RemoveGestureRecognizer(_finishSession);
            _finishSession.Dispose();
            _finishSession = null;
        }
#endif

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

        DetachLayer();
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
