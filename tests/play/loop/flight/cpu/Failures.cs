#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading.Tasks;
using Nova.Gameplay;
using static Live.FlightRoute;
using static Live.Rig;

namespace Live;

internal static partial class Checks
{
    private sealed class Direct : Behaviour
    {
        internal int Providers;
        protected override void Update(float dt)
        {
            _ = GameObject.World.Scenes.LoadSceneAsync(_ =>
            {
                ++Providers;
                return Task.FromResult(new SceneDefinition("flight", _ => { }, () => { }));
            });
        }
    }

    private sealed class Watch : Behaviour
    {
        internal int Visits, Destroyed;
        internal bool Fail;
        protected override void Update(float dt)
        {
            ++Visits;
            if (Fail) throw new IOException("Update aborted");
        }
        protected override void OnDestroy() => ++Destroyed;
    }

    private static object DirectFailure()
    {
        using var world = new World();
        var first = world.Create("old").AddComponent<Direct>();
        var second = world.Create("witness").AddComponent<Watch>();
        try { world.Advance(0); throw new InvalidDataException("E3 unexpectedly succeeded"); }
        catch (LifecycleException error)
        {
            var fail = error.Failures.Single();
            Check(first.Providers == 0 && second.Visits == 0 && fail.Stage == "Update" &&
                  fail.Error is InvalidOperationException, "E3 regression");
            return new { first.Providers, second.Visits, fail.Stage, fail.Error.Message };
        }
        finally { world.EndFrame(); }
    }

    private static object FailedLoads()
    {
        var failures = new List<object>();
        foreach (string fault in new[] { "missing", "verify", "awake" })
        {
            using var rig = new Rig(cases, "speed-80", fault, trace);
            var game = rig.Game;
            int outcomes = 0;
            game.Outcome = _ => ++outcomes;
            var old = game.Main;
            var motor = game.Hangar!.Ships[0].Motor;
            var original = rig.Words.ToArray();
            game.FaultNext = fault;
            rig.ClickAt("Launch");
            var request = game.Requests.Single();
            Check(request.FollowersAtStart == 1 && request.Completion.IsFaulted &&
                  outcomes == 0 && request.Providers == 1, "failed load side effects");
            var reason = request.Completion.Exception!.InnerException!;
            if (fault == "awake")
            {
                Check(reason is LifecycleException && request.Committed == game.Main &&
                      request.Status == "activation_failed" && !old.IsLoaded && !motor.IsAlive &&
                      request.Activations == 1 && request.Releases == 1 && game.ScreenName == "Recovery",
                      "failed activation must not resurrect the previous scene");
                rig.Step(Wait(500));
                rig.ClickAt("Replay");
                Check(game.Requests.Count == 1 && request.Activations == 1 && game.Ticks == 0 &&
                      outcomes == 0 && game.ScreenName == "Recovery", "automatic replay");
                rig.ClickAt("Return");
                Check(game.ScreenName == "Hangar" && game.Main != old && request.Destroyed == 1,
                      "explicit recovery");
            }
            else
            {
                Check(request.Committed == null && request.Status == "rejected" &&
                      request.Activations == 0 && motor.IsAlive && game.Main == old &&
                      rig.Words.SequenceEqual(original), "candidate leaked");
                if (fault == "verify")
                    Check(reason is InvalidDataException && request.Flight is { IsAlive: false } &&
                          request.Verifications == 1 && request.Releases == 1, "failed Verify cleanup");
                else
                    Check(reason is FileNotFoundException && request.Builds == 0 &&
                          request.Releases == 0, "missing definition cleanup");
            }
            rig.ClickAt("Launch");
            Check(game.ScreenName == "Playing" && game.Ticks == 0 && game.Gems == 0 &&
                  game.Lives == 3 && game.Battle!.Sim.Shield && outcomes == 0, "retry");
            failures.Add(new { fault, requests = game.Requests.Select(r => r.Report()).ToArray() });
        }
        return failures;
    }

    private static object CancelledLoads()
    {
        using var rig = new Rig(cases, "speed-80", "races", trace);
        var game = rig.Game;
        var old = game.Main;
        game.HoldNext = true;
        rig.ClickAt("Launch");
        var first = game.Requests.Single();
        Check(first.Status == "pending" && first.FollowersAtStart == 1 && first.Builds == 0 &&
              old.IsLoaded, "premature activation");
        game.Cancel(first.Id);
        game.Cancel(first.Id);
        Check(first.Completion.IsCanceled && game.Complete(first.Id) && !game.Complete(first.Id),
              "cancel before completion");
        rig.Step(Wait(0));
        Check(first.Releases == 1 && first.Committed == null && old.IsLoaded, "late candidate");

        game.HoldNext = true;
        rig.ClickAt("Launch");
        var replaced = game.Requests.Last();
        ulong side = game.AddHangar();
        rig.Step(Wait(50));
        var additive = game.Requests.Single(r => r.Id == side);
        Check(additive.Committed!.IsLoaded && replaced.Status == "pending" &&
              old.IsLoaded && game.World.Scenes.Loaded.Count == 2, "additive cancelled a pending main");
        game.HoldNext = true;
        rig.ClickAt("Launch");
        var active = game.Requests.Last();
        Check(replaced.Completion.IsCanceled && active.Status == "pending", "supersession");
        Check(Task.Run(() => game.Complete(active.Id)).GetAwaiter().GetResult(), "worker completion");
        Check(game.Main == old && active.Committed == null && active.Builds == 0, "published outside EndFrame");
        rig.Step(Wait(0));
        var current = game.Main;
        game.Cancel(active.Id);
        Check(game.Complete(replaced.Id), "late superseded completion");
        rig.Step(Wait(0));
        Check(replaced.Releases == 1 && replaced.Builds == 0 && replaced.Committed == null &&
              active.Committed == current && active.Releases == 1 && active.Activations == 1 &&
              game.Main == current && !old.IsLoaded && additive.Committed.IsLoaded,
              "late or post-commit cancellation changed the active scene");
        game.World.Scenes.UnloadScene(additive.Committed);
        rig.Step(Wait(0));
        Check(!additive.Committed.IsLoaded && current.IsLoaded, "unload additive");

        using var stopping = new Rig(cases, "speed-80", "stop", trace);
        stopping.Game.HoldNext = true;
        stopping.ClickAt("Launch");
        var stopped = stopping.Game.Requests.Single();
        stopping.Game.Dispose();
        Check(stopped.Completion.IsCanceled && stopping.Game.Complete(stopped.Id) &&
              !stopping.Game.Complete(stopped.Id) && stopped.Releases == 1 &&
              stopped.Committed == null && stopped.Activations == 0, "release after exit");
        return new { requests = game.Requests.Select(r => r.Report()).ToArray(), stopped = stopped.Report() };
    }

    private static object Burst()
    {
        using var rig = new Rig(cases, "speed-80", "burst", trace);
        var game = rig.Game;
        for (int i = 0; i < 41; ++i)
        {
            game.HoldNext = true;
            rig.ClickAt("Launch");
        }
        var pending = game.Requests.ToArray();
        Check(pending.Length == 41 && pending.All(r => r.Releases == 0), "dropped a deferred provider");
        foreach (var request in pending.Reverse()) Check(game.Complete(request.Id), "lost completion");
        rig.Step(Wait(0));
        Check(game.Requests.Count == 32 && pending.All(r => r.Releases == 1) &&
              pending.Count(r => r.Completion.IsCanceled) == 40 && pending[^1].Committed == game.Main,
              $"expected 32 records after draining burst, got {game.Requests.Count}");
        game.Cancel(pending[0].Id);
        Check(!game.Complete(pending[0].Id), "retired request accepted a duplicate completion");
        for (int i = 0; i < 5; ++i)
        {
            game.AddHangar();
            rig.Step(Wait(0));
        }
        Check(game.Requests.Count == 32 && game.ScreenName == "Playing" &&
              pending[^1].Committed == game.Main, "unbounded request history");
        return new { total = pending.Length, releases = pending.Sum(r => r.Releases),
                     retained = game.Requests.Count, winner = pending[^1].Id };
    }

    private static object Aborts()
    {
        using var rig = new Rig(cases, "speed-80", "abort", trace);
        var game = rig.Game;
        var old = game.Main;
        var failure = game.World.Create("broken").AddComponent<Watch>();
        var next = game.World.Create("tail").AddComponent<Watch>();
        failure.Fail = true;
        ulong ended = game.Ended;
        try { rig.ClickAt("Launch"); throw new InvalidDataException("Advance should fail"); }
        catch (LifecycleException error)
        {
            Check(error.Failures.Single().Error is IOException && game.Ended == ended + 1 &&
                  next.Visits == 0 && rig.Count == 0 && game.Main == old, "Advance abort");
        }
        var cancelled = game.Requests.Single();
        Check(cancelled.Completion.IsCanceled && cancelled.Providers == 0, "provider after failed traversal");
        failure.Fail = false;
        game.Overlay = static (ref GameFrame frame) =>
        {
            frame.Draw(3800, 10, 10, 10, 10);
            throw new IOException("overlay failed");
        };
        try { rig.Step(Wait(0)); throw new InvalidDataException("drawing should fail"); }
        catch (IOException error) when (error.Message == "overlay failed")
        {
            Check(game.Ended == ended + 2 && next.Visits == 1 && rig.Count == 0, "partial draw escaped");
        }
        game.Overlay = null;
        rig.ClickAt("Launch");
        Check(game.ScreenName == "Playing" && next.Visits == 2, "did not recover after abort");

        var tail = game.World.Create("past battle").AddComponent<Watch>();
        game.Outcome = _ => game.RequestExit();
        try
        {
            foreach (var move in Play(game, "RLRLRLRL")) rig.Step(move);
            throw new InvalidDataException("exit ignored");
        }
        catch (OperationCanceledException error) when (error.InnerException is LifecycleException)
        {
            Check(game.Ticks == 1100 && game.Ended == (ulong)game.Advances &&
                  tail.Visits + 1 == game.Battle!.Updates && rig.Count == 0,
                  "exit must finish one frame without a partial submission or another Update");
        }
        return new { cancelled = cancelled.Report(), game.Ended, game.Advances, exitAt = game.Ticks };
    }
}
