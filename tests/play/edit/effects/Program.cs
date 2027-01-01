using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;
using Nova.Effects;

const ulong Star = 9007199254740992, Event = 9007199254741001;
const string Guid = "c300000000000025";
var emissions = new List<object>();
var rejected = new List<object>();
var requests = new List<object>();

static void Check(bool condition, string message)
{
    if (!condition) throw new InvalidDataException(message);
}

static string Digest(EffectSnapshot view) =>
    Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(view.Particles.Span)));

#if NOVA_PACK_ONLY
Check(!typeof(PreviewLoader).GetMethods().Any(m => m.Name.StartsWith("Prepare", StringComparison.Ordinal)),
      "preview reader in player");
#else
const string FileName = "Assets/stars.json";
var loader = new PreviewLoader("project");
PreviewSnapshot? prior = null;

void Trace(string name)
{
    if (name != "original")
        Check(!loader.Expanded && loader.Decoded.SequenceEqual([FileName]) &&
              !loader.Reads.Any(p => p.StartsWith("Assets/", StringComparison.Ordinal) && p != FileName),
              $"reparsed unrelated definitions for {name}");
    requests.Add(new { name, loader.Reads, loader.Decoded, loader.Expanded, loader.BytesRead });
}

static AssetFault Reject(Func<PreviewSnapshot> prepare)
{
    try { prepare(); }
    catch (AssetFault error) when (error.Code == "invalid_emitter_parameter" && error.File == FileName &&
                                 error.Path == "/emitters/0/seed") { return error; }
    throw new InvalidDataException("bad seed accepted before effect construction");
}
#endif

EffectPlayer? active = null;
EffectSnapshot? previous = null;
try
{
    // Each triple contains the case name, exact JSON token and an input pin.
    for (int i = 2; i < args.Length; i += 3)
    {
        string name = args[i], token = args[i + 1], pin = args[i + 2];
#if NOVA_PACK_ONLY
        var pack = PackReader.Open(name, pin, args[1]);
        var graph = PreviewLoader.Decode(pack.Startup());
        pack.CheckGraph(graph);
#else
        string target = Path.Combine("project", FileName);
        File.Copy(Path.Combine("inputs", name), target, true);
        string hash = Convert.ToHexStringLower(SHA256.HashData(File.ReadAllBytes(target)));
        if (pin == "-")
        {
            var error = Reject(() => loader.PrepareIncremental(prior, Guid));
            Trace(name);
            var cold = Reject(() => new PreviewLoader("project").Prepare());
            Check(error.Offset == cold.Offset, "different fault locations");
            var retained = active!.Read(previous!.Report);
            Check(retained.Report.Live == 12 && Digest(retained) == Digest(previous), "lost previous effect");
            rejected.Add(new { name, token, hash, error.Code, error.File, error.Path, error.Offset,
                               retained.Report.Generation });
            continue;
        }
        var snapshot = loader.PrepareIncremental(prior, Guid);
        Check(pin == hash && pin == snapshot.Hashes[FileName], "preview did not consume the edit");
        Check(snapshot.Digest == new PreviewLoader("project").Prepare().Digest, "different cold source snapshot");
        var graph = snapshot.Graph;
#endif
        string guid = graph.Identities.ResolveKey(args[0] + ":fx/stars", "", "");
        Check(guid == Guid && graph.Assets[guid].GetProperty("emitters")[0].GetProperty("seed").GetRawText()
              == token, "wrong seed lexeme");
        var plan = EffectPlan.FromGraph(graph, guid);
        uint seed = uint.Parse(token, NumberStyles.None, CultureInfo.InvariantCulture);
        Check(plan.Emitters.Single() == new EffectEmitter(Star, 0, 0, 12, 500, 48, seed), "wrong emitter");
        ulong generation = (ulong)emissions.Count + 1;
        var candidate = new EffectPlayer(plan, generation);
        try
        {
            var birth = candidate.Read(candidate.Step(1, 10_000, Event, 37, -5));
            Check(birth.Report == new EffectReport(generation, 1, 10_000, 12, false) &&
                  birth.States.Span[0] == new EffectState(Star, 12, 12, 0, 12), "burst failed");
            foreach (var row in birth.Particles.Span)
                Check(row.LocalId == Star && row.X == 37 && row.Y == -5 && row.Age == 0, "birth");
            var view = candidate.Read(candidate.Step(2, 100_000, Event));
            Check(view.Report == new EffectReport(generation, 2, 110_000, 12, true) &&
                  view.States.Span[0] == new EffectState(Star, 0, 0, 0, 12), "repeated event");
            foreach (var row in view.Particles.Span)
                Check(row.LocalId == Star && MathF.Abs(row.Age - 0.1f) < 1e-6f &&
                      float.IsFinite(row.X) && float.IsFinite(row.Y) && (row.X != 37 || row.Y != -5), "motion");
#if NOVA_PACK_ONLY
            pack.Verify();
            requests.Add(new { name, pack.Reads, pack.ContentRevision });
#else
            loader.Verify(snapshot);
            Trace(name);
            prior = snapshot;
#endif
            previous = view;
            emissions.Add(new { name, token, seed, birth = birth.States.Span[0], view.Report, particles = Digest(view) });
        }
        catch { candidate.Dispose(); throw; }
        active?.Dispose();
        active = candidate;
    }
}
finally { active?.Dispose(); }

using var process = Process.GetCurrentProcess();
var module = process.Modules.Cast<ProcessModule>().Single(m =>
    string.Equals(m.ModuleName, "NovaEffects.dll", StringComparison.OrdinalIgnoreCase));
Check(string.Equals(module.FileName, Path.Combine(AppContext.BaseDirectory, module.ModuleName),
                    StringComparison.OrdinalIgnoreCase), "native effects module outside deployment");
Console.WriteLine(JsonSerializer.Serialize(new {
    runtime = RuntimeInformation.FrameworkDescription, module = module.ModuleName, emissions, rejected, requests
}));
