#nullable enable

using System;
using System.Collections.Generic;
using System.Diagnostics.CodeAnalysis;
using System.Threading;
using System.Threading.Tasks;
using Nova.Language;

namespace Nova.Gameplay;

/// <summary>Optional entry point. The application drives simulation and frame boundaries explicitly.</summary>
public abstract class SceneGame2D : Game2D
{
    private bool stopped;
    public World DefaultWorld { get; } = new();

    protected virtual void OnStop(Session session) { }

    public sealed override void Stop(Session session)
    {
        if (stopped) return;
        DefaultWorld.RequireBoundary();
        stopped = true;
        try { OnStop(session); }
        catch (Exception failure)
        {
            try { DefaultWorld.Dispose(); }
            catch (Exception cleanup) { throw new AggregateException(failure, cleanup); }
            throw;
        }
        DefaultWorld.Dispose();
    }
}

/// <summary>Opt in to multiple occurrences of the same concrete component type.</summary>
[AttributeUsage(AttributeTargets.Class, Inherited = false)]
public sealed class AllowMultipleAttribute : Attribute { }

/// <summary>Recorded independently of user exceptions, which may be reused or immutable.</summary>
public readonly record struct CallbackFailure(string Stage, ulong ObjectId, ulong ComponentId, Exception Error);

public sealed class LifecycleException : AggregateException
{
    public IReadOnlyList<CallbackFailure> Failures { get; }

    internal LifecycleException(List<CallbackFailure> failures)
        : base("Lifecycle callback failed.", failures.ConvertAll(item => item.Error))
    {
        Failures = failures.AsReadOnly();
    }
}

public abstract partial class Component
{
    private GameObject? owner;
    private bool removed;
    public GameObject GameObject => owner ?? throw new InvalidOperationException("Unattached component.");
    public bool IsAlive => !removed && owner is { IsAlive: true };
    public Transform Transform => IsAlive ? GameObject.Transform : throw new InvalidOperationException("Stale component.");
    public ulong Id { get; private set; }

    public void Destroy()
    {
        if (!IsAlive) return;
        GameObject.RequireWritable();
        if (!GameObject.Published) throw new InvalidOperationException("Cannot destroy a private candidate.");
        removed = true;
        GameObject.Remove(this);
    }

    internal void Attach(GameObject target, ulong id)
    {
        if (owner != null) throw new InvalidOperationException("Component already attached.");
        owner = target;
        Id = id;
    }
}

public abstract class Behaviour : Component
{
    private bool enabled = true;
    private bool awake, running, started, notified;

    public bool Enabled
    {
        get => enabled;
        set
        {
            if (!IsAlive) throw new InvalidOperationException("Stale behaviour.");
            GameObject.RequireWritable();
            if (enabled == value) return;
            enabled = value;
            Synchronize();
            GameObject.World.Flush();
        }
    }

    protected virtual void Awake() { }
    protected virtual void OnEnable() { }
    protected virtual void Start() { }
    protected virtual void Update(float dt) { }
    protected virtual void OnDisable() { }
    protected virtual void OnDestroy() { }

    internal enum Hook { Awake, OnEnable, Start, Update, OnDisable, OnDestroy }

    internal void Synchronize()
    {
        var world = GameObject.World;
        bool active = IsAlive && GameObject.ActiveInHierarchy;
        if (active && !awake)
        {
            awake = true;
            world.Enqueue(this, Hook.Awake);
        }
        bool next = active && enabled;
        if (running == next) return;
        running = next;
        world.Enqueue(this, next ? Hook.OnEnable : Hook.OnDisable);
    }

    internal void Step(float dt)
    {
        if (!running) return;
        var world = GameObject.World;
        if (!started)
        {
            started = true;
            world.Enqueue(this, Hook.Start);
            world.Flush();
        }
        if (!running) return;
        world.Enqueue(this, Hook.Update, dt);
        world.Flush();
    }

    // An earlier callback can invalidate a queued activation before it is delivered.
    internal void Invoke(Hook phase, float dt)
    {
        switch (phase)
        {
            case Hook.Awake: if (IsAlive) Awake(); break;
            case Hook.OnEnable:
                if (!running || notified) return;
                notified = true;
                OnEnable();
                break;
            case Hook.Start: Start(); break;
            case Hook.Update: Update(dt); break;
            case Hook.OnDisable:
                if (!notified) return;
                notified = false;
                OnDisable();
                break;
            case Hook.OnDestroy: OnDestroy(); break;
        }
    }
}

/// <summary>Local IDs are decimal strings. Only placement IDs contribute to the slash-separated path.</summary>
public sealed record ObjectSource(string RootGuid, string Placements, string AssetGuid, string LocalId);

public enum LoadSceneMode { Single, Additive }

/// <summary>A checked definition can be expanded many times. Verify runs again just before publication.</summary>
public abstract class ObjectDefinition
{
    public string Guid { get; }
    internal Action<SceneBuilder> Build { get; }
    internal Action Verify { get; }

    private protected ObjectDefinition(string guid, Action<SceneBuilder> build, Action verify)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(guid);
        Guid = guid;
        Build = build ?? throw new ArgumentNullException(nameof(build));
        Verify = verify ?? throw new ArgumentNullException(nameof(verify));
    }
}

public sealed class SceneDefinition(string guid, Action<SceneBuilder> build, Action verify)
    : ObjectDefinition(guid, build, verify) { }

public sealed class Prefab(string guid, Action<SceneBuilder> build, Action verify)
    : ObjectDefinition(guid, build, verify) { }

/// <summary>Private construction scope. Parents must precede their children in this expansion.</summary>
public sealed class SceneBuilder
{
    internal Scene Owner { get; }
    internal List<GameObject> Nodes { get; } = new();
    internal List<GameObject> Roots { get; } = new();
    internal bool Open { get; set; } = true;
    internal bool Verifying { get; set; }

    internal SceneBuilder(Scene scene) => Owner = scene;

    public GameObject Create(string name, GameObject? parent = null, ObjectSource? source = null, bool active = true)
        => Owner.World.CreateCandidate(this, name, parent, source, active);
}

/// <summary>One load in one world. Parenting and template identity do not change ownership.</summary>
public sealed partial class Scene
{
    private readonly CancellationTokenSource lifetime = new();

    internal Scene(World world, ulong id, string guid)
    {
        (World, InstanceId, Guid) = (world, id, guid);
        CancellationToken = lifetime.Token;
    }

    public World World { get; }
    public CancellationToken CancellationToken { get; }
    internal void Cancel() => lifetime.Cancel();
    public ulong InstanceId { get; }
    public string Guid { get; }
    // Readers can finish on another thread while the owner is still dispatching
    // cancellations. Publish liveness independently of callback ordering.
    private volatile bool loaded;
    public bool IsLoaded { get => loaded; internal set => loaded = value; }
    /// <summary>Each access allocates a sorted membership snapshot. Capture it once or reuse a list via GetObjects.</summary>
    public IReadOnlyList<GameObject> Objects => World.Owned(this, rootsOnly: false).AsReadOnly();
    public IReadOnlyList<GameObject> Roots => World.Owned(this, rootsOnly: true).AsReadOnly();

    public GameObject Instantiate(Prefab prefab, Action<GameObject>? configure = null)
    {
        var roots = InstantiateAll(prefab, items =>
        {
            if (items.Count != 1) throw new InvalidOperationException("Instantiate requires one root. Use InstantiateAll.");
            configure?.Invoke(items[0]);
        });
        return roots[0];
    }

    public IReadOnlyList<GameObject> InstantiateAll(Prefab prefab, Action<IReadOnlyList<GameObject>>? configure = null)
    {
        ArgumentNullException.ThrowIfNull(prefab);
        World.RequireWrite();
        if (!IsLoaded) throw new InvalidOperationException("The owning scene is not loaded.");
        return World.Expand(this, prefab, configure, null);
    }
}

/// <summary>One request in this world. Completion reports errors from both preparation and activation.</summary>
public sealed class SceneLoadRequest
{
    private volatile Scene? committed;

    internal SceneLoadRequest(ulong id, Task<Scene> completion) => (Id, Completion) = (id, completion);
    /// <summary>Monotonic within one world, independent of the scene instance ID.</summary>
    public ulong Id { get; }
    public Task<Scene> Completion { get; }
    /// <summary>Published before activation. Retained even if a callback fails or the scene is later unloaded.</summary>
    public Scene? CommittedScene => committed;
    internal void Publish(Scene scene) => committed = scene;
}

public sealed class SceneManager
{
    private readonly World world;
    private readonly List<Scene> loaded = new();
    private readonly List<PendingLoad> loads = new();
    private readonly List<(PendingLoad Load, Func<CancellationToken, Task<SceneDefinition>> Loader)> posted = new();
    private readonly List<Exception> cleanupFailures = new();
    private PendingLoad? replacing, postedReplacement;
    private ulong nextId, nextRequestId;
    private ulong mainGeneration;

    internal SceneManager(World world) => this.world = world;
    public Scene? Main { get; private set; }
    /// <summary>At a world boundary, pair this with Main. The last committed
    /// primary instance ID survives unload and ignores additive loads.</summary>
    public ulong MainGeneration
    {
        get { world.RequireBoundary(); return mainGeneration; }
    }

    public IReadOnlyList<Scene> Loaded => loaded.AsReadOnly();
    public IReadOnlyList<Exception> CleanupFailures
    {
        get { lock (cleanupFailures) return cleanupFailures.ToArray(); }
    }

    internal bool InsideProvider { get; private set; }

    private void Guard(Action callback)
    {
        bool local = world.OnOwnerThread;
        bool nested = local && InsideProvider;
        if (local) InsideProvider = true;
        try { callback(); }
        finally { if (local) InsideProvider = nested; }
    }

    private void Cleanup(Action callback)
    {
        try { Guard(callback); }
        catch (Exception error)
        {
            lock (cleanupFailures)
            {
                if (error is AggregateException aggregate) cleanupFailures.AddRange(aggregate.Flatten().InnerExceptions);
                else cleanupFailures.Add(error);
            }
        }
    }

    // The creating thread owns the pending list and commits. Cancellation can
    // race a provider on another thread, including during the final Verify.
    private sealed class PendingLoad(SceneManager manager, LoadSceneMode mode, CancellationToken caller,
                                     Action<SceneDefinition>? release)
    {
        private const int Waiting = 0, Canceled = 1, Claimed = 2;
        private readonly Scene? original = manager.Main;
        private readonly CancellationTokenSource stop = new();
        private readonly TaskCompletionSource<Scene> result = new(TaskCreationOptions.RunContinuationsAsynchronously);
        private Task<SceneDefinition>? source;
        private CancellationTokenRegistration external;
        private int state, observing;
        internal bool Primary => mode == LoadSceneMode.Single;
        internal SceneLoadRequest? Receipt { get; private set; }
        internal Task<Scene> Result => result.Task;

        internal SceneLoadRequest Post(ulong id) => Receipt = new(id, Result);
        internal void Register() => external = caller.Register(Cancel);

        internal bool CanStart()
        {
            // An earlier token callback may be blocking ours. An already cancelled
            // post must not displace a running provider when the queue drains.
            if (caller.IsCancellationRequested) Cancel();
            return Volatile.Read(ref state) == Waiting;
        }

        internal void Start(Func<CancellationToken, Task<SceneDefinition>> loader)
        {
            if (!CanStart()) return;
            Task<SceneDefinition>? work = null;
            try
            {
                manager.Guard(() => work = loader(stop.Token));
                if (work == null) throw new InvalidOperationException("Loader returned no task.");
            }
            catch (Exception error)
            {
                Fail(error);
                return;
            }
            // Pair publication with Cancel's state exchange. Neither side may
            // miss the other when startup races cancellation on another CPU.
            Interlocked.Exchange(ref source, work);
            if (Volatile.Read(ref state) == Canceled) ObserveLate(work);
        }

        internal void Cancel()
        {
            if (Interlocked.CompareExchange(ref state, Canceled, Waiting) != Waiting) return;
            manager.Cleanup(stop.Cancel);
            result.TrySetCanceled(stop.Token);
            if (Volatile.Read(ref source) is { } work) ObserveLate(work);
        }

        // Either the owner consumes the result, or a late continuation releases
        // it. A canceled request must drain even if the world never ticks again.
        private void ObserveLate(Task<SceneDefinition> work)
        {
            if (Interlocked.Exchange(ref observing, 1) != 0) return;
            _ = work.ContinueWith(Return, CancellationToken.None, TaskContinuationOptions.ExecuteSynchronously,
                                  TaskScheduler.Default);
        }

        private void Return(Task<SceneDefinition> work)
        {
            if (work.IsCompletedSuccessfully)
            {
                if (release != null && work.Result is { } definition) manager.Cleanup(() => release(definition));
            }
            else _ = work.Exception;
        }

        private void Fail(Exception error)
        {
            if (Interlocked.CompareExchange(ref state, Claimed, Waiting) == Canceled) return;
            if (error is OperationCanceledException cancel) result.TrySetCanceled(cancel.CancellationToken);
            else result.TrySetException(error);
        }

        private void Claim()
        {
            if (caller.IsCancellationRequested ||
                (mode == LoadSceneMode.Single && (manager.replacing != this || manager.Main != original)))
                Cancel();
            if (Interlocked.CompareExchange(ref state, Claimed, Waiting) != Waiting)
                throw new OperationCanceledException(stop.Token);
        }

        internal void Poll()
        {
            // A different callback may still be running ahead of ours on the caller's token.
            if (caller.IsCancellationRequested) Cancel();
            if (source is not { IsCompleted: true } work || Interlocked.Exchange(ref observing, 1) != 0) return;
            try
            {
                if (Volatile.Read(ref state) == Canceled) return;
                var definition = work.GetAwaiter().GetResult();
                var scene = manager.Install(definition, mode, null, Claim, Receipt);
                result.TrySetResult(scene);
            }
            catch (Exception error) { Fail(error); }
            finally { Return(work); }
        }

        internal void Forget() => external.Unregister();
    }

    /// <summary>The provider can finish on any thread. Only EndFrame installs the result.</summary>
    public Task<Scene> LoadSceneAsync(Func<CancellationToken, Task<SceneDefinition>> loader,
                                      LoadSceneMode mode = LoadSceneMode.Single,
                                      CancellationToken cancellationToken = default,
                                      Action<SceneDefinition>? release = null)
    {
        ArgumentNullException.ThrowIfNull(loader);
        Validate(mode);
        if (cancellationToken.IsCancellationRequested) return Task.FromCanceled<Scene>(cancellationToken);
        var request = new PendingLoad(this, mode, cancellationToken, release);
        request.Register();
        StartLoad(request, loader);
        return request.Result;
    }

    /// <summary>Post from Update or a world boundary. A successful Advance starts providers after
    /// traversal. EndFrame also starts queued requests in paused frames and alone publishes results.</summary>
    public SceneLoadRequest RequestLoadScene(Func<CancellationToken, Task<SceneDefinition>> loader,
                                             LoadSceneMode mode = LoadSceneMode.Single,
                                             CancellationToken cancellationToken = default,
                                             Action<SceneDefinition>? release = null)
    {
        ArgumentNullException.ThrowIfNull(loader);
        Validate(mode, allowUpdate: true);
        ulong id = checked(++nextRequestId);
        if (cancellationToken.IsCancellationRequested)
            return new(id, Task.FromCanceled<Scene>(cancellationToken));
        var request = new PendingLoad(this, mode, cancellationToken, release);
        var receipt = request.Post(id);
        request.Register();
        posted.Add((request, loader));
        if (request.Primary)
        {
            // Supersede queued work now. A running provider's cancellation callbacks
            // must wait until the entire Update traversal has finished.
            postedReplacement?.Cancel();
            postedReplacement = request;
        }
        return receipt;
    }

    private void StartLoad(PendingLoad request, Func<CancellationToken, Task<SceneDefinition>> loader)
    {
        if (!request.CanStart())
        {
            request.Forget();
            return;
        }
        if (request.Primary)
        {
            // A direct boundary load can supersede work queued since the last frame.
            if (request != postedReplacement) postedReplacement?.Cancel();
            replacing?.Cancel();
            replacing = request;
        }
        loads.Add(request);
        request.Start(loader);
    }

    internal void DrainPosted(bool cancel = false)
    {
        if (posted.Count == 0) return;
        foreach (var (request, loader) in posted)
        {
            if (cancel)
            {
                request.Cancel();
                request.Forget();
            }
            else StartLoad(request, loader);
        }
        posted.Clear();
        postedReplacement = null;
    }

    internal void Poll()
    {
        DrainPosted();
        for (int i = 0; i < loads.Count;)
        {
            var load = loads[i];
            load.Poll();
            if (load.Result.IsCompleted)
            {
                load.Forget();
                if (replacing == load) replacing = null;
                loads.RemoveAt(i);
            }
            else ++i;
        }
    }

    private void Validate(LoadSceneMode mode, bool allowUpdate = false)
    {
        if (mode is not (LoadSceneMode.Single or LoadSceneMode.Additive))
            throw new ArgumentOutOfRangeException(nameof(mode));
        world.RequireBoundary(allowUpdate);
    }

    public Scene LoadScene(SceneDefinition definition, LoadSceneMode mode = LoadSceneMode.Single,
                           Action<IReadOnlyList<GameObject>>? configure = null)
    {
        Validate(mode);
        return Install(definition, mode, configure, null);
    }

    private Scene Install(SceneDefinition definition, LoadSceneMode mode, Action<IReadOnlyList<GameObject>>? configure,
                          Action? claim, SceneLoadRequest? request = null)
    {
        ArgumentNullException.ThrowIfNull(definition);
        var scene = new Scene(world, checked(++nextId), definition.Guid);
        loaded.EnsureCapacity(checked(loaded.Count + 1));
        try { world.Expand(scene, definition, configure, mode, claim, request); }
        catch
        {
            if (!scene.IsLoaded) Cleanup(scene.Cancel);
            throw;
        }
        return scene;
    }

    private void Remove(Scene scene)
    {
        world.RetireGroup(world.Owned(scene, rootsOnly: false));
        scene.IsLoaded = false;
        loaded.Remove(scene);
        if (Main == scene) Main = null;
    }

    /// <summary>Change only this object's unload owner. Null keeps it in the world until destruction
    /// or disposal. Parent, children, placement source and activation are unchanged.</summary>
    public void MoveGameObjectToScene(GameObject item, Scene? target)
    {
        ArgumentNullException.ThrowIfNull(item);
        world.RequireBoundary();
        if (item.World != world || !item.Published || !item.IsAlive)
            throw new InvalidOperationException("The object must be live in this world.");
        if (target != null && (target.World != world || !target.IsLoaded))
            throw new InvalidOperationException("The target scene must be loaded in this world.");
        item.Scene = target;
    }

    public void UnloadScene(Scene scene)
    {
        ArgumentNullException.ThrowIfNull(scene);
        world.RequireBoundary();
        if (scene.World != world) throw new InvalidOperationException("Scene belongs to a different world.");
        if (!scene.IsLoaded) return;
        bool primary = Main == scene;
        Remove(scene);
        Retired(scene, primary);
        world.Flush();
    }

    internal Scene? Commit(Scene scene, LoadSceneMode mode)
    {
        Scene? previous = null;
        if (mode == LoadSceneMode.Single)
        {
            previous = Main;
            if (previous != null) Remove(previous);
            Main = scene;
            mainGeneration = scene.InstanceId;
        }
        loaded.Add(scene);
        return previous;
    }

    // Cancellation callbacks can inspect the world. Do not invoke them until
    // the whole replacement is published and every old object is invalid.
    internal void Retired(Scene? previous, bool primary)
    {
        if (primary)
        {
            postedReplacement?.Cancel();
            replacing?.Cancel();
            replacing = null;
        }
        if (previous != null) Cleanup(previous.Cancel);
    }

    internal void Close()
    {
        var remaining = loaded.ToArray();
        foreach (var scene in remaining) scene.IsLoaded = false;
        loaded.Clear();
        Main = null;
        replacing = null;
        DrainPosted(cancel: true);
        foreach (var request in loads)
        {
            request.Cancel();
            request.Forget();
        }
        loads.Clear();
        foreach (var scene in remaining) Cleanup(scene.Cancel);
    }
}

public sealed partial class GameObject
{
    private readonly List<Component> components = new();
    private ulong nextComponent;
    internal bool Published { get; private set; }
    public World World { get; }
    public Scene? Scene { get; internal set; }
    public ObjectSource? Source { get; internal init; }
    public Transform Transform { get; }
    public string Name { get; }
    public ulong Id { get; }
    public bool IsAlive { get; internal set; } = true;
    public bool ActiveSelf { get; private set; }
    public bool ActiveInHierarchy { get; private set; }

    internal GameObject(World world, ulong id, string name, bool active)
    {
        World = world;
        Id = id;
        Name = name;
        ActiveSelf = active;
        Transform = new Transform(this);
    }

    internal void RequireWritable()
    {
        World.RequireWrite(this);
        if (!IsAlive) throw new InvalidOperationException($"Object {Id} is no longer alive.");
    }

    public T AddComponent<T>() where T : Component, new()
    {
        RequireWritable();
        if (!typeof(T).IsDefined(typeof(AllowMultipleAttribute), false))
            foreach (var component in components)
                if (component.GetType() == typeof(T))
                    throw new InvalidOperationException($"Duplicate {typeof(T)} on {Id}.");
        var value = World.Construct<T>();
        value.Attach(this, checked(++nextComponent));
        components.Add(value);
        if (Published && value is Behaviour script)
        {
            World.Register(script);
            script.Synchronize();
            World.Flush();
        }
        return value;
    }

    public T[] GetComponents<T>() where T : Component
    {
        if (!IsAlive) return Array.Empty<T>();
        List<T> matches = new();
        foreach (var component in components)
            if (component is T match) matches.Add(match);
        return matches.ToArray();
    }

    public T? GetComponent<T>() where T : Component
    {
        if (!IsAlive) return null;
        T? found = null;
        foreach (var component in components)
        {
            if (component is not T match) continue;
            if (found != null)
            {
                var ids = Array.ConvertAll(GetComponents<T>(), item => item.Id);
                throw new InvalidOperationException($"Ambiguous {typeof(T)} on {Id}: {string.Join(", ", ids)}.");
            }
            found = match;
        }
        return found;
    }

    public bool TryGetComponent<T>([NotNullWhen(true)] out T? result) where T : Component =>
        (result = GetComponent<T>()) != null;

    public T GetRequiredComponent<T>() where T : Component =>
        GetComponent<T>() ?? throw new InvalidOperationException($"Missing {typeof(T)} on {Id} ({Name}).");

    public void SetActive(bool active)
    {
        RequireWritable();
        if (ActiveSelf == active) return;
        ActiveSelf = active;
        RefreshHierarchy();
    }

    public void Destroy()
    {
        if (!IsAlive) return;
        RequireWritable();
        if (!Published) throw new InvalidOperationException("Cannot destroy a private candidate.");
        World.Retire(this);
        World.Flush();
    }

    internal void Publish()
    {
        Published = true;
        foreach (var component in components)
            if (component is Behaviour script) World.Register(script);
        RefreshActivity();
    }

    internal void Remove(Component target)
    {
        // User-defined equality must never retire an equal-valued sibling.
        for (int i = 0; i < components.Count; ++i)
            if (ReferenceEquals(components[i], target))
            {
                components.RemoveAt(i);
                break;
            }
        if (target is Behaviour script)
        {
            World.RetireScript(script);
            World.Flush();
        }
    }

    internal void RefreshHierarchy()
    {
        World.Refresh(this);
        World.Flush();
    }

    internal bool RefreshActivity()
    {
        bool active = IsAlive && Published && ActiveSelf && (Transform.Parent?.GameObject.ActiveInHierarchy ?? true);
        if (active == ActiveInHierarchy) return false;
        ActiveInHierarchy = active;
        foreach (var component in components)
            if (component is Behaviour script) script.Synchronize();
        return true;
    }

    internal void MarkRetired()
    {
        IsAlive = false;
        ActiveInHierarchy = false;
        Transform.Detach();
        foreach (var component in components)
            if (component is Behaviour script) World.RetireScript(script);
    }
}

/// <summary>One owner thread per world. A game may hold several independent worlds.</summary>
public sealed partial class World : IDisposable
{
    private readonly int owner = Environment.CurrentManagedThreadId;
    private readonly Dictionary<ulong, GameObject> live = new();
    private readonly Queue<GameObject> pending = new();
    private readonly List<Behaviour> retired = new();
    private readonly List<Behaviour> scripts = new();
    private readonly Queue<(Behaviour Script, Behaviour.Hook Phase, float Dt)> callbacks = new();
    private GameObject? candidate;
    private SceneBuilder? preparing;
    private Behaviour.Hook? dispatching;
    private bool constructing, disposed;
    private ulong nextId;

    public World() => Scenes = new SceneManager(this);
    public SceneManager Scenes { get; }
    internal bool OnOwnerThread => owner == Environment.CurrentManagedThreadId;
    public int Count => live.Count;
    public GameObject? Find(ulong id) => live.GetValueOrDefault(id);

    private void RequireOwner()
    {
        if (!OnOwnerThread)
            throw new InvalidOperationException("World mutation requires the owning thread.");
        if (disposed) throw new ObjectDisposedException(nameof(World));
        if (Scenes.InsideProvider)
            throw new InvalidOperationException("A provider or cleanup callback cannot mutate its world.");
        if (constructing)
            throw new InvalidOperationException("A component constructor cannot mutate its world.");
    }

    internal void RequireWrite(GameObject? target = null)
    {
        RequireOwner();
        if (preparing != null && (preparing.Verifying || target == null || target.Published ||
                                  target.Scene != preparing.Owner))
            throw new InvalidOperationException("Only candidates in this expansion can change before verification.");
        if (candidate != null && candidate != target)
            throw new InvalidOperationException("Only the private candidate can change during configuration.");
    }

    internal void RequireBoundary(bool allowUpdate = false)
    {
        RequireWrite();
        if (dispatching is { } phase && !(allowUpdate && phase == Behaviour.Hook.Update))
            throw new InvalidOperationException("Cannot reenter a world boundary from a callback.");
    }

    /// <summary>Configure privately, then publish and activate. A rejected candidate never receives callbacks.</summary>
    public GameObject Create(string name, Action<GameObject>? configure = null, bool active = true)
    {
        RequireWrite();
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        var obj = new GameObject(this, checked(++nextId), name, active);
        candidate = obj;
        try { configure?.Invoke(obj); }
        catch
        {
            obj.IsAlive = false;
            throw;
        }
        finally { candidate = null; }
        live.Add(obj.Id, obj);
        obj.Publish();
        Flush();
        return obj;
    }

    internal GameObject CreateCandidate(SceneBuilder builder, string name, GameObject? parent,
                                        ObjectSource? source, bool active)
    {
        RequireOwner();
        if (preparing != builder || !builder.Open)
            throw new InvalidOperationException("The construction scope is closed.");
        ArgumentException.ThrowIfNullOrWhiteSpace(name);
        if (parent != null && (!parent.IsAlive || parent.Published || parent.Scene != builder.Owner))
            throw new InvalidOperationException("Parent must be a live candidate from this expansion.");
        var obj = new GameObject(this, checked(++nextId), name, active) { Scene = builder.Owner, Source = source };
        builder.Nodes.Add(obj);
        if (parent == null) builder.Roots.Add(obj);
        else obj.Transform.AttachCandidate(parent.Transform);
        return obj;
    }

    internal List<GameObject> Owned(Scene ownerScene, bool rootsOnly, List<GameObject>? destination = null)
    {
        var items = destination ?? new List<GameObject>();
        items.Clear();
        foreach (var obj in live.Values)
            if (obj.Scene == ownerScene && (!rootsOnly || obj.Transform.Parent?.GameObject.Scene != ownerScene))
                items.Add(obj);
        items.Sort(static (a, b) => a.Id.CompareTo(b.Id));
        return items;
    }

    internal IReadOnlyList<GameObject> Expand(Scene scene, ObjectDefinition definition,
                                              Action<IReadOnlyList<GameObject>>? configure, LoadSceneMode? mode,
                                              Action? claim = null, SceneLoadRequest? request = null)
    {
        var batch = new SceneBuilder(scene);
        var roots = batch.Roots.AsReadOnly();
        preparing = batch;
        try
        {
            definition.Build(batch);
            batch.Open = false;
            configure?.Invoke(roots);
            live.EnsureCapacity(checked(live.Count + batch.Nodes.Count));
            batch.Verifying = true;
            definition.Verify();
            claim?.Invoke();
        }
        catch
        {
            // No callbacks, live entries or ownership changes until the whole batch is ready.
            for (int i = batch.Nodes.Count - 1; i >= 0; --i)
            {
                var obj = batch.Nodes[i];
                obj.IsAlive = false;
                obj.Transform.Detach();
            }
            throw;
        }
        finally { preparing = null; }

        var previous = mode.HasValue ? Scenes.Commit(scene, mode.Value) : null;
        foreach (var obj in batch.Nodes)
        {
            live.Add(obj.Id, obj);
            obj.Publish();
        }
        if (mode.HasValue)
        {
            scene.IsLoaded = true;
            request?.Publish(scene);
            Scenes.Retired(previous, mode == LoadSceneMode.Single);
        }
        Flush();
        return roots;
    }

    // Keep the uniqueness check and attachment atomic even if the constructor
    // can reach this world via another user object.
    internal T Construct<T>() where T : Component, new()
    {
        constructing = true;
        try { return new T(); }
        finally { constructing = false; }
    }

    internal void Register(Behaviour script) => scripts.Add(script);

    // No user callback runs until the entire subtree has its new state.
    internal void Refresh(GameObject root)
    {
        pending.Enqueue(root);
        while (pending.TryDequeue(out var obj))
        {
            if (!obj.RefreshActivity()) continue;
            foreach (var child in obj.Transform.Children) pending.Enqueue(child.GameObject);
        }
    }

    internal void RetireScript(Behaviour script)
    {
        retired.Add(script);
        script.Synchronize();
    }

    internal void Retire(GameObject root)
    {
        var group = new List<GameObject> { root };
        for (int i = 0; i < group.Count; ++i)
            foreach (var child in group[i].Transform.Children)
                if (child.GameObject.Scene == root.Scene) group.Add(child.GameObject);
        RetireGroup(group);
    }

    internal void RetireGroup(List<GameObject> group)
    {
        // A whole-scene replacement can also retire objects below a surviving branch.
        // Collect the cuts first. Detaching to the root copies an already checked
        // world matrix exactly and requires neither an inverse nor a new allocation.
        var survivors = new List<GameObject>();
        foreach (var obj in group)
            foreach (var child in obj.Transform.Children)
                if (child.GameObject.Scene != obj.Scene) survivors.Add(child.GameObject);
        foreach (var obj in survivors) obj.Transform.Detach();
        foreach (var obj in group)
        {
            live.Remove(obj.Id);
            obj.MarkRetired();
        }
        foreach (var obj in survivors) Refresh(obj);
    }

    internal void Enqueue(Behaviour script, Behaviour.Hook phase, float dt = 0) =>
        callbacks.Enqueue((script, phase, dt));

    // Capture errors without retrying the callback or dropping later cleanup.
    internal void Flush(bool commit = false)
    {
        if (dispatching.HasValue || (callbacks.Count == 0 && (!commit || retired.Count == 0))) return;
        List<CallbackFailure>? errors = null;
        try
        {
            do
            {
                if (commit && retired.Count > 0)
                {
                    foreach (var script in retired) Enqueue(script, Behaviour.Hook.OnDestroy);
                    retired.Clear();
                }
                while (callbacks.TryDequeue(out var call))
                {
                    dispatching = call.Phase;
                    try { call.Script.Invoke(call.Phase, call.Dt); }
                    catch (Exception error)
                    {
                        var script = call.Script;
                        (errors ??= new()).Add(new(call.Phase.ToString(), script.GameObject.Id, script.Id, error));
                    }
                }
            } while (commit && retired.Count > 0);
            if (commit) scripts.RemoveAll(static script => !script.IsAlive);
        }
        finally { dispatching = null; }
        if (errors != null) throw new LifecycleException(errors);
    }

    /// <summary>Advance once. New components wait for the next step. A failed
    /// traversal cancels unstarted scene requests before returning the error.</summary>
    public void Advance(float dt)
    {
        RequireBoundary();
        if (!float.IsFinite(dt) || dt < 0) throw new ArgumentOutOfRangeException(nameof(dt));
        int count = scripts.Count;
        try
        {
            for (int index = 0; index < count; ++index) scripts[index].Step(dt);
        }
        catch
        {
            Scenes.DrainPosted(cancel: true);
            throw;
        }
        Scenes.DrainPosted();
    }

    /// <summary>Commit pending removals even in paused frames.</summary>
    public void EndFrame()
    {
        RequireBoundary();
        Scenes.Poll();
        Flush(commit: true);
    }

    public void Dispose()
    {
        if (disposed) return;
        RequireBoundary();
        disposed = true;
        foreach (var obj in live.Values) obj.MarkRetired();
        live.Clear();
        Scenes.Close();
        Flush(commit: true);
    }
}
