#nullable enable
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

namespace Nova.Ui;

public enum UiKey : uint { Next, Previous, Enter, Escape, Backspace }
public enum UiImageState : uint { Empty, Pending, Ready, Failed }

public readonly record struct UiImageTicket(ulong Token, ulong Key, uint Row);
public readonly record struct UiImage(ulong Key, ulong Generation, ulong Resource, UiImageState State);
public readonly record struct UiKeyboard(ulong Token, uint Row, bool Requested, UiRect Area);
public sealed record UiControlState(UiKeyboard Keyboard, UiImage Image, float Offset, string Text, string Preedit);
public readonly record struct UiResult(UiStatus Status, UiHit Hit, UiImageTicket Ticket);

/// <summary>Indices in the logical data set. Bind Count slots starting at First,
/// then scroll to Top. Key is a requested focus, not a presentation receipt.</summary>
public readonly record struct UiListWindow(int First, int Count, int Top, ulong Key);

/// <summary>Immutable business order for a fixed-stride virtual list. Rebuild on
/// data changes. Preparing the next window has no effect on input or focus.</summary>
public sealed class UiListIndex
{
    private readonly ulong[] keys;
    private readonly Dictionary<ulong, int> indices;
    private readonly int slots, visible;

    public UiListIndex(IReadOnlyList<ulong> keys, int slots, int visible)
    {
        ArgumentNullException.ThrowIfNull(keys);
        if (slots < 1) throw new ArgumentOutOfRangeException(nameof(slots));
        if (visible < 1 || visible > slots) throw new ArgumentOutOfRangeException(nameof(visible));
        this.slots = slots;
        this.visible = visible;
        this.keys = new ulong[keys.Count];
        indices = new(this.keys.Length);
        for (int i = 0; i < this.keys.Length; ++i)
        {
            ulong key = keys[i];
            if (key == 0 || !indices.TryAdd(key, i)) throw new UiException(UiStatus.InvalidTree);
            this.keys[i] = key;
        }
    }

    public int Count => keys.Length;
    public ulong this[int index] => keys[index];
    public int IndexOf(ulong key) => indices.GetValueOrDefault(key, -1);

    /// <summary>Reveal the requested key with the smallest scroll from the displayed top.</summary>
    public UiListWindow Locate(ulong key, int top)
    {
        int index = IndexOf(key);
        if (index < 0) throw new UiException(UiStatus.Unavailable);
        int last = Math.Max(0, Count - visible);
        top = Math.Clamp(top, Math.Max(0, index - visible + 1), Math.Min(index, last));
        // Keep a slot page while it contains the viewport. At a page boundary
        // move just enough slots to cover both sides of the boundary.
        int first = Math.Clamp(top / slots * slots, Math.Max(0, top - (slots - visible)),
                               Math.Max(0, Count - slots));
        return new(first, Math.Min(Count, slots), top, key);
    }

    /// <summary>Resolve adjacent business keys, including those without a bound control.
    /// Stop at the first and last items instead of wrapping within the visible rows.</summary>
    public UiListWindow Move(ulong key, UiKey direction, int top)
    {
        int index = IndexOf(key);
        if (index < 0) throw new UiException(UiStatus.Unavailable);
        int next = direction switch
        {
            UiKey.Next => Math.Min(index + 1, Count - 1),
            UiKey.Previous => Math.Max(index - 1, 0),
            _ => throw new ArgumentOutOfRangeException(nameof(direction))
        };
        return Locate(keys[next], top);
    }
}

internal enum Operation : uint
{
    Press = 1, Release, Key, Blur, ScrollTo, RequestImage, ResolveImage, Composition, Commit, Cancel
}

/// <summary>Positions are in target pixels, scroll offsets are logical units.
/// Obtain the current keyboard token from UiSession.ReadControl.</summary>
public readonly struct UiEvent
{
    private readonly NativeControls.Event fields;
    private readonly string? text;

    private UiEvent(Operation kind, uint row = 0, uint pointer = 0, UiKey key = default,
                    float x = 0, float y = 0, float offset = 0, ulong token = 0,
                    ulong imageKey = 0, ulong resource = 0, string? text = null)
    {
        fields = new(kind, row, pointer, key, x, y, offset, 0, token, imageKey, resource, default);
        this.text = text;
    }

    public static UiEvent Press(uint pointer, float x, float y) => new(Operation.Press, pointer: pointer, x: x, y: y);
    public static UiEvent Release(uint pointer, float x, float y) => new(Operation.Release, pointer: pointer, x: x, y: y);
    public static UiEvent Key(UiKey key) => new(Operation.Key, key: key);
    public static UiEvent Blur() => new(Operation.Blur);
    public static UiEvent ScrollTo(uint row, float offset) => new(Operation.ScrollTo, row, offset: offset);
    public static UiEvent RequestImage(uint row) => new(Operation.RequestImage, row);
    public static UiEvent ResolveImage(UiImageTicket ticket, ulong resource) =>
        new(Operation.ResolveImage, ticket.Row, token: ticket.Token, imageKey: ticket.Key, resource: resource);
    public static UiEvent Composition(ulong token, string text) =>
        new(Operation.Composition, token: token, text: text ?? throw new ArgumentNullException(nameof(text)));
    public static UiEvent Commit(ulong token, string text) =>
        new(Operation.Commit, token: token, text: text ?? throw new ArgumentNullException(nameof(text)));
    public static UiEvent Cancel(ulong token) => new(Operation.Cancel, token: token);

    internal NativeControls.Event Pack(BatchStrings strings) => fields with { Text = strings.Encode(text ?? "") };
}

// ui_controls.h v1. The optional imports are resolved only on control operations.
internal static unsafe class NativeControls
{
    internal const uint Abi = 1;
    internal readonly record struct Event(Operation Kind, uint Row, uint Pointer, UiKey Key, float X, float Y,
                                          float Offset, uint Reserved, ulong Token, ulong ImageKey, ulong Resource,
                                          Native.Utf8 Text);
    internal readonly record struct Result(UiStatus Status, uint Reserved, UiHit Hit,
                                           ulong Token, ulong ImageKey, uint Row, uint Reserved2);
    internal readonly record struct State(ulong KeyboardToken, uint KeyboardRow, uint Requested, UiRect Area,
                                          ulong ImageKey, ulong Generation, ulong Resource, UiImageState ImageState,
                                          float Offset, uint TextSize, uint PreeditSize);

    [DllImport("NovaUiBinding", EntryPoint = "nova_ui_controls_batch", CallingConvention = CallingConvention.Cdecl)]
    internal static extern UiStatus Process(Native.Handle handle, uint abi, Event* events, uint eventBytes,
                                            Result* results, uint resultBytes, uint count);

    [DllImport("NovaUiBinding", EntryPoint = "nova_ui_controls_read", CallingConvention = CallingConvention.Cdecl)]
    internal static extern UiStatus Read(Native.Handle handle, uint abi, uint row, out State state, uint stateBytes,
                                        byte* text, uint textCapacity, byte* preedit, uint preeditCapacity);
}

public sealed unsafe partial class UiSession
{
    private static readonly UTF8Encoding Utf8 = new(false, true);
    private bool dispatching;

    /// <summary>Resolve a business key against the last confirmed layout only. Call after
    /// the corresponding presentation succeeds. An offscreen key cannot acquire focus.</summary>
    public UiStatus FocusListItem(ulong listLocalId, ulong key)
    {
        var layout = Shown;
        if (layout == null) return UiStatus.NotPresented;
        for (int i = 0; i < layout.Rows.Count; ++i)
        {
            var row = layout.Rows[i];
            if (row.Payload != key || row.Parent >= layout.Rows.Count) continue;
            var parent = layout.Rows[(int)row.Parent];
            if (parent.Kind != UiKind.List || parent.LocalId != listLocalId) continue;
            return Focus((uint)i);
        }
        return UiStatus.Unavailable;
    }

    /// <summary>Read from the native service on the owning thread. The default row
    /// requests just the current keyboard token, visibility and target area.</summary>
    public UiControlState ReadControl(uint row = uint.MaxValue)
    {
        Verify();
        const uint abi = NativeControls.Abi;
        uint size = (uint)sizeof(NativeControls.State);
        byte[] text = [], preedit = [];
        NativeControls.State state;
        try
        {
            var status = NativeControls.Read(handle, abi, row, out state, size, null, 0, null, 0);
            if (status == UiStatus.Capacity)
            {
                text = new byte[state.TextSize];
                preedit = new byte[state.PreeditSize];
                fixed (byte* body = text, composing = preedit)
                    status = NativeControls.Read(handle, abi, row, out state, size, body, (uint)text.Length,
                                                 composing, (uint)preedit.Length);
            }
            Check(status);
        }
        catch (EntryPointNotFoundException) { throw new UiException(UiStatus.IncompatibleAbi); }
        if (state.TextSize != text.Length || state.PreeditSize != preedit.Length)
            throw new UiException(UiStatus.IncompatibleAbi);
        return new UiControlState(
            new UiKeyboard(state.KeyboardToken, state.KeyboardRow, state.Requested != 0, state.Area),
            new UiImage(state.ImageKey, state.Generation, state.Resource, state.ImageState),
            state.Offset, Utf8.GetString(text), Utf8.GetString(preedit));
    }

    /// <summary>Submit once, then dispatch successful releases and keys in order.
    /// A per-event error does not undo other operations. If a callback throws,
    /// the batch is already consumed. Never replay it to recover a failed action.</summary>
    public UiResult[] Process(params ReadOnlySpan<UiEvent> events)
    {
        Verify();
        if (dispatching) throw new UiException(UiStatus.Reentrant);
        if (events.Length > 65536) throw new UiException(UiStatus.Capacity);
        var input = new NativeControls.Event[events.Length];
        var output = new NativeControls.Result[events.Length];
        var results = new UiResult[events.Length];
        var routes = shown;
        using (var strings = new BatchStrings())
        {
            for (int i = 0; i < events.Length; ++i)
                input[i] = events[i].Pack(strings);
            uint count = (uint)events.Length;
            try
            {
                fixed (NativeControls.Event* source = input)
                fixed (NativeControls.Result* target = output)
                    Check(NativeControls.Process(handle, NativeControls.Abi,
                        source, count * (uint)sizeof(NativeControls.Event),
                        target, count * (uint)sizeof(NativeControls.Result), count));
            }
            catch (EntryPointNotFoundException) { throw new UiException(UiStatus.IncompatibleAbi); }
        }

        dispatching = true;
        try
        {
            for (int i = 0; i < output.Length; ++i)
            {
                var item = output[i];
                UiHit hit = item.Hit;
                results[i] = new(item.Status, hit, new UiImageTicket(item.Token, item.ImageKey, item.Row));
                if (item.Status != UiStatus.Ok || hit.Action == 0) continue;
                // A game callback may retire this view or present a new one.
                // Never rebind the remaining activations to the replacement.
                if (input[i].Kind is not (Operation.Release or Operation.Key) ||
                    routes == null || !ReferenceEquals(routes, shown) || hit.Row >= routes.Origins.Length ||
                    !routes.Actions.TryGetValue(hit.Action, out var callback))
                {
                    results[i] = new(UiStatus.Stale, hit with { Action = 0 }, default);
                    continue;
                }
                callback(routes.Origins[hit.Row].LocalId);
            }
        }
        finally { dispatching = false; }
        return results;
    }
}
