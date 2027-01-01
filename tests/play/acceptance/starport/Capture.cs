// Test-only managed frame transport. The project and SDK ship as C# sources.
// Compile together to construct the internal GameFrame, as in the model tests.
// Only pointer edges and clock samples enter Update. No expected data is read.
using System;
using System.Collections.Generic;
using System.Text.Json;
using Desktop;
using Nova.Gameplay;

internal record Input(string session, string step, uint width, uint height, ulong dtNs,
                      string edge, int x, int y);
internal record Sprite(uint tag, uint slot, float x, float y, float w, float h, uint alpha);
internal record Sample(Input input, Sprite[] sprites);

internal sealed class Capture
{
    private readonly Game2D game = new Port();
    private ulong clock;

    private Sample Observe(Input item)
    {
        Span<uint> words = stackalloc uint[9 + 64 * 4];
        words.Clear();
        words[0] = 0x4e470002;
        words[1] = item.width;
        words[2] = item.height;
        words[7] = item.edge == "down" ? 2u : 0u;
        foreach (var kind in new[] { EdgeKind.Capture, EdgeKind.Uncapture })
        {
            if (item.edge == "idle" || (kind == EdgeKind.Capture && item.edge == "up") ||
                (kind == EdgeKind.Uncapture && item.edge == "down")) continue;
            int i = 9 + (int)words[4]++ * 4;
            words[i] = (uint)kind | (item.edge == "unpositioned" ? 0u : 256u);
            words[i + 1] = 1;
            words[i + 2] = unchecked((uint)item.x);
            words[i + 3] = unchecked((uint)item.y);
        }
        if (!GameHost.ValidInput(words)) throw new ArgumentException(item.step);
        Span<uint> draws = stackalloc uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
        draws.Clear();
        draws[0] = words[0];
        clock += item.dtNs;
        GameFrame frame = new(default, clock, item.dtNs, words, draws);
        game.Update(ref frame);
        if (frame.ContentVersion != 0) throw new InvalidOperationException("Unexpected theme request");
        Sprite[] sprites = new Sprite[frame.SpriteCount];
        for (int j = 0; j < sprites.Length; ++j)
        {
            var row = draws.Slice(GameFrame.HeaderWords + GameFrame.SpriteWords * j, GameFrame.SpriteWords);
            if (row[1] != 0 || row[3] != 0) throw new InvalidOperationException("Unexpected rotation");
            sprites[j] = new(row[7], row[8], BitConverter.UInt32BitsToSingle(row[2]),
                             BitConverter.UInt32BitsToSingle(row[5]), BitConverter.UInt32BitsToSingle(row[0]),
                             BitConverter.UInt32BitsToSingle(row[4]), row[6] & 255);
        }
        return new(item, sprites);
    }

    public static void Main()
    {
        var sessions = new Dictionary<string, Capture>();
        var inputs = JsonSerializer.Deserialize<Input[]>(Console.OpenStandardInput())!;
        using var writer = new Utf8JsonWriter(Console.OpenStandardOutput());
        writer.WriteStartArray();
        foreach (var input in inputs)
        {
            if (!sessions.TryGetValue(input.session, out var instance))
                sessions[input.session] = instance = new Capture();
            JsonSerializer.Serialize(writer, instance.Observe(input));
        }
        writer.WriteEndArray();
        writer.Flush();
    }
}
