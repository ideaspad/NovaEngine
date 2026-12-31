using System;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;

namespace PreviewSample;

// Isolated CPU consumer. No native device, frame submission or presentation.
internal sealed class Host(string root)
{
    private static readonly JsonSerializerOptions Options = new(JsonSerializerDefaults.Web);
    private readonly PreviewLoader loader = new(root);
    private CardGame? game;
    private int generation;
    private ulong tick;

    private object Step(EdgeKind? edge = null, uint x = 0, uint y = 0)
    {
        if (game == null) throw new AssetFault("no_active_game", "");
        const ulong interval = 16_666_667;
        uint[] input = new uint[9 + 64 * 4];
        input[0] = 0x4e470002;
        input[1] = 960;
        input[2] = 540;
        if (edge.HasValue)
        {
            input[4] = 1;
            input[7] = edge == EdgeKind.Capture ? 2u : 0u;
            input[9] = 768u | (uint)edge.Value;
            input[10] = 1;
            input[11] = x;
            input[12] = y;
        }
        if (!GameHost.ValidInput(input)) throw new InvalidDataException("Invalid CPU input");
        uint[] output = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
        output[0] = input[0];
        var frame = new GameFrame(default, ++tick * interval, interval, input, output);
        game.Update(ref frame);
        object[] commands = new object[frame.SpriteCount];
        for (int i = 0; i < frame.SpriteCount; ++i)
        {
            int row = GameFrame.HeaderWords + i * GameFrame.SpriteWords;
            commands[i] = new
            {
                tag = output[row + 7], slot = output[row + 8], rgba = output[row + 6],
                x = BitConverter.UInt32BitsToSingle(output[row + 2]),
                y = BitConverter.UInt32BitsToSingle(output[row + 5]),
                width = BitConverter.UInt32BitsToSingle(output[row]),
                height = BitConverter.UInt32BitsToSingle(output[row + 4])
            };
        }
        return new { tick, commands, game.Clicked, game.Clicks };
    }

    private object Open()
    {
        var snapshot = loader.Prepare();
        var candidate = new CardGame(snapshot);
        loader.Verify(snapshot);
        game = candidate;
        generation++;
        return new
        {
            snapshot.Hashes,
            health = new { game.Health.MaxHp, game.Health.RecoverySpeed },
            cards = game.Cards.Select(c => new
            {
                c.Button.Id, c.Button.Bounds, c.Text, c.Action, c.Effect, c.Count, c.Image,
                panel = Describe(CardGame.PanelRoot, c.Panel.Opacity, c.PanelOpacity),
                sword = Describe(CardGame.SceneRoot, c.Sword.Opacity, c.SwordOpacity)
            }),
            frame = Step()
        };
    }

    private static object Describe(string root, float opacity, EffectiveValue field) =>
        new { root, opacity, field.TypeGuid, field.StableId, field.File, field.Path, field.Layer,
              field.Chain, field.Placements };

    private void Execute(int seq, JsonElement request)
    {
        string? op = request.GetProperty("op").GetString();
        object? data = null, error = null;
        try
        {
            if (op == "open") data = Open();
            else if (op == "tap")
            {
                uint x = request.GetProperty("x").GetUInt32(), y = request.GetProperty("y").GetUInt32();
                data = new { down = Step(EdgeKind.Capture, x, y), up = Step(EdgeKind.Uncapture, x, y) };
            }
            else throw new InvalidDataException("Unknown operation");
        }
        catch (AssetFault failure)
        {
            error = new { failure.Code, failure.File, failure.Path, failure.Offset,
                          chain = failure.Data["chain"] };
        }
        Send(new
        {
            seq, op, process = Environment.ProcessId, generation, source = game?.Source.Digest,
            reads = op == "open" ? loader.Reads : Array.Empty<string>(),
            error, data
        });
    }

    private static void Send(object response)
    {
        Console.WriteLine(JsonSerializer.Serialize(response, Options));
        Console.Out.Flush();
    }

    public static void Main(string[] args)
    {
        if (args.Length != 1) throw new ArgumentException("Supply the project root");
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false, true);
        var host = new Host(args[0]);
        Send(new { process = Environment.ProcessId, scope = "managed-cpu", runtime = Environment.Version.ToString() });
        int seq = 0;
        while (Console.ReadLine() is string line)
        {
            using var doc = JsonDocument.Parse(line);
            host.Execute(++seq, doc.RootElement);
        }
    }
}
