using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json;
using Demo;
using Nova.Assets;
using Nova.Gameplay;

namespace PreviewSample;

// Explicit project binding. Identical LocalIds in different roots have no
// automatic relation. The asset layer knows nothing about these game slots.
internal sealed record Slice(string Guid, string LocalId, string File, string Digest, int[] Rect);
internal sealed record Card(UiButton Button, string Text, string Action, string Effect, uint Count,
                            EffectiveValue PanelOpacity, EffectiveValue SwordOpacity,
                            Sprite Panel, Sprite Sword, Slice Image, PreviewSnapshot Source,
                            ulong Generation);

internal sealed record CardDraw(Card Owner, bool IsSword, uint Tag, UiRect Bounds, uint Color);

internal sealed class CardGame : Game2D
{
    internal const string PanelRoot = "c300000000000024";
    internal const string SceneRoot = "c300000000000021";
    private const string HealthRoot = "c300000000000026";
    private const string Blade = "c300000000000012";
    private const string BladeSlice = "7";
    private static readonly Dictionary<string, string> SwordSlots = new()
    {
        ["16"] = "16",
        ["17"] = "17"
    };

    internal readonly PreviewSnapshot Source;
    internal readonly Card[] Cards;
    internal readonly Health Health;
    private sealed class PlayState
    {
        internal readonly UiContext Ui = new();
        internal int Clicks;
        internal uint Clicked;
        internal uint Hit;
        internal bool Consumed;
        internal uint Capture;
    }

    private readonly PlayState state;
    internal uint Clicked => state.Clicked;
    internal int Clicks => state.Clicks;
    internal uint Hit => state.Hit;
    internal bool Consumed => state.Consumed;
    internal readonly CardDraw[] Draws;
    internal readonly ulong Generation;
    private readonly UiButton[] buttons;

    internal CardGame(PreviewSnapshot source, CardGame? previous = null)
    {
        Source = source;
        state = previous?.state ?? new PlayState();
        Generation = checked((previous?.Generation ?? 0) + 1);
        var graph = source.Graph;
        if (!graph.Assets.TryGetValue(PanelRoot, out var panel) ||
            panel.GetProperty("type").GetString() != "UI" ||
            !graph.Assets.TryGetValue(SceneRoot, out var scene) ||
            scene.GetProperty("type").GetString() != "Scene")
            throw new AssetFault("missing_card_root", "nova.project.json", "/groups");
        Health = previous?.Health ?? new Health
        {
            MaxHp = (int)graph.ResolveData(HealthRoot, "maxHp").Runtime,
            RecoverySpeed = (float)graph.ResolveData(HealthRoot, "recoverySpeed").Runtime
        };
        Cards = panel.GetProperty("children").EnumerateArray().Select((node, index) =>
            previous != null && node.GetProperty("localId").GetString() == "16"
                ? previous.Cards.Single(c => c.Button.Id == 16)
                : Bind(node, index)).ToArray();
        if (Cards.Length != SwordSlots.Count)
            throw new AssetFault("missing_card", graph.Identities.Paths[PanelRoot], "/children");
        buttons = Cards.Select(c => c.Button).ToArray();
        Draws = Cards.SelectMany(Commands).ToArray();
    }

    private Card Bind(JsonElement node, int index)
    {
        var graph = Source.Graph;
        string local = node.GetProperty("localId").GetString()!;
        string file = graph.Identities.Paths[PanelRoot];
        string path = $"/children/{index}";
        if (!SwordSlots.TryGetValue(local, out string? placement) ||
            !node.TryGetProperty("type", out var type) || type.GetString() != "Button" ||
            !node.TryGetProperty("action", out var action) || action.GetString() != "claim" ||
            !node.TryGetProperty("text", out var text) || !node.TryGetProperty("layout", out var layout) ||
            !node.TryGetProperty("effect", out var effect))
            throw new AssetFault("bad_card_binding", file, path);
        float Measure(string name) => LayoutMeasure.Read(layout, name, file, path + "/layout");
        var bounds = new UiRect(Measure("x"), Measure("y"), Measure("width"), Measure("height"));
        if (!float.IsFinite(bounds.X + bounds.Width) || !float.IsFinite(bounds.Y + bounds.Height))
            throw new AssetFault("invalid_bounds", file, path + "/layout");
        var button = new UiButton(uint.Parse(local, CultureInfo.InvariantCulture), bounds);
        var panel = graph.Resolve(PanelRoot, [local, "4"], "9", "11", "opacity");
        var sword = graph.Resolve(SceneRoot, [placement, "4"], "9", "11", "opacity");
        var texture = graph.Resolve(SceneRoot, [placement, "4"], "9", "12", "texture");
        if (texture.Target != Blade || !texture.Value.TryGetProperty("localId", out var slice) ||
            slice.GetString() != BladeSlice)
            throw new AssetFault("unbound_texture_slot", texture.File, texture.Path);
        string png = graph.Identities.Paths[Blade][..^".meta".Length];
        var clips = graph.Assets[Blade].GetProperty("import").GetProperty("slices").EnumerateArray();
        var rect = clips.Single(c => c.GetProperty("localId").GetString() == BladeSlice)
            .GetProperty("rect").EnumerateArray().Select(v => v.GetInt32()).ToArray();
        var image = new Slice(Blade, BladeSlice, png, Source.Hashes[png], rect);
        string fx = graph.Identities.Resolve(effect, "VFX", file, path + "/effect");
        var emitter = graph.Assets[fx].GetProperty("emitters")[0];
        return new Card(button, text.GetString()!, action.GetString()!, fx,
            emitter.GetProperty("count").GetUInt32(), panel, sword,
            new Sprite { Opacity = (float)panel.Runtime }, new Sprite { Opacity = (float)sword.Runtime },
            image, Source, Generation);
    }

    public override void Update(ref GameFrame frame)
    {
        Input(ref frame);
        Paint(ref frame);
    }

    // One mouse in this project. Only a committed right-card replacement
    // invalidates its active press. The old release is still consumed.
    internal void CommitRight()
    {
        if (state.Capture == 17) state.Ui.CancelCaptures();
    }

    internal void Input(ref GameFrame frame)
    {
        state.Clicked = state.Hit = 0;
        state.Consumed = false;
        state.Ui.Update(ref frame, buttons);
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            var edge = frame.ReadEdge(i);
            if (edge.Kind is not (EdgeKind.Capture or EdgeKind.Uncapture)) continue;
            state.Hit = 0;
            if (edge.HasPosition && edge.X >= 0 && edge.Y >= 0 && edge.X < frame.Width && edge.Y < frame.Height)
                foreach (var button in buttons)
                    if (button.Bounds.Contains(edge.X, edge.Y)) state.Hit = button.Id;
            state.Capture = edge.Kind == EdgeKind.Capture ? state.Hit : 0;
            state.Consumed |= state.Ui.Consumed(i);
            uint target = state.Ui.ClickedButton(i);
            if (target != 0) { state.Clicked = target; state.Clicks++; }
        }
    }

    private static IEnumerable<CardDraw> Commands(Card card)
    {
        UiRect rect = card.Button.Bounds;
        uint id = card.Button.Id;
        yield return new(card, false, id, rect, Tint(card.Panel) & 0x60ffffffu);
        yield return new(card, true, 1000 + id, new UiRect(rect.X + 8, rect.Y + 8, 24, 24), Tint(card.Sword));
    }

    internal void Paint(ref GameFrame frame)
    {
        foreach (var row in Draws)
            frame.Draw(row.Tag, row.Bounds.X, row.Bounds.Y, row.Bounds.Width, row.Bounds.Height,
                       row.Color, texture: 0);
    }

    private static uint Tint(Sprite sprite) => 0xffffff00u | (uint)MathF.Round(sprite.Opacity * 255);
}
