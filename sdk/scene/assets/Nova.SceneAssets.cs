#nullable enable

using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Nova.Assets;
using Nova.Declarations;

namespace Nova.Gameplay;

/// <summary>The key includes any subresource. Remounting the same content changes the generation.</summary>
public readonly record struct SceneAssetKey(string Key, string ContentRevision, ulong MountGeneration);

/// <summary>Borrow immutable data for this lease's lifetime. Retain a separate reader before submitting work.</summary>
public sealed class SceneAssetLease<T> : IDisposable where T : notnull
{
    private readonly SceneAssetPool<T> pool;
    private readonly CancellationTokenRegistration registration;
    private Scene? owner;
    internal CancellationToken Token => owner?.CancellationToken ?? default;
    internal bool Expired => owner is { IsLoaded: false } || Token.IsCancellationRequested;
    internal SceneAssetPool<T>.Entry? Entry;
    public SceneAssetKey Key { get; }

    internal SceneAssetLease(SceneAssetPool<T> pool, SceneAssetKey key, Scene? owner = null)
    {
        this.pool = pool;
        Key = key;
        this.owner = owner;
        registration = Token.UnsafeRegister(static state => ((SceneAssetLease<T>)state!).Dispose(), this);
    }

    internal void Detach()
    {
        Entry = null;
        owner = null;
        registration.Unregister();
    }

    public bool IsAlive
    {
        get { lock (pool.Gate) return Entry != null && !Expired; }
    }

    private SceneAssetPool<T>.Entry Require() => Entry != null && !Expired
        ? Entry : throw new ObjectDisposedException(nameof(SceneAssetLease<T>));

    public T Value
    {
        get { lock (pool.Gate) return Require().Value; }
    }

    /// <summary>The caller owns this additional reader, independent of scene unload or replacement.</summary>
    public SceneAssetLease<T> Retain()
    {
        lock (pool.Gate)
        {
            var entry = Require();
            var reader = new SceneAssetLease<T>(pool, Key) { Entry = entry };
            checked { ++entry.Users; }
            return reader;
        }
    }

    public void Dispose() => pool.Return(this);
}

/// <summary>One provider's shared reads. Load and release callbacks run outside the pool lock.
/// Release may run on the loading thread for a late result or on the thread returning the last reader.</summary>
public sealed class SceneAssetPool<T> where T : notnull
{
    internal sealed class Entry
    {
        internal readonly CancellationTokenSource Stop = new();
        internal Dictionary<SceneAssetLease<T>, TaskCompletionSource<SceneAssetLease<T>>>? Pending = new();
        internal int Users;
        internal bool Canceling;
        internal T Value = default!;
    }

    internal readonly object Gate = new();
    private readonly Dictionary<SceneAssetKey, Entry> entries = new();
    private readonly List<Exception> lateFailures = new();
    private readonly Func<SceneAssetKey, CancellationToken, Task<T>> load;
    private readonly Action<T> release;

    public SceneAssetPool(Func<SceneAssetKey, CancellationToken, Task<T>> load, Action<T> release)
    {
        this.load = load ?? throw new ArgumentNullException(nameof(load));
        this.release = release ?? throw new ArgumentNullException(nameof(release));
    }

    /// <summary>Each request belongs to this load of the scene, even when other scenes share the read.</summary>
    public Task<SceneAssetLease<T>> LoadAsync(Scene scene, SceneAssetKey key)
    {
        ArgumentNullException.ThrowIfNull(scene);
        ArgumentException.ThrowIfNullOrWhiteSpace(key.Key);
        ArgumentException.ThrowIfNullOrWhiteSpace(key.ContentRevision);
        if (key.MountGeneration == 0) throw new ArgumentOutOfRangeException(nameof(key));
        // Register before joining a shared read. A synchronous cancellation sees an unbound lease.
        var lease = new SceneAssetLease<T>(this, key, scene);
        TaskCompletionSource<SceneAssetLease<T>> request;
        Entry entry;
        lock (Gate)
        {
            if (lease.Expired)
            {
                lease.Detach();
                if (scene.CancellationToken.IsCancellationRequested)
                    return Task.FromCanceled<SceneAssetLease<T>>(scene.CancellationToken);
                throw new InvalidOperationException("The owning scene is not loaded.");
            }
            // A scene cancellation callback can request the same key for its replacement
            // before our registrations run. Only join a pending read with a live subscriber.
            if (!entries.TryGetValue(key, out var current) ||
                current.Pending != null && current.Pending.Keys.All(waiter => waiter.Expired))
            {
                current = new Entry();
                entries[key] = current;
            }
            lease.Entry = entry = current;
            checked { ++entry.Users; }
            if (entry.Pending == null) return Task.FromResult(lease);
            request = new(TaskCreationOptions.RunContinuationsAsynchronously);
            entry.Pending.Add(lease, request);
            if (entry.Users > 1) return request.Task;
        }
        _ = CompleteAsync(key, entry);
        return request.Task;
    }

    private void Forget(SceneAssetKey key, Entry entry)
    {
        if (entries.TryGetValue(key, out var current) && current == entry) entries.Remove(key);
    }

    private async Task CompleteAsync(SceneAssetKey key, Entry entry)
    {
        T value = default!;
        Exception? failure = null;
        try
        {
            entry.Stop.Token.ThrowIfCancellationRequested();
            value = await load(key, entry.Stop.Token).ConfigureAwait(false);
            if (value is null) throw new InvalidOperationException("The asset provider returned null.");
        }
        catch (Exception error) { failure = error; }

        lock (Gate)
        {
            bool reported = false;
            foreach (var (lease, request) in entry.Pending!)
            {
                if (failure == null && !lease.Expired)
                {
                    request.SetResult(lease);
                    continue;
                }
                --entry.Users;
                if (lease.Expired) request.SetCanceled(lease.Token);
                else if (failure is OperationCanceledException cancel) request.SetCanceled(cancel.CancellationToken);
                else
                {
                    request.SetException(failure!);
                    reported = true;
                }
                // An unload that no longer sees this callback must already see a settled task.
                lease.Detach();
            }
            entry.Pending = null;
            if (!entry.Canceling) entry.Stop.Dispose();
            if (entry.Users > 0)
            {
                entry.Value = value;
                return;
            }
            Forget(key, entry);
            if (failure != null)
            {
                if (!reported && failure is not OperationCanceledException) lateFailures.Add(failure);
                return;
            }
        }
        try { release(value); }
        catch (Exception error) { lock (Gate) lateFailures.Add(error); }
    }

    internal void Return(SceneAssetLease<T> lease)
    {
        Entry entry;
        bool pending;
        lock (Gate)
        {
            if (lease.Entry == null) return;
            entry = lease.Entry;
            if (entry.Pending != null && entry.Pending.Remove(lease, out var request))
                request.SetCanceled(lease.Token);
            lease.Detach();
            if (--entry.Users != 0) return;
            Forget(lease.Key, entry);
            pending = entry.Canceling = entry.Pending != null;
        }
        if (!pending)
        {
            release(entry.Value);
            return;
        }
        // Cancel can synchronously complete the provider. Dispose only after both operations finish.
        try { entry.Stop.Cancel(); }
        finally
        {
            lock (Gate)
            {
                entry.Canceling = false;
                if (entry.Pending == null) entry.Stop.Dispose();
            }
        }
    }

    /// <summary>Report and clear provider errors arriving after all waiting scenes were canceled.</summary>
    public void ThrowIfFaulted()
    {
        lock (Gate)
        {
            if (lateFailures.Count == 0) return;
            var fault = new AggregateException(lateFailures);
            lateFailures.Clear();
            throw fault;
        }
    }
}

/// <summary>One creation-time field. Layers run from the declaration to the winning input.</summary>
public sealed class SceneValue
{
    public ObjectSource Source { get; }
    public string Component { get; }
    public string Type { get; }
    public IReadOnlyList<EffectiveValue> Layers { get; }
    public EffectiveValue Current => Layers[^1];
    public bool IsMasked => Current.Layer == "argument";
    public EffectiveValue Asset => IsMasked ? Layers[^2] : Current;
    public object Runtime => Current.Runtime;

    internal SceneValue(ObjectSource source, string component, string type, List<EffectiveValue> layers)
    {
        Source = source;
        Component = component;
        Type = type;
        Layers = layers.AsReadOnly();
    }
}

/// <summary>A node in one private instance. Candidates and Require are scoped to its build callbacks.</summary>
public sealed class SceneNode
{
    private readonly AssetGraph graph;
    private readonly IReadOnlyDictionary<(string Placements, string LocalId), GameObject> objects;

    public GameObject GameObject { get; }
    public ObjectSource Source { get; }
    public string File => graph.Identities.Paths[Source.AssetGuid];
    public string Path { get; }
    public JsonElement Element { get; }
    public IReadOnlyList<GameObject> Candidates { get; }

    internal SceneNode(AssetGraph graph, GameObject obj, ObjectSource source, string path, JsonElement element,
                       IReadOnlyList<GameObject> candidates,
                       IReadOnlyDictionary<(string, string), GameObject> objects)
    {
        this.graph = graph;
        this.objects = objects;
        GameObject = obj;
        Source = source;
        Path = path;
        Element = element;
        Candidates = candidates;
    }

    /// <summary>Read the declared field and its actual source, including outer placement overrides.</summary>
    public EffectiveValue Resolve(string component, string field) =>
        graph.Resolve(Source.RootGuid, Source.Placements.Length == 0 ? [] : Source.Placements.Split('/'),
                      Source.LocalId, component, field);

    // Access rules and declaration defaults come from the same generated assembly
    // used by Nova.Assets. Serialized field names can alias a single stable ID.
    private static readonly Dictionary<(string Guid, string Id), Field> declarations = Index();

    private static Dictionary<(string, string), Field> Index()
    {
        var result = new Dictionary<(string, string), Field>();
        foreach (var row in Catalog.Fields)
            result.Add((row.Guid.ToString("x16", CultureInfo.InvariantCulture),
                        row.Id.ToString(CultureInfo.InvariantCulture)), row);
        return result;
    }

    private static Field Declaration(string type, string id, string file, string path) =>
        declarations.TryGetValue((type, id), out var row) ? row :
            throw new AssetFault("missing_declaration", file, path);

    private string? Target(FieldValue value, string file, string path) =>
        value.Value.ValueKind == JsonValueKind.Object
            ? graph.Identities.Resolve(value.Value, "Texture", file, path) : null;

    /// <summary>Explain the complete field stack. Arguments are a sparse object for this one component.</summary>
    public SceneValue Evaluate(FieldCatalog catalog, string component, string field,
                               JsonElement arguments = default, string origin = "arguments")
    {
        ArgumentNullException.ThrowIfNull(catalog);
        ArgumentException.ThrowIfNullOrWhiteSpace(origin);
        var asset = Resolve(component, field);
        var row = Declaration(asset.TypeGuid, asset.StableId, asset.File, asset.Path);
        var layers = new List<EffectiveValue>();
        if (row.DefaultText is string text)
        {
            string file = "catalog:" + catalog.Digest;
            string path = $"/types/{asset.TypeGuid}/fields/{asset.StableId}/defaultText";
            var initial = catalog.Override(row.TypeName, row.Name, JsonElement.Parse(text), file, path);
            layers.Add(asset with { File = file, Path = path, Layer = "default", Value = initial.Value,
                                    Runtime = initial.Runtime, Target = Target(initial, file, path) });
        }

        // Resolve each suffix with the graph's own override rules. A value
        // inherited unchanged from a descendant belongs only to its source layer.
        for (int i = asset.Chain.Count - 1; i >= 0; --i)
        {
            string guid = asset.Chain[i];
            var layer = i == 0 ? asset : graph.Resolve(guid, asset.Placements.Skip(i).ToArray(),
                                                        Source.LocalId, component, field);
            if (layer.Layer != "default" && layer.File == graph.Identities.Paths[guid])
                layers.Add(layer with { Chain = asset.Chain, Placements = asset.Placements });
        }
        if (layers.Count == 0) throw new AssetFault("missing_declaration", asset.File, asset.Path);

        // Validate the whole argument object, including siblings, before
        // exposing any result. Prefab permission alone cannot authorize creation.
        var supplied = catalog.Validate(row.TypeName, arguments, origin, "", partial: true);
        foreach (var value in supplied.Values)
        {
            string path = "/" + value.SourceName.Replace("~", "~0").Replace("/", "~1");
            var member = Declaration(value.TypeGuid, value.StableId, origin, path);
            if ((member.Permissions & Access.Create) == 0)
                throw new AssetFault("permission_denied", origin, path);
            string? target = Target(value, origin, path);
            if (value.StableId == asset.StableId)
                layers.Add(asset with { File = origin, Path = path, Layer = "argument", Value = value.Value,
                                        Runtime = value.Runtime, Target = target });
        }
        return new SceneValue(Source, component, row.Type, layers);
    }

    /// <summary>Resolve a local ID in this template occurrence or a nested placement below it.</summary>
    public GameObject Require(string localId, params string[] placements)
    {
        ArgumentNullException.ThrowIfNull(placements);
        string path = Source.Placements;
        foreach (var id in placements)
        {
            if (string.IsNullOrEmpty(id) || id.Contains('/'))
                throw new InvalidOperationException($"Expected a single placement ID at {File}{Path}.");
            path = path.Length == 0 ? id : path + "/" + id;
        }
        if (objects.TryGetValue((path, localId), out var target) && target.IsAlive) return target;
        throw new InvalidOperationException($"Missing instance reference {Source.RootGuid}/{path}/{localId} at {File}{Path}.");
    }
}

/// <summary>Convert a validated graph into a reusable scene or prefab definition, without opening files.</summary>
public static class SceneAssets
{
    public static SceneDefinition Scene(AssetGraph graph, string guid, Action<SceneNode> configure,
                                        Action<SceneNode> bind, Action verify, int maxNodes = 65536,
                                        int maxPlacementDepth = 1024) =>
        new(guid, Build(graph, guid, "Scene", configure, bind, maxNodes, maxPlacementDepth), verify);

    public static Prefab Prefab(AssetGraph graph, string guid, Action<SceneNode> configure,
                                Action<SceneNode> bind, Action verify, int maxNodes = 65536,
                                int maxPlacementDepth = 1024) =>
        new(guid, Build(graph, guid, "Prefab", configure, bind, maxNodes, maxPlacementDepth), verify);

    private sealed record Entry(ObjectSource Source, string Path, JsonElement Element, int Parent, int Depth);

    private static Action<SceneBuilder> Build(AssetGraph graph, string guid, string type, Action<SceneNode> configure,
                                              Action<SceneNode> bind, int maxNodes, int maxPlacementDepth)
    {
        ArgumentNullException.ThrowIfNull(graph);
        ArgumentNullException.ThrowIfNull(configure);
        ArgumentNullException.ThrowIfNull(bind);
        if (maxNodes < 0) throw new ArgumentOutOfRangeException(nameof(maxNodes));
        if (maxPlacementDepth < 0) throw new ArgumentOutOfRangeException(nameof(maxPlacementDepth));
        if (!graph.Assets.TryGetValue(guid, out var root)) throw new AssetFault("missing_root", guid);
        string file = graph.Identities.Paths[guid];
        if (!root.GetProperty("type").ValueEquals(type)) throw new AssetFault("wrong_type", file, "/type");

        // Every occurrence after the root has a placement node, even for an empty template.
        // Check the expanded count before allocating a potentially exponential plan.
        var count = graph.Count(guid);
        if (count.Nodes > Math.Min(maxNodes, Array.MaxLength) || count.Instances - 1 > maxNodes)
            throw new AssetFault("scene_node_limit", file, "/children");
        var plan = new List<Entry>((int)count.Nodes);
        var pending = new Stack<Entry>();
        void Push(JsonElement owner, string asset, string path, string placements, int parent, int depth)
        {
            if (!owner.TryGetProperty("children", out var children)) return;
            var nodes = children.EnumerateArray().ToArray();
            for (int i = nodes.Length - 1; i >= 0; --i)
            {
                var node = nodes[i];
                string id = node.GetProperty("localId").GetString()!;
                string at = path + "/children/" + i.ToString(CultureInfo.InvariantCulture);
                pending.Push(new(new ObjectSource(guid, placements, asset, id), at, node, parent, depth));
            }
        }

        Push(root, guid, "", "", -1, 0);
        while (pending.TryPop(out var entry))
        {
            int index = plan.Count;
            plan.Add(entry);
            var source = entry.Source;
            // The template's roots precede explicit children on that placement.
            // Ordinary parents affect the hierarchy, never the placement address.
            Push(entry.Element, source.AssetGuid, entry.Path, source.Placements, index, entry.Depth);
            if (!entry.Element.TryGetProperty("prefab", out _)) continue;
            string site = entry.Path + "/prefab";
            if (entry.Depth >= maxPlacementDepth)
                throw new AssetFault("placement_depth", graph.Identities.Paths[source.AssetGuid], site);
            string prefab = graph.Targets[(source.AssetGuid, site)];
            string chain = source.Placements.Length == 0 ? source.LocalId : source.Placements + "/" + source.LocalId;
            Push(graph.Assets[prefab], prefab, "", chain, index, entry.Depth + 1);
        }
        return builder => Instantiate(builder, graph, plan, configure, bind);
    }

    private static void Instantiate(SceneBuilder builder, AssetGraph graph, List<Entry> plan,
                                    Action<SceneNode> configure, Action<SceneNode> bind)
    {
        // Neither the lookup nor the objects are shared by two loads of this definition.
        var objects = new Dictionary<(string, string), GameObject>(plan.Count);
        var ordered = new List<GameObject>(plan.Count);
        var candidates = ordered.AsReadOnly();
        var nodes = new List<SceneNode>(plan.Count);
        try
        {
            foreach (var entry in plan)
            {
                var source = entry.Source;
                string name = entry.Element.TryGetProperty("name", out var text) ? text.GetString()! : source.LocalId;
                var obj = builder.Create(name, entry.Parent < 0 ? null : ordered[entry.Parent], source);
                ordered.Add(obj);
                objects.Add((source.Placements, source.LocalId), obj);
                nodes.Add(new(graph, obj, source, entry.Path, entry.Element, candidates, objects));
            }
            foreach (var node in nodes) configure(node);
            foreach (var node in nodes) bind(node);
        }
        finally
        {
            // A retained callback argument must not keep a resolver for the whole instance.
            objects.Clear();
            ordered.Clear();
        }
    }
}
