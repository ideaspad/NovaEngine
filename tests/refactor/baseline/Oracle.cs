using System;
using System.Collections.Generic;
using System.IO;
using System.Reflection;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;

// The recorder receives actions only. The separate verifier owns all expected outcomes.
internal static class Oracle
{
    private const ulong Tick = 16_666_667;

    private static uint[] Input()
    {
        uint[] words = new uint[9 + 64 * 4];
        words[0] = 0x4e470002;
        words[1] = 960;
        words[2] = 540;
        return words;
    }

    private static void Edge(uint[] input, EdgeKind kind, uint code, uint x = 0, uint y = 0)
    {
        int offset = 9 + (int)input[4]++ * 4;
        input[offset] = (uint)kind | (kind is EdgeKind.Capture or EdgeKind.Uncapture ? 256u : 0u);
        input[offset + 1] = code;
        input[offset + 2] = x;
        input[offset + 3] = y;
    }

    private static GameFrame MakeFrame(uint[] input, uint[] commands, int index)
    {
        if (!GameHost.ValidInput(input)) throw new InvalidDataException("Invalid CPU input");
        commands[0] = input[0];
        return new GameFrame(default, (ulong)index * Tick, Tick, input, commands);
    }

    private static uint[] Commands() => new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];

    private static object Circuit(string[] actions, bool together)
    {
        var board = new Board();
        // Test-only observation of this Board's model. Do not run a second puzzle to infer the result.
        var model = (Puzzle)typeof(Board).GetField("puzzle", BindingFlags.NonPublic | BindingFlags.Instance)!
                                         .GetValue(board)!;
        var records = new List<object>();
        void Frame(params string[] buttons)
        {
            var input = Input();
            foreach (string button in buttons)
            {
                uint code = button switch { "Right" => 2, "Z" => 5, _ => throw new InvalidDataException(button) };
                Edge(input, EdgeKind.Press, code);
                Edge(input, EdgeKind.Release, code);
            }
            var frame = MakeFrame(input, Commands(), records.Count + 1);
            board.Update(ref frame);
            // Capture before another Update, including before any zero-time draw.
            int[]? socket = null, box = null;
            for (int y = 0; y < Puzzle.Height; ++y)
            for (int x = 0; x < Puzzle.Width; ++x)
            {
                if (model.Target(x, y))
                {
                    if (socket != null) throw new InvalidDataException("Extra socket");
                    socket = [x, y];
                }
                if (model.Box(x, y))
                {
                    if (box != null || model.BoxId(x, y) != 1) throw new InvalidDataException("Unexpected battery");
                    box = [x, y];
                }
            }
            records.Add(new {
                frame = records.Count + 1, actions = buttons, sprites = frame.SpriteCount,
                state = new { level = model.Level, player = new[] { model.PlayerX, model.PlayerY },
                              box, socket, steps = model.Steps, matched = model.Matched, won = model.Won }
            });
        }

        Frame();
        if (together) Frame(actions[0], actions[1]);
        else { Frame(actions[0]); Frame(actions[1]); }
        Frame(actions[2]);
        return records;
    }

    private static object Cards(JsonElement test, JsonElement inputPlan)
    {
        var game = new RewardCards(test.GetProperty("enabled").GetBoolean());
        var tap = inputPlan.GetProperty("tap");
        var input = Input();
        Edge(input, EdgeKind.Capture, 1, tap[0].GetUInt32(), tap[1].GetUInt32());
        Edge(input, EdgeKind.Uncapture, 1, tap[0].GetUInt32(), tap[1].GetUInt32());
        var frame = MakeFrame(input, Commands(), 1);
        game.Tap(ref frame);
        var receipt = test.GetProperty("receipt");
        void Deliver()
        {
            if (receipt.ValueKind == JsonValueKind.Null) return;
            game.Receive(receipt.GetProperty("request").GetString()!,
                         receipt.GetProperty("granted").GetBoolean(), receipt.GetProperty("reason").GetString());
        }
        object Observe()
        {
            var commands = Commands();
            var view = MakeFrame(Input(), commands, 1);
            game.Draw(ref view);
            return new { state = game.State(), commands = commands[..(GameFrame.HeaderWords +
                                                      view.SpriteCount * GameFrame.SpriteWords)] };
        }
        var tapped = Observe();
        Deliver();
        var received = Observe();
        Deliver();  // repeated completion of the same request
        var duplicate = Observe();
        var secondView = Observe();
        game.Advance(inputPlan.GetProperty("elapsedMs").GetInt32() / 1000f);
        var expired = Observe();
        return new { tapped, receipt, received, duplicate, secondView, expired };
    }

    public static void Main(string[] args)
    {
        using var doc = JsonDocument.Parse(File.ReadAllBytes(args[0]));
        var inputs = doc.RootElement;
        var actions = inputs.GetProperty("keyPairs").Deserialize<string[]>()!;
        var cards = new Dictionary<string, object>();
        foreach (JsonElement item in inputs.GetProperty("cases").EnumerateArray())
            cards.Add(item.GetProperty("id").GetString()!, Cards(item, inputs));
        Console.WriteLine(JsonSerializer.Serialize(new {
            separate = Circuit(actions, false), together = Circuit(actions, true), cards
        }));
    }
}
