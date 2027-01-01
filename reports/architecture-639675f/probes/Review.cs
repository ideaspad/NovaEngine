using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading.Tasks;
using Nova.Assets;
using Nova.Effects;
using Nova.Gameplay;

// Uses only an extracted StarlightCode project. No renderer or private engine classes.
internal static class Review
{
    private static void Check(bool ok, string condition)
    {
        if (!ok) throw new InvalidOperationException(condition);
    }

    private static void CardsTest(Dictionary<string, ReadOnlyMemory<byte>> files)
    {
        const string sceneFile = "assets/scene.json";
        var original = files[sceneFile];
        const string ledger = "assets.ids.json";
        var history = files[ledger];
        var root = JsonNode.Parse(original.Span)!;
        var items = root["children"]!.AsArray();
        foreach (var trial in new[] { "baseline", "unregistered", "third", "reordered", "duplicate" })
        {
            if (trial == "unregistered")
                items.Add(JsonNode.Parse("""{"localId":"18","name":"New","prefab":{"key":"ui/card"},"overrides":[{"placements":["4"],"node":"9","component":"11","field":"opacity","value":0.25}]}"""));
            if (trial == "third")
            {
                var ids = JsonNode.Parse(history.Span)!;
                ids["events"]!.AsArray().Add(JsonNode.Parse("""{"addLocal":"c300000000000021","localId":"18"}"""));
                files[ledger] = Encoding.UTF8.GetBytes(ids.ToJsonString());
            }
            if (trial == "reordered")
            {
                var first = items[0]!;
                items.RemoveAt(0);
                items.Add(first);
            }
            if (trial == "duplicate") items[1]!["localId"] = "17";
            files[sceneFile] = Encoding.UTF8.GetBytes(root.ToJsonString());
            AssetGraph graph;
            try { graph = PreviewLoader.Decode(files); }
            catch (AssetFault fault) when (trial == "unregistered" && fault.Code == "identity_mismatch")
            {
                Console.WriteLine($"cards {trial} decode={fault.Code}");
                continue;
            }
            catch (AssetFault fault) when (trial == "duplicate" && fault.Code == "duplicate_local_id")
            {
                Console.WriteLine($"cards {trial} decode={fault.Code}");
                files[sceneFile] = original;
                files[ledger] = history;
                return;
            }
            Check(trial != "duplicate" && trial != "unregistered", "invalid identity accepted");
            var catalog = Cards.Catalog(key => files[key]);
            using var generic = new World();
            var values = new SortedDictionary<string, float>(StringComparer.Ordinal);
            var def = SceneAssets.Scene(graph, Cards.SceneRoot, node => {
                if (node.Source.LocalId == "9")
                    values.Add(node.Source.Placements, (float)node.Evaluate(catalog, "11", "opacity").Runtime);
            }, _ => { }, () => { });
            var loaded = generic.Scenes.LoadScene(def);
            Check(values["16/4"] == 1 && values["17/4"] == 1 &&
                  (trial == "baseline" ? values.Count == 2 : values.Count == 3 && values["18/4"] == 0.25f), "scope");
            using var game = new World();
            string outcome = "ok";
            try { Cards.Load(game, graph, catalog, () => { }); }
            catch (AssetFault fault) { outcome = fault.Code; }
            Console.WriteLine($"cards {trial} objects={loaded.Objects.Count} " +
                string.Join(",", values.Select(p => $"{p.Key}={p.Value}")) + $" sample={outcome}");
            Check(outcome == (trial == "baseline" ? "ok" : "unexpected_sword"), "sample changed");
        }
    }

    private static void Numbers(Dictionary<string, ReadOnlyMemory<byte>> files)
    {
        const string path = "assets/stars.json";
        var original = files[path];
        var text = Encoding.UTF8.GetString(original.Span);
        Check(text.Contains("\"seed\": 42"), "seed fixture");
        foreach (var token in new[] { "0", "-0", "0.0", "0e0", "-1", "4294967295", "4294967296" })
        {
            files[path] = Encoding.UTF8.GetBytes(text.Replace("\"seed\": 42", "\"seed\": " + token));
            string stage = "decode";
            string outcome;
            try
            {
                var graph = PreviewLoader.Decode(files);
                stage = "plan";
                var plan = EffectPlan.FromGraph(graph, "c300000000000025");
                outcome = plan.Emitters.Single().Seed.ToString();
            }
            catch (AssetFault fault) { outcome = fault.Code + "@" + fault.Path; }
            catch (FormatException) { outcome = "FormatException"; }
            Console.WriteLine($"seed {token} {stage}={outcome}");
            if (token == "-0") Check(stage == "plan" && outcome == "FormatException", "seed result changed");
        }
        files[path] = original;
    }

    private sealed class Activation : Behaviour
    {
        public static int Calls;
        protected override void Awake()
        {
            Calls++;
            throw new InvalidOperationException("activation fault");
        }
    }

    private static void Ownership(Dictionary<string, ReadOnlyMemory<byte>> files)
    {
        using var world = new World();
        var manager = world.Scenes;
        var graph = PreviewLoader.Decode(files);
        var def = SceneAssets.Scene(graph, Cards.SceneRoot, _ => { }, _ => { }, () => { });
        var a = manager.LoadScene(def);
        var b = manager.LoadScene(def, LoadSceneMode.Additive);
        static GameObject Right(Scene s) => s.Objects.Single(o =>
            o.Source is { Placements: "17/4", LocalId: "9" });
        var one = Right(a);
        var two = Right(b);
        Check(one.Source == two.Source && one.Id != two.Id && a.InstanceId != b.InstanceId, "identity");
        Console.WriteLine($"sharedSource=True loads={a.InstanceId},{b.InstanceId} liveIds={one.Id},{two.Id}");
        manager.UnloadScene(b);
        Check(one.IsAlive && !two.IsAlive, "independent unload");

        Activation.Calls = 0;
        void Build(SceneBuilder batch) => batch.Create("start").AddComponent<Activation>();
        try { manager.LoadScene(new SceneDefinition("bad", Build, () => throw new InvalidDataException("verify"))); }
        catch (InvalidDataException error) when (error.Message == "verify")
        {
            Console.WriteLine($"verify oldAlive={one.IsAlive} main={manager.Main?.Guid} calls={Activation.Calls}");
        }
        Check(one.IsAlive && manager.Main == a && Activation.Calls == 0, "precommit");
        try { manager.LoadScene(new SceneDefinition("next", Build, () => { })); }
        catch (LifecycleException error) when (error.Failures.Single().Stage == "Awake")
        {
            Console.WriteLine($"awake oldAlive={one.IsAlive} main={manager.Main?.Guid} calls={Activation.Calls}");
        }
        Check(!one.IsAlive && manager.Main?.Guid == "next" && Activation.Calls == 1, "postcommit");
    }

    private sealed class Change : Behaviour
    {
        public int Requests;
        public Task<Scene> Request() => GameObject.World.Scenes.LoadSceneAsync(_ =>
        {
            Requests++;
            return Task.FromResult(new SceneDefinition("map2", b => b.Create("next"), () => { }));
        });
        protected override void Update(float dt) => Request();
    }

    private sealed class Counter : Behaviour
    {
        public int Calls;
        protected override void Update(float dt) => Calls++;
    }

    private static void Transition()
    {
        using var world = new World();
        var change = world.Create("trigger").AddComponent<Change>();
        var other = world.Create("next").AddComponent<Counter>();
        string outcome = "ok";
        try { world.Advance(1f / 60); }
        catch (LifecycleException error)
        {
            var failure = error.Failures.Single();
            outcome = $"{failure.Stage}/{failure.Error.GetType().Name}";
        }
        Console.WriteLine($"transition {outcome} reads={change.Requests} laterUpdates={other.Calls}");
        Check(outcome == "Update/InvalidOperationException" && change.Requests == 0 && other.Calls == 0, "transition changed");
        var next = change.Request();
        bool before = next.IsCompleted;
        world.EndFrame();
        Console.WriteLine($"between reads={change.Requests} completeBefore={before} completeAfter={next.IsCompletedSuccessfully}");
        Check(next.IsCompletedSuccessfully, "synchronous provider was not installed");
    }

    private static ulong Loop(Scene scene, bool once)
    {
        ulong sum = 0;
        if (once)
        {
            var entries = scene.Objects;
            for (int i = 0; i < entries.Count; i++) sum += entries[i].Id;
        }
        else
            for (int i = 0; i < scene.Objects.Count; i++) sum += scene.Objects[i].Id;
        return sum;
    }

    private static void Allocations(int count)
    {
        using var world = new World();
        var scene = world.Scenes.LoadScene(new SceneDefinition("units", b => {
            for (int i = 0; i < count; i++) b.Create("unit");
        }, () => { }));
        ulong expected = Loop(scene, true);
        Check(Loop(scene, false) == expected, "unequal sums");
        foreach (bool once in new[] { true, false })
        {
            var bytes = new List<long>();
            var elapsed = new List<double>();
            for (int r = 0; r < 5; r++)
            {
                long start = Stopwatch.GetTimestamp();
                long alloc = GC.GetAllocatedBytesForCurrentThread();
                ulong sum = Loop(scene, once);
                long size = GC.GetAllocatedBytesForCurrentThread() - alloc;
                double ms = Stopwatch.GetElapsedTime(start).TotalMilliseconds;
                Check(sum == expected, "sum");
                bytes.Add(size);
                elapsed.Add(ms);
            }
            Console.WriteLine($"iteration n={count} once={once} sum={expected} bytes={bytes.Order().ElementAt(2)} ms={elapsed.Order().ElementAt(2):F3}");
        }
    }

    public static void Main(string[] args)
    {
        CultureInfo.CurrentCulture = CultureInfo.InvariantCulture;
        string path = Path.GetFullPath(args.Single());
        var files = Directory.GetFiles(path, "*", SearchOption.AllDirectories).ToDictionary(
            p => Path.GetRelativePath(path, p).Replace('\\', '/'), p => (ReadOnlyMemory<byte>)File.ReadAllBytes(p));
        Console.WriteLine($"dotnet={Environment.Version} files={files.Count}");
        CardsTest(files);
        Ownership(files);
        Numbers(files);
        Transition();
        foreach (int size in new[] { 128, 512, 1024 }) Allocations(size);
    }
}
