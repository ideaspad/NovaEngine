using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Text.Json;
using Lab.@base;
using Nova.Assets;
using Nova.Gameplay;
using Nova.Generated;

static void Require(bool result, string message)
{
    if (!result) throw new InvalidOperationException(message);
}

var files = new Dictionary<string, ReadOnlyMemory<byte>>
{
    ["types.json"] = File.ReadAllBytes("types.json"),
    ["nova.project.json"] = Encoding.UTF8.GetBytes($$$"""
        {"namespace":"lab","assetRoots":["assets"],"identityFiles":["assets.ids.json"],
         "declarations":{"path":"types.json","version":1,"sha256":"{{{ProjectFactory.Digest}}}"}}
        """),
    ["assets.ids.json"] = """
        {"events":[{"allocate":"b200000000000001","key":"lab:main","locals":["1","2","3","4"]},
                   {"allocate":"b200000000000002","key":"lab:unit","locals":["5","6","7","8"]}]}
        """u8.ToArray(),
    ["assets/main.json"] = """
        {"schemaVersion":1,"type":"Scene","guid":"b200000000000001","key":"main","children":[
          {"localId":"1","components":[]},
          {"localId":"2","prefab":{"key":"unit"}},
          {"localId":"3","prefab":{"key":"unit"},"overrides":[
            {"placements":[],"node":"5","component":"6","field":"oldPace","value":7.25}]},
          {"localId":"4","components":[]}]}
        """u8.ToArray(),
    ["assets/unit.json"] = """
        {"schemaVersion":1,"type":"Prefab","guid":"b200000000000002","key":"unit","children":[
          {"localId":"5","components":[{"localId":"6","type":"Meter","fields":{"oldPace":5.5}},
            {"localId":"7","type":"Marker","fields":{"number":4294967295}},
            {"localId":"8","type":"Marker","fields":{"number":1}}]}]}
        """u8.ToArray()
};

var declaration = JsonElement.Parse(files["nova.project.json"].Span).GetProperty("declarations");
var catalog = new FieldCatalog(files["types.json"], declaration);
Require(ProjectFactory.Supports("a200000000000001") && ProjectFactory.Supports("a200000000000002")
        && !ProjectFactory.Supports("a200000000000003"), "wrong GUID set");
using var world = new World();
var placed = new Dictionary<string, Gauge>();
Scene Load(Action<SceneNode, FieldCatalog> attach)
{
    placed.Clear();
    var graph = new AssetGraph(files, catalog);
    return world.Scenes.LoadScene(SceneAssets.Scene(graph, "b200000000000001", n => attach(n, catalog), n =>
    {
        if (n.Source.LocalId != "5") return;
        var tags = n.GameObject.GetComponents<Lab.Tag>();
        Require(tags.Length == 2 && tags[0].Number == uint.MaxValue && tags[1].Number == 1, "marker order");
        placed.Add(n.Source.Placements, n.GameObject.GetRequiredComponent<Gauge>());
    }, () => {}));
}

var first = Load(ProjectFactory.Attach);
var left = placed["2"];
var right = placed["3"];
Require(left.@class == 5.5f && right.@class == 7.25f && left.Ready && right.Ready, "alias or placement");
const string meter = "a200000000000001", marker = "a200000000000002", number = "18446744073709551615";
Require(ProjectFactory.ReadValue(right.GameObject, meter, "1", 0, out var actual) is float and 7.25f
        && actual == right, "float getter");
Require(ProjectFactory.ReadValue(left.GameObject, meter, "2", 0, out actual) is int and int.MinValue
        && actual == left, "signed field");
var obj = right.GameObject;
var markers = obj.GetComponents<Lab.Tag>();
Require(ProjectFactory.ReadValue(obj, marker, number, 0, out actual) is uint and uint.MaxValue
        && actual == markers[0], "unsigned field");
Require(ProjectFactory.ReadValue(obj, marker, number, 1, out actual) is uint and 1u
        && actual == markers[1], "second occurrence");
var extra = world.Create("mixed types");
extra.AddComponent<Lab.SpecialTag>();
var exact = extra.AddComponent<Lab.Tag>();
exact.Number = 33;
Require(ProjectFactory.ReadValue(extra, marker, number, 0, out actual) is uint and 33u
        && actual == exact, "subclass counted as exact type");
void RejectRead(string guid, string id, int index, string code)
{
    try { ProjectFactory.ReadValue(obj, guid, id, index, out _); }
    catch (InvalidOperationException error) when (error.Message.StartsWith(code, StringComparison.Ordinal))
    {
        return;
    }
    throw new InvalidOperationException("expected read rejection: " + code);
}
RejectRead(marker, number, -1, "missing_component");
RejectRead(marker, number, 2, "missing_component");
RejectRead(meter, "3", 0, "unreadable_field");
RejectRead(meter, "oldPace", 0, "unreadable_field");
RejectRead("a200000000000003", "1", 0, "unreadable_type");
void Reject(Action<SceneNode, FieldCatalog> attach, string code, string path)
{
    try { Load(attach); }
    catch (Exception error) when (error is InvalidOperationException or AssetFault)
    {
        Require(error.Message.StartsWith(code + " at " + path, StringComparison.Ordinal),
                $"expected {code} at {path}, got {error.Message}");
        Require(world.Scenes.Main == first && left.IsAlive && right.IsAlive && Gauge.Count == 2,
                "a rejected candidate ran a constructor or replaced the active scene");
        return;
    }
    throw new InvalidOperationException("expected rejection: " + code);
}
const string unit = "assets/unit.json/children/0/components/";
Reject(Stale.ProjectFactory.Attach, "factory_digest_mismatch", "assets/main.json/children/0");
Reject(Conflict.ProjectFactory.Attach, "factory_field_mismatch", unit + "1/fields/number");
Reject(Incomplete.ProjectFactory.Attach, "missing_factory", unit + "1/type");
var template = Encoding.UTF8.GetString(files["assets/unit.json"].Span);
files["assets/unit.json"] = Encoding.UTF8.GetBytes(template.Replace("\"oldPace\":5.5", "\"oldPace\":5.5,\"pace\":1"));
Reject(ProjectFactory.Attach, "duplicate_field", unit + "0/fields/pace");
files["assets/unit.json"] = Encoding.UTF8.GetBytes(template.Replace("\"oldPace\":5.5", ""));
Load(ProjectFactory.Attach);
Require(!left.IsAlive && !right.IsAlive && Gauge.Count == 4 && placed["2"].Ready && placed["3"].Ready
        && placed["2"].@class == 2.5f && placed["3"].@class == 7.25f,
        "default or recovery");
Console.WriteLine("factory scene passed");

namespace Lab
{
    [AllowMultiple]
    public class Tag : Nova.Gameplay.Component
    {
        public uint Number;
    }

    public sealed class SpecialTag : Tag { }
}

namespace Lab.@base
{
    public sealed class Gauge : Behaviour
    {
        public static int Count;
        public Gauge() => ++Count;
        public int Bias;
        public uint Seed;
        private int writes;
        public float @class { get; set { field = value; ++writes; } }
        public bool Ready { get; private set; }
        protected override void Awake() => Ready = writes == 1 && Bias == int.MinValue && Seed == uint.MaxValue;
    }
}
