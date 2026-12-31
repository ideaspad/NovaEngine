#nullable enable

using System;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Nova.Assets;
using Nova.Gameplay;

namespace RoomGame;

internal static class Rejected
{
    private const string Pair = "c400000000000003";
    private const string Left = "9007199254740992/4";
    private const string Gate = "assets/gate.json";

    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception(reason);
    }

    private static T Expect<T>(Action operation) where T : Exception
    {
        try { operation(); }
        catch (T error) { return error; }
        throw new Exception($"Expected {typeof(T).Name} from {operation.Method.Name}");
    }

    private static Switch Button(Scene scene) => scene.Objects
        .Single(obj => obj.Source is { Placements: Left, LocalId: "10" }).GetRequiredComponent<Switch>();

    private sealed class Activation : Behaviour
    {
        internal Action Inspect = null!;
        protected override void Awake() => Inspect();
    }

    private static void Changes(PreviewLoader loader, PreviewSnapshot original, string variant, Action<string> edit)
    {
        using var world = new World();
        Action? onBind = null, onAwake = null;
        int builds = 0, checks = 0;
        GameObject[] staged = [];
        var preview = new ScenePreview(world, Pair, Bindings.Configure, node =>
        {
            Bindings.Bind(node);
            if (node.Source is not { Placements: Left, LocalId: "10" }) return;
            ++builds;
            staged = node.Candidates.ToArray();
            onBind?.Invoke();
            if (onAwake != null) node.GameObject.AddComponent<Activation>().Inspect = onAwake;
        });
        PreviewCandidate Prepare(PreviewSnapshot snapshot) =>
            preview.Prepare(snapshot.Graph, snapshot.Digest, () => { ++checks; loader.Verify(snapshot); });

        var old = preview.Rebuild(Prepare(original));
        var previous = preview.Definition;
        var button = Button(old);
        var door = button.Target!;
        float speed = variant == "shadow" ? 2.5f : 1f;
        button.Press();
        world.Advance(0.125f);
        world.EndFrame();

        void Preserved()
        {
            Check(old.IsLoaded && preview.Instance == old && preview.AppliedRevision == original.Digest &&
                  world.Scenes.Main == old && world.Scenes.Loaded.Count == 1 && world.Count == old.Objects.Count &&
                  !old.CancellationToken.IsCancellationRequested && Button(old) == button && button.Target == door &&
                  door.IsAlive && door.IsOpen && door.Toggles == 1 && door.Speed == speed &&
                  door.Progress == speed * 0.125f && door.Awakes == 1, "Lost the live instance or its state");
        }

        void Unpublished()
        {
            Preserved();
            Check(previous != null && preview.Definition == previous && preview.Revision == original.Digest,
                  "Rejected revision displaced the definition");
        }

        edit("invalid");
        var invalid = Expect<AssetFault>(() => loader.Prepare(original, Pair));
        int index = variant == "reordered" ? 1 : 0;
        Check(invalid.Code == "field_out_of_range" && invalid.File == Gate && invalid.Offset > 0 &&
              invalid.Path == $"/children/{index}/components/0/fields/speed", "Bad speed lost its source location");
        Unpublished();

        // A later read of identical bytes still supersedes the earlier request.
        edit("new");
        var first = loader.Prepare(original, Pair);
        var stale = Prepare(first);
        var current = loader.Prepare(original, Pair);
        Check(current.Digest == first.Digest && current.Digest != original.Digest &&
              Expect<AssetFault>(() => preview.Publish(stale)).Code == "stale_request", "Accepted an old read");
        Unpublished();

        var changed = Prepare(current);
        edit("old");
        Check(Expect<AssetFault>(() => preview.Publish(changed)) is { Code: "source_changed", File: Gate } &&
              builds == 1 && checks == 3, "Publish skipped verification or touched an instance");
        edit("new");
        Expect<InvalidOperationException>(() => preview.Publish(changed));
        Unpublished();

        // Change the source during binding to catch an early check that misses the actual commit.
        var race = Prepare(current);
        onBind = () => edit("old");
        Check(Expect<AssetFault>(() => preview.Rebuild(race)) is { Code: "source_changed", File: Gate } &&
              builds == 2 && checks == 4 && staged.Length == old.Objects.Count &&
              staged.All(obj => !obj.IsAlive && world.Find(obj.Id) == null), "Stale private instance escaped");
        onBind = null;
        edit("new");
        Expect<InvalidOperationException>(() => preview.Rebuild(race));
        Unpublished();

        preview.Publish(Prepare(current));
        var published = preview.Definition;
        Check(published != null && published != previous && preview.Revision == current.Digest &&
              builds == 2 && checks == 5, "Repaired publish did not change just the definition");
        Preserved();
        edit("old");
        Check(Expect<AssetFault>(() => preview.Rebuild()) is { Code: "source_changed", File: Gate } &&
              preview.Definition == published && preview.Revision == current.Digest && checks == 6,
              "Explicit rebuild failed to recheck the published source");
        Preserved();

        edit("new");
        var fresh = preview.Rebuild();
        Check(!old.IsLoaded && !door.IsAlive && preview.Instance == fresh && preview.AppliedRevision == current.Digest &&
              Button(fresh).Target is { IsOpen: false, Toggles: 0, Progress: 0, Awakes: 1 } repaired &&
              repaired.Speed == (variant == "shadow" ? 2.5f : 3f), "Retry retained stale values or transient state");
        world.EndFrame();

        // Once callbacks can see the new scene, a thrown Awake must not roll its definition back.
        edit("old");
        var next = Prepare(loader.Prepare(original, Pair));
        bool Committed() => world.Scenes.Main is { IsLoaded: true } main && main != fresh &&
            preview.Instance == main && preview.AppliedRevision == original.Digest &&
            preview.Revision == original.Digest && preview.Definition != null && preview.Definition != published;
        bool cancelled = false;
        using var registration = fresh.CancellationToken.Register(() => cancelled = Committed());
        var injected = new Exception("activation failure");
        onAwake = () => { Check(Committed(), "Awake saw stale metadata"); throw injected; };
        var failure = Expect<LifecycleException>(() => preview.Rebuild(next));
        Check(failure.Failures is [{ Stage: "Awake" } item] && item.Error == injected && cancelled && Committed() &&
              Button(preview.Instance!).Target!.Speed == speed, "Activation failure rolled back a committed revision");
        world.EndFrame();
    }

    private static void Requests(PreviewLoader loader, PreviewSnapshot source)
    {
        using var world = new World();
        var preview = new ScenePreview(world, Pair, Bindings.Configure, Bindings.Bind);
        var other = new ScenePreview(world, Pair, Bindings.Configure, Bindings.Bind);
        int checks = 0;
        PreviewCandidate Prepare() => preview.Prepare(source.Graph, source.Digest,
            () => { ++checks; loader.Verify(source); });

        Expect<InvalidOperationException>(() => preview.Rebuild());
        var first = Prepare();
        var latest = Prepare();
        Expect<InvalidOperationException>(() => preview.Publish(first));
        Expect<InvalidOperationException>(() => other.Rebuild(latest));
        Check(checks == 0 && world.Count == 0 && first.Sequence < latest.Sequence && latest.Original == null &&
              latest.Revision == source.Digest, "A stale or foreign ticket advanced the preview");
        var start = preview.Rebuild(latest);
        var definition = preview.Definition!;
        Expect<InvalidOperationException>(() => preview.Publish(latest));

        // A failed synchronous replacement must leave an already queued asynchronous load eligible.
        var queued = world.Scenes.LoadSceneAsync(_ => Task.FromResult(definition));
        var injected = new FormatException("bad candidate");
        var bad = preview.Prepare(source.Graph, source.Digest, () => throw injected);
        Check(Expect<FormatException>(() => preview.Rebuild(bad)) == injected && !queued.IsCompleted &&
              preview.Instance == start && preview.Definition == definition, "Failed rebuild dropped a pending load");
        var waiting = Prepare();
        world.EndFrame();
        Check(queued.IsCompletedSuccessfully && queued.Result != start && !start.IsLoaded &&
              waiting.Original == start && preview.Instance == null && preview.AppliedRevision == null,
              "Preview claimed a different instance of its own definition");
        Expect<InvalidOperationException>(() => preview.Rebuild(waiting));
        Check(checks == 2 && world.Scenes.Main == queued.Result, "Old request replaced the asynchronous result");

        // Conversely a successful rebuild wins, even when a provider completes afterwards.
        var late = new TaskCompletionSource<SceneDefinition>();
        int released = 0;
        var pending = world.Scenes.LoadSceneAsync(_ => late.Task, release: value =>
        {
            Check(value == definition, "Released the wrong definition");
            ++released;
        });
        Expect<InvalidOperationException>(() => preview.Rebuild());
        preview.Publish(Prepare());
        Check(!pending.IsCompleted && preview.Instance == null && world.Scenes.Main == queued.Result,
              "Publishing a definition adopted an external main or cancelled a load");
        var obsolete = Prepare();
        var restored = preview.Rebuild();
        Expect<InvalidOperationException>(() => preview.Publish(obsolete));
        late.SetResult(definition);
        world.EndFrame();
        Check(pending.IsCanceled && released == 1 && checks == 4 && world.Scenes.CleanupFailures.Count == 0 &&
              world.Scenes.Main == restored && preview.Instance == restored && preview.AppliedRevision == source.Digest,
              "Late provider displaced the rebuilt instance");
    }

    private static void Ownership(PreviewLoader loader, PreviewSnapshot source)
    {
        using var world = new World();
        using var foreign = new World();
        var preview = new ScenePreview(world, Pair, Bindings.Configure, Bindings.Bind);
        var other = new ScenePreview(foreign, Pair, Bindings.Configure, Bindings.Bind);
        void Verify() => loader.Verify(source);

        // Both worlds have a valid request with the same revision and sequence number.
        var local = preview.Prepare(source.Graph, source.Digest, Verify);
        var outside = other.Prepare(source.Graph, source.Digest, Verify);
        Expect<InvalidOperationException>(() => other.Publish(local));
        Expect<InvalidOperationException>(() => preview.Rebuild(outside));
        var here = preview.Rebuild(local);
        var there = other.Rebuild(outside);
        var definition = preview.Definition!;
        for (int i = 0; i < 3; ++i)
        {
            // Each rebuild must remember its new target generation without another Publish.
            var next = preview.Rebuild();
            Check(!here.IsLoaded && here.CancellationToken.IsCancellationRequested && next.IsLoaded &&
                  next == preview.Instance && next == world.Scenes.Main && preview.Definition == definition &&
                  preview.AppliedRevision == source.Digest && there.IsLoaded && there == other.Instance &&
                  there == foreign.Scenes.Main, "Repeated rebuild lost its target or disturbed another world");
            here = next;
        }

        // The verifier can itself replace Main with a fresh load of the same definition.
        Scene? swapped = null;
        var race = preview.Prepare(source.Graph, source.Digest, () =>
        {
            Verify();
            swapped = world.Scenes.LoadScene(definition);
        });
        Expect<InvalidOperationException>(() => preview.Publish(race));
        Check(swapped is { IsLoaded: true } && world.Scenes.Main == swapped && !here.IsLoaded &&
              preview.Definition == definition && preview.Instance == null && preview.AppliedRevision == null,
              "Publish failed to recheck the selected main after verification");
        var restored = preview.Rebuild(preview.Prepare(source.Graph, source.Digest, Verify));
        Check(preview.Instance == restored && preview.Definition != definition && !swapped!.IsLoaded,
              "A rejected publish blocked recovery");
        world.EndFrame();
        foreign.EndFrame();
    }

    private static void Boundaries(PreviewLoader loader, PreviewSnapshot source)
    {
        using var world = new World();
        ScenePreview Create() => new(world, Pair, Bindings.Configure, Bindings.Bind);
        var preview = Create();
        void Verify() => loader.Verify(source);
        PreviewCandidate Prepare() => preview.Prepare(source.Graph, source.Digest, Verify);

        // A return to an empty slot is still a different main-scene generation.
        var missing = Prepare();
        var scenes = world.Scenes;
        var generation = scenes.MainGeneration;
        scenes.UnloadScene(scenes.LoadScene(SceneAssets.Scene(source.Graph, Pair, Bindings.Configure, Bindings.Bind, Verify)));
        Check(scenes.Main == null && scenes.MainGeneration != generation, "Empty main lost its history");
        Expect<InvalidOperationException>(() => preview.Rebuild(missing));

        var usable = Prepare();
        void Denied()
        {
            Expect<InvalidOperationException>(() => Create());
            Expect<InvalidOperationException>(() => Prepare());
            Expect<InvalidOperationException>(() => preview.Publish(usable));
            Expect<InvalidOperationException>(() => preview.Rebuild(usable));
            Expect<InvalidOperationException>(() => preview.Rebuild());
        }
        Task.Run(Denied).GetAwaiter().GetResult();
        generation = scenes.MainGeneration;
        var side = scenes.LoadScene(new SceneDefinition(Pair, builder =>
        {
            builder.Create("trigger").AddComponent<Activation>().Inspect = Denied;
        }, Verify), LoadSceneMode.Additive);
        Check(scenes.MainGeneration == generation && scenes.Main == null, "Additive load displaced a request");
        var main = preview.Rebuild(usable);
        Check(side.IsLoaded && main == scenes.Main && preview.Instance == main, "Failed to recover at owner boundary");

        var nested = preview.Prepare(source.Graph, source.Digest, () =>
        {
            Expect<InvalidOperationException>(() => Prepare());
            Expect<InvalidOperationException>(() => preview.Rebuild());
            Verify();
        });
        preview.Publish(nested);
        usable = Prepare();
        world.Dispose();
        Denied();
    }

    public static void Run(string root, string variant)
    {
        var project = Path.Combine(root, "project");
        var gate = Path.Combine(project, Gate);
        string Change(string name) => Path.Combine(root, "changes", name + ".json");
        void Edit(string name) => File.Copy(Change(name), gate, overwrite: true);
        var loader = new PreviewLoader(project);
        var original = loader.Prepare();
        Check(original.Read(Gate).Span.SequenceEqual(File.ReadAllBytes(Change("old"))), "Unexpected initial gate");
        try { Changes(loader, original, variant, Edit); }
        finally { Edit("old"); }
        var restored = loader.Prepare();
        Check(restored.Digest == original.Digest, "Retry changed source assets");
        Requests(loader, restored);
        Ownership(loader, restored);
        Boundaries(loader, restored);
        Console.WriteLine($"Rejected variant={variant} invalid=field_out_of_range changed=source_changed " +
                          "stale=stale_request async=ok recovered=ok");
    }
}
