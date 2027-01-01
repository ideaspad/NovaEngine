using System.Text.Json;
using Nova.Assets;
using Nova.Authoring;
using Nova.Gameplay;
using Starfall;

namespace Nova.Tests.Ownership;

internal sealed class Hooks : Behaviour
{
    internal int EnabledCount, DisabledCount, DestroyedCount, Steps, Refused;
    protected override void OnEnable() => ++EnabledCount;
    protected override void OnDisable() => ++DisabledCount;
    protected override void OnDestroy() => ++DestroyedCount;
    protected override void Update(float dt)
    {
        ++Steps;
        try { GameObject.World.Scenes.MoveGameObjectToScene(GameObject, null); }
        catch (InvalidOperationException) { ++Refused; }
    }
}

internal sealed class FailsOnce : Behaviour
{
    public int Calls;
    protected override void Awake()
    {
        ++Calls;
        throw new InvalidOperationException("activation probe");
    }
}

// The game owns delivery. An already queued reply outlives an unsubscribe.
// Resolve its original load and component on the owner thread before writing.
internal sealed record Reply(Guid Session, World World, Scene Load, ulong ObjectId, ulong ComponentId)
{
    internal bool Deliver(Guid session, World world, float speed)
    {
        if (session != Session || world != World || !Load.IsLoaded ||
            world.Find(ObjectId) is not { IsAlive: true } obj || obj.Scene != Load ||
            obj.GetComponent<Thruster>() is not { IsAlive: true } thruster || thruster.Id != ComponentId)
            return false;
        thruster.Speed = speed;
        return true;
    }
}

internal static class Program
{
    private const string Key = "starfall:hangar", Root = "c211000000000001", Ship = "c211000000000002";
    private static readonly string[] Ids = ["16", "17", "18"];
    private static readonly Guid Session = Guid.NewGuid();

    private static void Require(bool ok, string message)
    {
        if (!ok) throw new InvalidOperationException(message);
    }

    private static void Refused(Action operation)
    {
        try { operation(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidOperationException("Unexpected success: " + operation.Method.Name);
    }

    private static PreparedScene Prepare(string directory, InstanceArgument? argument = null)
    {
#if NOVA_PACK_ONLY
        byte[] catalog = File.ReadAllBytes(Path.Combine(directory, "catalog.json"));
        var pin = Convert.ToHexStringLower(System.Security.Cryptography.SHA256.HashData(catalog));
        var buildId = JsonElement.Parse(catalog).GetProperty("buildId").GetString();
        return ProjectScene.Prepare(directory, Key, pin, buildId, argument);
#else
        return ProjectScene.Prepare(directory, Key, argument: argument);
#endif
    }

    private static BoundObject ShipAt(LoadedScene scene, string id) =>
        scene.Bindings.Single(x => x.Source.Source.Placements == id);

    private static Thruster Motor(LoadedScene scene, string id) =>
        ShipAt(scene, id).Object.GetRequiredComponent<Thruster>();

    private static float[] Positions(LoadedScene scene) =>
        Ids.Select(id => ShipAt(scene, id).Object.Transform.Position.X).ToArray();

    private static Reply Capture(LoadedScene scene, string id)
    {
        var motor = Motor(scene, id);
        return new(Session, scene.Scene.World, scene.Scene, motor.GameObject.Id, motor.Id);
    }

    private static object Describe(LoadedScene scene, string worldName, BoundObject row)
    {
        var obj = row.Object;
        var source = row.Source.Source;
        var field = row.Source.Current;
        var motor = obj.GetRequiredComponent<Thruster>();
        Require(obj.IsAlive && obj.Scene == scene.Scene && obj.World.Find(obj.Id) == obj &&
                source == obj.Source && source.RootGuid == Root && source.AssetGuid == Ship &&
                source.LocalId == "9" && row.Source.Component == "11" && field.StableId == "1" &&
                field.TypeGuid == "f211000000000001" && row.TypeName == "Thruster" && row.Member == "Speed",
                "runtime object lost its authored address");
        return new
        {
            id = $"{Session:N}/{worldName}/{scene.Scene.InstanceId}/{obj.Id}/{motor.Id}", world = worldName,
            load = scene.Scene.InstanceId.ToString(), @object = obj.Id.ToString(),
            // World allocates object IDs monotonically and never recycles one.
            objectGeneration = obj.Id, componentGeneration = motor.Id, alive = obj.IsAlive,
            address = new
            {
                rootGuid = source.RootGuid, placements = source.Placements.Split('/'), node = source.LocalId,
                component = row.Source.Component, typeGuid = field.TypeGuid, stableId = field.StableId, field = "speed"
            },
            layers = row.Source.Layers.Select(v =>
                new { layer = v.Layer, value = v.Runtime, file = v.File, path = v.Path }).ToArray(),
            runtime = motor.Speed, runtimeOverride = row.Source.IsMasked || !Equals(motor.Speed, field.Runtime),
            dynamic = false
        };
    }

    private static LoadedScene PausedLoad(World world, PreparedScene prepared, LoadSceneMode mode)
    {
        var request = world.Scenes.RequestLoadScene(_ => Task.FromResult(prepared.Definition), mode);
        Require(request.CommittedScene == null && !request.Completion.IsCompleted, "published before EndFrame");
        world.EndFrame();
        Require(request.Completion.IsCompletedSuccessfully && request.CommittedScene == request.Completion.Result,
                "paused boundary did not publish the requested instance");
        return prepared.Resolve(request.Completion.Result);
    }

    private static object Pair(string worldName, string path, string[] expectedOrder, string image)
    {
        var prepared = Prepare(path);
        using var world = new World();
        using var other = new World();
        var main = prepared.Load(world);
        var extra = PausedLoad(world, prepared, LoadSceneMode.Additive);
        var twin = prepared.Load(other);
        Require(world.Scenes.Main == main.Scene && world.Scenes.Loaded.Count == 2 &&
                main.Scene.InstanceId != extra.Scene.InstanceId && main.Scene.InstanceId == twin.Scene.InstanceId &&
                main.Scene.Guid == extra.Scene.Guid && main.Revision == extra.Revision, "load identities");
        Refused(() => Prepare(path).Resolve(main.Scene));
        foreach (var loaded in new[] { main, extra, twin })
        {
            var rows = prepared.Resolve(loaded.Scene).Bindings;
            Require(rows.Count == 3 && rows.SequenceEqual(loaded.Bindings) &&
                    rows.Select(row => row.Source.Source.Placements).SequenceEqual(expectedOrder) &&
                    rows.All(row => row.Object.Scene == loaded.Scene), "instance binding isolation");
        }
        foreach (var id in Ids)
        {
            var a = ShipAt(main, id);
            var b = ShipAt(extra, id);
            Require(a.Source.Source == b.Source.Source && a.Object != b.Object &&
                    a.Object.Id == ShipAt(twin, id).Object.Id && a.Object.World != ShipAt(twin, id).Object.World,
                    "same authored source must expand to distinct live objects");
        }
        world.Advance(.5f);
        world.EndFrame();
        var primaryDx = Positions(main);
        var extraDx = Positions(extra);
        Require(primaryDx.SequenceEqual([20f, 20f, 40f]) && extraDx.SequenceEqual(primaryDx) &&
                Positions(twin).SequenceEqual([0f, 0f, 0f]), "displacement or World isolation");
        var reply = Capture(extra, "18");
        Require(!reply.Deliver(Guid.NewGuid(), world, 1) && !reply.Deliver(Session, other, 1) &&
                !Capture(main, "18").Deliver(Session, other, 1), "accepted wrong session or World");
        Require(Motor(twin, "18").Speed == 80, "wrong-world reply changed its matching ID");
        other.Dispose();
        // Only two instances remain live when requesting source scope.
        var observed = new[] { main, extra }.SelectMany(load => load.Bindings.Select(row =>
            Describe(load, worldName, row))).ToArray();
        Require(reply.Deliver(Session, world, 60) && Motor(main, "18").Speed == 80,
                "temporary write escaped its load");
        world.Advance(.5f);
        world.EndFrame();
        float[] temporaryDx = [Positions(main)[2] - primaryDx[2], Positions(extra)[2] - extraDx[2]];
        Require(temporaryDx.SequenceEqual([40f, 30f]), "temporary write ignored");

        var lifecycle = Boundaries(prepared, main, extra, reply, image);
        return new
        {
            revision = main.Revision, order = expectedOrder, primaryDx, extraDx, temporaryDx,
            instancesComplete = true, instances = observed, lifecycle
        };
    }

    private static object Boundaries(PreparedScene definition, LoadedScene main, LoadedScene extra,
                                     Reply reply, string image)
    {
        var world = main.Scene.World;
        var scenes = world.Scenes;
        var resident = world.Create("persistent");
        var keeper = ShipAt(main, "16").Object;
        var parent = ShipAt(extra, "17").Object;
        var removed = ShipAt(extra, "18").Object;
        var life = keeper.AddComponent<Hooks>();
        var retired = removed.AddComponent<Hooks>();
        var start = keeper.Transform.Position;
        keeper.Transform.SetParent(parent.Transform);
        resident.Transform.SetParent(parent.Transform);
        removed.Transform.SetParent(ShipAt(main, "17").Object.Transform);
        parent.SetActive(false);
        Require(keeper.Scene == main.Scene && resident.Scene == null && removed.Scene == extra.Scene &&
                keeper.ActiveSelf && !keeper.ActiveInHierarchy && life.DisabledCount == 1,
                "reparent changed ownership or failed to propagate visibility");
        var previous = Positions(main);
        world.EndFrame();
        Require(previous.SequenceEqual(Positions(main)) && life.Steps == 0, "paused frame advanced simulation");

        var pending = new TaskCompletionSource<byte[]>();
        int loads = 0, releases = 0, cancellations = 0;
        var pool = new SceneAssetPool<byte[]>((_, token) =>
        {
            if (++loads == 1)
            {
                token.Register(() => ++cancellations);
                return pending.Task;
            }
            return Task.FromResult(File.ReadAllBytes(image));
        }, _ => Interlocked.Increment(ref releases));
        var key = new SceneAssetKey("drone.png", main.Revision, 1);
        var oldImage = pool.LoadAsync(extra.Scene, key);
        int unsubscribed = 0, rejectedReplies = 0;
        Action<float>? subscribers = null;
        void Send(float speed)
        {
            if (!reply.Deliver(Session, world, speed)) ++rejectedReplies;
        }
        subscribers += Send;
        var queued = subscribers;
        using var registration = extra.Scene.CancellationToken.Register(() =>
        {
            subscribers -= Send;
            ++unsubscribed;
        });
        scenes.UnloadScene(extra.Scene);
        scenes.UnloadScene(extra.Scene);
        Require(!removed.IsAlive && retired.DisabledCount == 1 && retired.DestroyedCount == 0 &&
                !extra.Scene.IsLoaded && extra.Scene.CancellationToken.IsCancellationRequested &&
                keeper.IsAlive && keeper.Scene == main.Scene && keeper.Transform.Parent == null &&
                keeper.Transform.Position == start && keeper.ActiveInHierarchy && life.EnabledCount == 2 &&
                resident.IsAlive && resident.Transform.Parent == null && resident.Scene == null &&
                unsubscribed == 1 && subscribers == null && oldImage.IsCanceled && cancellations == 1,
                "unload affected the wrong ownership group");
        Refused(() => definition.Resolve(extra.Scene));
        Refused(() => scenes.MoveGameObjectToScene(removed, main.Scene));
        Refused(() => scenes.MoveGameObjectToScene(keeper, extra.Scene));
        var reopened = PausedLoad(world, definition, LoadSceneMode.Additive);
        Require(retired.DestroyedCount == 1 && reopened.Scene.InstanceId != extra.Scene.InstanceId &&
                keeper.Transform.Position == start && life.Steps == 0, "paused reopen");
        using (var fresh = pool.LoadAsync(reopened.Scene, key).GetAwaiter().GetResult())
        {
            var visible = fresh.Value;
            pending.SetResult(File.ReadAllBytes(image));
            Require(SpinWait.SpinUntil(() => Volatile.Read(ref releases) == 1, 3000) &&
                    loads == 2 && fresh.IsAlive && visible == fresh.Value && oldImage.IsCanceled,
                    "late image displaced the live lease");
        }
        pool.ThrowIfFaulted();
        Require(releases == 2, "each completed read must be returned once");
        queued(5);
        Require(rejectedReplies == 1 && Motor(reopened, "18").Speed == 80,
                "late subscription changed same-source reload");
        var oldMain = Capture(main, "18");
        var replacement = PausedLoad(world, definition, LoadSceneMode.Single);
        Require(scenes.Main == replacement.Scene && !main.Scene.IsLoaded && !keeper.IsAlive &&
                life.DestroyedCount == 1 && resident.IsAlive && reopened.Scene.IsLoaded &&
                !oldMain.Deliver(Session, world, 5), "primary replacement affected additive load");
        world.Advance(.5f);
        world.EndFrame();
        Require(Positions(replacement).SequenceEqual([20f, 20f, 40f]) &&
                Positions(reopened).SequenceEqual(Positions(replacement)), "new loads inherited temporary speed");
        return new
        {
            primary = main.Scene.InstanceId, additive = extra.Scene.InstanceId, reopened = reopened.Scene.InstanceId,
            replaced = scenes.MainGeneration, unsubscribed, rejectedReplies, imageReads = loads, imageReleases = releases,
            imageCancellations = cancellations, reenabled = life.EnabledCount, destroyed = life.DestroyedCount
        };
    }

    private static void Transfers(PreparedScene prepared)
    {
        using var world = new World();
        using var other = new World();
        var scenes = world.Scenes;
        var main = prepared.Load(world);
        var extra = prepared.Load(world, LoadSceneMode.Additive);
        var foreign = prepared.Load(other);
        var item = ShipAt(extra, "16").Object;
        var parent = item.Transform.Parent!.GameObject;
        var source = parent.Source;
        var retire = ShipAt(main, "17").Object;
        var persistent = ShipAt(extra, "18").Object;
        var target = Capture(extra, "18");
        var life = parent.AddComponent<Hooks>();
        world.Advance(.5f);
        world.EndFrame();
        Require(life.Refused == 1 && parent.Scene == extra.Scene, "transfer from callback");
        Refused(() => scenes.MoveGameObjectToScene(parent, foreign.Scene));
        Refused(() => scenes.MoveGameObjectToScene(ShipAt(foreign, "16").Object, main.Scene));
        var position = item.Transform.Position;
        scenes.MoveGameObjectToScene(parent, main.Scene);
        scenes.MoveGameObjectToScene(retire, extra.Scene);
        scenes.MoveGameObjectToScene(persistent, null);
        Require(item.Scene == extra.Scene && parent.Scene == main.Scene && parent.Source == source &&
                item.Transform.Parent?.GameObject == parent && item.Transform.Position == position &&
                main.Scene.Objects.Contains(parent) && !extra.Scene.Objects.Contains(parent) &&
                extra.Scene.Roots.Contains(item) && life.DisabledCount == 0 &&
                !target.Deliver(Session, world, 2), "explicit transfer changed hierarchy, source or descendants");
        scenes.UnloadScene(extra.Scene);
        world.EndFrame();
        Require(parent.IsAlive && !item.IsAlive && !retire.IsAlive && persistent.IsAlive &&
                persistent.Scene == null && persistent.Transform.Parent == null, "transfer not reflected at unload");
        scenes.UnloadScene(main.Scene);
        world.EndFrame();
        Require(!parent.IsAlive && life.DestroyedCount == 1 && world.Count == 1, "persistent ownership");
        world.Dispose();
        Require(!persistent.IsAlive && world.Count == 0, "persistent object survived World disposal");
    }

    private static void Arguments(string path)
    {
        using var world = new World();
        PreparedScene prepared;
        using (var json = JsonDocument.Parse("""{"speed":60}"""))
            prepared = Prepare(path, new("18", "Thruster", json.RootElement, static (obj, value) =>
                obj.GetRequiredComponent<Thruster>().Speed = (float)value.Runtime));
        var first = prepared.Load(world);
        var second = prepared.Load(world, LoadSceneMode.Additive);
        foreach (var load in new[] { first, second })
            Require(Motor(load, "18").Speed == 60 && ShipAt(load, "18").Source.IsMasked &&
                    Equals(ShipAt(load, "18").Source.Asset.Runtime, 80f), "argument leaked between loads");
        var old = Capture(second, "18");
        var ship = ShipAt(second, "18").Object;
        Motor(second, "18").Destroy();
        world.EndFrame();
        var replacement = ship.AddComponent<Thruster>();
        replacement.Speed = 40;
        Require(!old.Deliver(Session, world, 3) && replacement.Speed == 40, "replaced component received stale reply");
    }

    [System.Runtime.CompilerServices.MethodImpl(System.Runtime.CompilerServices.MethodImplOptions.NoInlining)]
    private static WeakReference Retire(PreparedScene prepared)
    {
        using var world = new World();
        var scene = prepared.Load(world).Scene;
        world.Scenes.UnloadScene(scene);
        world.EndFrame();
        return new WeakReference(scene);
    }

    private static void Failures(string path)
    {
        using var world = new World();
        var prepared = Prepare(path);
        var retired = Retire(prepared);
        GC.Collect();
        GC.WaitForPendingFinalizers();
        GC.Collect();
        Require(!retired.IsAlive, "reusable definition retained an unloaded scene");
        var original = prepared.Load(world);
        var extra = prepared.Load(world, LoadSceneMode.Additive);
        var bad = Prepare(path, new("900", "Thruster", JsonElement.Parse("""{"speed":50}"""),
                                    static (_, _) => throw new InvalidOperationException("unexpected argument")));
        try
        {
            bad.Load(world);
            throw new InvalidOperationException("missing argument accepted");
        }
        catch (AssetFault ex) when (ex.Code == "missing_argument_target") { }
        Require(original.Scene == world.Scenes.Main && original.Scene.IsLoaded && extra.Scene.IsLoaded,
                "precommit failure displaced live scenes");
        FailsOnce? failing = null;
        try
        {
            world.Scenes.LoadScene(prepared.Definition, configure: roots => failing = roots[0].AddComponent<FailsOnce>());
            throw new InvalidOperationException("activation failure not reported");
        }
        catch (LifecycleException ex) when (ex.Failures.Count == 1 && ex.Failures[0].Stage == "Awake") { }
        var committed = prepared.Resolve(world.Scenes.Main!);
        Require(!original.Scene.IsLoaded && extra.Scene.IsLoaded && committed.Bindings.Count == 3 &&
                failing?.Calls == 1, "postcommit failure lost committed identity");
        var recovered = prepared.Load(world);
        world.Advance(.5f);
        world.EndFrame();
        Require(failing!.Calls == 1 && Positions(recovered)[2] == 40 && !committed.Scene.IsLoaded,
                "activation failure replayed");
    }

#if !NOVA_PACK_ONLY
    private static void SourceChecks(string emptyDirectory, string writeCopy)
    {
        using var world = new World();
        var empty = Prepare(emptyDirectory);
        var first = empty.Load(world);
        Require(first.Bindings.Count == 0 && empty.Resolve(first.Scene).Bindings.Count == 0, "empty scene");
        var next = ProjectScene.Load(world, emptyDirectory, Key);
        Refused(() => empty.Resolve(next.Scene));
        var prepared = Prepare(writeCopy);
        var main = prepared.Load(world);
        string path = Path.Combine(writeCopy, "Assets", "ship.json");
        File.AppendAllText(path, "\n");
        try
        {
            prepared.Load(world);
            throw new InvalidOperationException("second publication accepted an altered dependency");
        }
        catch (AssetFault ex) when (ex.Code == "source_changed") { }
        Require(world.Scenes.Main == main.Scene && world.Count == 6 && prepared.Resolve(main.Scene).Bindings.Count == 3,
                "failed verification leaked bindings or retired the previous instance");
        var fresh = Prepare(writeCopy).Load(world);
        Require(fresh.Revision != prepared.Revision && !main.Scene.IsLoaded, "fresh candidate did not replace stale source");
    }
#endif

    private static void Main(string[] args)
    {
        var original = Pair("first", args[0], Ids, args[2]);
        var sorted = Pair("sorted", args[1], ["18", "16", "17"], args[2]);
        Transfers(Prepare(args[0]));
        Arguments(args[1]);
        Failures(args[0]);
#if !NOVA_PACK_ONLY
        SourceChecks(args[3], args[4]);
#endif
        Console.WriteLine(JsonSerializer.Serialize(new
        {
            ok = true, session = Session.ToString("N"), runtimeId = Environment.ProcessId,
            original, sorted, transferred = true, argumentIsolation = true, failureRecovery = true
        }));
    }
}
