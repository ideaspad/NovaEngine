using System;
using System.IO;
using System.Text.Json;

namespace Desktop;

// The two step_host_a bodies are adapted from the pinned scripts by run.py.
// Model only a live entity. Count actual calls, independently of state.events.
internal sealed partial class Legacy
{
    private Legacy state => this;
    private readonly ulong worldKey = 0x0000000100000001UL;
    private readonly ulong entityHandle = 0x000000020000002AUL;
    public int tick, score, x = 360, y = 640, actionSeq, events, reserved, total;

    private bool nova_host_validate_entity(ulong world, ulong entity) =>
        worldKey == world && entityHandle == entity;

    private void nova_host_emit_score_event(ulong world, ulong entity, int at, int value, int position)
    {
        if (!nova_host_validate_entity(world, entity) || (at, value, position) != (tick, score, x))
            throw new InvalidOperationException("bad reference score event");
        ++total;
    }
}

internal static class Compare
{
    private static readonly Round game = new();
    private static Legacy script = new();
    private static int steps, rounds, checkpoints;

    private static void Reset(Mode mode)
    {
        game.Reset(mode);
        script = new Legacy();
        if (game.Mode != mode) throw new InvalidOperationException("mode switch failed");
        ++rounds;
        CompareState();
    }

    private static void CompareState()
    {
        int raw = script.reserved;
        int view = raw & 15;
        bool won = view == (game.Mode == Mode.Gate ? 1 : 2);
        bool lost = view == (game.Mode == Mode.Gate ? 2 : 3);
        var expected = (script.tick, script.score, script.x, script.y, script.actionSeq,
                        script.events, script.total, raw, view, (raw >> 4) & 4095, raw >> 16, won, lost);
        var actual = (game.Tick, game.Score, game.X, game.Y, game.Actions, game.Events, game.Total,
                      game.Reserved, game.View, game.Slot, game.Counter, game.Won, game.Lost);
        if (expected != actual)
            throw new InvalidOperationException($"{game.Mode} round {rounds} expected {expected}, got {actual}");
    }

    private static void Step(int clicks)
    {
        int tick = script.tick + 1;
        int previous = script.total;
        int result = game.Mode == Mode.Gate ? script.Gate(tick, clicks) : script.Relay(tick, clicks);
        if (result != 0 || script.total - previous != script.events)
            throw new InvalidOperationException("bad reference execution");
        game.Step(tick, clicks);
        ++steps;
        CompareState();
    }

    private static int Read(string field) => field switch
    {
        "x" => game.X, "y" => game.Y, "tick" => game.Tick, "actions" => game.Actions,
        "events" => game.Events, "total" => game.Total, "score" => game.Score,
        "view" => game.View, "slot" => game.Slot, "counter" => game.Counter,
        _ => throw new InvalidOperationException($"unknown checkpoint {field}")
    };

    // Reuse the original probes/new-game/verify.py expectations. Mirror play.js:
    // a first touch has already scored in A, gaps run empty ticks, a successful
    // change resets the game and queued clicks. No package loading is simulated.
    private static void HistoricalReplay()
    {
        using var data = JsonDocument.Parse(File.ReadAllText("scenarios.json"));
        foreach (string profile in new[] { "C11", "C21" })
        {
            Reset(Mode.Gate);
            Step(1);
            int pending = 0;
            foreach (JsonElement item in data.RootElement.GetProperty(profile).EnumerateArray())
            {
                if (item.TryGetProperty("load", out var load))
                {
                    if (item.GetProperty("rc").GetInt32() == 0)
                    {
                        Reset(load.GetString() == "A" ? Mode.Gate : Mode.Relay);
                        pending = 0;
                    }
                }
                else
                {
                    if (item.TryGetProperty("touch", out _) || item.TryGetProperty("queue", out _)) ++pending;
                    if (item.GetProperty("tick").ValueKind == JsonValueKind.Number)
                    {
                        int target = item.GetProperty("tick").GetInt32();
                        while (script.tick + 1 < target) Step(0);
                        Step(item.GetProperty("clicks").GetInt32() + pending);
                        pending = 0;
                    }
                }
                foreach (var field in item.GetProperty("expect").EnumerateObject())
                {
                    if (field.Name == "text") continue; // UI belongs to the platform tests.
                    if (Read(field.Name) != field.Value.GetInt32())
                        throw new InvalidOperationException($"{profile} checkpoint failed: {item}");
                }
                ++checkpoints;
            }
        }
    }

    // Exhaust all six-beat traces over silence, a normal tap, a double tap
    // and the original host's maximum burst. Repeat across each timeout.
    private static void Sweep(Mode mode, int deadline)
    {
        int[] bursts = { 0, 1, 2, 32 };
        foreach (int start in new[] { 1, deadline - 5 })
        {
            for (int pattern = 0; pattern < 4096; ++pattern)
            {
                Reset(mode);
                for (int tick = 1; tick < start; ++tick) Step(0);
                for (int i = 0; i < 6; ++i) Step(bursts[(pattern >> (2 * i)) & 3]);
                Step(32);
                Step(0);
            }
        }
        // Sweep every valid count and every legal first-to-second tap delay.
        for (int clicks = 0; clicks <= 32; ++clicks)
        {
            for (int delay = 1; delay <= deadline; ++delay)
            {
                Reset(mode);
                Step(clicks);
                for (int i = 1; i < delay; ++i) Step(0);
                Step(1);
            }
        }
    }

    public static void Main()
    {
        HistoricalReplay();
        Sweep(Mode.Gate, 120);
        Sweep(Mode.Relay, 48);
        Console.WriteLine($"Gate/Relay CPU comparison passed: checkpoints={checkpoints} rounds={rounds} steps={steps}");
    }
}
