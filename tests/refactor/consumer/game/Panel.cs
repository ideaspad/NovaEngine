using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using Nova.Assets;
using Nova.Composition;
using Nova.Effects;
using Nova.Ui;

// One viewport. A prepared layout becomes the input surface only after presentation.
internal sealed class Panel : IDisposable
{
    private readonly UiSession session = new();
    private readonly UiAction claim;
    private readonly Dictionary<uint, Playback> players = [];
    private ulong version;
    private Paint? pending;
    private Paint? shown;

    internal Panel(Action<ulong>? onClaim = null)
    {
        claim = UiAction.Invoke("claim", 1, onClaim ?? (_ => { }));
    }

    private sealed record Playback(EffectPlan Plan, EffectPlayer Player);
    private sealed record CardSlot(CardView Card, ImageSlot Image, ulong Slot, EffectPlan Plan,
                                   FloatSlot Opacity, UiBinding[] Bindings);

    private static CardSlot Bind(AssetGraph graph, CardView card, bool enabled)
    {
        // Cards binds both asset roots. These UI slots refer to persistent local IDs.
        var (button, placement, image, clip, slot, label, color) = card.Id switch
        {
            16 => (16UL, "16", 161UL, 162UL, 163UL, 164UL, 0x183453ffu),
            17 => (17UL, "17", 171UL, 172UL, 173UL, 174UL, 0x203048ffu),
            _ => throw new AssetFault("unknown_card", Cards.PanelRoot)
        };
        var source = card.Sword.Source;
        var current = card.Sword.Current;
        if (card.Sword.IsMasked || source.RootGuid != Cards.SceneRoot || source.Placements != placement + "/4"
            || source.LocalId != "9" || card.Sword.Component != "11"
            || current.TypeGuid != "d100000000000001" || current.StableId != "2"
            || current.Runtime is not float opacity || opacity != card.Opacity)
            throw new AssetFault("invalid_projection", current.File, current.Path);
        var field = new FloatSlot(source.RootGuid, source.Placements.Split('/'), source.LocalId,
                                  card.Sword.Component, "opacity", current.TypeGuid, current.StableId);
        var texture = card.Texture.Current;
        if (card.Texture.IsMasked || texture.Target == null)
            throw new AssetFault("invalid_projection", texture.File, texture.Path);
        var brush = new ImageSlot(image, Convert.ToUInt64(texture.Target, 16),
            ulong.Parse(texture.Value.GetProperty("localId").GetString()!, CultureInfo.InvariantCulture));
        var plan = EffectPlan.FromGraph(graph, card.Effect);
        if (plan.Emitters.Count != 1 || plan.Emitters.Any(e => e.TextureGuid != brush.Guid ||
                                                             e.TextureLocalId != brush.Slice))
            throw new AssetFault("invalid_effect", graph.Identities.Paths[card.Effect]);
        return new(card, brush, slot, plan, field, [
            new(button, Local: new UiStyle(color), Enabled: enabled, Clip: true),
            new(image, Opacity: field, Payload: image),
            new(clip, Clip: true),
            new(slot, Payload: slot),
            new(label, Local: new UiStyle(0xffc434ff))
        ]);
    }

    private Playback Player(CardSlot card)
    {
        if (!players.TryGetValue(card.Card.Id, out var state))
        {
            state = new Playback(card.Plan, new EffectPlayer(card.Plan, card.Card.Id));
            players.Add(card.Card.Id, state);
        }
        if (!state.Plan.Emitters.SequenceEqual(card.Plan.Emitters) ||
            !state.Plan.Dependencies.SequenceEqual(card.Plan.Dependencies))
            throw new AssetFault("effect_changed", card.Card.Effect);
        return state;
    }

    private static Paint.Binding Link(UiSnapshot layout, CardSlot card)
    {
        int row = Enumerable.Range(0, layout.Rows.Count).Single(i => layout.Rows[i].LocalId == card.Image.Payload);
        var image = layout.Rows[row];
        var field = card.Opacity;
        var value = layout.Origins[row].Opacity;
        if (image.Kind != UiKind.Image || image.Opacity != card.Card.Opacity
            || image.Parent >= layout.Rows.Count || layout.Rows[(int)image.Parent].LocalId != card.Card.Id
            || value is null || !value.Placements.SequenceEqual(field.Placements)
            || value.Chain[^1] != card.Card.Sword.Source.AssetGuid)
            throw new AssetFault("invalid_projection", layout.Origins[row].File, layout.Origins[row].Path);
        return new((uint)row, image.LocalId.ToString(CultureInfo.InvariantCulture),
                   card.Card.Id.ToString(CultureInfo.InvariantCulture), card.Card.Instance, field);
    }

    internal Paint Prepare(AssetGraph graph, Shop shop, bool occlude = false, uint deltaUs = 0,
                           ulong leftEvent = 0, ulong rightEvent = 0, bool leftEnabled = true, bool rightEnabled = true)
    {
        pending = null;
        if (deltaUs > 1_000_000 || (deltaUs == 0 && (leftEvent != 0 || rightEvent != 0)))
            throw new ArgumentOutOfRangeException(nameof(deltaUs));
        CardSlot left = Bind(graph, shop.Left.View, leftEnabled && shop.Left.Available);
        CardSlot right = Bind(graph, shop.Right.View, rightEnabled && shop.Right.Available);
        if (left.Card.Id == right.Card.Id || left.Card.Instance == right.Card.Instance)
            throw new AssetFault("ambiguous_instance", Cards.SceneRoot);
        ulong tick = checked(++version);
        var request = new UiFrame(41, tick, tick, 1, Display.Width, Display.Height,
            Theme: new UiStyle(0xffffffff, "Microsoft YaHei UI", 24, 400));
        UiSnapshot layout = session.Prepare(graph, Cards.PanelRoot, request,
                                            [.. left.Bindings, .. right.Bindings], [claim]);
        Paint.Binding[] bindings = [Link(layout, left), Link(layout, right)];
        Playback a = Player(left), b = Player(right);
        EffectSnapshot Advance(Playback state, ulong eventId) =>
            state.Player.Read(state.Player.Step(tick, deltaUs, eventId, 40, 20, paused: deltaUs == 0));
        var idle = Advance(a, leftEvent);
        var stars = Advance(b, rightEvent);
        var frame = Composer.Build(layout, Display.Width, Display.Height, [left.Image, right.Image],
                                   [new(left.Slot, a.Plan, idle), new(right.Slot, b.Plan, stars)]);
        return pending = new Paint(frame, bindings, idle, stars, occlude);
    }

    internal void Present(Paint paint, bool presented)
    {
        if (!ReferenceEquals(pending, paint))
            throw new UiException(UiStatus.Stale);
        pending = null;
        UiStatus status = paint.Frame.Present(session, paint.Layout.Version, presented);
        if (status != (presented ? UiStatus.Ok : UiStatus.NotPresented))
            throw new UiException(status);
        if (presented) shown = paint;
    }

    internal ulong Hit(int x, int y)
    {
        if (shown == null) return 0;
        var hit = session.HitTest(x, y);
        return hit.Input == UiInput.Receive ? shown.Layout.Origins[(int)hit.Row].LocalId : 0;
    }

    internal bool InvokeAt(int x, int y) => shown != null && session.InvokeAt(x, y);

    internal object Snapshot(Paint paint)
    {
        if (!ReferenceEquals(shown, paint) || session.Shown is not { } saved ||
            saved.Version != paint.Layout.Version || saved.Submission != saved.Version)
            throw new UiException(UiStatus.Stale);
        return paint.Snapshot(saved, session);
    }

    internal void ResetEffects()
    {
        foreach (Playback state in players.Values) state.Player.Dispose();
        players.Clear();
    }

    public void Dispose()
    {
        pending = shown = null;
        ResetEffects();
        session.Dispose();
    }
}
