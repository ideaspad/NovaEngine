using System.Text.Json;
using Nova.Application;

namespace Check;

internal static class Routes
{
    private static readonly string[] Named =
        ["LRLRLLRL", "LRLRLRRL", "LRLRLRLL", "LRLRLRLR", "RLRLRLRL", "LLLLLLLL", "midpoint"];

    private static int Balance(string root, int? gems = null)
    {
        var path = Path.Combine(root, "badge", "ledger", "ledger.json");
        var data = JsonElement.Parse(File.ReadAllBytes(path)).GetProperty("data");
        int balance = data.GetProperty("balance").GetInt32();
        var receipts = data.GetProperty("requests");
        if (receipts.GetArrayLength() != balance ||
            gems.HasValue && (receipts[0].GetProperty("crystals").GetInt32() != gems ||
                              receipts[0].GetProperty("state").GetString() != "claimed"))
            throw new InvalidDataException("Receipt differs from the played route.");
        return balance;
    }

    internal static object Run(StartInfo info, JsonElement plan, TextWriter trace)
    {
        string route = plan.GetProperty("route").GetString()!;
        info = info with { SaveRoot = Path.Combine(info.SaveRoot, route) };
        using var game = new Driver(info, route, Named.Contains(route) ? trace : null);
        game.Step();
        game.Step(500);
        foreach (uint id in new uint[] { 16, 17, 18 })
            game.Check(game.Cell(2000 + id, 9) == id && BitConverter.UInt32BitsToSingle(game.Cell(2000 + id, 2)) == 388,
                       "hangar origin + 20px + 48px rotated half width");
        game.Tap(480, 490);
        uint player = game.Cell(2000, 9);
        int tick = 0;

        void Advance(int to)
        {
            while (tick < to)
            {
                int batch = Math.Min(15, to - tick);
                game.Step(batch * 10);
                tick += batch;
#if !NOVA_PACK_ONLY
                game.Check(game.State.GetProperty("ticks").GetInt32() == tick, $"time at tick {tick}");
#endif
            }
        }

        var actions = plan.GetProperty("actions").EnumerateArray()
            .Where(a => a.GetProperty("action").GetString() is not ("LAUNCH" or "PLAY_AGAIN")).ToList();
        foreach (var crossing in plan.GetProperty("crossings").EnumerateArray())
        {
            int next = crossing.GetProperty("step").GetInt32();
            while (actions.Count > 0 && actions[0].GetProperty("step").GetInt32() <= next)
            {
                var input = actions[0];
                actions.RemoveAt(0);
                Advance(input.GetProperty("step").GetInt32());
                if (input.TryGetProperty("waitMs", out var wait))
                {
                    game.Step(wait.GetInt32());
                    game.Check(game.Cell(3001, 8) == 15, "pause indicator");
                }
                bool toggle = input.GetProperty("action").GetString() is "PAUSE" or "RESUME";
                game.Tap(input.GetProperty("x").GetInt32(), input.GetProperty("y").GetInt32(), toggle ? 25 : 0);
#if !NOVA_PACK_ONLY
                game.Check(game.State.GetProperty("ticks").GetInt32() == tick, "input advanced time");
#endif
            }
            Advance(next);
            if (crossing.GetProperty("lives").GetInt32() > 0)
                game.Check(BitConverter.UInt32BitsToSingle(game.Cell(2000, 2)) + 34 == crossing.GetProperty("x").GetInt32(),
                           "flight position");
#if !NOVA_PACK_ONLY
            foreach (var key in new[] { "x", "gems", "lives", "shield" })
                game.Check(JsonElement.DeepEquals(game.State.GetProperty(key), crossing.GetProperty(key)),
                           $"bad {key} at {tick}");
#endif
        }

        var final = plan.GetProperty("result");
        Advance(final.GetProperty("step").GetInt32());
        int gems = final.GetProperty("gems").GetInt32();
        bool won = final.GetProperty("won").GetBoolean();
        game.Check(game.Cell(3001, 8) == (won ? 9 : 10), "wrong result panel");
        for (uint i = 0; i < 6; i++)
            game.Check((game.Cell(3010 + i, 6) == 0xffffffff) == (i < gems), "lit socket");
        game.Check(game.InRange(3016, 3017) == Math.Max(0, gems - 6), "bonus stars");
        game.Check(game.InRange(3500, 3511) == 0 && Balance(info.SaveRoot) == 0, "automatic credit");
#if !NOVA_PACK_ONLY
        game.Check(game.State.GetProperty("screen").GetString() == (won ? "Won" : "Lost"), "outcome");
        game.Check(game.State.GetProperty("score").GetInt32() == gems * 100 + game.State.GetProperty("kills").GetInt32() * 50,
                   "score");
#endif
        game.Tap(757, 366, 10);
        game.Check(game.InRange(3500, 3511) == (won ? 12 : 0), "credit feedback");
        if (won)
        {
            game.Check(Balance(info.SaveRoot, gems) == 1, "missing credit");
#if !NOVA_PACK_ONLY
            game.Check(game.App.Inspect().Decision is { Target: "badge", Action: "claim", Accepted: true,
                Before: 0, After: 1, Feedback: true }, "wrong business evidence");
#endif
            for (int i = 0; i < 4; i++) game.Step(125);
            game.Check(game.InRange(3500, 3511) == 0, "stars did not expire");
        }
        game.Tap(757, 366, 10);
        game.Check(Balance(info.SaveRoot) == (won ? 1 : 0) && game.InRange(3500, 3511) == 0,
                   "duplicate or unqualified grant");
        if (Named.Contains(route))
        {
            game.Tap(480, 490);
            game.Check(game.Cell(3101, 8) == 8, "return");
            game.Tap(480, 490);
        }
        else
        {
            game.Tap(480, 366, 120);
            game.Check(game.Cell(2000, 9) != player, "retry reused its ship");
        }
        game.Check(BitConverter.UInt32BitsToSingle(game.Cell(2000, 2)) + 34 == 336, "wrong starting lane");
#if !NOVA_PACK_ONLY
        var reset = game.State;
        game.Check(reset.GetProperty("gems").GetInt32() == 0 && reset.GetProperty("shield").GetBoolean() &&
                   reset.GetProperty("lives").GetInt32() == 3 && reset.GetProperty("ticks").GetInt32() == 0,
                   "retry leaked state");
#endif
        return new { route, tick, won, gems, frames = game.Number, peak = game.Peak, commands = game.Digest() };
    }
}
