#nullable enable

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;
using static RoomGame.Refresh;

namespace RoomGame;

internal static class Arguments
{
    private const string TypeId = "d400000000000001", DoorId = "18446744073709551615";
    private const string Caller = "RoomGame.CreateDoor";

    private static void Trace(SceneValue value, string digest, string variant, bool edited, bool supplied)
    {
        string path = value.Source.Placements;
        Check((path == First || path == Second) && value.Source == new ObjectSource(Pair, path, Gate, "9") &&
              value.Type == "float32" && value.Component == DoorId && value.IsMasked == supplied,
              $"Ambiguous field address at {path}");
        var expected = new List<(string Layer, string File, string Path, float Speed)>
        {
            ("default", "catalog:" + digest, $"/types/{TypeId}/fields/2/defaultText", 1)
        };
        int index = variant == "reordered" ? 1 : 0;
        if (edited)
            expected.Add(("field", "assets/gate.json", $"/children/{index}/components/0/fields/speed", 3));
        if (variant == "shadow")
            expected.Add(("placement", "assets/room.json", "/children/0/overrides/0/value", 2.5f));
        if (path == Second)
            expected.Add(("placement", "assets/pair.json", $"/children/{1 - index}/overrides/0/value", 2));
        int asset = expected.Count - 1;
        if (supplied)
            expected.Add(("argument", Caller, "/speed", 4));
        Check(value.Layers.Count == expected.Count && value.Asset == value.Layers[asset] &&
              value.Current == value.Layers[^1] && (float)value.Runtime == expected[^1].Speed,
              $"Incomplete field history at {path}");
        for (int i = 0; i < expected.Count; ++i)
        {
            var row = value.Layers[i];
            Check((row.Layer, row.File, row.Path, (float)row.Runtime) == expected[i] &&
                  row.Value.GetSingle() == expected[i].Speed && row.TypeGuid == TypeId && row.StableId == "2" &&
                  row.Placements.SequenceEqual(path.Split('/')) && row.Chain.SequenceEqual([Pair, Room, Gate]),
                  $"Wrong source at {path} layer {i}: {row.Layer} {row.File}{row.Path}");
        }
    }

    internal static (float Speed, string Layer) Run(PreviewSnapshot snapshot, string variant, bool edited, Action verify)
    {
        var declarations = JsonElement.Parse(snapshot.Read("nova.project.json").Span).GetProperty("declarations");
        var catalog = new FieldCatalog(snapshot.Read("types.json"), declarations);
        using var world = new World();
        SceneValue? selected = null;

        Scene Load(string address, JsonElement input)
        {
            selected = null;
            void Configure(SceneNode node)
            {
                Bindings.Configure(node);
                if (node.GameObject.GetComponent<Door>() is not Door door) return;
                bool supplied = node.Source.Placements == address;
                var value = node.Evaluate(catalog, DoorId, "speed", supplied ? input : default, Caller);
                Trace(value, catalog.Digest, variant, edited, supplied);
                Check(value.Source == node.Source && door.Speed == (float)value.Asset.Runtime,
                      "Evaluation changed the underlying asset or crossed placements");
                if (supplied) selected = value;
                door.Speed = (float)value.Runtime;
            }
            return world.Scenes.LoadScene(SceneAssets.Scene(snapshot.Graph, Pair, Configure, Bindings.Bind, verify));
        }

        // Supply an argument to just one room, then move it to the other room.
        var speed = JsonElement.Parse("""{"speed":4}""");
        var original = Load(First, speed);
        var left = new Device(original, First);
        var right = new Device(original, Second);
        left.Expect(4);
        right.Expect(2);
        left.Button.Press();
        Step(world);
        left.Expect(4, 1, 0.5f);
        right.Expect(2);
        int count = world.Count;

        void Reject(string json, string code, string path)
        {
            try { Load(Second, JsonElement.Parse(json)); }
            catch (AssetFault ex) when (ex.Code == code && ex.File == Caller && ex.Path == path)
            {
                Check(world.Scenes.Main == original && world.Count == count && world.Scenes.Loaded.Count == 1,
                      "Rejected argument replaced an active scene");
                left.Expect(4, 1, 0.5f);
                right.Expect(2);
                return;
            }
            throw new InvalidOperationException($"Expected {code} for {json}");
        }
        Reject("""{"speed":4,"speed":4}""", "duplicate_key", "/speed");
        Reject("""{"speed":"4"}""", "invalid_field_value", "/speed");
        Reject("""{"speed":0}""", "field_out_of_range", "/speed");
        Reject("""{"speed":4,"channel":0}""", "field_out_of_range", "/channel");
        Reject("""{"speed":4,"progress":0}""", "unknown_field", "/progress");

        var next = Load(Second, speed);
        var current = selected ?? throw new InvalidOperationException("Missing creation argument");
        var plain = new Device(next, First);
        var masked = new Device(next, Second);
        float inherited = variant == "shadow" ? 2.5f : edited ? 3 : 1;
        plain.Expect(inherited);
        masked.Expect(4);
        masked.Button.Press();
        Step(world);
        plain.Expect(inherited);
        masked.Expect(4, 1, 0.5f);
        verify();
        return (masked.Door.Speed, current.Current.Layer);
    }
}
