using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using Nova.Assets;

// run.py creates a fresh RFLOAD card project outside the checkout.
string root = args.Single();
var loader = new PreviewLoader(root);
var first = loader.Prepare();
var rows = new List<object>();
const string Project = "nova.project.json", Ledger = "assets.ids.json", Types = "types.json";
const string Scene = "assets/scene.json", Sword = "assets/sword.json", Card = "assets/card.json";
const string Health = "assets/health.json", Panel = "assets/panel.json", Stars = "assets/stars.json";
string Id(string file) => first.Graph.Identities.Paths.Single(pair => pair.Value == file).Key;
string scene = Id(Scene);
string FileName(string file) => Path.Combine(root, file);
string Original(string file) => Encoding.UTF8.GetString(first.Read(file).Span);
void Write(string file, string text) => File.WriteAllText(FileName(file), text);
float Opacity(PreviewSnapshot state) =>
    (float)state.Graph.Resolve(scene, ["17", "4"], "9", "11", "opacity").Runtime;

static void Check(bool condition, string message)
{
    if (!condition) throw new InvalidDataException(message);
}

static AssetFault Reject(string code, Action action)
{
    try { action(); }
    catch (AssetFault error) when (error.Code == code) { return error; }
    throw new InvalidDataException($"Accepted {code}");
}

void Trace(string name, bool full, AssetFault? error = null)
{
    string[] reads = loader.Reads;
    Check(loader.Expanded == full, name + " scope");
    Check(reads.Sum(f => new FileInfo(FileName(f)).Length) == loader.BytesRead, name + " read bytes");
    rows.Add(new {
        name, reads, loader.BytesRead, loader.InventoryCount, loader.Decoded, loader.Expanded,
        error = error == null ? null : new { error.Code, error.File, error.Path, error.Offset }
    });
}

void SameLengthEdit(string file, string from, string to)
{
    string path = FileName(file);
    DateTime time = File.GetLastWriteTimeUtc(path);
    long length = new FileInfo(path).Length;
    string changed = Original(file).Replace(from, to, StringComparison.Ordinal);
    Check(changed != Original(file), "missing edit " + file);
    Write(file, changed);
    File.SetLastWriteTimeUtc(path, time);
    Check(new FileInfo(path).Length == length && File.GetLastWriteTimeUtc(path) == time, "metadata drift");
}

loader.Verify(first);
Trace("open", true);
Check(first.Hashes.Count == 11 && loader.Reads.Length == 22 && loader.InventoryCount == 22, "cold inventory");
Check(loader.Decoded.Order().SequenceEqual(new[] { Scene, Sword, Card, Stars, Panel, Health }.Order()),
    "definition trace includes metadata or pins");
Check(Opacity(first) == 0.5f, "initial placement");
SameLengthEdit(Scene, "0.5", "0.8");
var active = loader.PrepareIncremental(first, scene);
loader.Verify(active);
Trace("equal-time-active", false);
string[] selected = [Project, Ledger, Types, "art/blade.png", "art/blade.png.meta", Card, Scene, Sword];
Check(loader.Decoded.SequenceEqual([Scene]) && loader.InventoryCount == 22, "incorrect hot decode work");
if (OperatingSystem.IsWindows())
    Check(loader.Reads.SequenceEqual(selected.Concat(selected)), "unexpected body reads");
Check(Opacity(active) == 0.8f && Opacity(first) == 0.5f && active.Digest != first.Digest, "overlay mutation");
Check(active.Graph.Assets[Id(Health)].Equals(first.Graph.Assets[Id(Health)]), "unrelated document reparsed");
var same = loader.PrepareIncremental(active, scene);
loader.Verify(same);
Trace("no-change", false);
Check(loader.Decoded.Length == 0 && same.Digest == active.Digest, "no-op reparse");
var complete = loader.PrepareIncremental(null, scene);
loader.Verify(complete);
Trace("eviction", true);
Check(complete.Digest == active.Digest && Opacity(complete) == Opacity(active) &&
      loader.Decoded.Length == 6, "cold and indexed views differ");
Reject("stale_request", () => loader.Verify(same));
Reject("foreign_snapshot", () => new PreviewLoader(root).PrepareIncremental(active, scene));

void Failure(string label, string code, string file, string path, bool full)
{
    var fault = Reject(code, () => loader.PrepareIncremental(active, scene));
    Trace(label, full, fault);
    Check(fault.File == file && fault.Path == path, label + " wrong location " + fault.Message);
    var cold = Reject(code, () => loader.PrepareIncremental(null, scene));
    Trace(label + "-evicted", true, cold);
    Check(fault.File == cold.File && fault.Path == cold.Path && fault.Offset == cold.Offset &&
          ((string[]?)fault.Data["chain"] ?? []).SequenceEqual((string[]?)cold.Data["chain"] ?? []),
        label + " cold diagnostics differ");
    Check(Opacity(active) == 0.8f && Opacity(first) == 0.5f, label + " failed candidate escaped");
}

Write(Scene, Original(Scene).Replace("0.5", "-1"));
Failure("invalid-value", "field_out_of_range", Scene, "/children/1/overrides/0/value", false);
Write(Scene, Original(Scene).Replace("ui/card", "ui/absent"));
Failure("broken-link", "missing_target", Scene, "/children/0/prefab", true);
Write(Scene, Original(Scene).Replace("\"4\"", "\"55\""));
Failure("broken-overlay", "missing_placement", Scene, "/children/1/overrides/0/placements/0", true);
Write(Scene, Original(Scene).Replace("0.5", "0.8"));
Write(Sword, Original(Sword).Replace("\"7\"", "\"8\""));
Failure("bad-slice", "missing_slice", Sword, "/children/0/components/1/fields/texture/localId", true);
Write(Sword, Original(Sword));
Write(Card, Original(Card).Replace("ui/sword", "ui/card"));
Failure("cycle", "asset_cycle", Card, "/children/0/prefab", true);
Write(Card, Original(Card));
var repaired = loader.PrepareIncremental(active, scene);
loader.Verify(repaired);
Trace("repair", false);
Check(repaired.Digest == active.Digest, "repair digest");

// Drop the placement override and supply a template field. The new view
// inherits it, and reverting both files restores the original placement.
var noOverride = JsonNode.Parse(Original(Scene))!;
Check(noOverride["children"]![1]!.AsObject().Remove("overrides"), "missing test overlay");
Write(Scene, noOverride.ToJsonString());
Write(Sword, Original(Sword).Replace("\"fields\": {}", "\"fields\": {\"opacity\":0.6}"));
var inherited = loader.PrepareIncremental(active, scene);
loader.Verify(inherited);
Trace("restore-inheritance", false);
Check(loader.Decoded.SequenceEqual([Scene, Sword]) && Opacity(inherited) == 0.6f &&
      Opacity(active) == 0.8f, "overlay or field was retained");
Write(Scene, Original(Scene).Replace("0.5", "0.8"));
Write(Sword, Original(Sword));
repaired = loader.PrepareIncremental(inherited, scene);
loader.Verify(repaired);
Trace("restore-override", false);
Check(repaired.Digest == active.Digest && Opacity(repaired) == 0.8f && Opacity(inherited) == 0.6f,
    "old view aliased edited overlay");

// Inactive data changed after capture can neither publish with the prior
// candidate nor hide behind a restored length/time pair at the next refresh.
SameLengthEdit(Health, "150", "-10");
Reject("source_changed", () => loader.Verify(repaired));
Failure("equal-time-inactive", "field_out_of_range", Health, "/fields/maxHp", true);
SameLengthEdit(Health, "150", "151");
active = loader.PrepareIncremental(active, scene);
loader.Verify(active);
Trace("inactive-repair", true);
Check((int)active.Graph.ResolveData(Id(Health), "maxHp").Runtime == 151, "stale inactive data");

Write(Types, Original(Types) + "\n");
Failure("declaration-pin", "catalog_digest_mismatch", Types, "", true);
Write(Types, Original(Types));
Write(Ledger, Original(Ledger) + "\n");
Reject("baseline_changed", () => loader.Prepare(active, scene));
active = loader.PrepareIncremental(active, scene);
loader.Verify(active);
Trace("ledger-pin", true);
Write(Project, Original(Project).Replace("\"game:shop/panel\"", "\"game:shop/panel\", \"shop/panel\""));
Failure("duplicate-root", "duplicate_root", Project, "/groups/startup", true);
Write(Project, Original(Project).Replace("\"game:shop/main\"", "\"shop/panel\", \"game:shop/main\""));
active = loader.PrepareIncremental(active, scene);
loader.Verify(active);
Trace("shared-groups", true);

const string New = "assets/extra.json", NewId = "c300000000000033";
var pending = loader.PrepareIncremental(active, scene);
Write(New, """{"schemaVersion":1,"guid":"c300000000000033","type":"Prefab","children":[]}""");
Reject("source_changed", () => loader.Verify(pending));
Failure("unregistered", "unregistered_asset", New, "/guid", true);
Write(Ledger, Original(Ledger).Replace("\"events\": [", "\"events\": [{\"allocate\":\"" + NewId + "\"},"));
active = loader.PrepareIncremental(active, scene);
loader.Verify(active);
Trace("added", true);
Check(active.Graph.Identities.Paths[NewId] == New && loader.Decoded.Length == 7, "lost new member");
var switchTarget = JsonNode.Parse(active.Read(Scene).Span)!;
switchTarget["children"]![0]!["prefab"] = new JsonObject { ["guid"] = NewId };
Write(Scene, switchTarget.ToJsonString());
Reject("expanded_scope", () => loader.Prepare(active, scene));
var newEdge = loader.PrepareIncremental(active, scene);
loader.Verify(newEdge);
Trace("retarget", true);
Check(newEdge.Graph.Dependencies[scene].Contains(NewId) && !active.Graph.Dependencies[scene].Contains(NewId),
    "new reference resolved against the old closure");
Write(Scene, Original(Scene).Replace("0.5", "0.8"));
active = loader.PrepareIncremental(newEdge, scene);
loader.Verify(active);
Trace("restore-target", true);
const string moved = "assets/inner-card.json";
File.Move(FileName(Card), FileName(moved));
active = loader.PrepareIncremental(active, scene);
loader.Verify(active);
Trace("moved", true);
Check(active.Graph.Identities.Paths[Id(Card)] == moved && Opacity(active) == 0.8f, "wrong binding after move");

// The same path is used by UI layout, effect emitters and ordinary data.
Write(Panel, Original(Panel).Replace("\"width\": 80", "\"width\": 121"));
Write(Stars, Original(Stars).Replace("\"count\": 12", "\"count\": 20"));
var ui = loader.PrepareIncremental(active, Id(Panel));
loader.Verify(ui);
Trace("ui-effect", false);
Check(loader.Decoded.SequenceEqual([Panel, Stars]) &&
      ui.Graph.Assets[Id(Panel)].GetProperty("children")[1].GetProperty("layout").GetProperty("width").GetInt32() == 121 &&
      ui.Graph.Assets[Id(Stars)].GetProperty("emitters")[0].GetProperty("count").GetInt32() == 20,
      "wrong updated UI or emitter");
Write(Health, Original(Health));
var data = loader.PrepareIncremental(ui, Id(Health));
loader.Verify(data);
Trace("data", false);
Check(loader.Decoded.SequenceEqual([Health]) && (int)data.Graph.ResolveData(Id(Health), "maxHp").Runtime == 150,
    "wrong updated data");
var last = loader.Prepare();
loader.Verify(last);
Trace("final-cold", true);
Check(last.Digest == data.Digest && Opacity(last) == 0.8f && Opacity(first) == 0.5f, "cold replay");
Console.WriteLine(JsonSerializer.Serialize(rows));
