// TEST-010-07. Exercise the same lifecycle on desktop CoreCLR. No UIKit or device receipt.
using System;
using System.Runtime.InteropServices;

namespace Nova.Probe;

internal static class HostProbe
{
    [DllImport("nova_transport", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeOpen(out uint id, out uint generation);

    [DllImport("nova_transport", CallingConvention = CallingConvention.Cdecl)]
    private static extern uint NovaProbeClose(uint id, uint generation);

    // Fill the real registry before a retry, then again after termination to catch leaks.
    private static void AtCapacity(Action? attempt)
    {
        const uint capacityError = 6;
        var slots = new (uint id, uint generation)[64];
        int opened = 0;
        try
        {
            for (; opened < slots.Length; ++opened)
            {
                if (NovaProbeOpen(out slots[opened].id, out slots[opened].generation) != 0)
                    throw new InvalidOperationException($"registry exhausted after {opened} slots");
            }
            if (NovaProbeOpen(out _, out _) != capacityError)
                throw new InvalidOperationException("unexpected capacity result");
            attempt?.Invoke();
        }
        finally
        {
            while (opened > 0)
            {
                var slot = slots[--opened];
                if (NovaProbeClose(slot.id, slot.generation) != 0)
                    throw new InvalidOperationException($"failed to close {slot.id}/{slot.generation}");
            }
        }
    }

    public static int Main(string[] args)
    {
        if (args.Length != 2 || args[1] is not ("normal" or "exhausted" or "incomplete"))
            return 2;
        // Both imports must see the same registry. Resolve only the library built for this run.
        nint library = NativeLibrary.Load(args[0]);
        NativeLibrary.SetDllImportResolver(typeof(Transport).Assembly, (name, _, _) =>
            name is "nova_transport" or "__Internal" ? library : nint.Zero);
        var session = new ProbeLifecycle(message => Console.WriteLine($"HOST {message}"), Architecture.X64);
        session.ReportCreated();
        session.ReportCreated();
        session.OnResume();
        session.OnResume();
        session.OnPause();
        session.OnPause();
        if (args[1] == "exhausted")
        {
            AtCapacity(session.OnResume);
        }
        if (args[1] != "incomplete")
        {
            session.OnResume();
            session.OnResume();
        }
        session.OnTerminate();
        session.OnTerminate();
        session.OnResume();
        session.OnPause();
        AtCapacity(null);
        Console.WriteLine("HOST capacity restored=64");
        return 0;
    }
}
