#if !NOVA_DEV_WINDOW || NOVA_SHIPPING
#error Window observation belongs in a development build only.
#endif
#nullable enable

using System;
using System.Runtime.CompilerServices;
using System.Text.Json;
using Nova.Gameplay;

namespace Nova.Development;

// A project supplies its action receipts, query and tag mapping. The adapter
// reads the SDK's actual hit and click results, without a second hit test.
internal sealed class WindowObservation(Func<uint, uint> tag)
{
    private static readonly ConditionalWeakTable<UiContext, uint?[]> Hits = new();
    private static readonly JsonSerializerOptions Options = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
    private readonly record struct Button(uint Id, float X, float Y, float Width, float Height, bool Enabled, uint Tag);
    private readonly record struct View(uint Width, uint Height, uint Version, float Scale, float OffsetX, float OffsetY);
    private readonly record struct Outcome(uint Action, ulong Request, bool Accepted);
    private readonly Outcome[] outcomes = new Outcome[64];
    private ulong sequence, layoutGeneration, inputGeneration;
    private View view;
    private Button[] layout = [], inputLayout = [];
    private object? before;

    // Only the isolated development copy calls this immediately after the SDK's Hit.
    internal static void RecordHit(UiContext owner, int index, uint id) =>
        Hits.GetValue(owner, static _ => new uint?[64])[index] = id;

    private void Layout(View current, scoped ReadOnlySpan<UiButton> buttons)
    {
        Button[] next = new Button[buttons.Length];
        for (int i = 0; i < next.Length; ++i)
        {
            UiButton b = buttons[i];
            UiRect r = b.Bounds;
            next[i] = new(b.Id, r.X, r.Y, r.Width, r.Height, b.Enabled, tag(b.Id));
        }
        if (view == current && next.AsSpan().SequenceEqual(layout)) return;
        layoutGeneration = checked(layoutGeneration + 1);
        view = current;
        layout = next;
    }

    internal void Begin(ref GameFrame frame, Viewport2D viewport, scoped ReadOnlySpan<UiButton> buttons,
                        UiContext owner, object? state)
    {
        Layout(new(frame.Width, frame.Height, frame.ActiveContentVersion, viewport.Scale,
                   viewport.OffsetX, viewport.OffsetY), buttons);
        inputLayout = layout;
        inputGeneration = layoutGeneration;
        before = state;
        Array.Clear(outcomes);
        if (Hits.TryGetValue(owner, out var hits)) Array.Clear(hits);
    }

    // Called only where the game actually dispatched this action.
    internal void Action(int edge, uint action, bool accepted) =>
        outcomes[edge] = new(action, checked(++sequence), accepted);

    internal void Complete(ref GameFrame frame, scoped ReadOnlySpan<UiButton> buttons,
                           UiContext owner, Func<int, bool> consumed, object? after)
    {
        Layout(view, buttons);
        object[] edges = new object[frame.EdgeCount];
        Hits.TryGetValue(owner, out var hits);
        for (int i = 0; i < edges.Length; ++i)
        {
            Edge e = frame.ReadEdge(i);
            Outcome outcome = outcomes[i];
            uint? hit = e.Kind is EdgeKind.Capture or EdgeKind.Uncapture ? hits?[i] : 0u;
            edges[i] = new
            {
                index = i, kind = (uint)e.Kind, e.Code, e.X, e.Y, e.HasPosition, e.Injected,
                hit, clicked = owner.ClickedButton(i), consumed = consumed(i),
                outcome.Action, outcome.Request,
                result = outcome.Request == 0 ? "none" : outcome.Accepted ? "applied" : "rejected"
            };
        }

        // These are application facts. Only a matching native submission and
        // readback can attest to the resulting image, even if Update succeeded.
        var scope = frame.Session.Scope;
        var row = new
        {
            scope.id, runtimeGeneration = scope.generation, frame = scope.frameId,
            view.Width, view.Height, view.Version, view.Scale, view.OffsetX, view.OffsetY,
            layoutGeneration = inputGeneration, layout = inputLayout,
            layoutAfterGeneration = layoutGeneration, layoutAfter = layout,
            edges, before, after
        };
        Console.WriteLine("RF_GAME " + JsonSerializer.Serialize(row, Options));
    }
}
