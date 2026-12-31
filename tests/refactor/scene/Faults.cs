using System;
using System.Collections;
using System.Collections.Generic;
using Nova.Gameplay;
using static Lifecycle;

internal static class Faults
{
    private sealed class UserFailure : Exception
    {
        public override IDictionary Data => throw new InvalidOperationException("Diagnostic accessed user Data");
    }

    private sealed class Recursive : Component
    {
        [ThreadStatic] internal static GameObject? Target;
        internal readonly bool Rejected;

        public Recursive()
        {
            if (Target is not GameObject obj) return;
            Target = null; // Limit the recursion even if a broken SDK accepts the inner attachment.
            try { obj.AddComponent<Recursive>(); }
            catch (InvalidOperationException) { Rejected = true; }
        }
    }

    private static void ConstructorReentry()
    {
        using var world = new World();
        GameObject actor = world.Create("owner");
        Recursive.Target = actor;
        try
        {
            Recursive outer = actor.AddComponent<Recursive>();
            Check(outer.Rejected && actor.GetComponents<Recursive>().Length == 1 &&
                  actor.GetRequiredComponent<Recursive>() == outer, "Constructor bypassed unique attachment");
        }
        finally { Recursive.Target = null; }
    }

    private static void Reported(HashSet<string> stages, Action invoke,
                                 params (Exception Failure, string Stage, Witness Source)[] expected)
    {
        try { invoke(); }
        catch (LifecycleException report)
        {
            Check(report.InnerExceptions.Count == expected.Length && report.Failures.Count == expected.Length,
                  "Wrong number of reported failures");
            foreach (var (failure, stage, source) in expected)
            {
                ulong id = source.GameObject.Id;
                Check(report.InnerExceptions.Contains(failure), $"Missing {stage} failure on {id}");
                int matches = 0;
                foreach (CallbackFailure entry in report.Failures)
                {
                    if (entry.Stage == stage && entry.ObjectId == id && entry.ComponentId == source.Id &&
                        ReferenceEquals(entry.Error, failure))
                    {
                        stages.Add(entry.Stage);
                        ++matches;
                    }
                }
                Check(matches == 1, $"Wrong failure origin for {stage} on {id}/{source.Id}");
            }
            return;
        }
        throw new InvalidOperationException($"Swallowed {expected[0].Stage} failure");
    }

    private static void Unpublished()
    {
        using var world = new World();
        GameObject original = world.Create("original");
        Witness survivor = original.AddComponent<Witness>();
        var failure = new Exception("configuration interrupted after attachment");
        Witness abandoned = null!;
        try
        {
            world.Create("candidate", obj =>
            {
                abandoned = obj.AddComponent<Witness>();
                Check(world.Find(obj.Id) is null && world.Count == 1, "Visible unfinished configuration");
                throw failure;
            });
            throw new InvalidOperationException("Missing initialization failure");
        }
        catch (Exception error) when (ReferenceEquals(error, failure)) { }

        Check(world.Count == 1 && world.Find(original.Id) == original, "Changed the live set on rollback");
        Expired(world, abandoned.GameObject, abandoned);
        world.Advance(0.25f);
        world.EndFrame();
        survivor.Expect("Awake OnEnable Start Update");
        abandoned.Expect("");
        GameObject retry = world.Create("candidate", obj => obj.AddComponent<Witness>());
        world.Advance(0.5f);
        world.EndFrame();
        Check(world.Count == 2 && world.Find(retry.Id) == retry, "Wrong publication count after retry");
        Expired(world, abandoned.GameObject, abandoned);
        abandoned.Expect("");
        survivor.Expect("Update");
        retry.GetRequiredComponent<Witness>().Expect("Awake OnEnable Start Update");
    }

    private static void ActivationFailure(HashSet<string> stages, string callback)
    {
        using var world = new World();
        GameObject actor = world.Create("activating", active: false);
        Witness component = actor.AddComponent<Witness>();
        var failure = new Exception(callback);
        int attempts = 0;
        component.During = stage =>
        {
            if (stage != callback) return;
            ++attempts;
            throw failure;
        };
        Reported(stages, () => actor.SetActive(true), (failure, callback, component));
        world.EndFrame();
        Check(world.Find(actor.Id) == actor && component.IsAlive && attempts == 1,
              $"{callback} failure rolled back publication or replayed the callback");
        component.During = stage => Check(stage != "Awake", "Replayed activation after failure");
        actor.SetActive(false);
        actor.SetActive(true);
        world.Advance(0.125f);
        actor.Destroy();
        world.EndFrame();
        Check(!actor.IsAlive && !component.IsAlive && component.Steps is [0.125f],
              "Faulted component failed to resume or retire");
    }

    private static int FailedStep(HashSet<string> stages, string callback)
    {
        using var world = new World();
        Witness player = world.Create("player").AddComponent<Witness>();
        var failure = new Exception(callback);
        int effects = 0;
        player.During = stage =>
        {
            if (stage != callback) return;
            ++effects;
            throw failure;
        };
        Reported(stages, () => world.Advance(0.25f), (failure, callback, player));
        world.EndFrame();
        Check(effects == 1 && player.IsAlive, $"Invalid side effects after failed {callback}");
        player.Expect(callback == "Start" ? "Awake OnEnable Start" : "Awake OnEnable Start Update");
        player.During = null;
        world.Advance(0.5f);
        world.EndFrame();
        player.Expect("Update");
        Check(callback == "Start" ? player.Steps is [0.5f] : player.Steps is [0.25f, 0.5f],
              $"Replayed the failed {callback} step or skipped the next one");
        return effects;
    }

    private static void Cleanup(HashSet<string> stages)
    {
        using var world = new World();
        GameObject actor = world.Create("actor");
        Witness sibling = actor.AddComponent<Witness>();
        Witness faulty = actor.AddComponent<Witness>();
        Witness peer = world.Create("peer").AddComponent<Witness>();
        Witness late = world.Create("late").AddComponent<Witness>();
        var disable = new Exception("disable");
        // The game can throw the same instance repeatedly and override Exception.Data.
        var shared = new UserFailure();
        faulty.During = stage =>
        {
            if (stage == "OnDisable") throw disable;
            if (stage != "OnDestroy") return;
            late.GameObject.Destroy();
            throw shared;
        };
        peer.During = late.During = stage =>
        {
            if (stage == "OnDestroy") throw shared;
        };
        Reported(stages, () => actor.Destroy(), (disable, "OnDisable", faulty));
        Expired(world, actor, faulty);
        Expired(world, actor, sibling);
        actor.Destroy();
        peer.GameObject.Destroy();
        faulty.Expect("Awake OnEnable OnDisable");
        sibling.Expect("Awake OnEnable OnDisable");
        peer.Expect("Awake OnEnable OnDisable");
        late.Expect("Awake OnEnable");
        // One paused frame must drain both the initial requests and the one accepted in OnDestroy.
        Reported(stages, () => world.EndFrame(), (shared, "OnDestroy", faulty),
                 (shared, "OnDestroy", peer), (shared, "OnDestroy", late));
        faulty.Expect("OnDestroy");
        sibling.Expect("OnDestroy");
        peer.Expect("OnDestroy");
        late.Expect("OnDisable OnDestroy");
        world.EndFrame();
        Check(world.Count == 0, "Cleanup failure leaked an object");
        Witness next = world.Create("recovered").AddComponent<Witness>();
        world.Advance(0.125f);
        world.EndFrame();
        next.Expect("Awake OnEnable Start Update");
        faulty.Expect("");
        sibling.Expect("");
        peer.Expect("");
        late.Expect("");
    }

    public static void Run()
    {
        ConstructorReentry();
        Unpublished();
        var stages = new HashSet<string>();
        ActivationFailure(stages, "Awake");
        ActivationFailure(stages, "OnEnable");
        int effects = FailedStep(stages, "Start") + FailedStep(stages, "Update");
        Cleanup(stages);
        Console.WriteLine($"Faults failedStepEffects={effects} stages={stages.Count} cleanup=drained");
    }
}
