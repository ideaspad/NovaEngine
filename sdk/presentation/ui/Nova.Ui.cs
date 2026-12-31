#nullable enable
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using Nova.Assets;

namespace Nova.Ui;

public enum UiStatus : uint
{
    Ok, InvalidArgument, InvalidTree, InvalidAction, MissingResource, MeasureFailed,
    Capacity, Stale, NotPresented, Unavailable, Reentrant, IncompatibleAbi
}

public enum UiKind : uint { Panel, Button, Text, Image, EffectSlot, Scroll, List, TextInput, Layer }
public enum UiFlow : uint { Stack, Row, Column }
public enum UiAlign : uint { Start, Center, End, Stretch }
public enum UiInput : uint { Pass, Block, Receive }
public enum UiBlend : uint { Alpha, Opaque, Additive, PremultipliedAlpha }

[Flags]
public enum StyleMask : uint
{
    None = 0, Color = 1, Family = 2, FontSize = 4, Weight = 8, Padding = 16, Gap = 32, Motion = 64
}

/// <summary>Null entries inherit. Explicit zeros override earlier layers.</summary>
public sealed record UiStyle(uint? Color = null, string? Family = null, float? FontSize = null,
                             uint? Weight = null, float? Padding = null, float? Gap = null, float? MotionMs = null);

public readonly record struct UiInsets(float Left, float Top, float Right, float Bottom);
public sealed record UiFrame(ulong Instance, ulong Frame, ulong Version, ulong BindingGeneration,
                             float Width, float Height, float Scale = 1, UiInsets Safe = default,
                             UiStyle? Theme = null, string Language = "zh-CN",
                             ulong Target = 1, ulong TargetGeneration = 1);

/// <summary>A projection retains its asset identity, separate from the UI node consuming it.</summary>
public sealed record FloatSlot(string RootGuid, IReadOnlyList<string> Placements, string Node, string Component,
                               string Field, string TypeGuid, string StableId);

public sealed record UiBinding(ulong LocalId, FloatSlot? Opacity = null, UiStyle? Local = null,
                               UiStyle? InstanceStyle = null, bool Enabled = true, ulong Generation = 1,
                               UiFlow Flow = UiFlow.Stack, UiAlign Horizontal = UiAlign.Start,
                               UiAlign Vertical = UiAlign.Start, UiInput? Input = null, UiBlend Blend = UiBlend.Alpha,
                               bool Clip = false, bool Wrap = false, ulong Payload = 0,
                               float MinWidth = 0, float MinHeight = 0,
                               float MaxWidth = 16777216, float MaxHeight = 16777216);

/// <summary>Invoke passes the control LocalId to the game.</summary>
public sealed record UiAction(string Name, ulong Id, Delegate Handler)
{
    public static UiAction Invoke(string name, ulong id, Action<ulong> handler) => new(name, id, handler);
}

public sealed record UiOrigin(ulong LocalId, string File, string Path, string Text, string? Action,
                              EffectiveValue? Opacity, string? LocalFamily, string? InstanceFamily);
public readonly record struct UiRect(float X, float Y, float Width, float Height);
public readonly record struct UiTransform(float M00, float M01, float M02, float M10, float M11, float M12);
public readonly record struct UiHit(UiInput Input, uint Row, ulong Action);

/// <summary>Copied from one native snapshot. Bounds are local, clip is in target pixels.</summary>
[StructLayout(LayoutKind.Sequential, Pack = 8)]
public readonly struct UiRow
{
    public readonly ulong RootGuid, Instance, Generation, LocalId, Component, Payload, Action;
    public readonly uint Parent;
    public readonly UiKind Kind;
    public readonly UiInput Input;
    public readonly UiBlend Blend;
    public readonly uint EnabledFlag;
    public readonly UiTransform Transform;
    public readonly UiRect Bounds, Clip;
    public readonly float Opacity;
    public readonly uint Color;
    public readonly float FontSize;
    public readonly uint Weight;
    public readonly float Padding, Gap, MotionMs;
    public readonly StyleMask ThemeMask, LocalMask, InstanceMask;
    public readonly float TextWidth, TextHeight, Baseline;
    public readonly uint Lines, Fallbacks;
    public bool Enabled => EnabledFlag != 0;
}

public sealed record UiSnapshot(ulong Frame, ulong Version, ulong BindingGeneration, ulong Target,
                                ulong TargetGeneration, ulong Submission, IReadOnlyList<UiRow> Rows,
                                IReadOnlyList<UiOrigin> Origins, string Language, string? ThemeFamily);

public sealed class UiException(UiStatus status) : InvalidOperationException(status.ToString())
{
    public UiStatus Status { get; } = status;
}

// ui_layout.h v1. The native side validates all three structure sizes before
// creating a service. UTF-8 input spans expire before Prepare returns.
internal static unsafe class Native
{
    private const string Library = "NovaUiBinding";
    private const CallingConvention Call = CallingConvention.Cdecl;
    internal readonly record struct Utf8(nint Data, uint Size);
    internal readonly record struct Style(StyleMask Mask, uint Color, Utf8 Family, float FontSize,
                                          uint Weight, float Padding, float Gap, float MotionMs);
    internal struct Node
    {
        internal ulong RootGuid, Instance, Generation, LocalId, Component;
        internal nint Placements;
        internal uint PlacementCount, Parent;
        internal UiKind Kind;
        internal UiFlow Flow;
        internal UiAlign Horizontal, Vertical;
        internal UiInput Input;
        internal UiBlend Blend;
        internal uint Clip, Enabled;
        internal float X, Y, Width, Height, MinWidth, MinHeight, MaxWidth, MaxHeight, Opacity;
        internal Style Local, InstanceStyle;
        internal Utf8 Text;
        internal ulong Payload, Action;
        internal uint Signature, Wrap;
    }

    internal struct Request
    {
        internal Node* Nodes;
        internal uint Count, NodeBytes;
        internal ulong Frame, Version, BindingGeneration, Target, TargetGeneration;
        internal float Width, Height, Scale;
        internal UiInsets Safe;
        internal Style Theme;
        internal Utf8 Language;
    }

    internal readonly record struct Receipt(ulong Frame, ulong Version, ulong Target, ulong TargetGeneration,
                                             ulong Submission, uint Presented);
    internal readonly record struct Header(ulong Frame, ulong Version, ulong BindingGeneration, ulong Target,
                                            ulong TargetGeneration, ulong Submission, uint Count);
    internal sealed class Handle : SafeHandle
    {
        public Handle() : base(IntPtr.Zero, true) { }
        public override bool IsInvalid => handle == IntPtr.Zero;
        protected override bool ReleaseHandle() => Destroy(handle) == UiStatus.Ok;
    }

    [DllImport(Library, EntryPoint = "nova_ui_create", CallingConvention = Call)]
    internal static extern UiStatus Create(uint abi, uint request, uint node, uint row, out Handle handle);
    [DllImport(Library, EntryPoint = "nova_ui_destroy", CallingConvention = Call)]
    private static extern UiStatus Destroy(nint handle);
    [DllImport(Library, EntryPoint = "nova_ui_prepare", CallingConvention = Call)]
    internal static extern UiStatus Prepare(Handle handle, in Request request);
    [DllImport(Library, EntryPoint = "nova_ui_present", CallingConvention = Call)]
    internal static extern UiStatus Present(Handle handle, in Receipt receipt);
    [DllImport(Library, EntryPoint = "nova_ui_snapshot", CallingConvention = Call)]
    internal static extern UiStatus Snapshot(Handle handle, uint shown, UiRow* rows, uint capacity, out Header header);
    [DllImport(Library, EntryPoint = "nova_ui_hit_test", CallingConvention = Call)]
    internal static extern UiStatus HitTest(Handle handle, float x, float y, out UiHit hit);
    [DllImport(Library, EntryPoint = "nova_ui_focus", CallingConvention = Call)]
    internal static extern UiStatus Focus(Handle handle, uint row);
    [DllImport(Library, EntryPoint = "nova_ui_focused", CallingConvention = Call)]
    internal static extern UiStatus Focused(Handle handle, out uint row);
    [DllImport(Library, EntryPoint = "nova_ui_invalidate", CallingConvention = Call)]
    internal static extern UiStatus Invalidate(Handle handle);
}

internal sealed class BatchStrings : IDisposable
{
    private static readonly UTF8Encoding Encoding = new(false, true);
    private readonly List<GCHandle> pins = new();

    internal Native.Utf8 Encode(string value)
    {
        if (value.Length == 0) return default;
        byte[] bytes = Encoding.GetBytes(value);
        pins.EnsureCapacity(pins.Count + 1);
        var pin = GCHandle.Alloc(bytes, GCHandleType.Pinned);
        pins.Add(pin);
        return new Native.Utf8(pin.AddrOfPinnedObject(), (uint)bytes.Length);
    }

    internal Native.Style Style(UiStyle? style)
    {
        if (style is null) return default;
        StyleMask mask = 0;
        if (style.Color.HasValue) mask |= StyleMask.Color;
        if (style.Family != null) mask |= StyleMask.Family;
        if (style.FontSize.HasValue) mask |= StyleMask.FontSize;
        if (style.Weight.HasValue) mask |= StyleMask.Weight;
        if (style.Padding.HasValue) mask |= StyleMask.Padding;
        if (style.Gap.HasValue) mask |= StyleMask.Gap;
        if (style.MotionMs.HasValue) mask |= StyleMask.Motion;
        return new Native.Style(mask, style.Color ?? 0, Encode(style.Family ?? ""), style.FontSize ?? 0,
                                style.Weight ?? 0, style.Padding ?? 0, style.Gap ?? 0, style.MotionMs ?? 0);
    }

    public void Dispose()
    {
        foreach (var pin in pins) pin.Free();
        pins.Clear();
    }
}

/// <summary>The native session owns layout, focus and hit testing.
/// Managed state retains source metadata and the game's action bindings.</summary>
public sealed unsafe partial class UiSession : IDisposable
{
    private sealed record Routes(UiOrigin[] Origins, Dictionary<ulong, Action<ulong>> Actions,
                                 string Language, string? ThemeFamily);

    // Keep just the most recently decoded panel. Source values have no references
    // to JSON storage, bindings or actions. A reload can reuse every asset ID.
    private readonly record struct SourceRow(ulong Local, uint Parent, UiKind Kind, string Path,
                                             string Text, string? Action, UiRect Bounds);
    private sealed record PanelSource(WeakReference<AssetGraph> Graph, string Root, SourceRow[] Rows);
    private PanelSource? decoded;

    private static SourceRow Decode(JsonElement item, string file, string path, uint parent)
    {
        ulong local = ulong.Parse(item.GetProperty("localId").GetString()!, CultureInfo.InvariantCulture);
        string type = item.TryGetProperty("type", out var kindName) ? kindName.GetString()! : "Panel";
        if (!Enum.TryParse<UiKind>(type, out var kind) || Enum.GetName(kind) != type)
            throw new AssetFault("unknown_control", file, path + "/type");
        string? action = item.TryGetProperty("action", out var key) ? key.GetString() : null;
        string text = item.TryGetProperty("text", out var label) ? label.GetString()! : "";
        bool hasLayout = item.TryGetProperty("layout", out var layout);
        float Measure(string name, float fallback) =>
            hasLayout && layout.TryGetProperty(name, out _) ?
                LayoutMeasure.Read(layout, name, file, path + "/layout") : fallback;
        var bounds = new UiRect(Measure("x", 0), Measure("y", 0), Measure("width", -1), Measure("height", -1));
        return new SourceRow(local, parent, kind, path, text, action, bounds);
    }

    private readonly int owner = Environment.CurrentManagedThreadId;
    private readonly Native.Handle handle;
    private Routes? pending, shown;
    private WeakReference<UiSnapshot>? candidateIdentity;

    public UiSession()
    {
        Check(Native.Create(1, (uint)sizeof(Native.Request), (uint)sizeof(Native.Node), (uint)sizeof(UiRow), out handle));
    }

    private static void Check(UiStatus status)
    {
        if (status != UiStatus.Ok) throw new UiException(status);
    }

    private void Verify()
    {
        ObjectDisposedException.ThrowIf(handle.IsClosed, this);
        if (Environment.CurrentManagedThreadId != owner)
            throw new InvalidOperationException("The UI service belongs to its creating thread.");
    }

    public void Dispose()
    {
        if (handle.IsClosed) return;
        Verify();
        handle.Dispose();
        decoded = null;
        pending = shown = null;
        candidateIdentity = null;
    }

    public UiSnapshot Prepare(AssetGraph graph, string root, UiFrame frame,
                              IReadOnlyList<UiBinding> bindings, IReadOnlyList<UiAction> actions)
    {
        Verify();
        pending = null;
        candidateIdentity = null;
        if (!graph.Assets.TryGetValue(root, out var panel) || panel.GetProperty("type").GetString() != "UI")
            throw new AssetFault("missing_ui_root", root);
        string file = graph.Identities.Paths[root];
        ulong guid = ulong.Parse(root, NumberStyles.HexNumber, CultureInfo.InvariantCulture);
        var names = new Dictionary<string, ulong>(StringComparer.Ordinal);
        var callbacks = new Dictionary<ulong, Action<ulong>>();
        foreach (var action in actions)
        {
            if (action.Handler is not Action<ulong> invoke)
                throw new AssetFault("invalid_action_signature", file, "/actions");
            if (string.IsNullOrWhiteSpace(action.Name) || action.Id == 0 ||
                !names.TryAdd(action.Name, action.Id) || !callbacks.TryAdd(action.Id, invoke))
                throw new AssetFault("invalid_action", file, "/actions");
        }
        var overrides = new Dictionary<ulong, UiBinding>();
        foreach (var binding in bindings)
            if (!overrides.TryAdd(binding.LocalId, binding))
                throw new AssetFault("duplicate_binding", file);

        // Decode only the immutable source. Always re-bind and run layout, even
        // when a frame repeats the same version, dimensions and control IDs.
        var cached = decoded;
        SourceRow[]? source = cached != null && cached.Root == root &&
                              cached.Graph.TryGetTarget(out var previous) && ReferenceEquals(previous, graph)
            ? cached.Rows : null;
        using var strings = new BatchStrings();
        var nodes = new List<Native.Node>(source?.Length ?? 0);
        var origins = new List<UiOrigin>(source?.Length ?? 0);
        void Bind(in SourceRow item)
        {
            ulong local = item.Local;
            var binding = overrides.Remove(local, out var entry) ? entry : new UiBinding(local);
            ulong actionId = 0;
            if ((item.Action == null && item.Kind == UiKind.Button) ||
                (item.Action != null && !names.TryGetValue(item.Action, out actionId)))
                throw new AssetFault("missing_action", file, item.Path + "/action");
            EffectiveValue? projection = null;
            float opacity = 1;
            if (binding.Opacity is FloatSlot slot)
            {
                projection = graph.Resolve(slot.RootGuid, slot.Placements, slot.Node, slot.Component, slot.Field);
                if (projection.TypeGuid != slot.TypeGuid || projection.StableId != slot.StableId ||
                    projection.Runtime is not float value)
                    throw new AssetFault("invalid_projection", projection.File, projection.Path);
                opacity = value;
            }
            nodes.Add(new Native.Node
            {
                RootGuid = guid, Instance = frame.Instance, Generation = binding.Generation, LocalId = local,
                Component = 0, Placements = 0, PlacementCount = 0, Parent = item.Parent, Kind = item.Kind, Flow = binding.Flow,
                Horizontal = binding.Horizontal, Vertical = binding.Vertical, Blend = binding.Blend,
                Input = binding.Input ?? (item.Kind is UiKind.Button or UiKind.TextInput ? UiInput.Receive : UiInput.Pass),
                Clip = binding.Clip ? 1u : 0u, Enabled = binding.Enabled ? 1u : 0u, Wrap = binding.Wrap ? 1u : 0u,
                X = item.Bounds.X, Y = item.Bounds.Y, Width = item.Bounds.Width, Height = item.Bounds.Height,
                MinWidth = binding.MinWidth, MinHeight = binding.MinHeight,
                MaxWidth = binding.MaxWidth, MaxHeight = binding.MaxHeight, Opacity = opacity,
                Local = strings.Style(binding.Local), InstanceStyle = strings.Style(binding.InstanceStyle),
                Text = strings.Encode(item.Text), Payload = binding.Payload, Action = actionId,
                Signature = actionId == 0 ? 0u : 1u
            });
            origins.Add(new UiOrigin(local, file, item.Path, item.Text, item.Action, projection,
                                     binding.Local?.Family, binding.InstanceStyle?.Family));
        }

        if (source != null)
        {
            foreach (ref readonly var row in source.AsSpan()) Bind(row);
        }
        else
        {
            // Interleave decoding and binding to report the first invalid control in tree order.
            var rows = new List<SourceRow>();
            void Visit(JsonElement owner, string parentPath, uint parent)
            {
                if (!owner.TryGetProperty("children", out var children)) return;
                int index = 0;
                foreach (var child in children.EnumerateArray())
                {
                    var row = Decode(child, file, parentPath + "/children/" + index++, parent);
                    uint number = (uint)rows.Count;
                    Bind(row);
                    rows.Add(row);
                    Visit(child, row.Path, number);
                }
            }
            Visit(panel, "", uint.MaxValue);
            cached = new PanelSource(new WeakReference<AssetGraph>(graph), root, rows.ToArray());
        }
        if (overrides.Count != 0) throw new AssetFault("unknown_binding", file);
        var routes = new Routes(origins.ToArray(), callbacks, frame.Language, frame.Theme?.Family);
        fixed (Native.Node* rows = CollectionsMarshal.AsSpan(nodes))
        {
            var request = new Native.Request
            {
                Nodes = rows, Count = (uint)nodes.Count, NodeBytes = checked((uint)nodes.Count * (uint)sizeof(Native.Node)),
                Frame = frame.Frame, Version = frame.Version, BindingGeneration = frame.BindingGeneration,
                Target = frame.Target, TargetGeneration = frame.TargetGeneration,
                Width = frame.Width, Height = frame.Height, Scale = frame.Scale, Safe = frame.Safe,
                Theme = strings.Style(frame.Theme), Language = strings.Encode(frame.Language)
            };
            Check(Native.Prepare(handle, in request));
        }
        var snapshot = Snapshot(routes, false);
        candidateIdentity = new(snapshot);
        pending = routes;
        decoded = cached;
        return snapshot;
    }

    private UiSnapshot Snapshot(Routes routes, bool active)
    {
        var rows = new UiRow[routes.Origins.Length];
        Native.Header header;
        fixed (UiRow* start = rows)
            Check(Native.Snapshot(handle, active ? 1u : 0u, start, (uint)rows.Length, out header));
        if (header.Count != rows.Length) throw new UiException(UiStatus.IncompatibleAbi);
        return new UiSnapshot(header.Frame, header.Version, header.BindingGeneration, header.Target,
                              header.TargetGeneration, header.Submission, Array.AsReadOnly(rows),
                              Array.AsReadOnly(routes.Origins), routes.Language, routes.ThemeFamily);
    }

    public UiSnapshot? Shown
    {
        get
        {
            Verify();
            return shown == null ? null : Snapshot(shown, true);
        }
    }

    /// <summary>Report the actual display result. A stale receipt cannot publish routes.</summary>
    public UiStatus Present(UiSnapshot candidate, ulong submission, bool presented)
    {
        Verify();
        // Two sessions can have identical frame/target counters. Accept only
        // the actual candidate object issued by this Prepare, even for an empty UI.
        if (pending == null || candidateIdentity == null || !candidateIdentity.TryGetTarget(out var issued) ||
            !ReferenceEquals(issued, candidate))
            return UiStatus.Stale;
        var receipt = new Native.Receipt(candidate.Frame, candidate.Version, candidate.Target,
                                         candidate.TargetGeneration, submission, presented ? 1u : 0u);
        var status = Native.Present(handle, in receipt);
        if (status == UiStatus.Ok) shown = pending;
        if (status is UiStatus.Ok or UiStatus.NotPresented)
        {
            pending = null;
            candidateIdentity = null;
        }
        return status;
    }

    public UiHit HitTest(float x, float y)
    {
        Verify();
        Check(Native.HitTest(handle, x, y, out var hit));
        return hit;
    }

    /// <summary>Dispatch one game action for a confirmed activation in target pixels.</summary>
    public bool InvokeAt(float x, float y)
    {
        UiHit hit = HitTest(x, y);
        if (hit.Input != UiInput.Receive || hit.Action == 0) return false;
        if (shown == null || hit.Row >= shown.Origins.Length || !shown.Actions.TryGetValue(hit.Action, out var dispatch))
            throw new UiException(UiStatus.Stale);
        dispatch(shown.Origins[hit.Row].LocalId);
        return true;
    }

    public UiStatus Focus(uint row)
    {
        Verify();
        return Native.Focus(handle, row);
    }

    public uint Focused
    {
        get
        {
            Verify();
            Check(Native.Focused(handle, out uint row));
            return row;
        }
    }

    public void Invalidate()
    {
        Verify();
        Check(Native.Invalidate(handle));
        pending = null;
        candidateIdentity = null;
        shown?.Actions.Clear();
    }
}
