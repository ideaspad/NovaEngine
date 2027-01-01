// CPU-only measurement. The real Board sees pointer edges. A separate run of the
// project's model exposes the score and events that aren't printed on the HUD.
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;
using Desktop;
using Nova.Gameplay;

[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
internal sealed record Input(string session, int frame, int ms, string action, int[] xy);
[JsonUnmappedMemberHandling(JsonUnmappedMemberHandling.Disallow)]
internal sealed record Route(string route, bool pause, Input[] inputs);

internal sealed class Replay(string session)
{
    private readonly Board board = new();
    private readonly Simulation model = new();
    private readonly uint[] edges = new uint[9 + 64 * 4];
    private readonly uint[] words = new uint[GameFrame.HeaderWords + GameFrame.SpriteWords * GameFrame.MaxSprites];
    private readonly Dictionary<uint, int> sprites = new();
    private int frame, ms, pickups, blocks, damage, destroyed;
    private bool paused;

    private void Tick()
    {
        ms += 10;
        Draw(10, []);
        if (paused) return;
        model.Step(0.01f);
        foreach (var effect in model.Effects)
        {
            switch (effect.Kind)
            {
                case EffectKind.Crystal: ++pickups; break;
                case EffectKind.Shield: ++blocks; break;
                case EffectKind.Damage: ++damage; break;
                case EffectKind.Destroyed: ++destroyed; break;
                default: throw new InvalidDataException("unrecognized effect");
            }
        }
    }

    private void Draw(ulong elapsed, int[] xy)
    {
        ++frame;
        edges[0] = 0x4e470002;
        edges[1] = 960;
        edges[2] = 540;
        edges[4] = xy.Length == 0 ? 0u : 2u;
        for (int i = 0; i < edges[4]; ++i)
        {
            int offset = 9 + i * 4;
            edges[offset] = 256u | (uint)(i == 0 ? EdgeKind.Capture : EdgeKind.Uncapture);
            edges[offset + 1] = 1;
            edges[offset + 2] = (uint)xy[0];
            edges[offset + 3] = (uint)xy[1];
        }
        if (!GameHost.ValidInput(edges)) throw new InvalidDataException("invalid pointer frame");
        words[2] = 0;
        GameFrame current = new(default, (ulong)ms * 1_000_000, elapsed * 1_000_000, edges, words);
        board.Update(ref current);
    }

    private uint Word(uint tag, int slot) => words[sprites[tag] + slot];
    private float Number(uint tag, int slot) => BitConverter.UInt32BitsToSingle(Word(tag, slot));

    private object Sample(Input input)
    {
        if (session != input.session || input.ms < ms || input.ms % 10 != 0 ||
            input.ms > 26_000 || input.frame != frame + (input.ms - ms) / 10 + 1 ||
            input.xy.Length != (input.action == "" ? 0 : 2))
            throw new InvalidDataException($"invalid frame {input.frame} in {session}");
        while (ms < input.ms) Tick();
        Draw(0, input.xy);
        switch (input.action)
        {
            case "LAUNCH":
            case "PLAY_AGAIN":
                model.Reset();
                pickups = blocks = damage = destroyed = 0;
                break;
            case "L": model.Select(0); break;
            case "R": model.Select(1); break;
            case "PAUSE": paused = true; break;
            case "RESUME": paused = false; break;
            case "": break;
            default: throw new InvalidDataException($"invalid input {input.action}");
        }
        sprites.Clear();
        int first = -1, length = 0;
        for (int index = 0; index < words[2]; ++index)
        {
            int at = GameFrame.HeaderWords + GameFrame.SpriteWords * index;
            uint tag = words[at + 7];
            sprites.Add(tag, at);
            if (tag is >= 2000 and < 3000)
            {
                if (first < 0) first = at;
                length += GameFrame.SpriteWords;
            }
        }
        string flight = first < 0 ? "" : Convert.ToHexString(
            SHA256.HashData(MemoryMarshal.AsBytes(words.AsSpan(first, length))));
        uint panel = sprites.ContainsKey(3001) ? Word(3001, 8) : 0;
        int lit = 0, stars = 0, lives = 0;
        if (panel != 7)
        {
            for (uint tag = 3010; tag <= 3015; ++tag)
                if (Word(tag, 6) == 0xffffffff && Word(tag, 8) == 2) ++lit;
            for (uint tag = 3016; tag <= 3017; ++tag)
                if (sprites.ContainsKey(tag) && Word(tag, 8) == 5) ++stars;
        }
        if (panel == 0)
            for (uint tag = 3021; tag <= 3023; ++tag)
                if (Word(tag, 6) == 0xffffffff && Word(tag, 8) == 14) ++lives;
        bool shipDrawn = sprites.ContainsKey(2000);
        return new {
            input = new { session, frame, ms, input.action, xy = edges[4] == 0 ? Array.Empty<uint>() : edges[11..13] },
            panel, button = Word(3006, 8), accent = Word(panel == 0 ? 3027u : 3002u, 6),
            lit, stars, lives, shield = panel == 0 && Word(3024, 6) == 0x53e5dbff,
            progress = panel == 0 ? (int)MathF.Round((Number(3030, 2) + 12 - 274) * 2500 / 412) : -1,
            flight, ship = shipDrawn ? Word(2000, 9) : 0,
            shipX = shipDrawn ? Number(2000, 2) + Number(2000, 0) * 0.5f : 0,
            model = new {
                step = (int)MathF.Round(model.Elapsed * 100), gems = model.Gems,
                lives = model.Lives, shield = model.Shield, won = model.Won, lost = model.Lost,
                score = model.Score, kills = model.Kills, pickups, blocks, damage, destroyed
            }
        };
    }

    public static int Main(string[] args)
    {
        try
        {
            foreach (string line in File.ReadLines("inputs.jsonl"))
            {
                var request = JsonSerializer.Deserialize<Route>(line) ?? throw new InvalidDataException();
                var replay = new Replay(request.route + (request.pause ? "-pause" : ""));
                var observations = Array.ConvertAll(request.inputs, replay.Sample);
                Console.WriteLine(JsonSerializer.Serialize(new {
                    format = "starfall.commands.v1", game = "starfall", baseline = "1dcaa0d",
                    trial = args[0] == "trial", request.route, request.pause, frames = observations
                }));
            }
            return 0;
        }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            return 2;
        }
    }
}
