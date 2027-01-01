#nullable enable
#if !NOVA_PACK_ONLY
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using Desktop;
using Nova.Application;
using Nova.Assets;
using Nova.Gameplay;

namespace Project;

public sealed partial class Game
{
    private static long nextWorld;
    private ulong worldId = AllocateWorld(), layout = 1, frameNumber, queued, settled, before, generation;
    private bool reloaded;
    private static ulong AllocateWorld() => checked((ulong)Interlocked.Increment(ref nextWorld));

    partial void BeginFrame()
    {
        ++frameNumber;
        reloaded = false;
    }
    partial void LayoutChanged() => ++layout;
    partial void FinishRequest() => settled = frameNumber;
    partial void BeginRequest()
    {
        before = world.Scenes.Main!.InstanceId;
        generation = world.Scenes.MainGeneration;
        queued = frameNumber;
        settled = 0;
    }

    public void Reload(Action? beforePublish = null)
    {
        RequireStarted();
        if (changing || awaitingPresentation)
            throw new InvalidOperationException("Wait for the pending Starfall handoff.");
        var next = ReadHangar();
        var candidate = new World();
        try
        {
            // Build and activate in a separate world. PNG staging can fail after
            // the new scene is valid, and must never retire the displayed one.
            var pilot = candidate.Create("Navigation").AddComponent<Navigation>();
            var nextHangar = new Hangar(next.Load(candidate));
            ulong nextId = AllocateWorld();
            beforePublish?.Invoke();
            CancelInput();
            prepared = next;
            reloaded = true;
            if (hangar == null) return; // Preserve the current run. Install on return.
            (world, candidate) = (candidate, world);
            worldId = nextId;
            hangar = nextHangar;
            director = pilot;
            change = null;
            interactive = false;
            LayoutChanged();
        }
        finally { candidate.Dispose(); }
    }

    private object? Request()
    {
        if (change == null) return null;
        var task = change.Completion;
        var fault = task.Exception?.GetBaseException();
        var lifecycle = task.Exception?.InnerException as LifecycleException;
        string status = task.IsCanceled ? "cancelled" : task.IsFaulted
            ? (change.CommittedScene == null ? "rejected" : "activation_failed")
            : task.IsCompletedSuccessfully ? "committed" : "pending";
        return new
        {
            id = change.Id, target = launching ? "Flight" : "Hangar", before, generation, queued,
            settled, committed = change.CommittedScene?.InstanceId, status,
            error = fault is AssetFault asset ? asset.Code : fault?.GetType().Name,
            failures = lifecycle?.Failures.Select(item => new
            {
                item.Stage, item.ObjectId, item.ComponentId, kind = item.Error.GetType().Name
            }).ToArray()
        };
    }

    private static object InspectShip(Hangar.Ship ship, List<Target> targets)
    {
        var binding = ship.Binding;
        var field = binding.Source;
        var src = field.Source;
        var current = field.Current;
        var address = new
        {
            src.RootGuid, placements = src.Placements.Split('/'), node = src.LocalId, field.Component,
            current.TypeGuid, current.StableId, field = "speed"
        };
        var layers = field.Layers.Select((layer, i) => new
        {
            layer.Layer, layer.Value, layer.File, layer.Path, sourceName = binding.SourceNames[i]
        }).ToArray();
        var source = new
        {
            address, layers, runtime = ship.Motor.Speed,
            runtimeOverride = field.IsMasked || !Equals(ship.Motor.Speed, field.Runtime), dynamic = false
        };
        targets.Add(new("ship-" + src.Placements, "select", ship.X - 48, ship.Y - 48, 96, 96,
                        binding.Object.Id, source));
        return new
        {
            placement = src.Placements, ship.Motor.Speed, ship.Dx, ship.X, ship.Y, ship.Tag,
            objectId = binding.Object.Id, componentId = ship.Motor.Id,
            current.Layer, current.File, current.Path
        };
    }

    public Observation Inspect()
    {
        RequireStarted();
        if (submission == 0 || awaitingPresentation || reloaded)
            throw new InvalidOperationException("Starfall has no confirmed current presentation.");
        var targets = new List<Target>();
        object[] items = hangar?.Ships.Select(ship => InspectShip(ship, targets)).ToArray() ?? [];
        var sim = mission?.Sim;
        var state = new
        {
            world = worldId, frame = frameNumber, revision = prepared.Revision,
            scene = hangar != null ? "Hangar" : "Flight",
            screen = hangar != null ? "Hangar" : mission?.Screen.ToString() ?? "Recovery",
            instance = world.Scenes.Main!.InstanceId, generation = world.Scenes.MainGeneration,
            request = Request(), items, ticks = (int)MathF.Round((sim?.Elapsed ?? 0) * 100),
            gems = sim?.Gems ?? 0, lives = sim?.Lives ?? 0, shield = sim?.Shield ?? false,
            kills = sim?.Kills ?? 0, score = sim?.Score ?? 0, x = sim?.PlayerX, lane = sim?.Lane,
            player = sim?.PlayerId, badge = badge.State, measures = new { balance = badge.Balance }
        };

        if (!interactive) return new(worldId, state.instance, state, []);
        if (mission?.Screen == Screen.Playing)
        {
            targets.Add(new("left", "lane", 0, 0, 480, 540, layout));
            targets.Add(new("right", "lane", 480, 0, 480, 540, layout));
            targets.Add(new("pause", "pause", 876, 19, 52, 52, layout));
        }
        else if (mission != null)
        {
            string action = mission.Screen == Screen.Paused ? "resume" : "retry";
            targets.Add(new(action, action, 360, 330, 240, 72, layout));
        }
        if (hangar != null || Returning)
        {
            string action = hangar != null ? "launch" : "return";
            targets.Add(new(action, action, Dock.X, Dock.Y, Dock.Width, Dock.Height, layout));
        }
        if (Victory) targets.AddRange(badge.Targets);
        return new(worldId, state.instance, state, targets.ToArray(), Victory ? badge.Decision : null);
    }
}
#endif
