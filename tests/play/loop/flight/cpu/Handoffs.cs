#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using static Live.FlightRoute;
using static Live.Rig;

namespace Live;

internal static partial class Checks
{
    private static object InputGate()
    {
        using var rig = new Rig(cases, "speed-80", "withheld", trace);
        var game = rig.Game;
        var home = game.Accepted;
        rig.Step(Click("Launch"), accept: false);
        // The legacy Board has no separate acceptance boundary.
        rig.StopComparing();
        Check(game.ScreenName == "Playing" && game.Accepted == home, "accepted too early");
        rig.ClickAt("R");
        var sim = game.Battle!.Sim;
        Check(sim.Lane == 0 && game.Accepted != home, "stale screen accepted a lane change");
        rig.ClickAt("R");
        rig.Step(Wait(100));
        Check(sim.Lane == 1 && sim.PlayerX == 480, "no control after accepting Flight");
        var previous = game.Accepted!.Value;
        rig.Step(Click("L"), previous);
        rig.Step(Click("R"), previous);
        var state = JsonSerializer.SerializeToElement(rig.State);
        Check(sim.Lane == 0 && state.GetProperty("droppedInput").GetInt32() == 4,
              "expired input frame on same scene");
        return state;
    }

    private static object Handoffs()
    {
        var report = new List<object>();
        foreach (var stage in new[] { "speed-80", "sorted-80" })
        {
            using var rig = new Rig(cases, stage, $"dual-{stage}", trace);
            var game = rig.Game;
            var primary = game.Hangar!;
            var holder = game.World.Create("persistent");
            ulong extra = game.AddHangar();
            rig.Step(Wait(0));
            var second = game.Resolve(game.Requests.Single(r => r.Id == extra).Committed!);
            rig.Step(Wait(500));
            string order = stage == "speed-80" ? "16/17/18" : "18/16/17";
            var observations = new List<object>();
            Check(primary.Owner != second.Owner && game.Main == primary.Owner &&
                  game.World.Scenes.Loaded.Count == 2, "duplicate scene identity");
            foreach (var bays in new[] { primary, second })
            {
                Check(string.Join('/', bays.Ships.Select(s => s.Number)) == order, "wrong placement order");
                foreach (var ship in bays.Ships)
                {
                    bool faster = ship.Number == 18;
                    var obj = ship.Motor.GameObject;
                    Check(ship.Motor.IsAlive && obj.Scene == bays.Owner &&
                          ship.Motor.Speed == (faster ? 80 : 40) &&
                          ship.Dx == (faster ? 40 : 20), "placement identity or motor");
                    observations.Add(new
                    {
                        instance = bays.Owner.InstanceId, ship.Number, ship.Motor.Speed, ship.Dx, obj.Id
                    });
                }
            }
            Check(!primary.Ships.Select(s => s.Motor).Intersect(second.Ships.Select(s => s.Motor)).Any(),
                  "shared a motor across instances");
            rig.ClickAt("Launch");
            Check(!primary.Owner.IsLoaded && second.Owner.IsLoaded && holder.IsAlive &&
                  primary.Ships.All(s => !s.Motor.IsAlive) && second.Ships.All(s => s.Motor.IsAlive),
                  "main replacement affected the additive copy");

            // A 2-second host delay contributes just 15 ticks to combat.
            var sim = game.Battle!.Sim;
            rig.Step(Click("R") with { ElapsedMs = 2000 });
            Check(game.Ticks == 15 && sim.PlayerX == 552, "battle clock cap");
            rig.Step(Wait(40));
            Check(game.Ticks == 19 && sim.PlayerX < 624, "arrived before step 20");
            rig.Step(Wait(10));
            Check(game.Ticks == 20 && sim.PlayerX == 624, "preview affected lane timing");
            rig.Step(Click("L") with { ElapsedMs = 100 });
            Check(game.Ticks == 30 && sim.PlayerX == 480 && sim.Lane == 0, "mid-switch");
            int advances = game.Advances;
            rig.Step(Click("Pause") with { ElapsedMs = 125 });
            Check(game.ScreenName == "Paused" && sim.Lane == 0, "HUD input leaked into lane control");
            var paused = rig.Words.ToArray();
            var retire = game.World.Create("paused removal").AddComponent<Watch>();
            retire.Destroy();
            game.HoldNext = true;
            ulong id = game.AddHangar();
            rig.Step(Wait(1000));
            var pending = game.Requests.Single(r => r.Id == id);
            Check(pending.Providers == 1 && !pending.Settled && game.Complete(id), "paused provider");
            rig.Step(Wait(1000));
            Check(game.Ticks == 30 && game.Advances == advances && sim.PlayerX == 480 &&
                  rig.Words.SequenceEqual(paused) && retire.Destroyed == 1 && pending.Committed!.IsLoaded,
                  "pause must redraw without advancing and still drain EndFrame");
            game.World.Scenes.UnloadScene(pending.Committed!);
            game.World.Scenes.UnloadScene(second.Owner);
            rig.Step(Click("Resume") with { ElapsedMs = 150 });
            Check(game.Ticks == 30 && game.Advances == advances && sim.PlayerX == 480 && holder.IsAlive &&
                  !second.Owner.IsLoaded && game.Main.IsLoaded, "paused resume or unload");
            rig.Step(Wait(100));
            Check(game.Ticks == 40 && sim.PlayerX == 336, "resume");
            report.Add(new { stage, observations, paused = pending.Report(), rig.Comparisons });
        }
        return report;
    }

    private static object Deliveries(string texture)
    {
        using var rig = new Rig(cases, "speed-80", "returns", trace);
        var game = rig.Game;
        var first = game.Accepted!.Value;
        var firstCallback = game.Subscribe(first);
        rig.ClickAt("Launch");
        var flight = game.Accepted!.Value;
        var subscription = game.Subscribe(flight);
        var load = File.ReadAllBytesAsync(texture);
        subscription(14);
        rig.Step(Wait(0));
        Check(JsonSerializer.SerializeToElement(rig.State).GetProperty("deliveries")
              .GetProperty("pulse").GetUInt32() == 14, "live subscription was not exercised");
        foreach (var move in Play(game, "LRLRLRLR")) rig.Step(move);
        rig.ClickAt("Return");
        var newHome = game.Main;
        var before = rig.Words.ToArray();
        ulong request = game.LastId;
        byte[] png = load.GetAwaiter().GetResult();
        Check(!game.DeliverImage(flight, png), "late image accepted");
        firstCallback(33);
        subscription(42);
        rig.Step(Click("Launch"), first);
        rig.Step(Click("Launch"), flight);
        var state = JsonSerializer.SerializeToElement(rig.State);
        var delivery = state.GetProperty("deliveries");
        Check(game.LastId == request && before.AsSpan().SequenceEqual(rig.Words) && game.Main == newHome &&
              delivery.GetProperty("pulse").GetUInt32() == 0 && delivery.GetProperty("rejected").GetInt32() == 3 &&
              delivery.GetProperty("image").ValueKind == JsonValueKind.Null &&
              state.GetProperty("droppedInput").GetInt32() == 4, "stale callback changed fresh Hangar");
        Check(game.DeliverImage(game.Accepted!.Value, png), "live image rejected");
        rig.Step(Wait(0));
        var valid = JsonSerializer.SerializeToElement(rig.State).GetProperty("deliveries");
        using var reopened = new Rig(cases, "speed-80", "reopen", trace);
        Check(reopened.Game.Main.InstanceId == first.Instance && reopened.Game.Accepted!.Value.World != first.World &&
              !reopened.Game.DeliverImage(first, png), "cross-World delivery");
        reopened.Step(Click("Launch"), first);
        Check(reopened.Game.ScreenName == "Hangar" && reopened.Game.LastId == 0, "cross-World input");
        reopened.ClickAt("Launch");
        Check(reopened.Game.ScreenName == "Playing", "fresh click after stale input");
        return new { first, flight, state, valid };
    }
}
