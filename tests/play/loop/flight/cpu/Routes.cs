#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using static Live.FlightRoute;
using static Live.Rig;

namespace Live;

internal static partial class Checks
{
    private static void Match(FlightLoop game, JsonElement expected)
    {
        var sim = game.Battle!.Sim;
        Check(game.Ticks == expected.GetProperty("step").GetInt32() &&
              game.Gems == expected.GetProperty("gems").GetInt32() &&
              game.Lives == expected.GetProperty("lives").GetInt32() &&
              sim.Shield == expected.GetProperty("shield").GetBoolean(), $"state at step {game.Ticks}");
        if (expected.TryGetProperty("x", out var x)) Check(sim.PlayerX == x.GetSingle(), "lane");
        if (expected.TryGetProperty("won", out var won))
            Check(game.ScreenName == (won.GetBoolean() ? "Won" : "Lost"), "ending");
    }

    private static object Routes(string input)
    {
        var tests = JsonElement.Parse(File.ReadAllBytes(input));
        int won = 0, shortfall = 0, fatal = 0, compared = 0, peak = 0;
        var rows = new List<object>();
        foreach (var test in tests.EnumerateArray())
        {
            string key = test.GetProperty("route").GetString()!;
            bool record = key is "LRLRLLRL" or "LRLRLRRL" or "LRLRLRLL" or "LRLRLRLR" or "midpoint"
                or "RLRLRLRL" or "LLLLLLLL";
            using var rig = new Rig(cases, "speed-80", key, record ? trace : null);
            var game = rig.Game;
            var hangar = game.Main;
            var callbacks = new List<bool>();
            game.Outcome = callbacks.Add;
            rig.ClickAt("Launch");
            var load = game.Requests.Single();
            Check(load.Committed == game.Main && !hangar.IsLoaded && load.Followers == 1 &&
                  load.FollowersAtStart == 1 && load.Providers == 1 && load.Releases == 1 &&
                  load.ProviderThread == Environment.CurrentManagedThreadId && load.Activations == 1 &&
                  load.Frame == load.AppliedFrame && callbacks.Count == 0, "immediate handoff");
            var flight = game.Main;
            var crossings = test.GetProperty("crossings");
            int seen = 0;
            foreach (var move in Play(game, key, record))
            {
                rig.Step(move);
                if (move.Action == "Wait" && seen < crossings.GetArrayLength() &&
                    crossings[seen].GetProperty("step").GetInt32() == game.Ticks)
                    Match(game, crossings[seen++]);
            }
            Check(seen == crossings.GetArrayLength(), $"missing crossing on {key}");
            Match(game, test.GetProperty("result"));
            var sim = game.Battle!.Sim;
            bool victory = game.ScreenName == "Won";
            Check(callbacks.Count == 1 && callbacks[0] == victory, "duplicate or missing outcome");
            if (key != "midpoint")
            {
                if (victory) ++won;
                else if (game.Lives > 0) ++shortfall;
                else ++fatal;
            }
            rows.Add(new
            {
                route = key, game.Ticks, game.Gems, game.Lives, sim.Shield, sim.Kills, sim.Score,
                won = victory, crossings = seen
            });
            if (record)
            {
                var player = sim.PlayerId;
                rig.ClickAt("Replay");
                Match(game, test.GetProperty("retry"));
                Check(sim.PlayerId != player && sim.Score == 0 && game.ScreenName == "Playing" &&
                      callbacks.Count == 1, "PLAY AGAIN reset");
                foreach (var move in Play(game, key)) rig.Step(move);
                Check(callbacks.Count == 2 && callbacks[1] == victory, "second result");
            }
            rig.ClickAt("Return");
            Check(game.ScreenName == "Hangar" && !flight.IsLoaded && game.Main != hangar &&
                  game.Main.Guid == hangar.Guid && load.Destroyed == 1, "fresh Hangar");
            compared += rig.Comparisons;
            peak = Math.Max(peak, rig.Peak);
        }
        Check(won == 37 && shortfall == 56 && fatal == 163 && rows.Count == 257, "route distribution");
        return new { won, shortfall, fatal, compared, peak, rows };
    }
}
