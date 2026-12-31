#nullable enable

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;

// A proposed right-hand view can be evaluated without touching either live component.
internal sealed record CardView(uint Id, ulong Instance, SceneValue Sword, SceneValue Texture,
                                string Text, string Action, string Effect)
{
    private readonly Demo.Sprite sprite = new() { Opacity = (float)Sword.Runtime };
    public float Opacity => sprite.Opacity;
}

// One game component on each actual sword node. UI rows are not scene objects.
internal sealed class Card : Behaviour
{
    internal CardView View { get; set; } = null!;
    internal ulong RequestId { get; set; }
    internal bool Pending => RequestId != 0;
    internal bool Claimed { get; set; }
    internal bool Available => IsAlive && Enabled && GameObject.ActiveInHierarchy && !Pending && !Claimed;

    protected override void Awake()
    {
        if (View.Instance != GameObject.Id || View.Sword.Source != GameObject.Source ||
            View.Texture.Source != GameObject.Source)
            throw new InvalidOperationException("Sword fields belong to a different instance.");
    }

    internal object Snapshot()
    {
        var value = View.Sword;
        return new
        {
            instance = GameObject.Id, componentInstance = Id,
            placements = value.Current.Placements, node = value.Source.LocalId, component = value.Component,
            typeGuid = value.Current.TypeGuid, fieldId = value.Current.StableId, field = "opacity",
            opacity = View.Opacity, layers = value.Layers
        };
    }
}

internal static class Cards
{
    public const string SceneRoot = "c300000000000021", PanelRoot = "c300000000000024";
    private const string Template = "c300000000000022", Blade = "c300000000000023";

    public static FieldCatalog Catalog(Func<string, ReadOnlyMemory<byte>> read)
    {
        var manifest = JsonElement.Parse(read("nova.project.json").Span);
        var declarations = manifest.GetProperty("declarations");
        return new FieldCatalog(read(declarations.GetProperty("path").GetString()!), declarations);
    }

    // The game explicitly binds each Scene placement to a Button in a separate UI root.
    private static JsonElement Child(JsonElement parent, string localId, string type, string file)
    {
        if (parent.TryGetProperty("children", out var children))
            foreach (var node in children.EnumerateArray())
                if (node.GetProperty("localId").ValueEquals(localId) && node.GetProperty("type").ValueEquals(type))
                    return node;
        throw new AssetFault("missing_card_binding", file, "/children");
    }

    private static CardView Bind(AssetGraph graph, FieldCatalog catalog, SceneNode node, uint id)
    {
        var sword = node.Evaluate(catalog, "11", "opacity");
        var texture = node.Evaluate(catalog, "12", "texture");
        if (sword.Current.TypeGuid != "d100000000000001" || sword.Current.StableId != "2" ||
            sword.Type != "float32" || !sword.Current.Chain.SequenceEqual([SceneRoot, Template, Blade]) ||
            texture.Type != "Texture" || texture.Current.Target != "c300000000000012" ||
            !texture.Current.Value.GetProperty("localId").ValueEquals("7"))
            throw new AssetFault("wrong_sword_binding", node.File, node.Path);

        string file = graph.Identities.Paths[PanelRoot];
        string slot = id == 16 ? "16" : "17";
        var button = Child(graph.Assets[PanelRoot], slot, "Button", file);
        var label = Child(button, slot + "4", "Text", file);
        var clip = Child(button, slot + "2", "Panel", file);
        var effect = Child(clip, slot + "3", "EffectSlot", file);
        var image = Child(button, slot + "1", "Image", file).GetProperty("image");
        string action = button.GetProperty("action").GetString()!;
        if (action != "claim" || graph.Identities.Resolve(image, "Texture", file, "/image") != texture.Current.Target ||
            !image.GetProperty("localId").ValueEquals("7"))
            throw new AssetFault("wrong_card_binding", file, "/children");
        string fx = graph.Identities.Resolve(effect.GetProperty("effect"), "VFX", file, "/effect");
        return new CardView(id, node.GameObject.Id, sword, texture, label.GetProperty("text").GetString()!, action, fx);
    }

    public static (Scene Scene, Card Left, Card Right) Load(World world, AssetGraph graph,
                                                            FieldCatalog catalog, Action verify)
    {
        var cards = new Dictionary<uint, Card>();
        void Configure(SceneNode node)
        {
            if (node.Source.AssetGuid != Blade || node.Source.LocalId != "9") return;
            uint id = node.Source.Placements switch
            {
                "16/4" => 16,
                "17/4" => 17,
                _ => throw new AssetFault("unexpected_sword", node.File, node.Path)
            };
            var card = node.GameObject.AddComponent<Card>();
            card.View = Bind(graph, catalog, node, id);
            if (!cards.TryAdd(id, card)) throw new AssetFault("duplicate_card", node.File, node.Path);
        }

        void Verify()
        {
            if (cards.Count != 2 || graph.Assets[SceneRoot].GetProperty("children").GetArrayLength() != 2)
                throw new AssetFault("missing_card", graph.Identities.Paths[SceneRoot], "/children");
            verify();
        }
        var scene = world.Scenes.LoadScene(SceneAssets.Scene(graph, SceneRoot, Configure, _ => { }, Verify));
        return (scene, cards[16], cards[17]);
    }

#if !NOVA_PACK_ONLY
    // A one-card refresh may reorder the two placements, but may change only
    // the opacity override on 17/4. The left view and shared assets stay live.
    public static void CheckEdit(AssetGraph active, AssetGraph candidate)
    {
        string file = active.Identities.Paths[SceneRoot];
        if (active.Assets.Count != candidate.Assets.Count)
            throw new AssetFault("reload_scope", file);
        foreach (var (guid, previous) in active.Assets)
        {
            if (!candidate.Assets.TryGetValue(guid, out var next) ||
                active.Identities.Paths[guid] != candidate.Identities.Paths[guid] ||
                (guid != SceneRoot && !JsonElement.DeepEquals(previous, next)))
                throw new AssetFault("reload_scope", active.Identities.Paths[guid]);
        }
        var original = active.Assets[SceneRoot];
        var edited = candidate.Assets[SceneRoot];
        if (!SameExcept(original, edited, "children"))
            throw new AssetFault("reload_scope", file);
        foreach (string id in new[] { "16", "17" })
        {
            JsonElement At(JsonElement scene) => scene.GetProperty("children").EnumerateArray()
                .Single(item => item.GetProperty("localId").ValueEquals(id));
            var a = At(original);
            var b = At(edited);
            if (id == "16" ? !JsonElement.DeepEquals(a, b) :
                !SameExcept(a, b, "overrides") || !SwordOnly(a) || !SwordOnly(b))
                throw new AssetFault("reload_scope", file, "/children");
        }
    }

    private static bool SameExcept(JsonElement a, JsonElement b, string skip) =>
        a.EnumerateObject().Count(p => p.Name != skip) == b.EnumerateObject().Count(p => p.Name != skip) &&
        a.EnumerateObject().All(p => p.Name == skip ||
            (b.TryGetProperty(p.Name, out var value) && JsonElement.DeepEquals(p.Value, value)));

    private static bool SwordOnly(JsonElement placement)
    {
        if (!placement.TryGetProperty("overrides", out var edits) || edits.GetArrayLength() == 0) return true;
        var field = edits[0];
        return edits.GetArrayLength() == 1 && field.GetProperty("placements").GetArrayLength() == 1 &&
               field.GetProperty("placements")[0].ValueEquals("4") && field.GetProperty("node").ValueEquals("9") &&
               field.GetProperty("component").ValueEquals("11") && field.GetProperty("field").ValueEquals("opacity");
    }
#endif
}
