using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using Nova.Assets;
using Nova.Effects;

const ulong Star = 9007199254740992, Lead = 9007199254740993, Event = 9007199254741001;
var expected = new EffectEmitter(Star, 0xc300000000000012, 7, 12, 500, 48, 42);
var rejected = new List<string>();

static void Check(bool condition, string detail)
{
    if (!condition) throw new InvalidDataException(detail);
}

void Reject(EffectStatus expectedStatus, Action operation)
{
    try { operation(); }
    catch (EffectException e) when (e.Status == expectedStatus)
    {
        rejected.Add(e.Status.ToString());
        return;
    }
    throw new InvalidDataException($"Expected {expectedStatus}");
}

static string Digest(EffectSnapshot view) =>
    Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(view.Particles.Span)));

EffectPlan Load(string name, string revision, EffectEmitter first)
{
    var pack = PackReader.Open(Path.Combine(AppContext.BaseDirectory, name), revision, args[0]);
    var files = pack.Startup();
    var graph = PreviewLoader.Decode(files);
    if (name == "ordered")
        graph = RepairGraph(files, graph.Identities.Paths["c300000000000025"]);
    pack.CheckGraph(graph);
    var guid = graph.Identities.ResolveKey("game:fx/stars", "", "");
    Check(graph.Assets.Count == 5 && guid == "c300000000000025", "startup closure");
    var plan = EffectPlan.FromGraph(graph, guid);
    Check(plan.Emitters[0] == first, "star parameters and slice");
    if (name == "ordered")
    {
        Check(plan.Emitters.Count == 2 && plan.Emitters[1] == new EffectEmitter(Lead, 0, 0, 3, 250, 8, 7)
              && plan.Dependencies.Single() == new EffectDependency(Star, Lead), "declaration order");
        Check(graph.EmitterOrder[guid].SequenceEqual(["9007199254740993", "9007199254740992"]), "graph order");
    }
    else Check(plan.Emitters.Count == 1 && plan.Dependencies.Count == 0, "single emitter");
    pack.Verify();
    return plan;
}

// Inject a back edge into a separate in-memory candidate, preserving the delivery.
AssetGraph RepairGraph(IReadOnlyDictionary<string, ReadOnlyMemory<byte>> files, string file)
{
    var candidate = new Dictionary<string, ReadOnlyMemory<byte>>(files);
    var effect = JsonNode.Parse(files[file].Span)!;
    effect["emitters"]![1]!["dependencies"] = new JsonArray("9007199254740992");
    candidate[file] = JsonSerializer.SerializeToUtf8Bytes(effect);
    try { PreviewLoader.Decode(candidate); }
    catch (AssetFault e) when (e.Code == "emitter_cycle" && e.File == file && e.Path == "/emitters/1/dependencies/0")
    {
        rejected.Add(e.Code);
        candidate[file] = files[file];
        return PreviewLoader.Decode(candidate);
    }
    throw new InvalidDataException("Expected an emitter cycle in the candidate");
}

(string Digest, EffectReport[] Timeline) Play(EffectPlan plan, ulong generation)
{
    using var player = new EffectPlayer(plan, generation);
    var idle = player.Read(player.Step(1, 10_000));
    Check(idle.Report.Live == 0 && idle.States.Span[0] == new EffectState(Star, 0, 0, 0, 0), "idle");
    var birth = player.Read(player.Step(2, 10_000, Event, 37, -5));
    Check(birth.Report == new EffectReport(generation, 2, 20_000, 12, false)
          && birth.States.Span[0] == new EffectState(Star, 12, 12, 0, 12), "first award");
    foreach (var row in birth.Particles.Span)
        Check(row.LocalId == Star && row.X == 37 && row.Y == -5 && row.Age == 0, "burst anchor");
    var replay = player.Step(3, 100_000, Event);
    var view = player.Read(replay);
    Check(replay == new EffectReport(generation, 3, 120_000, 12, true)
          && view.States.Span[0] == new EffectState(Star, 0, 0, 0, 12), "duplicate");
    foreach (var row in view.Particles.Span)
        Check(MathF.Abs(row.Age - 0.1f) < 1e-6f && float.IsFinite(row.X) && float.IsFinite(row.Y)
              && (row.X != 37 || row.Y != -5), "time advance");
    var states = new EffectState[1];
    var particles = new EffectParticle[12];
    Reject(EffectStatus.Capacity, () => player.Read(replay, states, new EffectParticle[11]));
    player.Read(replay, states, particles);
    Check(view.Particles.Span.SequenceEqual(particles) && view.States.Span.SequenceEqual(states), "second view");
    Reject(EffectStatus.Invalid, () => player.Step(4, 1, paused: true));
    var pause = player.Read(player.Step(4, 0, paused: true));
    Check(pause.Report == new EffectReport(generation, 4, replay.ClockUs, 12, false)
          && pause.States.Span.SequenceEqual(states) && pause.Particles.Span.SequenceEqual(particles), "pause");
    Reject(EffectStatus.Stale, () => player.Read(replay));
    var before = player.Step(5, 399_999);
    Check(before.ClockUs == 519_999 && before.Live == 12, "one microsecond before expiry");
    var expired = player.Read(player.Step(6, 1));
    Check(expired.Report.ClockUs == 520_000 && expired.Report.Live == 0 && expired.Particles.IsEmpty
          && expired.States.Span[0] == new EffectState(Star, 0, 0, 0, 0), "500 ms age");
    var after = player.Step(7, 1_000);
    Check(after.ClockUs == 521_000 && after.Live == 0, "501 ms age");
    Check(view.Particles.Span.SequenceEqual(particles), "snapshot mutated after resume");
    return (Digest(view), [idle.Report, birth.Report, replay, pause.Report, before, expired.Report, after]);
}

var original = Load("original", args[1], expected);
var sample = Play(original, 1);
var repeat = Play(original, 2);
var changed = Play(Load("seed", args[2], expected with { Seed = 43 }), 3);
Check(sample.Digest == repeat.Digest && sample.Digest != changed.Digest, "seed replay");

using var active = new EffectPlayer(Load("tight", args[3], expected with { Capacity = 5 }), 4);
var current = active.Read(active.Step(1, 1_000, Event));
var overflow = current.States.Span[0];
Check(overflow == new EffectState(Star, 12, 5, 7, 5) && current.Particles.Length == 5, "overflow");
var ordered = Load("ordered", args[4], expected);
var cyclic = new EffectPlan(ordered.Emitters.ToArray(), [ordered.Dependencies[0], new EffectDependency(Lead, Star)]);
Reject(EffectStatus.Cycle, () => { using var candidate = new EffectPlayer(cyclic, 5); });
Check(Digest(active.Read(current.Report)) == Digest(current), "rejected replacement changed active particles");
using var recovered = new EffectPlayer(ordered, 6);
var snapshot = recovered.Read(recovered.Step(1, 1_000, Event));
Check(snapshot.Report.Live == 15 && snapshot.States.Span.SequenceEqual(
    [new EffectState(Lead, 3, 3, 0, 3), new EffectState(Star, 12, 12, 0, 12)]), "native execution order");
for (int i = 0; i < snapshot.Particles.Length; i++)
    Check(snapshot.Particles.Span[i].LocalId == (i < 3 ? Lead : Star), "particle batch order");

using var process = Process.GetCurrentProcess();
var library = process.Modules.Cast<ProcessModule>().Single(m =>
    string.Equals(m.ModuleName, "NovaEffects.dll", StringComparison.OrdinalIgnoreCase));
Check(string.Equals(library.FileName, Path.Combine(AppContext.BaseDirectory, library.ModuleName),
                    StringComparison.OrdinalIgnoreCase), "native module outside the deployed game");
Console.WriteLine(JsonSerializer.Serialize(new {
    runtime = RuntimeInformation.FrameworkDescription, module = library.ModuleName, sample.Timeline,
    seed42 = sample.Digest, replay42 = repeat.Digest, seed43 = changed.Digest,
    overflow, recovered = snapshot.States.ToArray(), rejected = rejected.Distinct().ToArray()
}));
