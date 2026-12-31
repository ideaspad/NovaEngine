#nullable enable

using System;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Nova.Gameplay;

namespace RoomGame;

internal static class AsyncFaults
{
    private static void Check(bool condition, string message)
    {
        if (!condition) throw new InvalidOperationException(message);
    }

    private static void Reject(Action operation)
    {
        try { operation(); }
        catch (InvalidOperationException) { return; }
        throw new InvalidOperationException("Unexpected access to a scene boundary");
    }

    private static void Worker(Action action)
    {
        Exception? failure = null;
        var thread = new Thread(() =>
        {
            try { action(); }
            catch (Exception error) { failure = error; }
        }) { IsBackground = true };
        thread.Start();
        Check(thread.Join(TimeSpan.FromSeconds(10)), "Provider did not return");
        if (failure != null) throw new InvalidOperationException("Provider failed", failure);
    }

    // Deliberately reuse both the asset GUID and the object name across all requests.
    private static SceneDefinition Room(Action<GameObject>? build = null, Action? verify = null) =>
        new("room", builder =>
        {
            var root = builder.Create("cart");
            build?.Invoke(root);
        }, verify ?? (() => { }));

    private sealed class Request
    {
        private readonly TaskCompletionSource<SceneDefinition> provider;
        private readonly SceneDefinition definition;
        private int calls, cancellations, releases, verified;
        internal readonly Task<Scene> Result;
        internal GameObject? Candidate { get; private set; }

        internal Request(World world, LoadSceneMode mode = LoadSceneMode.Single,
                         CancellationToken token = default, Action<GameObject>? build = null,
                         Action? verify = null, Action? release = null, bool asynchronous = false)
        {
            int owner = Environment.CurrentManagedThreadId;
            provider = new(asynchronous ? TaskCreationOptions.RunContinuationsAsynchronously : TaskCreationOptions.None);
            definition = Room(obj =>
            {
                Check(owner == Environment.CurrentManagedThreadId && Candidate == null, "Off-thread or repeated build");
                Candidate = obj;
                build?.Invoke(obj);
            }, () =>
            {
                Check(owner == Environment.CurrentManagedThreadId && ++verified == 1, "Invalid verify dispatch");
                verify?.Invoke();
            });
            Result = world.Scenes.LoadSceneAsync(cancel =>
            {
                ++calls;
                cancel.Register(() => Interlocked.Increment(ref cancellations));
                return provider.Task;
            }, mode, token, returned =>
            {
                Check(ReferenceEquals(returned, definition), "Released another request's definition");
                Interlocked.Increment(ref releases);
                release?.Invoke();
            });
            Check(calls == 1 && !Result.IsCompleted, "Loader did not start exactly once");
        }

        internal void Finish() => provider.SetResult(definition);

        internal void Released()
        {
            Check(SpinWait.SpinUntil(() => Volatile.Read(ref releases) != 0, TimeSpan.FromSeconds(5)) &&
                  Volatile.Read(ref releases) == 1 && calls == 1, "Missing or repeated definition release");
        }

        internal void Cancelled(bool afterVerify = false)
        {
            Check(Result.IsCanceled && Volatile.Read(ref cancellations) == 1, "Missing or repeated cancellation");
            if (afterVerify)
                Check(verified == 1 && Candidate is { IsAlive: false } &&
                      Candidate.Scene!.CancellationToken.IsCancellationRequested, "Abandoned a live private scene");
            else Check(Candidate == null && verified == 0, "Built a cancelled request");
            Released();
        }

        internal Scene Published()
        {
            Check(Result.IsCompletedSuccessfully && verified == 1 && Volatile.Read(ref cancellations) == 0,
                  "Scene did not complete on the owner frame");
            var scene = Result.Result;
            Check(scene.IsLoaded && scene.Objects.Count == 1 && scene.Objects[0] == Candidate &&
                  scene.World.Find(scene.Objects[0].Id) == Candidate, "Wrong result for completed request");
            Released();
            return scene;
        }
    }

    private static void Order(int timing)
    {
        using var world = new World();
        var scenes = world.Scenes;
        Scene original = scenes.LoadScene(Room());
        var old = new Request(world);
        var side = new Request(world, LoadSceneMode.Additive);
        if (timing == 0) Worker(old.Finish); // Ready but not yet committed.
        var latest = new Request(world);
        Check(old.Result.IsCanceled && !side.Result.IsCompleted, "Replacement cancelled the wrong request");
        bool called = false;
        var invalid = scenes.LoadSceneAsync(_ =>
        {
            called = true;
            return Task.FromResult(Room());
        }, cancellationToken: new CancellationToken(true));
        Check(invalid.IsCanceled && !called && !latest.Result.IsCompleted, "Pre-cancelled request displaced a load");

        Worker(latest.Finish);
        if (timing == 1) Worker(old.Finish);
        Check(scenes.Main == original && latest.Candidate == null && !latest.Result.IsCompleted,
              "Background completion published before EndFrame");
        world.EndFrame();
        Scene replacement = latest.Published();
        Check(scenes.Main == replacement && !original.IsLoaded && original.CancellationToken.IsCancellationRequested &&
              !side.Result.IsCompleted, "Main replacement dropped an independent additive request");
        if (timing == 2) Worker(old.Finish);
        Worker(side.Finish);
        world.EndFrame();
        world.EndFrame();
        Check(side.Published() != replacement && scenes.Main == replacement && scenes.Loaded.Count == 2 &&
              world.Count == 2 && scenes.CleanupFailures.Count == 0, "Late load leaked into the new main scene");
        old.Cancelled();
        latest.Released();
    }

    private static void UnloadAndReopen()
    {
        using var world = new World();
        using var preview = new World();
        var scenes = world.Scenes;
        Scene old = scenes.LoadScene(Room());
        Scene other = preview.Scenes.LoadScene(Room());
        var pending = new Request(world);
        var independent = new Request(preview);
        int cancelled = 0;
        using var registration = old.CancellationToken.Register(() => ++cancelled);
        Reject(() => scenes.UnloadScene(other));
        Check(other.IsLoaded && cancelled == 0 && !pending.Result.IsCompleted, "Foreign unload invalidated a scene");
        scenes.UnloadScene(old);
        Check(scenes.Main == null && cancelled == 1 && !old.IsLoaded && pending.Result.IsCanceled,
              "Unload left a request alive");
        Scene reopened = scenes.LoadScene(Room());
        scenes.UnloadScene(old);
        Worker(pending.Finish);
        Worker(independent.Finish);
        world.EndFrame();
        Check(scenes.Main == reopened && reopened.InstanceId != old.InstanceId && cancelled == 1 &&
              world.Count == 1 && !independent.Result.IsCompleted && preview.Scenes.Main == other,
              "An old handle or another world affected reopening");
        preview.EndFrame();
        Check(preview.Scenes.Main == independent.Published(), "Preview lost its own completion");
        pending.Cancelled();
    }

    private static void SynchronousReplacement()
    {
        using var world = new World();
        var scenes = world.Scenes;
        var old = scenes.LoadScene(Room());
        var pending = new Request(world);
        var failure = new Exception("bad synchronous revision");
        try
        {
            scenes.LoadScene(Room(verify: () => throw failure));
            throw new InvalidOperationException("Swallowed synchronous failure");
        }
        catch (Exception error) when (ReferenceEquals(error, failure)) { }
        Check(scenes.Main == old && old.IsLoaded && !pending.Result.IsCompleted,
              "Failed synchronous candidate invalidated a request");
        var next = scenes.LoadScene(Room());
        Check(pending.Result.IsCanceled, "Synchronous commit did not supersede the pending request");
        pending.Finish();
        world.EndFrame();
        pending.Cancelled();
        Check(scenes.Main == next && world.Count == 1, "Old load replaced the committed scene");
    }

    private static void Cancellation()
    {
        using var world = new World();
        var scenes = world.Scenes;
        var original = scenes.LoadScene(Room());
        using var timeout = new CancellationTokenSource();
        var slow = new Request(world, token: timeout.Token, asynchronous: true);
        timeout.CancelAfter(TimeSpan.FromMilliseconds(1));
        Check(SpinWait.SpinUntil(() => slow.Result.IsCanceled, TimeSpan.FromSeconds(5)), "Timeout did not cancel");
        Worker(slow.Finish);
        world.EndFrame();
        slow.Cancelled();

        using var final = new CancellationTokenSource();
        var cancelled = new Request(world, token: final.Token, verify: final.Cancel);
        cancelled.Finish();
        world.EndFrame();
        Check(cancelled.Result.IsCanceled && cancelled.Candidate is { IsAlive: false } &&
              scenes.Main == original && original.IsLoaded && world.Count == 1,
              "Cancellation during final verification published a candidate");
        cancelled.Cancelled(afterVerify: true);
        var retry = new Request(world);
        retry.Finish();
        world.EndFrame();
        Check(scenes.Main == retry.Published() && !original.IsLoaded && scenes.CleanupFailures.Count == 0,
              "Retry after cancellation did not commit");
        slow.Cancelled();
        cancelled.Released();
    }

    private static void DelayedCancellation(bool duringVerify)
    {
        using var world = new World();
        var original = world.Scenes.LoadScene(Room());
        using var caller = new CancellationTokenSource();
        using var entered = new ManualResetEventSlim();
        using var resume = new ManualResetEventSlim();
        var timeout = TimeSpan.FromSeconds(10);
        Task cancellation = Task.CompletedTask;
        void Begin()
        {
            cancellation = Task.Run(caller.Cancel);
            Check(entered.Wait(timeout), "External cancellation did not start");
        }

        var load = new Request(world, token: caller.Token, verify: duringVerify ? Begin : null);
        // Registrations run in reverse order. Hold the newest callback while the
        // token already signals cancellation but the manager has not been notified.
        using var block = caller.Token.Register(() =>
        {
            entered.Set();
            Check(resume.Wait(timeout), "Cancellation waited for the owner");
        });
        load.Finish();
        try
        {
            if (!duringVerify) Begin();
            world.EndFrame();
            Check(load.Result.IsCanceled && world.Scenes.Main == original && world.Count == 1,
                  "Published after the caller cancelled but before its callback ran");
        }
        finally
        {
            resume.Set();
            Check(cancellation.Wait(timeout), "Cancellation did not finish");
        }
        world.EndFrame();
        load.Cancelled(afterVerify: duringVerify);
    }

    private static Exception Fault(Task<Scene> result)
    {
        Check(result.IsFaulted && result.Exception!.InnerExceptions.Count == 1, "Expected one task failure");
        return result.Exception!.InnerException!;
    }

    private sealed class Activation : Behaviour
    {
        internal readonly Exception Error = new("activation");
        internal int Awakes, Updates;
        protected override void Awake()
        {
            ++Awakes;
            throw Error;
        }
        protected override void Update(float dt) => ++Updates;
    }

    private static void Failures()
    {
        using var world = new World();
        var scenes = world.Scenes;
        Scene old = scenes.LoadScene(Room());
        var failure = new Exception("provider or candidate");
        int releases = 0;
        var stale = new Request(world);
        var sync = scenes.LoadSceneAsync(_ => throw failure, release: _ => ++releases);
        var asyncError = scenes.LoadSceneAsync(_ => Task.FromException<SceneDefinition>(failure),
                                               LoadSceneMode.Additive, release: _ => ++releases);
        var stopped = scenes.LoadSceneAsync(_ => Task.FromCanceled<SceneDefinition>(new CancellationToken(true)),
                                            LoadSceneMode.Additive, release: _ => ++releases);
        stale.Finish();
        world.EndFrame();
        Check(ReferenceEquals(Fault(sync), failure) && ReferenceEquals(Fault(asyncError), failure) &&
              stopped.IsCanceled && releases == 0 && scenes.Main == old && old.IsLoaded,
              "Failed provider replaced a live scene");
        stale.Cancelled();
        foreach (bool atVerify in new[] { false, true })
        {
            var load = atVerify ? new Request(world, verify: () => throw failure)
                                : new Request(world, build: _ => throw failure);
            load.Finish();
            world.EndFrame();
            Check(ReferenceEquals(Fault(load.Result), failure) && load.Candidate is { IsAlive: false } &&
                  scenes.Main == old && old.IsLoaded && world.Count == 1, "Failed preparation did not roll back");
            load.Released();
        }

        Activation script = null!;
        var accepted = new Request(world, build: obj => script = obj.AddComponent<Activation>());
        accepted.Finish();
        world.EndFrame();
        Check(Fault(accepted.Result) is LifecycleException { Failures: [var error] } &&
              error.Stage == "Awake" && error.ObjectId == script.GameObject.Id && error.ComponentId == script.Id &&
              ReferenceEquals(error.Error, script.Error) && script.GameObject.Scene == scenes.Main &&
              !old.IsLoaded && script.IsAlive && script.Updates == 0, "Activation error hid a committed scene");
        world.Advance(0.125f);
        world.EndFrame();
        Check(script.Awakes == 1 && script.Updates == 1 && world.Count == 1, "Activation replayed or stalled");
        accepted.Released();
    }

    private static void CleanupAndReentry()
    {
        using var world = new World();
        var scenes = world.Scenes;
        Scene original = scenes.LoadScene(Room());
        var cancellation = new Exception("cancel callback");
        var release = new Exception("release callback");
        int cancellations = 0, releases = 0;
        using var observe = original.CancellationToken.Register(() =>
        {
            Check(!original.IsLoaded && scenes.Main is { IsLoaded: true } next && next != original &&
                  next.Objects.Count == 1 && world.Find(next.Objects[0].Id) == next.Objects[0],
                  "Cancellation callback observed a partial commit");
            Reject(world.EndFrame);
            ++cancellations;
        });
        using var throwing = original.CancellationToken.Register(() => throw cancellation);
        var result = scenes.LoadSceneAsync(_ =>
        {
            Reject(world.EndFrame);
            return Task.FromResult(Room());
        }, release: _ =>
        {
            Reject(world.EndFrame);
            ++releases;
            throw release;
        });
        Check(!result.IsCompleted && scenes.Main == original, "Synchronous provider bypassed EndFrame");
        world.EndFrame();
        world.EndFrame();
        Check(result.IsCompletedSuccessfully && scenes.Main == result.Result &&
              releases == 1 && cancellations == 1 && scenes.CleanupFailures.Count == 2 &&
              scenes.CleanupFailures.Contains(cancellation) && scenes.CleanupFailures.Contains(release),
              "Cleanup error was lost, retried or interrupted publication");

        // Cancellation may occur before the provider has even returned its Task.
        foreach (bool delayed in new[] { false, true })
        {
            using var stop = new CancellationTokenSource();
            var provider = new TaskCompletionSource<SceneDefinition>();
            var room = Room();
            int returns = 0;
            if (!delayed) provider.SetResult(room);
            var cancelled = scenes.LoadSceneAsync(_ =>
            {
                stop.Cancel();
                return provider.Task;
            }, cancellationToken: stop.Token, release: value =>
            {
                Check(value == room, "Returned the wrong cancelled result");
                Interlocked.Increment(ref returns);
            });
            world.EndFrame();
            if (delayed)
            {
                // The owner has removed the cancelled request. Its provider is still outstanding.
                Check(cancelled.IsCanceled && returns == 0, "Returned before the provider completed");
                Worker(() => provider.SetResult(room));
            }
            Check(SpinWait.SpinUntil(() => Volatile.Read(ref returns) > 0, TimeSpan.FromSeconds(5)) &&
                  cancelled.IsCanceled && returns == 1 && scenes.Main == result.Result,
                  "Cancellation during startup leaked a result");
        }
    }

    private static void Close()
    {
        using var world = new World();
        var scenes = world.Scenes;
        Scene original = scenes.LoadScene(Room());
        var lateError = new Exception("late release");
        var ready = new Request(world);
        var late = new Request(world, LoadSceneMode.Additive, release: () => throw lateError, asynchronous: true);
        ready.Finish();
        world.Dispose();
        Check(ready.Result.IsCanceled && late.Result.IsCanceled && scenes.Main == null && scenes.Loaded.Count == 0 &&
              original.CancellationToken.IsCancellationRequested && !original.IsLoaded && world.Count == 0,
              "World shutdown left a load or scene accessible");
        // No more EndFrame calls are possible. Only a provider continuation can return this definition.
        Worker(late.Finish);
        ready.Cancelled();
        late.Cancelled();
        Check(SpinWait.SpinUntil(() => scenes.CleanupFailures.Count > 0, TimeSpan.FromSeconds(5)) &&
              scenes.CleanupFailures is [var error] && ReferenceEquals(error, lateError),
              "Lost or repeated a late release error");
        Reject(() => scenes.LoadSceneAsync(_ => Task.FromResult(Room())));
    }

    public static void Run()
    {
        for (int timing = 0; timing < 3; ++timing) Order(timing);
        UnloadAndReopen();
        SynchronousReplacement();
        Cancellation();
        DelayedCancellation(false);
        DelayedCancellation(true);
        Failures();
        CleanupAndReentry();
        Close();
        Console.WriteLine("AsyncFaults orders=3 cancellation=verified cleanup=drained");
    }
}
