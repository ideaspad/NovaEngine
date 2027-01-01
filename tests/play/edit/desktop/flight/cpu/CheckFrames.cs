#nullable enable
using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Assets;
using Nova.Gameplay;
using Nova.Language;

namespace Live;

// Observe only the actual SDK command buffer, never a display or presentation receipt.
internal static class CheckFrames
{
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong dt,
                                              ReadOnlySpan<uint> input, Span<uint> commands);

    private static void Check(bool valid, string detail)
    {
        if (!valid) throw new InvalidDataException(detail);
    }

    private static string Hash(ReadOnlySpan<byte> data) => Convert.ToHexStringLower(SHA256.HashData(data));

    private static void Stage(GameView game, string root, string name)
    {
#if NOVA_PACK_ONLY
        var receipt = JsonElement.Parse(File.ReadAllBytes(Path.Combine(root, "releases", name, "receipt.json")));
        game.Stage(Path.Combine(root, "player", name), receipt.GetProperty("contentRevision").GetString(),
                   receipt.GetProperty("buildId").GetString());
#else
        game.Stage(Path.Combine(root, "sources", name), null, null);
#endif
    }

    private static ulong clock;
    private static (string Rows, string View, int Count) Draw(GameView game, JsonElement spec,
                                                              ulong dt, float proportion)
    {
        Span<uint> input = stackalloc uint[9];
        Span<uint> words = stackalloc uint[3 + GameFrame.MaxSprites * 10];
        input.Clear();
        words.Clear();
        words[0] = input[0] = 0x4e470002;
        input[1] = 960;
        input[2] = 540;
        var frame = NewFrame(default, clock += dt, dt, input, words);
        var view = JsonSerializer.SerializeToElement(game.Draw(ref frame));
#if NOVA_PACK_ONLY
        const string revision = "contentRevision";
#else
        const string revision = "sourceRevision";
#endif
        Check(view.GetProperty("revision").GetString() == spec.GetProperty(revision).GetString(), "revision");
        var items = view.GetProperty("items");
        int count = items.GetArrayLength();
        Check(count == spec.GetProperty("order").GetArrayLength(), "ship count");
        var tags = new HashSet<uint>();
        int hulls = 0;
        for (int i = 0; i < frame.SpriteCount; ++i)
        {
            var row = words.Slice(3 + 10 * i, 10);
            Check(tags.Add(row[7]) && row[8] is 0 or 1 or 2 or 5 or 6, "tag or texture");
            if (row[9] == 0) continue;
            var item = items[hulls];
            string local = spec.GetProperty("order")[hulls].GetString()!;
            float dx = spec.GetProperty("dx")[hulls].GetSingle() * proportion;
            float x = 320 + dx, y = 126 + hulls * 144;
            Check(item.GetProperty("placement").GetString() == local && row[9] == uint.Parse(local)
                  && row[8] == 1 && row[7] == 2000 + row[9], "ship identity");
            Check(item.GetProperty("speed").GetSingle() == spec.GetProperty("speed")[hulls].GetSingle()
                  && item.GetProperty("dx").GetSingle() == dx && item.GetProperty("x").GetSingle() == x
                  && item.GetProperty("y").GetSingle() == y, "measured displacement");
            var matrix = MemoryMarshal.Cast<uint, float>(row[..6]);
            Check(matrix.SequenceEqual([0f, -96f, x + 48, 96f, 0f, y - 48]), "hull transform");
            ++hulls;
        }
        Check(hulls == count && frame.SpriteCount <= 128, "missing hull or sprite overflow");
        string rows = Hash(MemoryMarshal.AsBytes(words[..(3 + 10 * frame.SpriteCount)]));
        return (rows, view.GetRawText(), frame.SpriteCount);
    }

    private static void Main(string[] args)
    {
        string root = args[0];
        byte[] raw = File.ReadAllBytes(Path.Combine(root, "result.json"));
        Check(Hash(raw) == args[1], "unexpected Hangar recording");
        var cases = JsonElement.Parse(raw).GetProperty("cases");
        using var game = new GameView();
        var results = new Dictionary<string, object>();
        foreach (var name in new[] { "initial", "added", "speed-80", "speed-60", "reordered", "inherited",
                                     "template-60", "default-15", "retired", "remapped", "sorted-80",
                                     "without-18", "sorted-19", "undone" })
        {
            var spec = cases.GetProperty(name);
            Stage(game, root, name);
            var zero = Draw(game, spec, 0, 0);
            game.Accept();
            Check(zero == Draw(game, spec, 0, 0), "changed initial frame");
            var step = Draw(game, spec, 500_000_000, 1);
            game.Accept();
            Check(step == Draw(game, spec, 0, 1) && zero.Rows != step.Rows, "changed paused frame");
            results.Add(name, new { count = step.Count, start = zero.Rows, moved = step.Rows });
        }

        var added = cases.GetProperty("added");
        Stage(game, root, "added");
        var start = Draw(game, added, 0, 0);
        game.Accept();
        var pixel = Draw(game, added, 25_000_000, 0.05f);
        Check(pixel.Rows != start.Rows, "lost one pixel");
        Stage(game, root, "speed-80");
        Draw(game, cases.GetProperty("speed-80"), 500_000_000, 1);
        game.Discard();
        Check(pixel == Draw(game, added, 0, 0.05f), "discard changed current World");
#if !NOVA_PACK_ONLY
        try
        {
            game.Stage(Path.Combine(root, "negative"), null, null);
            throw new InvalidDataException("negative speed accepted");
        }
        catch (AssetFault error) when (error.Code == "field_out_of_range"
                                       && error.Path == "/children/2/overrides/0/value") { }
        Check(pixel == Draw(game, added, 0, 0.05f), "negative speed changed current World");
#endif
        Console.WriteLine(JsonSerializer.Serialize(new { ok = true, cases = results, onePixel = pixel.Rows }));
    }
}
