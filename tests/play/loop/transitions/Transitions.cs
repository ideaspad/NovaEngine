#nullable enable

using System;
using System.Diagnostics.CodeAnalysis;
using System.Threading;
using System.Threading.Tasks;
using Nova.Gameplay;

internal static partial class Transitions
{
    private static readonly TimeSpan Limit = TimeSpan.FromSeconds(10);

    private static void Check([DoesNotReturnIf(false)] bool ok, string detail)
    {
        if (!ok) throw new InvalidOperationException(detail);
    }

    private static T Reject<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T error) { return error; }
        throw new InvalidOperationException($"Expected {typeof(T).Name}");
    }

    private sealed class Hook : Behaviour
    {
        public Action? OnStep, OnAwake;
        public int Awakes, Steps, Destroys;
        protected override void Awake() { ++Awakes; OnAwake?.Invoke(); }
        protected override void Update(float dt) { ++Steps; OnStep?.Invoke(); }
        protected override void OnDestroy() => ++Destroys;
    }

    private static SceneDefinition Room(Action<GameObject>? prepare = null, Action? verify = null) =>
        new("room", batch => prepare?.Invoke(batch.Create("item")), verify ?? (() => { }));

    private static Task<SceneDefinition> Ready(CancellationToken _) => Task.FromResult(Room());

    private static void DirectAndAborted()
    {
        using var world = new World();
        var first = world.Create("first").AddComponent<Hook>();
        var later = world.Create("later").AddComponent<Hook>();
        int reads = 0;
        Task<SceneDefinition> Read(CancellationToken token) { ++reads; return Ready(token); }
        first.OnStep = () => world.Scenes.LoadSceneAsync(Read);
        var error = Reject<LifecycleException>(() => world.Advance(0.01f));
        Check(error.Failures is [{ Stage: "Update", Error: InvalidOperationException }] &&
              reads == 0 && later.Steps == 0, "E3 direct load semantics changed");
        SceneLoadRequest? aborted = null;
        first.OnStep = () => aborted = world.Scenes.RequestLoadScene(Read);
        later.OnStep = () => throw new FormatException("bad simulation input");
        Reject<LifecycleException>(() => world.Advance(0.01f));
        world.EndFrame();
        Check(aborted is { Completion.IsCanceled: true, CommittedScene: null } &&
              reads == 0 && world.Scenes.Loaded.Count == 0, "Aborted traversal started a provider");
        Console.WriteLine("E3 Update/InvalidOperationException provider=0 later=0 aborted=cancelled");
    }

    private static void Transition(bool delayed)
    {
        using var world = new World();
        var scenes = world.Scenes;
        using var caller = new CancellationTokenSource();
        int owner = Environment.CurrentManagedThreadId;
        int reads = 0, released = 0;
        var source = new TaskCompletionSource<SceneDefinition>(TaskCreationOptions.RunContinuationsAsynchronously);
        Hook first = null!, flight = null!;
        var original = scenes.LoadScene(Room(obj => first = obj.AddComponent<Hook>()));
        var later = world.Create("later").AddComponent<Hook>();
        SceneLoadRequest request = null!;
        var next = Room(obj =>
        {
            Check(Environment.CurrentManagedThreadId == owner && scenes.Main == original &&
                  request.CommittedScene == null, "Candidate exposed before commit");
            flight = obj.AddComponent<Hook>();
            flight.OnAwake = () =>
            {
                Check(request.CommittedScene == obj.Scene && scenes.Main == obj.Scene &&
                      !original.IsLoaded && !request.Completion.IsCompleted, "Publication not visible in Awake");
                Reject<InvalidOperationException>(() => scenes.RequestLoadScene(Ready));
                caller.Cancel();
            };
        });
        first.OnStep = () => request = scenes.RequestLoadScene(token =>
        {
            ++reads;
            Check(Environment.CurrentManagedThreadId == owner && later.Steps == 1, "Early or off-thread read");
            Reject<InvalidOperationException>(() => scenes.RequestLoadScene(Ready));
            return delayed ? source.Task : Task.FromResult(next);
        }, cancellationToken: caller.Token, release: definition =>
        {
            Check(definition == next, "Wrong definition returned");
            ++released;
        });
        later.OnStep = () => Check(reads == 0 && request.Id != 0 && !request.Completion.IsCompleted,
                                   "Provider started inside traversal");
        world.Advance(0.01f);
        Check(reads == 1 && later.Steps == 1 && first.Steps == 1 && flight == null &&
              scenes.Main == original && !request.Completion.IsCompleted, "Advance published a candidate");
        if (delayed)
        {
            world.EndFrame();
            Check(Task.Run(() => source.SetResult(next)).Wait(Limit), "Delivery timed out");
            Check(flight == null && scenes.Main == original, "Worker committed a scene");
        }
        // Paused simulation. Complete the transition, removals and activation without a second Advance.
        world.EndFrame();
        Check(request.Completion.IsCompletedSuccessfully && request.CommittedScene == scenes.Main &&
              request.Completion.Result == scenes.Main && scenes.MainGeneration == scenes.Main!.InstanceId &&
              flight is { Awakes: 1, Steps: 0 } && caller.IsCancellationRequested && released == 1 &&
              first.Destroys == 1 && !first.IsAlive && later.Steps == 1, "Commit, activation or retirement failed");
        var back = scenes.RequestLoadScene(Ready);
        world.EndFrame();
        Check(back.Id > request.Id && back.Completion.IsCompletedSuccessfully &&
              back.CommittedScene == scenes.Main && back.CommittedScene!.Guid == original.Guid &&
              scenes.MainGeneration > request.CommittedScene!.InstanceId &&
              request.CommittedScene.InstanceId > original.InstanceId && !request.CommittedScene.IsLoaded &&
              released == 1 && scenes.CleanupFailures.Count == 0, "Stale request affected a reopened scene");
        Console.WriteLine($"delayed={delayed} requests={request.Id},{back.Id} instances={original.InstanceId}," +
                          $"{request.CommittedScene.InstanceId},{scenes.MainGeneration} release={released}");
    }

    private static void Faults()
    {
        using var world = new World();
        var scenes = world.Scenes;
        Hook old = null!, candidate = null!;
        var original = scenes.LoadScene(Room(obj => old = obj.AddComponent<Hook>()));
        var missing = scenes.RequestLoadScene(_ => Task.FromResult<SceneDefinition>(null!));
        world.EndFrame();
        Check(missing.CommittedScene == null && missing.Completion.Exception?.InnerException is ArgumentNullException &&
              original.IsLoaded, "Missing definition replaced the original");
        var failure = new FormatException("revision");
        int returned = 0;
        var bad = scenes.RequestLoadScene(_ => Task.FromResult(Room(obj => candidate = obj.AddComponent<Hook>(),
            () => throw failure)), release: _ => ++returned);
        world.EndFrame();
        Check(bad.CommittedScene == null && bad.Completion.Exception?.InnerException == failure && returned == 1 &&
              candidate is { Awakes: 0, Destroys: 0, IsAlive: false } && scenes.Main == original &&
              candidate.GameObject.Scene!.CancellationToken.IsCancellationRequested, "Verify leaked a candidate");
        world.Advance(0.01f);
        Check(old.Steps == 1, "Original was not playable after failure");
        var fault = scenes.RequestLoadScene(_ => Task.FromResult(Room(obj =>
        {
            candidate = obj.AddComponent<Hook>();
            candidate.OnAwake = () => throw failure;
        })), release: _ => ++returned);
        world.EndFrame();
        world.EndFrame();
        Check(fault.Completion.Exception?.InnerException is LifecycleException { Failures: [var error] } &&
              error.Stage == "Awake" && error.Error == failure && candidate.Awakes == 1 &&
              fault.CommittedScene == scenes.Main && fault.CommittedScene == candidate.GameObject.Scene &&
              !original.IsLoaded && !old.IsAlive && old.Destroys == 1 && returned == 2, "Activation lost its commit");
        var recovery = scenes.RequestLoadScene(Ready);
        world.EndFrame();
        Check(recovery.Completion.IsCompletedSuccessfully && recovery.CommittedScene == scenes.Main &&
              candidate.Awakes == 1 && candidate.Destroys == 1 && returned == 2, "Automatic replay or bad recovery");
        Console.WriteLine("missing=uncommitted verify=uncommitted awake=committed effects=1 recovery=explicit");
    }

    public static void Main()
    {
        RoomGame.AsyncFaults.Run();
        DirectAndAborted();
        Transition(false);
        Transition(true);
        Faults();
        Ordering();
        BlockedCancellation(false);
        BlockedCancellation(true);
        Shutdown();
        Race();
        Ownership();
    }
}
