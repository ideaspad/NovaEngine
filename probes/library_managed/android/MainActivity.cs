using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Android.App;
using Android.Content.PM;
using Android.OS;
using Android.Util;
using Android.Widget;

namespace Nova.Probe;

// TEST-010-07. Only the Activity owns the native instance across Android events.
[Activity(Name = "org.novaengine.lbport04.MainActivity", MainLauncher = true,
          LaunchMode = LaunchMode.SingleTask, Exported = true)]
public sealed unsafe class MainActivity : Activity
{
    private const string Library = "nova_transport";
    private const uint Stale = 3;
    private uint id, generation;
    private bool active;
    private bool resumed;
    private string? run;
    private TextView? view;

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeOpen(out uint id, out uint generation);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeClose(uint id, uint generation);
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeDispatch(uint id, uint generation, uint serial, nint cookie, nint callback);

    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    private static uint Count(nint cookie, uint id, uint generation, uint serial)
    {
        ++*(uint*)cookie;
        return serial == 1 ? 0u : Stale;
    }

    private void Report(string message)
    {
        Log.Info("NovaLB04", $"{PackageName}/{run} {System.Environment.ProcessId} {message}");
        if (view != null) view.Text = message;
    }

    protected override void OnCreate(Bundle? state)
    {
        base.OnCreate(state);
        run = Intent?.GetStringExtra("run");
        view = new TextView(this);
        SetContentView(view);
        Report($"create {RuntimeInformation.FrameworkDescription} {RuntimeInformation.ProcessArchitecture}");
    }

    protected override void OnResume()
    {
        base.OnResume();
        try
        {
            if (active) throw new InvalidOperationException("duplicate resume");
            int result = Transport.Run();
            if (result != 0) throw new InvalidOperationException($"shared transport {result}");
            uint previousId = id, previousGeneration = generation;
            if (NovaProbeOpen(out id, out generation) != 0)
                throw new InvalidOperationException("open");
            active = true;
            if (previousId == 0)
            {
                Report($"ready V04 token={id}/{generation}");
                return;
            }

            // Keep only the previous value message. Never reuse a managed pointer
            // after pause. Dispatch borrows this counter synchronously.
            uint calls = 0;
            delegate* unmanaged[Cdecl]<nint, uint, uint, uint, uint> completion = &Count;
            for (int replay = 0; replay < 2; ++replay)
                if (NovaProbeDispatch(previousId, previousGeneration, 1, (nint)(&calls), (nint)completion) != Stale || calls != 0)
                    throw new InvalidOperationException("late callback");
            uint stale = calls;
            if (NovaProbeDispatch(id, generation, 1, (nint)(&calls), (nint)completion) != 0 || calls != 1)
                throw new InvalidOperationException("new callback");
            resumed = true;
            Report($"resumed V04 token={id}/{generation} stale={stale} callbacks={calls}");
            Finish();
        }
        catch (Exception error)
        {
            Report($"FAIL {error}");
            Finish();
        }
    }

    protected override void OnPause()
    {
        try
        {
            if (active && NovaProbeClose(id, generation) == 0)
            {
                active = false;
                Report($"paused token={id}/{generation}");
            }
            else Report("FAIL close");
        }
        catch (Exception error) { Report($"FAIL {error}"); }
        finally { base.OnPause(); }
    }

    protected override void OnDestroy()
    {
        Report(!active && resumed ? "destroyed" : "FAIL incomplete lifetime");
        base.OnDestroy();
    }
}
