#nullable enable

using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text.Json;
using Microsoft.Win32.SafeHandles;
using Nova.Assets;

namespace Nova.Effects;

public enum EffectStatus : uint
{
    Ok = 0, Invalid = 1, Capacity = 2, Dependency = 3, Cycle = 4, Stale = 5, Failed = 6, Version = 7
}

public sealed class EffectException : InvalidOperationException
{
    public EffectStatus Status { get; }

    internal EffectException(EffectStatus status) : base($"NovaEffects returned {status}") => Status = status;
}

[StructLayout(LayoutKind.Sequential)]
public readonly record struct EffectEmitter(ulong LocalId, ulong TextureGuid, ulong TextureLocalId,
                                             uint Count, uint LifetimeMs, uint Capacity, uint Seed);

[StructLayout(LayoutKind.Sequential)]
public readonly record struct EffectDependency(ulong Emitter, ulong Prerequisite);

[StructLayout(LayoutKind.Sequential)]
public readonly record struct EffectState(ulong LocalId, uint Requested, uint Accepted, uint Dropped, uint Live);

/// <summary>Local centre and extent, age in seconds and colour as 0xRRGGBBAA.</summary>
[StructLayout(LayoutKind.Sequential)]
public readonly record struct EffectParticle(ulong LocalId, float X, float Y, float Width,
                                              float Height, float Age, uint Rgba);

/// <summary>Comparable simulation values. Pass the original Step result to Read, not a reconstructed value.</summary>
public readonly record struct EffectReport(ulong Generation, ulong Tick, ulong ClockUs, uint Live, bool Duplicate)
{
    // Keep reports detached from the player and its native handle. Copies retain their
    // origin, but a deserialized report or a "with" edit of an old tick cannot read it.
    private readonly ulong owner;
    private readonly ulong issuedTick;

    internal EffectReport(EffectNative.Report row, ulong owner)
        : this(row.Generation, row.Tick, row.ClockUs, row.Live, row.Duplicate != 0)
    {
        this.owner = owner;
        issuedTick = row.Tick;
    }

    internal bool IssuedBy(ulong player) => owner == player && issuedTick == Tick;

    // Recorded timelines compare the same five public values across runs.
    public bool Equals(EffectReport other) => Generation == other.Generation && Tick == other.Tick
        && ClockUs == other.ClockUs && Live == other.Live && Duplicate == other.Duplicate;

    public override int GetHashCode() => HashCode.Combine(Generation, Tick, ClockUs, Live, Duplicate);
}

/// <summary>Rows are in execution order. Each state's Live rows are contiguous in Particles.</summary>
public sealed record EffectSnapshot(EffectReport Report, ReadOnlyMemory<EffectState> States,
                                    ReadOnlyMemory<EffectParticle> Particles);

/// <summary>Emitter declarations and explicit edges. The native service validates and schedules the plan.</summary>
public sealed class EffectPlan
{
    private readonly EffectEmitter[] emitters;
    private readonly EffectDependency[] dependencies;
    public IReadOnlyList<EffectEmitter> Emitters { get; }
    public IReadOnlyList<EffectDependency> Dependencies { get; }

    public EffectPlan(EffectEmitter[] emitters, EffectDependency[] dependencies)
    {
        ArgumentNullException.ThrowIfNull(emitters);
        ArgumentNullException.ThrowIfNull(dependencies);
        this.emitters = (EffectEmitter[])emitters.Clone();
        this.dependencies = (EffectDependency[])dependencies.Clone();
        Emitters = Array.AsReadOnly(this.emitters);
        Dependencies = Array.AsReadOnly(this.dependencies);
    }

    private static ulong Local(JsonElement id) =>
        ulong.Parse(id.GetString()!, NumberStyles.None, CultureInfo.InvariantCulture);

    /// <summary>Import an already checked source or packaged effect. Pass a GUID resolved by the graph.</summary>
    public static EffectPlan FromGraph(AssetGraph graph, string effectGuid)
    {
        ArgumentNullException.ThrowIfNull(graph);
        ArgumentNullException.ThrowIfNull(effectGuid);
        if (!graph.Assets.TryGetValue(effectGuid, out var effect))
            throw new AssetFault("missing_target", effectGuid);
        if (!graph.EmitterOrder.ContainsKey(effectGuid))
            throw new AssetFault("wrong_type", graph.Identities.Paths[effectGuid], "/type");

        // Preserve declaration order even when a prerequisite occurs later in the file.
        var items = effect.GetProperty("emitters");
        var rows = new EffectEmitter[items.GetArrayLength()];
        var edges = new List<EffectDependency>();
        int index = 0;
        foreach (var item in items.EnumerateArray())
        {
            ulong id = Local(item.GetProperty("localId"));
            ulong image = 0, slice = 0;
            if (item.TryGetProperty("texture", out var texture))
            {
                string path = $"/emitters/{index}/texture";
                string target = graph.Targets[(effectGuid, path)];
                image = ulong.Parse(target, NumberStyles.AllowHexSpecifier, CultureInfo.InvariantCulture);
                if (texture.TryGetProperty("localId", out var local)) slice = Local(local);
            }
            rows[index++] = new EffectEmitter(id, image, slice, item.GetProperty("count").GetUInt32(),
                item.GetProperty("lifetimeMs").GetUInt32(), item.GetProperty("capacity").GetUInt32(),
                item.GetProperty("seed").GetUInt32());
            if (item.TryGetProperty("dependencies", out var deps))
                foreach (var prerequisite in deps.EnumerateArray())
                    edges.Add(new EffectDependency(id, Local(prerequisite)));
        }
        return new EffectPlan(rows, edges.ToArray());
    }

    internal EffectNative.Handle Create(ulong generation)
    {
        EffectNative.Check(EffectNative.Create(EffectNative.Abi, generation, emitters, (uint)emitters.Length,
                                               dependencies, (uint)dependencies.Length, out var handle));
        return handle;
    }
}

/// <summary>One native simulation per generation. Only Step advances the selected game clock.</summary>
public sealed class EffectPlayer : IDisposable
{
    private static readonly object allocationLock = new();
    private static ulong lastOwner;
    private readonly ulong owner;
    private readonly EffectNative.Handle handle;
    private readonly int emitterCount;
    private EffectReport latest;

    public ulong Generation { get; }

    /// <summary>Use a fresh SDK generation for every instance, including seed-only replacements.</summary>
    public EffectPlayer(EffectPlan plan) : this(plan, null) { }

    /// <summary>Choose a generation for an externally numbered timeline. Reports still belong to one player.</summary>
    public EffectPlayer(EffectPlan plan, ulong generation) : this(plan, (ulong?)generation) { }

    private EffectPlayer(EffectPlan plan, ulong? generation)
    {
        ArgumentNullException.ThrowIfNull(plan);
        lock (allocationLock) owner = checked(++lastOwner);
        Generation = generation ?? owner;
        emitterCount = plan.Emitters.Count;
        handle = plan.Create(Generation);
    }

    /// <summary>Ticks strictly increase. Pause with zero time and event. Only new nonzero events emit.</summary>
    public EffectReport Step(ulong tick, uint deltaUs, ulong eventId = 0, float x = 0, float y = 0, bool paused = false)
    {
        lock (handle)
        {
            ObjectDisposedException.ThrowIf(handle.IsClosed, this);
            var input = new EffectNative.Input(Generation, tick, eventId, deltaUs, paused ? 1u : 0u, x, y);
            EffectNative.Check(EffectNative.Step(handle, in input, out var result));
            latest = new EffectReport(result, owner);
            return latest;
        }
    }

    private void RequireCurrent(EffectReport report)
    {
        ObjectDisposedException.ThrowIf(handle.IsClosed, this);
        if (!report.IssuedBy(owner) || latest != report) throw new EffectException(EffectStatus.Stale);
    }

    /// <summary>Copy the published tick into new storage, independent of subsequent simulation and disposal.</summary>
    public EffectSnapshot Read(EffectReport report)
    {
        lock (handle)
        {
            RequireCurrent(report);
            var states = new EffectState[emitterCount];
            var particles = new EffectParticle[report.Live];
            Copy(report, states, particles);
            return new EffectSnapshot(report, states, particles);
        }
    }

    /// <summary>Reuse caller-owned arrays. Read only the first plan.Emitters.Count states and report.Live particles.</summary>
    public void Read(EffectReport report, EffectState[] states, EffectParticle[] particles)
    {
        ArgumentNullException.ThrowIfNull(states);
        ArgumentNullException.ThrowIfNull(particles);
        lock (handle)
        {
            RequireCurrent(report);
            Copy(report, states, particles);
        }
    }

    private void Copy(EffectReport report, EffectState[] states, EffectParticle[] particles) =>
        EffectNative.Check(EffectNative.Read(handle, Generation, report.Tick, states, (uint)states.Length,
                                             particles, (uint)particles.Length));

    public void Dispose()
    {
        lock (handle) handle.Dispose();
    }
}

// Only fixed-width blittable rows cross the ABI. Each operation borrows one batch per array.
internal static class EffectNative
{
    internal const uint Abi = 1;
    private const string Library = "NovaEffects";

    internal sealed class Handle : SafeHandleZeroOrMinusOneIsInvalid
    {
        public Handle() : base(true) { }

        protected override bool ReleaseHandle()
        {
            Destroy(handle);
            return true;
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    internal readonly record struct Input(ulong Generation, ulong Tick, ulong EventId,
                                          uint DeltaUs, uint Paused, float X, float Y);

    [StructLayout(LayoutKind.Sequential)]
    internal readonly record struct Report(ulong Generation, ulong Tick, ulong ClockUs, uint Live, uint Duplicate);

    internal static void Check(EffectStatus status)
    {
        if (status != EffectStatus.Ok) throw new EffectException(status);
    }

    [DllImport(Library, EntryPoint = "NovaFxCreate", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern EffectStatus Create(uint abi, ulong generation, [In] EffectEmitter[] emitters,
        uint emitterCount, [In] EffectDependency[] dependencies, uint dependencyCount, out Handle handle);

    [DllImport(Library, EntryPoint = "NovaFxStep", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern EffectStatus Step(Handle handle, in Input input, out Report report);

    [DllImport(Library, EntryPoint = "NovaFxRead", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    internal static extern EffectStatus Read(Handle handle, ulong generation, ulong tick,
        [Out] EffectState[] states, uint stateCapacity, [Out] EffectParticle[] particles, uint particleCapacity);

    [DllImport(Library, EntryPoint = "NovaFxDestroy", ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern void Destroy(nint handle);
}
