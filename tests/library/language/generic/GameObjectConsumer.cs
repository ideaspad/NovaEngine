using System;
using Nova.Gameplay;

// Supply wire buffers in the same assembly as the copied SDK sources.
// The separate CoreCLR integration exercises the native host.
internal static class GameObjectConsumer
{
    private const uint Protocol = 0x4e470002;

    private static void Check(bool condition, string field)
    {
        if (!condition) throw new Exception(field);
    }

    private static uint[] Input()
    {
        uint[] words = new uint[9 + 64 * 4];
        words[0] = Protocol;
        words[1] = 960;
        words[2] = 540;
        words[3] = 1;
        words[4] = 64;
        words[6] = 1u << 31;
        words[8] = 1u << 30;
        words[^4] = 0x302;
        words[^3] = 63;
        words[^2] = unchecked((uint)-7);
        words[^1] = 19;
        Check(GameHost.ValidInput(words), "full input");
        Check(!GameHost.ValidInput(words.AsSpan(0, words.Length - 1)), "short input");
        foreach ((int index, uint value) in new (int, uint)[] {
            (0, 0x4e470001), (1, 0), (2, 0), (3, 2), (4, 65),
            (words.Length - 4, 4), (words.Length - 4, 0x402), (words.Length - 3, 64)
        })
        {
            uint original = words[index];
            words[index] = value;
            Check(!GameHost.ValidInput(words), "bad input accepted");
            words[index] = original;
        }
        return words;
    }

    private static void Main()
    {
        try { _ = new GameObject2D(0); throw new Exception("zero object ID"); }
        catch (ArgumentOutOfRangeException) { }

        uint[] input = Input();
        uint[] commands = new uint[3 + 128 * 10];
        commands[0] = Protocol;
        var hero = new GameObject2D(uint.MaxValue, 15) { X = -7, Y = 19, Width = 8, Height = 9 };
        var frame = new GameFrame(default, 11, 2, input, commands);
        Check(frame.Width == 960 && frame.Height == 540 && frame.TimeNs == 11 && frame.ElapsedNs == 2, "clock");
        Check(frame.Pressed == (1ul << 63) && frame.Captured == (1ul << 62), "high input bits");
        Check(frame.EdgeCount == 64 && frame.ReadEdge(63) == new Edge(EdgeKind.Capture, 63, true, -7, 19, true),
              "last edge");
        try { frame.ReadEdge(64); throw new Exception("out of bounds edge"); }
        catch (ArgumentOutOfRangeException) { }
        frame.ContentVersion = 1;
        hero.Draw(ref frame);
        Check(frame.SpriteCount == 1 && frame.RemainingSprites == 127, "initial count");
        Check(commands.AsSpan(0, 13).SequenceEqual(new uint[] {
            Protocol, 1, 1, 0x41000000, 0, 0xc0e00000, 0, 0x41100000, 0x41980000,
            0xffffffff, uint.MaxValue, 15, uint.MaxValue
        }), "first sprite layout");

        var alias = frame;
        var before = (uint[])commands.Clone();
        try { alias.Transform(2, 1, 0, 0, 0, 1, 0, objectId: hero.ObjectId); throw new Exception("duplicate"); }
        catch (InvalidOperationException) { }
        try { frame.Draw(3, 1, 2, 3, 4, texture: 16); throw new Exception("texture"); }
        catch (ArgumentOutOfRangeException) { }
        try { frame.Draw(4, float.NaN, 2, 3, 4); throw new Exception("NaN"); }
        catch (ArgumentException) { }
        Check(commands.AsSpan().SequenceEqual(before), "rejection changed output");

        // R01 positional calls remain transient even with identical tags.
        alias.Draw(hero.Tag, 1, 2, 3, 4, 0xf0e0d0c0);
        frame.Draw(hero.Tag, 1, 2, 3, 4);
        Check(frame.SpriteCount == 3 && commands[19] == 0xf0e0d0c0 && commands[21] == 0 &&
              commands[22] == 0 && commands[32] == 0, "transient draws");
        while (frame.RemainingSprites > 0)
            frame.Draw(1, 1, 2, 3, 4, objectId: (uint)frame.SpriteCount);
        Check(commands[^1] == 127, "last sprite");
        try { frame.Draw(1, 1, 2, 3, 4); throw new Exception("overflow"); }
        catch (InvalidOperationException) { }
        Check(frame.SpriteCount == 128 && commands[^1] == 127, "full commands changed");

        // Reset only the count, as GameHost does. IDs in unused rows must not leak.
        commands[2] = 0;
        var next = new GameFrame(default, 12, 1, input, commands);
        hero.X += 10;
        hero.Texture = 3;
        hero.Rgba = 0x44556677;
        hero.Tag = 10;
        next.Transform(10, 1, 2, 3, 4, 5, 6, texture: 2, objectId: 9);
        hero.Draw(ref next);
        Check(next.SpriteCount == 2 && commands[4] == 0x40000000 && commands[11] == 2 && commands[12] == 9 &&
              commands[15] == 0x40400000 && commands[19] == hero.Rgba && commands[20] == 10 &&
              commands[21] == 3 && commands[22] == hero.ObjectId, "reordered objects");
        hero.Visible = false;
        commands[2] = 0;
        var hidden = new GameFrame(default, 13, 1, input, commands);
        hero.Draw(ref hidden);
        Check(hidden.SpriteCount == 0 && hero.X == 3, "hidden object");
        hero.Visible = true;
        var shown = new GameFrame(default, 14, 1, input, commands);
        hero.Draw(ref shown);
        Check(shown.SpriteCount == 1 && commands[11] == 3 && commands[12] == hero.ObjectId, "shown object");
    }
}
