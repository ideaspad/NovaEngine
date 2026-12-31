// HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED: LBPORT-03 minimal iOS managed transport probe (ADR-0031).
// Requires Apple Silicon macOS + Xcode 27+ + .NET 10 iOS NativeAOT workload and physical arm64 iOS 15.0+.
// Zero JIT and zero dynamic code generation; all native symbols are statically linked.
using System;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
#if !NOVA_LB03_HOST
using System.Runtime.Versioning;
using System.Threading;
using Foundation;
using UIKit;

[assembly: SupportedOSPlatform("ios15.0")]
#endif

namespace Nova.Probe;

#if !NOVA_LB03_HOST
public static class Program
{
    private const string TransportLibrary = "nova_transport";
    private const string InternalLibrary = "__Internal";
    private static int _resolverInstalled;

    private static void EnsureStaticResolver()
    {
        if (Interlocked.Exchange(ref _resolverInstalled, 1) != 0)
        {
            return;
        }
        // Under NativeAOT, DirectPInvoke resolves static symbols directly at link time.
        // Installing the main-program handle resolver keeps P/Invoke static-only without
        // attempting any dynamic library lookup on iOS.
        NativeLibrary.SetDllImportResolver(typeof(Transport).Assembly, static (name, _, _) =>
            name == TransportLibrary || name == InternalLibrary ? NativeLibrary.GetMainProgramHandle() : nint.Zero);
    }

    [DynamicDependency(DynamicallyAccessedMemberTypes.PublicMethods | DynamicallyAccessedMemberTypes.NonPublicMethods, typeof(Transport))]
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(AppDelegate))]
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(ProbeSceneDelegate))]
    [DynamicDependency(DynamicallyAccessedMemberTypes.All, typeof(ProbeViewController))]
    public static void Main(string[] args)
    {
        EnsureStaticResolver();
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
            if (scene.Delegate is ProbeSceneDelegate owner)
            {
                owner.Shutdown();
            }
        }
    }
}

[Register("ProbeSceneDelegate")]
public sealed class ProbeSceneDelegate : UIWindowSceneDelegate
{
    private ProbeViewController? _controller;

    public override UIWindow? Window { get; set; }

    public override void WillConnect(UIScene scene, UISceneSession session, UISceneConnectionOptions options)
    {
        if (scene is not UIWindowScene windowScene || Window != null)
        {
            return;
        }
        _controller = new ProbeViewController();
        Window = new UIWindow(windowScene) { RootViewController = _controller };
        Window.MakeKeyAndVisible();
        _controller.ReportCreated();
        if (scene.ActivationState == UISceneActivationState.ForegroundActive)
        {
            _controller.OnResume();
        }
    }

    public override void WillResignActive(UIScene scene) => _controller?.OnPause();
    public override void DidEnterBackground(UIScene scene) => _controller?.OnBackground();
    public override void DidBecomeActive(UIScene scene) => _controller?.OnResume();
    public override void DidDisconnect(UIScene scene) => Shutdown();

    internal void Shutdown()
    {
        _controller?.OnTerminate();
        _controller = null;
        Window = null;
    }
}

[Register("ProbeViewController")]
internal sealed class ProbeViewController : UIViewController
{
    private UILabel? _label;
    private UILongPressGestureRecognizer? _finishSession;
    private readonly ProbeLifecycle _session;

    public ProbeViewController()
    {
        _session = new ProbeLifecycle(Report, Architecture.Arm64);
    }

    public void ReportCreated() => _session.ReportCreated();
    public void OnResume() => _session.OnResume();
    public void OnPause() => _session.OnPause();
    public void OnTerminate() => _session.OnTerminate();

    public void OnBackground()
    {
        // Losing focus alone (e.g. Control Center) must not satisfy the device gate.
        if (!_session.Terminated)
        {
            _session.OnPause();
            Report("scene background");
        }
    }

    private void Report(string message)
    {
        string bundleId = NSBundle.MainBundle.BundleIdentifier ?? "org.novaengine.lbport03";
        Console.WriteLine($"NOVA_LB03 {bundleId} {Environment.ProcessId} {message}");
        if (_label != null)
        {
            _label.Text = message;
        }
    }

    public override void LoadView()
    {
        var root = new UIView()
        {
            BackgroundColor = UIColor.Black
        };
        _label = new UILabel(root.Bounds)
        {
            TextColor = UIColor.White,
            Lines = 0,
            AutoresizingMask = UIViewAutoresizing.FlexibleWidth | UIViewAutoresizing.FlexibleHeight
        };
        root.AddSubview(_label);
        // The OS may kill a backgrounded process without WillTerminate.
        // End the capture while the foreground console is still attached.
        _finishSession = new UILongPressGestureRecognizer(gesture =>
        {
            if (gesture.State == UIGestureRecognizerState.Began)
            {
                OnTerminate();
            }
        }) { NumberOfTouchesRequired = 3, MinimumPressDuration = 1.5 };
        root.AddGestureRecognizer(_finishSession);
        View = root;
    }
}
#endif

// TEST-010-07. Keep the token, dispatch and cleanup logic identical on device and host.
internal sealed unsafe class ProbeLifecycle
{
    private readonly Action<string> _report;
    private readonly Architecture _architecture;

    internal ProbeLifecycle(Action<string> report, Architecture architecture)
    {
        _report = report;
        _architecture = architecture;
    }

    private const string Library = "__Internal";
    private const uint Ok = 0;
    private const uint Stale = 3;

    private uint _id;
    private uint _generation;
    private bool _created;
    private bool _active;
    private bool _resumed;
    private bool _terminated;

    internal bool Terminated => _terminated;

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeOpen(out uint id, out uint generation);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeClose(uint id, uint generation);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeDispatch(uint id, uint generation, uint serial, nint cookie, nint callback);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Count(nint cookie, uint id, uint generation, uint serial)
    {
        if (cookie == nint.Zero || id == 0 || generation == 0 || serial != 1)
        {
            return Stale;
        }
        ++*(uint*)cookie;
        return Ok;
    }

    [DynamicDependency(DynamicallyAccessedMemberTypes.PublicMethods | DynamicallyAccessedMemberTypes.NonPublicMethods, typeof(Transport))]
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static int RunSharedTransport(out string capturedOutput)
    {
        TextWriter previousOut = Console.Out;
        TextWriter previousErr = Console.Error;
        using var buffer = new StringWriter();
        try
        {
            Console.SetOut(buffer);
            Console.SetError(buffer);
            int status = Transport.Run();
            capturedOutput = buffer.ToString().Trim();
            return status;
        }
        finally
        {
            Console.SetOut(previousOut);
            Console.SetError(previousErr);
        }
    }

    public void ReportCreated()
    {
        if (_created)
        {
            return;
        }
        _created = true;
        _report($"create {RuntimeInformation.FrameworkDescription} {RuntimeInformation.ProcessArchitecture} ptrBits={IntPtr.Size * 8}");
    }

    public void OnResume()
    {
        if (_terminated || _active)
        {
            return;
        }
        try
        {
            if (IntPtr.Size != 8 || RuntimeInformation.ProcessArchitecture != _architecture)
            {
                throw new InvalidOperationException($"expected 64-bit {_architecture}, got {RuntimeInformation.ProcessArchitecture} ({IntPtr.Size * 8}-bit)");
            }

            int transportStatus = RunSharedTransport(out string v04Line);
            if (transportStatus != 0)
            {
                throw new InvalidOperationException($"shared transport failed ({transportStatus}): {v04Line}");
            }
            if (!string.IsNullOrEmpty(v04Line))
            {
                _report(v04Line);
            }

            uint previousId = _id;
            uint previousGeneration = _generation;
            if (NovaProbeOpen(out _id, out _generation) != Ok || _id == 0 || _generation == 0)
            {
                throw new InvalidOperationException("NovaProbeOpen failed");
            }
            _active = true;

            if (previousId == 0)
            {
                _report($"ready V04 token={_id}/{_generation}");
                return;
            }
            if (previousId == _id && previousGeneration == _generation)
            {
                throw new InvalidOperationException("reopened runtime reused stale token");
            }

            // Keep only the previous value token across pause/resume. Dispatch borrows this
            // stack counter synchronously on the main thread and must never invoke stale tokens.
            uint calls = 0;
            int attempted = 0, rejected = 0;
            delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint> completion = &Count;
            while (attempted < 2)
            {
                ++attempted;
                if (NovaProbeDispatch(previousId, previousGeneration, 1, (nint)(&calls), (nint)completion) != Stale || calls != 0)
                {
                    throw new InvalidOperationException("late callback delivered to stale token");
                }
                ++rejected;
            }
            uint staleDelivered = calls;
            if (NovaProbeDispatch(_id, _generation, 2, (nint)(&calls), (nint)completion) != Stale || calls != 0)
            {
                throw new InvalidOperationException("wrong serial accepted on live token");
            }
            if (NovaProbeDispatch(_id, _generation, 1, (nint)(&calls), (nint)completion) != Ok || calls != 1)
            {
                throw new InvalidOperationException("live callback not delivered");
            }

            _resumed = true;
            _report($"resumed V04 token={_id}/{_generation} stale={staleDelivered} callbacks={calls} attempted={attempted} rejected={rejected}");
        }
        catch (Exception error)
        {
            _report($"FAIL {error.GetType().Name}: {error.Message}");
        }
    }

    public void OnPause()
    {
        if (!_active)
        {
            return;
        }
        try
        {
            uint status = NovaProbeClose(_id, _generation);
            if (status == Ok)
            {
                _active = false;
                _report($"paused token={_id}/{_generation}");
            }
            else
            {
                _report($"FAIL close status={status}");
            }
        }
        catch (Exception error)
        {
            _report($"FAIL {error.GetType().Name}: {error.Message}");
        }
    }

    public void OnTerminate()
    {
        if (_terminated)
        {
            return;
        }
        _terminated = true;
        if (_active)
        {
            OnPause();
        }
        _report(!_active && _resumed ? "destroyed" : "FAIL incomplete lifetime");
    }
}
