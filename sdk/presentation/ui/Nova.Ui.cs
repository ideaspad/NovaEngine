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
                              EffectiveValue? Opacity, string? LocalFamily, string? InstanceFamily)
{
    public bool Wrap { get; init; }
    public float MeasureWidth { get; init; }
}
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
    internal ulong ActiveVersion { get; private set; }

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
        ActiveVersion = 0;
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
        var limits = new List<float>(source?.Length ?? 0);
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
            // BindRows measures against the available content width before
            // arranging auto-sized and stretched rows. Keep that input for paint.
            float available = item.Parent == uint.MaxValue
                ? (frame.Width - frame.Safe.Left - frame.Safe.Right) / frame.Scale : limits[(int)item.Parent];
            float width = MathF.Min(binding.MaxWidth, MathF.Max(binding.MinWidth,
                item.Bounds.Width == -1 ? available : item.Bounds.Width));
            float padding = binding.InstanceStyle?.Padding ?? binding.Local?.Padding ?? frame.Theme?.Padding ?? 0;
            float limit = MathF.Max(0, width - 2 * padding);
            limits.Add(limit);
            origins.Add(new UiOrigin(local, file, item.Path, item.Text, item.Action, projection,
                                     binding.Local?.Family, binding.InstanceStyle?.Family)
                { Wrap = binding.Wrap, MeasureWidth = MathF.Max(1, limit * frame.Scale) });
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

    internal bool Issued(UiSnapshot candidate)
    {
        Verify();
        // Two sessions can have identical frame/target counters. Accept only
        // the actual candidate object issued by this Prepare, even for an empty UI.
        return pending != null && candidateIdentity != null && candidateIdentity.TryGetTarget(out var issued) &&
               ReferenceEquals(issued, candidate);
    }

    internal void Discard(UiSnapshot candidate)
    {
        if (!handle.IsClosed && Issued(candidate))
        {
            pending = null;
            candidateIdentity = null;
        }
    }

    /// <summary>Report the actual display result. A stale receipt cannot publish routes.</summary>
    public UiStatus Present(UiSnapshot candidate, ulong submission, bool presented)
    {
        if (!Issued(candidate)) return UiStatus.Stale;
        var receipt = new Native.Receipt(candidate.Frame, candidate.Version, candidate.Target,
                                         candidate.TargetGeneration, submission, presented ? 1u : 0u);
        var status = Native.Present(handle, in receipt);
        if (status == UiStatus.Ok)
        {
            shown = pending;
            ActiveVersion = candidate.Version;
        }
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
        ActiveVersion = 0;
        pending = null;
        candidateIdentity = null;
        shown?.Actions.Clear();
    }
}

/// <summary>Skin parts are ordered within each control. No slot spans two controls.</summary>
public enum UiPaintSlot { Background, Content, Effect, Foreground }

/// <summary>Key identifies the item occupying a reusable control, independent of its position.</summary>
public sealed record UiOwner(ulong World, ulong Instance, ulong LocalId, ulong Generation, ulong Key,
                             FloatSlot? Source = null);

/// <summary>Texture zero is the solid brush. Rgba uses straight channels with alpha in the low byte.</summary>
public readonly record struct UiPart(UiPaintSlot Slot, UiRect Bounds, uint Texture = 0, uint Rgba = 0xffffffff,
                                     bool Decorative = false);

/// <summary>Bounds and parts share local coordinates. Transform maps them to target pixels.
/// Both clips are already in target pixels. Unspecified input passes through and is marked unknown.</summary>
public sealed record UiControl(UiOwner Owner, UiRect Bounds, IReadOnlyList<UiPart> Parts,
                               UiInput? Input = null, ulong Action = 0, bool Enabled = true,
                               UiTransform? Transform = null, UiRect? Clip = null, UiRect? InnerClip = null,
                               float Opacity = 1, UiBlend Blend = UiBlend.Alpha)
{
    internal UiSnapshot? Layout { get; init; }

    /// <summary>Use a resolved native layout row. Set targetPixels for already composed glyph runs.</summary>
    public static UiControl FromRow(UiSnapshot layout, int index, UiOwner owner, IReadOnlyList<UiPart> parts,
                                    bool targetPixels = false)
    {
        UiRow row = layout.Rows[index];
        UiRect bounds = row.Bounds;
        UiTransform transform = row.Transform;
        if (targetPixels)
        {
            bounds = UiGeometry.Map(bounds, transform);
            transform = UiGeometry.Identity;
        }
        return new(owner, bounds, parts, row.Input, row.Action, row.Enabled, transform, row.Clip,
                   Opacity: targetPixels ? 1 : row.Opacity, Blend: row.Blend) { Layout = layout };
    }
}

/// <summary>Pixels and UV are the clipped destination and normalized texture rectangle.</summary>
public readonly record struct UiCommand(UiOwner Owner, UiPart Part, UiRect Pixels, UiRect UV, UiRect Clip,
                                        UiTransform Transform, UiInput Input, ulong Action, float Opacity,
                                        UiBlend Blend, ulong Target, ulong TargetGeneration, bool Known);

/// <summary>Only an activated release authorizes the game to dispatch an action.</summary>
public readonly record struct UiPointer(UiStatus Status, UiInput Input, UiOwner? Owner, ulong Action,
                                        bool Consumed, bool Activated, bool Known)
{
    /// <summary>Pass this ticket back when pointer events may arrive out of order.</summary>
    public ulong Gesture { get; init; }
}

internal static class UiGeometry
{
    internal static readonly UiTransform Identity = new(1, 0, 0, 0, 1, 0);

    internal static void Check(bool condition, UiStatus error = UiStatus.InvalidArgument)
    {
        if (!condition) throw new UiException(error);
    }

    internal static UiRect Rect(UiRect r)
    {
        Check(r.Width >= 0 && r.Height >= 0 && float.IsFinite(r.X) && float.IsFinite(r.Y) &&
              float.IsFinite(r.X + r.Width) && float.IsFinite(r.Y + r.Height));
        return r;
    }

    internal static UiRect Map(UiRect r, UiTransform m)
    {
        // Match the native layout and the rectangular sprite submission path.
        // Never substitute an axis-aligned hit box for a rotated visual.
        Check(m.M01 == 0 && m.M10 == 0 && m.M00 > 0 && m.M11 > 0);
        return Rect(new(r.X * m.M00 + m.M02, r.Y * m.M11 + m.M12, r.Width * m.M00, r.Height * m.M11));
    }

    internal static UiRect Intersect(UiRect a, UiRect b)
    {
        if (a.X >= b.X && a.Y >= b.Y && a.X + a.Width <= b.X + b.Width &&
            a.Y + a.Height <= b.Y + b.Height) return a;
        float x = Math.Max(a.X, b.X), y = Math.Max(a.Y, b.Y);
        return new(x, y, Math.Max(0, Math.Min(a.X + a.Width, b.X + b.Width) - x),
                         Math.Max(0, Math.Min(a.Y + a.Height, b.Y + b.Height) - y));
    }

    internal static bool Contains(UiRect r, float x, float y) =>
        x >= r.X && y >= r.Y && x < r.X + r.Width && y < r.Y + r.Height;
}

/// <summary>One immutable frame. A candidate has no submission until the host confirms presentation.</summary>
public sealed class UiDisplay
{
    private readonly record struct Region(UiRect Area, UiPointer Hit);
    private readonly Region[] regions;
    public UiFrame Frame { get; }
    public ulong Submission { get; }
    public IReadOnlyList<UiControl> Controls { get; }
    public IReadOnlyList<UiCommand> Commands { get; }

    private UiDisplay(UiDisplay candidate, ulong submission)
    {
        Frame = candidate.Frame;
        Submission = submission;
        Controls = candidate.Controls;
        Commands = candidate.Commands;
        regions = candidate.regions;
    }

    internal UiDisplay Confirm(ulong submission) => new(this, submission);

    internal UiDisplay(UiFrame frame, IReadOnlyList<UiControl> controls, UiSnapshot? layout)
    {
        Frame = frame;
        UiInsets safe = frame.Safe;
        UiGeometry.Check(frame.Instance != 0 && frame.Frame != 0 && frame.Version != 0 &&
                         frame.Target != 0 && frame.TargetGeneration != 0 && frame.BindingGeneration != 0 &&
                         frame.Width > 0 && frame.Height > 0 && frame.Scale > 0 && float.IsFinite(frame.Scale) &&
                         safe.Left >= 0 && safe.Top >= 0 && safe.Right >= 0 && safe.Bottom >= 0);
        var viewport = UiGeometry.Rect(new(safe.Left, safe.Top, frame.Width - safe.Left - safe.Right,
                                           frame.Height - safe.Top - safe.Bottom));
        // The same template-local control can appear through different placement chains.
        var owners = new HashSet<(ulong World, ulong Instance, ulong Local, string? Root, string Path)>();
        UiGeometry.Check(controls.Count <= 65536, UiStatus.Capacity);
        var rows = new UiControl[controls.Count];
        var commands = new List<UiCommand>();
        regions = new Region[rows.Length];
        for (int i = 0; i < rows.Length; ++i)
        {
            UiControl control = controls[i] ?? throw new UiException(UiStatus.InvalidTree);
            if (layout != null && control.Layout != null && !ReferenceEquals(layout, control.Layout))
                throw new UiException(UiStatus.Stale);
            if (control.Parts == null) throw new UiException(UiStatus.InvalidTree);
            UiOwner owner = control.Owner ?? throw new UiException(UiStatus.InvalidTree);
            UiGeometry.Check(owner.World != 0 && owner.Instance != 0 && owner.LocalId != 0 &&
                             owner.Generation != 0, UiStatus.InvalidTree);
            bool known = false;
            string placements = "";
            if (owner.Source is FloatSlot slot)
            {
                if (slot.Placements == null) throw new UiException(UiStatus.InvalidTree);
                UiGeometry.Check(slot.Placements.Count <= 256, UiStatus.Capacity);
                known = control.Input != null && !string.IsNullOrWhiteSpace(slot.RootGuid) &&
                        !string.IsNullOrWhiteSpace(slot.Node) && !string.IsNullOrWhiteSpace(slot.Component) &&
                        !string.IsNullOrWhiteSpace(slot.TypeGuid) && !string.IsNullOrWhiteSpace(slot.Field) &&
                        !string.IsNullOrWhiteSpace(slot.StableId);
                var path = new string[slot.Placements.Count];
                for (int n = 0; n < path.Length; ++n)
                {
                    path[n] = slot.Placements[n];
                    known &= !string.IsNullOrWhiteSpace(path[n]);
                }
                owner = owner with { Source = slot with { Placements = Array.AsReadOnly(path) } };
                placements = string.Join('/', path);
            }
            UiGeometry.Check(owners.Add((owner.World, owner.Instance, owner.LocalId,
                                         owner.Source?.RootGuid, placements)), UiStatus.InvalidTree);
            UiInput policy = control.Input ?? UiInput.Pass;
            UiGeometry.Check(Enum.IsDefined(policy) && Enum.IsDefined(control.Blend) &&
                             control.Opacity is >= 0 and <= 1);
            UiTransform transform = control.Transform ?? UiGeometry.Identity;
            UiRect area = UiGeometry.Map(UiGeometry.Rect(control.Bounds), transform);
            UiRect clip = viewport;
            if (control.Clip is UiRect outer) clip = UiGeometry.Intersect(clip, UiGeometry.Rect(outer));
            if (control.InnerClip is UiRect inner) clip = UiGeometry.Intersect(clip, UiGeometry.Rect(inner));
            UiRect visible = UiGeometry.Intersect(area, clip);
            if (!control.Enabled && policy == UiInput.Receive) policy = UiInput.Block;
            ulong action = policy == UiInput.Receive ? control.Action : 0;
            var parts = new UiPart[control.Parts.Count];
            for (int j = 0; j < parts.Length; ++j)
            {
                UiPart part = parts[j] = control.Parts[j];
                UiGeometry.Check(Enum.IsDefined(part.Slot));
                UiGeometry.Rect(part.Bounds);
            }
            rows[i] = control with { Owner = owner, Parts = Array.AsReadOnly(parts), Layout = null };
            int start = commands.Count;
            bool body = false;
            for (var layer = UiPaintSlot.Background; layer <= UiPaintSlot.Foreground; ++layer)
            {
                foreach (UiPart part in parts)
                {
                    if (part.Slot != layer || control.Opacity == 0 || (part.Rgba & 255) == 0) continue;
                    UiRect original = UiGeometry.Map(part.Bounds, transform);
                    UiRect pixels = UiGeometry.Intersect(original, visible);
                    if (pixels.Width <= 0 || pixels.Height <= 0) continue;
                    UiRect uv = new((pixels.X - original.X) / original.Width, (pixels.Y - original.Y) / original.Height,
                                    pixels.Width / original.Width, pixels.Height / original.Height);
                    bool decoration = part.Decorative || layer == UiPaintSlot.Effect;
                    body |= !decoration;
                    commands.Add(new(owner, part, pixels, uv, clip, transform, decoration ? UiInput.Pass : policy,
                                     decoration ? 0 : action, control.Opacity, control.Blend,
                                     frame.Target, frame.TargetGeneration, known));
                }
            }
            // A hidden control cannot capture. An explicit modal blocker may be transparent.
            if (commands.Count == start && control.Input != UiInput.Block) visible = default;
            if (!body && control.Input == UiInput.Receive) { action = 0; policy = UiInput.Pass; }
            regions[i] = new(visible, new(UiStatus.Ok, policy, owner, action, policy != UiInput.Pass, false, known));
        }
        Controls = Array.AsReadOnly(rows);
        Commands = commands.AsReadOnly();
    }

    /// <summary>Topmost first, retaining pass-through and obscured regions for observation.</summary>
    public IReadOnlyList<UiPointer> HitStack(float x, float y)
    {
        UiGeometry.Check(float.IsFinite(x) && float.IsFinite(y));
        var stack = new List<UiPointer>();
        for (int i = regions.Length - 1; i >= 0; --i)
            if (UiGeometry.Contains(regions[i].Area, x, y)) stack.Add(regions[i].Hit);
        return stack.AsReadOnly();
    }

    internal UiPointer Route(float x, float y)
    {
        UiGeometry.Check(float.IsFinite(x) && float.IsFinite(y));
        for (int i = regions.Length - 1; i >= 0; --i)
            if (regions[i].Hit.Consumed && UiGeometry.Contains(regions[i].Area, x, y)) return regions[i].Hit;
        return default;
    }
}

/// <summary>One presentation stream per viewport. Only the host's last successful
/// receipt can change routing. All mutations belong to the game thread.</summary>
public sealed class UiViewport
{
    private static long nextGesture;
    private readonly record struct Capture(UiPointer Hit, float X, float Y);
    private readonly Dictionary<uint, Capture> pressed = new();
    private readonly HashSet<uint> cancelled = new();
    private readonly int thread = Environment.CurrentManagedThreadId;
    private UiDisplay? pending;
    private UiSession? activeSession;
    private UiSession? candidateSession;
    private UiSnapshot? candidateLayout;
    private ulong lastFrame, lastVersion, lastSubmission, revoked;
    private bool invalid;
    public UiDisplay? Shown { get; private set; }

    private void Verify()
    {
        if (Environment.CurrentManagedThreadId != thread)
            throw new InvalidOperationException("The UI viewport belongs to its creating thread.");
    }

    private bool Active => !invalid && (activeSession == null || activeSession.ActiveVersion == Shown?.Frame.Version);

    private void Discard()
    {
        candidateSession?.Discard(candidateLayout!);
        pending = null;
        candidateSession = null;
        candidateLayout = null;
    }

    /// <summary>Build the whole candidate before making it eligible for a receipt.</summary>
    public UiDisplay Prepare(UiFrame frame, IReadOnlyList<UiControl> controls) => Build(frame, controls, null, null);

    /// <summary>Join a native layout to its skin. Present only through this viewport
    /// so that input and drawing advance together on the same receipt.</summary>
    public UiDisplay Prepare(UiFrame frame, IReadOnlyList<UiControl> controls, UiSession session, UiSnapshot layout)
    {
        ArgumentNullException.ThrowIfNull(session);
        ArgumentNullException.ThrowIfNull(layout);
        return Build(frame, controls, session, layout);
    }

    private UiDisplay Build(UiFrame frame, IReadOnlyList<UiControl> controls, UiSession? session, UiSnapshot? layout)
    {
        Verify();
        Discard();
        ArgumentNullException.ThrowIfNull(frame);
        ArgumentNullException.ThrowIfNull(controls);
        try
        {
            if (layout != null && (!session!.Issued(layout) || layout.Frame != frame.Frame ||
                layout.Version != frame.Version || layout.Target != frame.Target ||
                layout.TargetGeneration != frame.TargetGeneration || layout.BindingGeneration != frame.BindingGeneration))
                throw new UiException(UiStatus.Stale);
            UiFrame? last = Shown?.Frame;
            UiGeometry.Check(frame.Frame != 0 && frame.Version != 0 && frame.BindingGeneration != 0);
            if (frame.Version <= lastVersion || frame.Frame < lastFrame || frame.BindingGeneration <= revoked ||
                (last != null && (frame.Target != last.Target || frame.TargetGeneration < last.TargetGeneration ||
                                  frame.BindingGeneration < last.BindingGeneration)))
                throw new UiException(UiStatus.Stale);
            var display = new UiDisplay(frame, controls, layout);
            lastVersion = frame.Version;
            lastFrame = frame.Frame;
            candidateSession = session;
            candidateLayout = layout;
            return pending = display;
        }
        catch
        {
            session?.Discard(layout!);
            throw;
        }
    }

    private static bool SameBinding(UiFrame a, UiFrame b) =>
        a.Target == b.Target && a.TargetGeneration == b.TargetGeneration && a.Instance == b.Instance &&
        a.BindingGeneration == b.BindingGeneration;

    private static bool SameOwner(UiOwner? a, UiOwner? b)
    {
        if (a == null || b == null || a.World != b.World || a.Instance != b.Instance ||
            a.LocalId != b.LocalId || a.Generation != b.Generation || a.Key != b.Key) return false;
        FloatSlot? x = a.Source, y = b.Source;
        if (x == null || y == null) return x == y;
        if (x.RootGuid != y.RootGuid || x.Node != y.Node || x.Component != y.Component ||
            x.TypeGuid != y.TypeGuid || x.StableId != y.StableId || x.Field != y.Field ||
            x.Placements.Count != y.Placements.Count) return false;
        for (int i = 0; i < x.Placements.Count; ++i)
            if (x.Placements[i] != y.Placements[i]) return false;
        return true;
    }

    private static bool Matches(UiPointer down, UiPointer now) =>
        down.Input == UiInput.Receive && now.Input == UiInput.Receive &&
        down.Action == now.Action && SameOwner(down.Owner, now.Owner);

    /// <summary>Pass zero and false for a submission failure. A failed display
    /// consumes the candidate without advancing the previous visible frame.</summary>
    public UiStatus Present(UiDisplay candidate, ulong submission, bool presented)
    {
        Verify();
        if (pending == null || !ReferenceEquals(pending, candidate)) return UiStatus.Stale;
        if (submission == 0 || submission <= lastSubmission)
        {
            Discard();
            if (submission != 0) return UiStatus.Stale;
            return presented ? UiStatus.InvalidArgument : UiStatus.NotPresented;
        }
        lastSubmission = submission;
        bool keep = Active && Shown != null && activeSession == candidateSession &&
                    SameBinding(Shown.Frame, candidate.Frame);
        UiSession? session = candidateSession;
        UiDisplay? published = presented ? candidate.Confirm(submission) : null;
        UiStatus status;
        try
        {
            status = session?.Present(candidateLayout!, submission, presented) ??
                     (presented ? UiStatus.Ok : UiStatus.NotPresented);
        }
        finally { Discard(); }
        if (status != UiStatus.Ok) return status;
        if (!keep) CancelCaptures();
        else
        {
            // A modal, disabled control or recycled row invalidates the old
            // press permanently, even if a later frame uncovers it again.
            foreach (var item in pressed)
            {
                Capture saved = item.Value;
                if (!Matches(saved.Hit, candidate.Route(saved.X, saved.Y)))
                {
                    cancelled.Add(item.Key);
                    pressed.Remove(item.Key);
                }
            }
        }
        activeSession = session;
        Shown = published;
        invalid = false;
        return UiStatus.Ok;
    }

    private static UiPointer Blocked(UiStatus status) =>
        new(status, UiInput.Block, null, 0, true, false, false);

    public UiPointer HitTest(float x, float y)
    {
        Verify();
        return !Active ? Blocked(UiStatus.Stale) : Shown?.Route(x, y) ?? Blocked(UiStatus.Unavailable);
    }

    public UiPointer Press(uint pointer, float x, float y)
    {
        Verify();
        if (pointer >= 64) return Blocked(UiStatus.InvalidArgument);
        if (pressed.ContainsKey(pointer)) return Blocked(UiStatus.Stale);
        UiPointer hit = HitTest(x, y);
        cancelled.Remove(pointer);
        if (hit.Consumed && hit.Status == UiStatus.Ok)
        {
            hit = hit with { Gesture = checked((ulong)System.Threading.Interlocked.Increment(ref nextGesture)) };
            pressed.Add(pointer, new(hit, x, y));
        }
        return hit with { Action = 0 };
    }

    /// <summary>Reject stale or cross-viewport deliveries without disturbing a newer press.</summary>
    public UiPointer Release(uint pointer, float x, float y, ulong gesture)
    {
        Verify();
        if (gesture == 0 || !pressed.TryGetValue(pointer, out var saved) || saved.Hit.Gesture != gesture)
            return Blocked(UiStatus.Stale);
        return Release(pointer, x, y);
    }

    /// <summary>For ordered host events. Asynchronous adapters should return the gesture ticket.</summary>
    public UiPointer Release(uint pointer, float x, float y)
    {
        Verify();
        if (pointer >= 64) return Blocked(UiStatus.InvalidArgument);
        if (cancelled.Remove(pointer)) return Blocked(UiStatus.Stale);
        bool hadPress = pressed.Remove(pointer, out Capture saved);
        UiPointer hit = HitTest(x, y);
        if (!hadPress) return hit.Consumed ? Blocked(UiStatus.Stale) : hit;
        if (!Matches(saved.Hit, hit)) return Blocked(UiStatus.Stale);
        return hit with { Activated = hit.Action != 0, Gesture = saved.Hit.Gesture };
    }

    public bool Held(ulong action)
    {
        Verify();
        if (!Active) return false;
        foreach (Capture capture in pressed.Values)
            if (action != 0 && capture.Hit.Action == action) return true;
        return false;
    }

    public void CancelCaptures()
    {
        Verify();
        foreach (uint pointer in pressed.Keys) cancelled.Add(pointer);
        pressed.Clear();
    }

    public void Blur() => CancelCaptures();

    /// <summary>Retain historical pixels for inspection, but reject input
    /// until a replacement binding or target has actually been displayed.</summary>
    public void Invalidate()
    {
        CancelCaptures();
        Discard();
        if (Shown != null) revoked = Shown.Frame.BindingGeneration;
        if (Active) activeSession?.Invalidate();
        invalid = true;
    }
}
