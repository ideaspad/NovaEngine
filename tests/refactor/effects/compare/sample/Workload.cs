using System;
using System.IO;
using Nova.Assets;
using Nova.Effects;

internal readonly record struct StepInput(ulong Tick, ulong EventId, uint DeltaUs, float X, float Y);

// Both players resolve the installed delivery. Nothing in the timed loop reads
// the project, samples wall time for simulation, or consumes an RNG in C#.
internal sealed class Workload
{
    public AssetGraph Graph { get; }
    public EffectPlan Plan { get; }

    private Workload(AssetGraph graph, EffectPlan plan) => (Graph, Plan) = (graph, plan);

    public static Workload Load(string input, string buildId, string revision, bool bad)
    {
        var reader = PackReader.Open(input, revision, buildId);
        var startup = PreviewLoader.Decode(reader.Startup());
        reader.CheckGraph(startup);
        var graph = PreviewLoader.Decode(reader.Complete());
        reader.CheckGraph(graph);
        reader.Verify();
        if (startup.Assets.Count != 5 || graph.Assets.Count != 7)
            throw new InvalidDataException("Expected the complete two-card delivery.");

        string panel = graph.Identities.ResolveKey("game:shop/panel", "", "");
        string stars = graph.Identities.ResolveKey("game:fx/stars", "", "");
        string blade = graph.Identities.ResolveKey("game:gear/blade", "", "");
        for (int i = 0; i < 2; ++i)
        {
            string path = $"/children/{i}/children";
            if (graph.Targets[(panel, path + "/1/children/0/effect")] != stars ||
                graph.Targets[(panel, path + "/0/image")] != blade)
                throw new InvalidDataException($"Unexpected effect or texture at card {i}.");
        }

        var plan = EffectPlan.FromGraph(graph, stars);
        if (plan.Emitters.Count != 1 || plan.Dependencies.Count != 0)
            throw new InvalidDataException("The comparison requires a single independent emitter.");
        var emitter = plan.Emitters[0];
        if (emitter.LocalId != 9007199254740992UL || emitter.Count != 12 || emitter.LifetimeMs != 500 ||
            emitter.Capacity != 48 || emitter.Seed != 42 || emitter.TextureGuid != 0xc300000000000012UL ||
            emitter.TextureGuid != Convert.ToUInt64(blade, 16) || emitter.TextureLocalId != 7)
            throw new InvalidDataException("The packaged emitter does not match the frozen workload.");

        // The negative control changes only the burst size in a new plan.
        if (bad) plan = new EffectPlan([emitter with { Count = 8 }], []);
        return new Workload(graph, plan);
    }

    public StepInput Next(ulong tick, bool fine)
    {
        if (tick == 0) throw new ArgumentOutOfRangeException(nameof(tick));
        // Birth is at step end. The fine trace reaches 500 ms of age on tick 501.
        if (fine) return new StepInput(tick, tick == 1 ? 1UL : 0UL, 1_000, 40, 20);
        ulong frame = tick - 1;
        ulong eventId = frame % 5 < 2 ? 1 + frame / 5 : 0;
        return new StepInput(tick, eventId, 125_000, 40, 20);
    }
}
