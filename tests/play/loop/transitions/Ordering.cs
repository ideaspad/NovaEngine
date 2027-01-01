#nullable enable

using System;
using System.Threading;
using System.Threading.Tasks;
using Nova.Gameplay;

internal static partial class Transitions
{
    private static void Ordering()
    {
        using var world = new World();
        var scenes = world.Scenes;
        var original = scenes.LoadScene(Room());
        var slow = new TaskCompletionSource<SceneDefinition>();
        int started = 0, cancelled = 0, released = 0;
        var active = scenes.RequestLoadScene(token =>
        {
            token.Register(() => ++cancelled);
            return slow.Task;
        }, release: _ => ++released);
        world.Advance(0);
        slow.SetResult(Room());
        SceneLoadRequest stale = null!, side = null!, latest = null!;
        var post = world.Create("post").AddComponent<Hook>();
        var witness = world.Create("witness").AddComponent<Hook>();
        post.OnStep = () =>
        {
            stale = scenes.RequestLoadScene(token => { ++started; return Ready(token); });
            latest = scenes.RequestLoadScene(Ready);
            side = scenes.RequestLoadScene(Ready, LoadSceneMode.Additive);
            var invalid = scenes.RequestLoadScene(Ready, cancellationToken: new CancellationToken(true));
            Check(invalid.Completion.IsCanceled && !latest.Completion.IsCompleted, "Invalid request superseded a load");
            Reject<ArgumentOutOfRangeException>(() => scenes.RequestLoadScene(Ready, (LoadSceneMode)999));
        };
        witness.OnStep = () => Check(cancelled == 0 && released == 0 && !active.Completion.IsCompleted,
                                     "Provider callback reentered Update");
        world.Advance(0.01f);
        Check(active.Completion.IsCanceled && stale.Completion.IsCanceled && cancelled == 1 && released == 1 &&
              started == 0 && scenes.Main == original && !latest.Completion.IsCompleted &&
              !side.Completion.IsCompleted, "Superseded provider started or survived");
        world.EndFrame();
        Check(latest.Completion.IsCompletedSuccessfully && side.Completion.IsCompletedSuccessfully &&
              scenes.Main == latest.CommittedScene && side.CommittedScene != scenes.Main &&
              scenes.Loaded.Count == 2 && released == 1, "Additive and primary requests interfered");

        var queued = scenes.RequestLoadScene(Ready);
        var direct = scenes.LoadSceneAsync(Ready);
        Check(queued.Completion.IsCanceled, "A queued post superseded a later direct request");
        world.EndFrame();
        Check(direct.IsCompletedSuccessfully && direct.Result == scenes.Main, "Direct async commit lost");
        var next = scenes.RequestLoadScene(Ready);
        Reject<FormatException>(() => scenes.LoadScene(Room(verify: () => throw new FormatException())));
        Check(!next.Completion.IsCompleted, "Rejected synchronous candidate cancelled queued work");
        var immediate = scenes.LoadScene(Room());
        Check(next.Completion.IsCanceled, "Committed synchronous replacement left a queued post alive");
        var abandoned = scenes.RequestLoadScene(Ready);
        scenes.UnloadScene(immediate);
        world.EndFrame();
        Check(abandoned.Completion.IsCanceled && scenes.Main == null && scenes.Loaded.Count == 1 &&
              side.CommittedScene!.IsLoaded && scenes.CleanupFailures.Count == 0, "Unload or same-name reopen leaked");
        Console.WriteLine("ordering queued=skipped active=cancelled additive=preserved sync=verified unload=verified");
    }

    private static void BlockedCancellation(bool duringVerify)
    {
        using var world = new World();
        using var caller = new CancellationTokenSource();
        using var entered = new ManualResetEventSlim();
        using var unblock = new ManualResetEventSlim();
        var scenes = world.Scenes;
        var original = scenes.LoadScene(Room());
        var prior = scenes.RequestLoadScene(Ready);
        world.Advance(0);
        Task cancelling = Task.CompletedTask;
        void Cancel()
        {
            cancelling = Task.Run(caller.Cancel);
            Check(entered.Wait(Limit), "Cancellation did not start");
        }
        int reads = 0, returns = 0;
        Hook? item = null;
        var request = scenes.RequestLoadScene(_ =>
        {
            ++reads;
            return Task.FromResult(Room(obj => item = obj.AddComponent<Hook>(), duringVerify ? Cancel : null));
        }, cancellationToken: caller.Token, release: _ => ++returns);
        // Token cancellation runs last registration first. The owner must see the
        // signal without blocking on our earlier manager registration.
        using var callback = caller.Token.Register(() =>
        {
            entered.Set();
            Check(unblock.Wait(Limit), "Owner stalled behind another cancellation callback");
        });
        try
        {
            if (!duringVerify) Cancel();
            world.EndFrame();
            Check(request.Completion.IsCanceled && request.CommittedScene == null,
                  "Cancelled request committed before its callback ran");
        }
        finally
        {
            unblock.Set();
            Check(cancelling.Wait(Limit), "Cancellation failed to return");
        }
        world.EndFrame();
        if (duringVerify)
            Check(reads == 1 && returns == 1 && item is { IsAlive: false, Awakes: 0 } &&
                  prior.Completion.IsCanceled && scenes.Main == original, "Verify cancellation leaked");
        else
            Check(reads == 0 && returns == 0 && prior.Completion.IsCompletedSuccessfully &&
                  scenes.Main == prior.CommittedScene, "A cancelled post displaced a valid provider");
        Console.WriteLine($"blocked duringVerify={duringVerify} reads={reads} releases={returns}");
    }

    private static void Shutdown()
    {
        using var world = new World();
        var scenes = world.Scenes;
        scenes.LoadScene(Room());
        var source = new TaskCompletionSource<SceneDefinition>(TaskCreationOptions.RunContinuationsAsynchronously);
        int starts = 0, returned = 0, cancelled = 0;
        var running = scenes.RequestLoadScene(token =>
        {
            token.Register(() => Interlocked.Increment(ref cancelled));
            return source.Task;
        }, release: _ =>
        {
            Interlocked.Increment(ref returned);
            throw new FormatException("late return");
        });
        world.Advance(0);
        var queued = scenes.RequestLoadScene(token => { ++starts; return Ready(token); }, LoadSceneMode.Additive);
        world.Dispose();
        world.Dispose();
        Reject<ObjectDisposedException>(() => scenes.RequestLoadScene(Ready));
        Check(queued.Completion.IsCanceled && running.Completion.IsCanceled && starts == 0 && cancelled == 1,
              "Shutdown started a provider or failed to cancel");
        source.SetResult(Room());
        Check(SpinWait.SpinUntil(() => scenes.CleanupFailures.Count > 0, Limit) &&
              scenes.CleanupFailures is [FormatException] && Volatile.Read(ref returned) == 1 &&
              scenes.Main == null && world.Count == 0 && running.CommittedScene == null,
              "Late cleanup missed or repeated after shutdown");
        Console.WriteLine("shutdown posted=cancelled running=cancelled lateRelease=1 cleanupFailure=1");
    }

    private static void Race()
    {
        const int rounds = 32;
        using var world = new World();
        var scenes = world.Scenes;
        scenes.LoadScene(Room());
        int published = 0, cancelled = 0;
        for (int i = 0; i < rounds; ++i)
        {
            using var caller = new CancellationTokenSource();
            using var start = new ManualResetEventSlim();
            int stops = 0, returns = 0;
            var before = scenes.Main;
            var candidate = Room();
            var provider = new TaskCompletionSource<SceneDefinition>(TaskCreationOptions.RunContinuationsAsynchronously);
            var request = scenes.RequestLoadScene(token =>
            {
                token.Register(() => Interlocked.Increment(ref stops));
                if (i % 4 == 0)
                    Check(Task.Run(caller.Cancel).Wait(Limit), "Cancellation during startup timed out");
                return provider.Task;
            }, cancellationToken: caller.Token, release: item =>
            {
                Check(item == candidate, "Returned a different revision");
                Interlocked.Increment(ref returns);
            });
            world.Advance(0);
            if (i % 4 == 1)
            {
                provider.SetResult(candidate);
                world.EndFrame();
                caller.Cancel();
            }
            else
            {
                var delivery = Task.Run(() =>
                {
                    Check(start.Wait(Limit), "Delivery gate timed out");
                    provider.SetResult(candidate);
                });
                var cancel = Task.Run(() =>
                {
                    Check(start.Wait(Limit), "Cancellation gate timed out");
                    caller.Cancel();
                });
                start.Set();
                world.EndFrame();
                Check(Task.WaitAll([delivery, cancel], Limit), "Cancellation race timed out");
            }
            world.EndFrame();
            Check(SpinWait.SpinUntil(() => Volatile.Read(ref returns) != 0, Limit) &&
                  returns == 1 && scenes.CleanupFailures.Count == 0, "Candidate did not return exactly once");
            if (request.Completion.IsCanceled)
            {
                ++cancelled;
                Check(stops == 1 && request.CommittedScene == null && scenes.Main == before,
                      "Cancelled task published or skipped cancellation");
            }
            else
            {
                ++published;
                Check(stops == 0 && request.Completion.IsCompletedSuccessfully &&
                      request.CommittedScene == scenes.Main && scenes.Main != before,
                      "Claimed task was rolled back or cancelled");
            }
        }
        Check(published >= rounds / 4 && cancelled >= rounds / 4, "Race controls did not exercise both outcomes");
        Console.WriteLine($"race rounds={rounds} outcomes=both returns={rounds}");
    }
}
