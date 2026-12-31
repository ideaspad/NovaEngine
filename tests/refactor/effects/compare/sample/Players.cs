using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using Nova.Effects;

// Single-owner, serialized access. Both implementations use the same ABI,
// handle ownership, marshalling and snapshot allocation in the timed loop.
internal sealed class Players : IDisposable
{
    private const uint Abi = 1;
    private readonly Handle handle;
    private readonly ulong generation;
    private EffectReport latest;

    public uint StepCalls { get; private set; }
    public uint ReadCalls { get; private set; }

    private Players(bool legacy, EffectEmitter emitter, ulong generation)
    {
        this.generation = generation;
        handle = new Handle(legacy, emitter, generation);
    }

    public static Players Open(string variant, EffectPlan plan, ulong generation)
    {
        bool legacy = variant switch
        {
            "A" => true,
            "B" => false,
            _ => throw new ArgumentOutOfRangeException(nameof(variant))
        };
        if (plan.Emitters.Count != 1 || plan.Dependencies.Count != 0)
            throw new ArgumentException("Expected one emitter with no dependencies.", nameof(plan));
        if (Marshal.SizeOf<EffectEmitter>() != 40 || Marshal.SizeOf<Input>() != 40 ||
            Marshal.SizeOf<Report>() != 32 || Marshal.SizeOf<EffectState>() != 24 ||
            Marshal.SizeOf<EffectParticle>() != 32)
            throw new InvalidOperationException("Unexpected Effects ABI row size.");
        return new Players(legacy, plan.Emitters[0], generation);
    }

    public EffectReport Step(StepInput input)
    {
        ObjectDisposedException.ThrowIf(handle.IsClosed, this);
        var row = new Input(generation, input.Tick, input.EventId, input.DeltaUs, 0, input.X, input.Y);
        Report report;
        var status = handle.Legacy ? NovaLegacyStep(handle, in row, out report)
                                   : NovaFxStep(handle, in row, out report);
        ++StepCalls;
        Check(status);
        latest = new EffectReport(report.Generation, report.Tick, report.ClockUs, report.Live, report.Duplicate != 0);
        return latest;
    }

    public EffectSnapshot Read(EffectReport report)
    {
        ObjectDisposedException.ThrowIf(handle.IsClosed, this);
        if (report.Tick == 0 || latest != report) throw new InvalidOperationException("Stale effect report.");
        var states = new EffectState[1];
        var particles = new EffectParticle[report.Live];
        var status = handle.Legacy
            ? NovaLegacyRead(handle, generation, report.Tick, states, 1, particles, report.Live)
            : NovaFxRead(handle, generation, report.Tick, states, 1, particles, report.Live);
        ++ReadCalls;
        Check(status);
        return new EffectSnapshot(report, states, particles);
    }

    public void Dispose() => handle.Dispose();

    private static void Check(EffectStatus status)
    {
        if (status != EffectStatus.Ok) throw new InvalidOperationException($"Effect service returned {status}.");
    }

    private sealed class Handle : SafeHandleZeroOrMinusOneIsInvalid
    {
        internal bool Legacy { get; }

        internal Handle(bool legacy, EffectEmitter emitter, ulong generation) : base(true)
        {
            Legacy = legacy;
            nint value;
            var status = legacy ? NovaLegacyCreate(Abi, generation, in emitter, 1, 0, 0, out value)
                                : NovaFxCreate(Abi, generation, in emitter, 1, 0, 0, out value);
            Check(status);
            SetHandle(value);
            if (IsInvalid) throw new InvalidOperationException("Effect service returned no instance.");
        }

        protected override bool ReleaseHandle()
        {
            if (Legacy) NovaLegacyDestroy(handle);
            else NovaFxDestroy(handle);
            return true;
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    private readonly record struct Input(ulong Generation, ulong Tick, ulong EventId,
                                         uint DeltaUs, uint Paused, float X, float Y);

    [StructLayout(LayoutKind.Sequential)]
    private readonly record struct Report(ulong Generation, ulong Tick, ulong ClockUs, uint Live, uint Duplicate);

    [DllImport("NovaFxLegacy", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern EffectStatus NovaLegacyCreate(uint abi, ulong generation, in EffectEmitter emitter,
        uint count, nint dependencies, uint dependencyCount, out nint handle);

    [DllImport("NovaFxLegacy", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern EffectStatus NovaLegacyStep(Handle handle, in Input input, out Report report);

    [DllImport("NovaFxLegacy", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern EffectStatus NovaLegacyRead(Handle handle, ulong generation, ulong tick,
        [Out] EffectState[] states, uint stateCapacity, [Out] EffectParticle[] particles, uint particleCapacity);

    [DllImport("NovaFxLegacy", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern void NovaLegacyDestroy(nint handle);

    [DllImport("NovaEffects", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern EffectStatus NovaFxCreate(uint abi, ulong generation, in EffectEmitter emitter,
        uint count, nint dependencies, uint dependencyCount, out nint handle);

    [DllImport("NovaEffects", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern EffectStatus NovaFxStep(Handle handle, in Input input, out Report report);

    [DllImport("NovaEffects", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern EffectStatus NovaFxRead(Handle handle, ulong generation, ulong tick,
        [Out] EffectState[] states, uint stateCapacity, [Out] EffectParticle[] particles, uint particleCapacity);

    [DllImport("NovaEffects", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern void NovaFxDestroy(nint handle);
}
