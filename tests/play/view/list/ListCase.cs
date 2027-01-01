#nullable enable
using System;
using System.Collections.Generic;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Declarations;
using Nova.Ui;
using GameFrame = Nova.Gameplay.GameFrame;
using EdgeKind = Nova.Gameplay.EdgeKind;

namespace Nova.Play.View;

/// <summary>Four reusable controls over an ordered collection of 4096 business keys.
/// Host calls Input, Draw and, after submission, Present with the actual display outcome.</summary>
public sealed class ListCase : IDisposable
{
    public const int Count = 4096;
    public const ulong FirstKey = 0xf100000000000001UL;
    private const int Slots = 4, Stride = 88, Start = 2;
    private const string Root = "c333000000000001";
    private readonly UiSession session;
    private readonly UiViewport viewport = new();
    private readonly UiListIndex index;
    private readonly AssetGraph graph;
    private readonly UiAction[] actions;
    private UiSnapshot? shown;
    private UiListWindow current;
    private UiListWindow? requested;
    private record Candidate(UiDisplay Display, UiListWindow Window, bool Navigate);
    private Candidate? pending;
    private ulong frameNumber, captured;
    private bool duplicate;

    public int Top => shown == null ? -1 : current.Top;
    public int First => shown == null ? -1 : current.First;
    public int LastActivated { get; private set; } = -1;
    public int Activations { get; private set; }
    public UiDisplay? Display => viewport.Shown;
    public UiSnapshot? Layout => shown;
    public int Focused
    {
        get
        {
            if (shown == null) return -1;
            uint row = session.Focused;
            return row < shown.Rows.Count ? index.IndexOf(shown.Rows[(int)row].Payload) : -1;
        }
    }

    public ListCase(ReadOnlyMemory<byte> declarations)
    {
        graph = CreateGraph(declarations);
        var keys = new ulong[Count];
        for (int i = 0; i < keys.Length; ++i) keys[i] = FirstKey + (ulong)i;
        index = new(keys, Slots, 2);
        requested = index.Locate(index[0], 0);
        actions = [UiAction.Invoke("select", 901, Select)];
        session = new UiSession();
    }

    // Two non-interactive spacers give the four slots their true scroll coordinates.
    // The same definition, action ID and slot IDs survive every data rebind.
    private static AssetGraph CreateGraph(ReadOnlyMemory<byte> types)
    {
        const string panel = """
        {"schemaVersion":1,"guid":"c333000000000001","type":"UI","key":"items","children":[
          {"localId":"1","type":"List","layout":{"x":32,"y":248,"width":368,"height":176},"children":[
            {"localId":"2","type":"Panel","layout":{"height":0}},
            {"localId":"3","type":"Button","action":"select","layout":{"width":368,"height":88}},
            {"localId":"4","type":"Button","action":"select","layout":{"width":368,"height":88}},
            {"localId":"5","type":"Button","action":"select","layout":{"width":368,"height":88}},
            {"localId":"6","type":"Button","action":"select","layout":{"width":368,"height":88}},
            {"localId":"7","type":"Panel","layout":{"height":0}}
          ]}
        ]}
        """;
        const string ids = """
        {"events":[{"allocate":"c333000000000001","key":"starport:items","locals":["1","2","3","4","5","6","7"]}]}
        """;
        string project = $$"""
        {"namespace":"starport","assetRoots":["Assets"],"identityFiles":["assets.ids.json"],
         "declarations":{"path":"types.json","version":{{Catalog.Version}},"sha256":"{{Catalog.Digest}}"} }
        """;
        var files = new Dictionary<string, ReadOnlyMemory<byte>>
        {
            ["nova.project.json"] = Encoding.UTF8.GetBytes(project),
            ["assets.ids.json"] = Encoding.UTF8.GetBytes(ids),
            ["Assets/items.json"] = Encoding.UTF8.GetBytes(panel),
            ["types.json"] = types
        };
        var catalog = new FieldCatalog(types, JsonElement.Parse(project).GetProperty("declarations"));
        return new AssetGraph(files, catalog);
    }

    public void Dispose() => session.Dispose();
    public void DuplicateTail(bool enabled) => duplicate = enabled;

    public void Jump(int item)
    {
        if ((uint)item >= Count) throw new ArgumentOutOfRangeException(nameof(item));
        requested = index.Locate(index[item], Math.Max(0, Top));
    }

    public void Move(int delta)
    {
        UiKey key = delta switch
        {
            1 => UiKey.Next, -1 => UiKey.Previous,
            _ => throw new ArgumentOutOfRangeException(nameof(delta))
        };
        int cursor = Focused;
        requested = requested is UiListWindow staged ? index.Move(staged.Key, key, staged.Top) :
            cursor >= 0 ? index.Move(index[cursor], key, Top) :
            index.Locate(index[Math.Max(0, Top)], Math.Max(0, Top));
    }

    private void Select(ulong local)
    {
        foreach (UiRow row in shown!.Rows)
            if (row.LocalId == local && index.IndexOf(row.Payload) >= 0)
            {
                LastActivated = index.IndexOf(row.Payload);
                ++Activations;
                return;
            }
        throw new InvalidOperationException("Activation has no displayed business item");
    }

    public int Hit(float x, float y)
    {
        if (shown == null) return -1;
        UiHit hit = session.HitTest(x, y);
        ulong key = hit.Action == 0 ? 0 : shown.Rows[(int)hit.Row].Payload;
        UiPointer painted = viewport.HitTest(x, y);
        if ((painted.Owner?.Key ?? 0) != key || hit.Action != painted.Action)
            throw new InvalidOperationException("Paint and native hit disagree");
        return index.IndexOf(key);
    }

    internal UiStatus FocusVisible(int item) => session.FocusListItem(1, index[item]);
    public UiResult Activate() => session.Process(UiEvent.Key(UiKey.Enter))[0];

    public UiResult Press(uint pointer, float x, float y)
    {
        UiResult result = session.Process(UiEvent.Press(pointer, x, y))[0];
        if (result.Hit.Input == UiInput.Receive) captured |= 1UL << (int)pointer;
        return result;
    }

    public UiResult Release(uint pointer, float x, float y)
    {
        UiResult result = session.Process(UiEvent.Release(pointer, x, y))[0];
        captured &= ~(1UL << (int)pointer);
        return result;
    }

    public void Blur()
    {
        captured = 0;
        requested = null;
        pending = null;
        session.Process(UiEvent.Blur());
        viewport.Blur();
    }

    public void Input(ref GameFrame frame)
    {
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            var edge = frame.ReadEdge(i);
            if (edge.Kind == EdgeKind.Capture && edge.HasPosition)
                Press(edge.Code, edge.X, edge.Y);
            if (edge.Kind == EdgeKind.Uncapture)
                Release(edge.Code, edge.HasPosition ? edge.X : -1, edge.HasPosition ? edge.Y : -1);
        }
        if ((captured & ~frame.Captured) != 0) Blur();
    }

    private uint Row(int item)
    {
        if (shown == null || item < First || item >= First + Slots) throw new UiException(UiStatus.Unavailable);
        return (uint)(Start + item - First);
    }

    public UiImageTicket RequestImage(int item) => session.Process(UiEvent.RequestImage(Row(item)))[0].Ticket;
    public UiImage Image(int item) => session.ReadControl(Row(item)).Image;
    public UiStatus ResolveImage(UiImageTicket ticket, ulong resource) =>
        session.Process(UiEvent.ResolveImage(ticket, resource))[0].Status;

    private UiBinding[] Bind(UiListWindow next)
    {
        int head = next.First * Stride, tail = (Count - Slots - next.First) * Stride;
        UiBinding[] bindings = new UiBinding[Slots + 3];
        bindings[0] = new(1, Flow: UiFlow.Column);
        bindings[1] = new(2, Payload: 1, MinHeight: head, MaxHeight: head);
        for (int i = 0; i < Slots; ++i)
            bindings[Start + i] = new((ulong)(3 + i), Payload: index[next.First + i]);
        bindings[^1] = new(7, Payload: duplicate ? index[Count - 1] : 2UL, MinHeight: tail, MaxHeight: tail);
        return bindings;
    }

    // Seven-segment foreground. All marks and the background belong to one
    // control and pass through the same layout transform and list clip.
    private static List<UiPart> Paint(UiRow row, int item, bool focus, bool selected, bool ready)
    {
        var parts = new List<UiPart>(32)
        {
            new(UiPaintSlot.Background, row.Bounds, Rgba: (item & 1) == 0 ? 0x163953ffu : 0x25355effu),
            new(UiPaintSlot.Content, new(0, 0, 8, Stride), Rgba: focus ? 0xffd365ff : 0x42617cff),
            new(UiPaintSlot.Content, new(310, 24, 38, 38), Rgba: ready ? 0x72f6a3ff :
                selected ? 0xffd365ff : (item & 1) == 0 ? 0x5ae1ceff : 0xff886fff)
        };
        ReadOnlySpan<byte> digits = [63, 6, 91, 79, 102, 109, 125, 7, 127, 111];
        ReadOnlySpan<UiRect> bars = [
            new(4, 0, 24, 5), new(28, 4, 5, 21), new(28, 29, 5, 21), new(4, 50, 24, 5),
            new(0, 29, 5, 21), new(0, 4, 5, 21), new(4, 25, 24, 5)
        ];
        for (int column = 3; column >= 0; --column, item /= 10)
            for (int bit = 0; bit < bars.Length; ++bit)
                if ((digits[item % 10] & (1 << bit)) != 0)
                {
                    var r = bars[bit];
                    parts.Add(new(UiPaintSlot.Foreground, r with { X = 64 + 48 * column + r.X, Y = 16 + r.Y },
                                  Rgba: focus ? 0xffedb1ff : 0xe5f4ffff));
                }
        return parts;
    }

    public void Draw(ref GameFrame frame)
    {
        pending = null;
        UiListWindow next = requested ?? current;
        if (shown != null)
        {
            var scroll = session.Process(UiEvent.ScrollTo(0, next.Top * Stride))[0];
            if (scroll.Status != UiStatus.Ok) throw new UiException(scroll.Status);
        }
        else if (next.Top != 0) throw new UiException(UiStatus.NotPresented);
        ++frameNumber;
        var target = new UiFrame(1, frameNumber, frameNumber, 1, frame.Width, frame.Height,
                                 Math.Min(frame.Width / 432f, frame.Height / 720f));
        var layout = session.Prepare(graph, Root, target, Bind(next), actions);
        UiControl[] controls = new UiControl[Slots];
        int focus = requested != null ? index.IndexOf(next.Key) : Focused;
        for (int i = 0; i < Slots; ++i)
        {
            var row = layout.Rows[Start + i];
            int item = index.IndexOf(row.Payload);
            var owner = new UiOwner(1, row.Instance, row.LocalId, row.Generation, row.Payload);
            bool ready = shown != null && shown.Rows[Start + i].Payload == row.Payload &&
                         session.ReadControl((uint)(Start + i)).Image.State == UiImageState.Ready;
            controls[i] = UiControl.FromRow(layout, Start + i, owner,
                Paint(row, item, item == focus, item == LastActivated, ready));
        }
        UiDisplay display = viewport.Prepare(target, controls, session, layout);
        if (frame.RemainingSprites < display.Commands.Count) throw new UiException(UiStatus.Capacity);
        foreach (var command in display.Commands)
        {
            var r = command.Pixels;
            frame.Draw((uint)(7000 + index.IndexOf(command.Owner.Key)), r.X, r.Y, r.Width, r.Height,
                       command.Part.Rgba);
        }
        pending = new(display, next, requested != null);
    }

    public UiStatus Present(ulong serial, bool ok)
    {
        if (pending is not Candidate candidate) return UiStatus.Stale;
        pending = null;
        UiStatus status = viewport.Present(candidate.Display, serial, ok);
        if (status != UiStatus.Ok) return status;
        shown = session.Shown;
        current = candidate.Window;
        if (requested == current) requested = null;
        if (candidate.Navigate)
        {
            UiStatus focus = session.FocusListItem(1, current.Key);
            if (focus != UiStatus.Ok) throw new UiException(focus);
        }
        return UiStatus.Ok;
    }
}
