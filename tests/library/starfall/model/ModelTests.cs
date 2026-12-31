using System;
using System.Collections.Generic;

namespace Desktop;

// TEST-010-06/13. Drive the real game with Select, Step and Reset only.
internal static class ModelTests
{
    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new InvalidOperationException(detail);
    }

    private static void CheckReset(Simulation game)
    {
        Check(game.Elapsed == 0 && game.Gems == 0 && game.Score == 0 && game.Kills == 0 &&
              game.Shield && game.Lives == 3 && !game.Won && !game.Lost &&
              game.Lane == 0 && game.SafeLane == 0 && game.PlayerX == 336 &&
              game.PlayerId != 0 && game.Effects.Length == 0, "initial state");
    }

    private static void Controls()
    {
        var game = new Simulation();
        CheckReset(game);
        foreach (float dt in new[] { 0f, -1f, float.NaN, float.PositiveInfinity, float.NegativeInfinity })
            game.Step(dt);
        game.Select(-1);
        game.Select(2);
        CheckReset(game);
        game.Select(1);
        game.Step(0.1f);
        Check(game.Lane == 1 && game.PlayerX > 336 && game.PlayerX < 624, "travel between lanes");
        game.Select(-1);
        game.Step(0.1f);
        Check(game.Lane == 1 && game.PlayerX == 624, "invalid lane interrupted movement");
        game.Select(0);
        game.Step(0.2f);
        Check(game.Lane == 0 && game.PlayerX == 336, "return to left");
        game.Reset();
        game.Step(1.9f);
        game.Select(1);
        game.Step(0.1f);
        Check(game.Gems == 0 && game.Shield && game.SafeLane == 1, "mid-lane dodge");
        game.Reset();
        game.Step(float.MaxValue);
        Check(game.Lost && game.Elapsed == 23 && game.Gems == 4 && game.Lives == 0, "oversized step");
        Check(game.Effects.Length == game.Gems + game.Kills + 4, "effects across a large step");
        game.Reset();
        CheckReset(game);
    }

    // Bit i chooses left (0) or right (1) in wave i. The safe side alternates,
    // beginning on the left. Check all decisions, including defeat with life left.
    private static void AllRoutes()
    {
        var game = new Simulation();
        int wins = 0, timeouts = 0, deaths = 0;
        for (int route = 0; route < 256; ++route)
        {
            uint previous = game.PlayerId;
            game.Reset();
            CheckReset(game);
            Check(previous != game.PlayerId, "reused player identity");
            int rocks = 0, gems = 0;
            for (int wave = 0; wave < 8; ++wave)
            {
                int lane = (route >> wave) & 1;
                Check(game.SafeLane == (wave & 1), $"route {route} wave {wave} guidance");
                game.Select(lane);
                if (lane == (wave & 1)) ++gems;
                else ++rocks;
                for (int i = 0; i < 300; ++i) game.Step(0.01f);
                Check(game.Gems == gems && game.Shield == (rocks == 0) &&
                      game.Lives == 3 - Math.Max(0, rocks - 1) &&
                      game.Score == gems * 100 + game.Kills * 50,
                      $"route {route} wave {wave} gems={game.Gems} lives={game.Lives} score={game.Score}");
                Check(!game.Won && game.Lost == (rocks == 4), $"route {route} wave {wave} early result");
                if (rocks == 4) break;
            }
            game.Step(1f);
            Check(game.Won == (gems >= 6) && game.Lost == (gems < 6), $"route {route} result");
            if (game.Won) ++wins;
            else if (game.Lives == 0) ++deaths;
            else ++timeouts;
            var terminal = (game.Elapsed, game.PlayerX, game.Lane, game.Score, game.Lives, game.Won, game.Lost);
            game.Select(1 - game.Lane);
            game.Step(1f);
            Check(terminal == (game.Elapsed, game.PlayerX, game.Lane, game.Score, game.Lives, game.Won, game.Lost)
                  && game.Effects.Length == 0, $"route {route} changed after result");
        }
        Check((wins, timeouts, deaths) == (37, 56, 163), "unexpected route counts");
        Console.WriteLine($"routes=256 wins={wins} missedGoal={timeouts} depletedLives={deaths}");
    }

    // Use absolute times like the physical tap sequence. Never steer based on hints or scores.
    private enum Strategy { Collect, Crash, Idle }

    private static void Replay(Strategy strategy, int hz, int offsetMs)
    {
        var game = new Simulation();
        int next = strategy == Strategy.Collect ? 1 : 0;
        int pickups = 0, hits = 0, blocks = 0, destroyed = 0;
        string label = $"{strategy} {hz}Hz offset={offsetMs}";
        for (int frame = 0; frame < hz * 27; ++frame)
        {
            if (strategy != Strategy.Idle && next < 8)
            {
                int tapMs = (next == 0 ? 700 : 3000 * next) + offsetMs;
                if (frame * 1000 >= tapMs * hz)
                {
                    game.Select((next & 1) ^ (strategy == Strategy.Crash ? 1 : 0));
                    ++next;
                }
            }
            game.Step(1f / hz);
            foreach (Effect effect in game.Effects)
            {
                switch (effect.Kind)
                {
                    case EffectKind.Crystal: ++pickups; break;
                    case EffectKind.Damage: ++hits; break;
                    case EffectKind.Shield: ++blocks; break;
                    case EffectKind.Destroyed: ++destroyed; break;
                    default: throw new InvalidOperationException("unknown effect");
                }
            }
            if (game.Lost || game.Won) break;
        }
        Check(pickups == game.Gems && hits == 3 - game.Lives && blocks == (game.Shield ? 0 : 1) &&
              destroyed == game.Kills, $"{label} missing or duplicate effect");
        (bool won, int gems, int seconds) = strategy switch
        {
            Strategy.Collect => (true, 8, 25),
            Strategy.Crash => (false, 0, 11),
            _ => (false, 4, 23)
        };
        Check(game.Won == won && game.Lost != game.Won && game.Gems == gems && game.Elapsed == seconds,
              $"{label} gems={game.Gems} lives={game.Lives} elapsed={game.Elapsed}");
        if (hz == 60 && offsetMs == 0)
            Console.WriteLine($"{label} won={game.Won} elapsed={game.Elapsed} gems={game.Gems} " +
                              $"lives={game.Lives} kills={game.Kills} score={game.Score}");
    }

    private static void Identities()
    {
        var game = new Simulation();
        var seen = new HashSet<uint>();
        var active = new HashSet<uint>();
        var current = new HashSet<uint>();
        var kinds = new HashSet<BodyKind>();
        for (int run = 0; run < 2; ++run)
        {
            game.Reset();
            active.Clear();
            Check(seen.Add(game.PlayerId), "reused player identity");
            for (int step = 0; step < 2500; ++step)
            {
                if (step % 300 == 0) game.Select((step / 300) & 1);
                game.Step(0.01f);
                Check(game.Bodies.Length <= Simulation.MaxBodies, "body capacity");
                current.Clear();
                foreach (Body body in game.Bodies)
                {
                    Check(body.Id != 0 && current.Add(body.Id), "invalid or duplicate body identity");
                    Check(active.Contains(body.Id) || seen.Add(body.Id), "retired body identity reused");
                    Check(float.IsFinite(body.X) && float.IsFinite(body.Y), "invalid body position");
                    kinds.Add(body.Kind);
                }
                (current, active) = (active, current);
            }
            Check(game.Won && game.Kills == 8 && game.Score == 1200, "perfect run");
        }
        Check(kinds.SetEquals(Enum.GetValues<BodyKind>()), "body kind missing from perfect runs");
        Console.WriteLine($"distinctObjects={seen.Count} across two rounds");
    }

    public static void Main()
    {
        Controls();
        AllRoutes();
        Identities();
        foreach (int hz in new[] { 30, 60, 90, 120 })
        {
            Replay(Strategy.Idle, hz, 0);
            foreach (int offset in new[] { -500, 0, 500 })
            {
                Replay(Strategy.Collect, hz, offset);
                Replay(Strategy.Crash, hz, offset);
            }
        }
        Console.WriteLine("Starfall CPU rules passed");
    }
}
