using System;
using Desktop;
using Nova.Gameplay;

// TEST-010-02,05,06,13. Exercise the actual managed board and UI against
// in-memory frame commands. Rendering and device checks are separate.
internal sealed class HudTests(uint width, uint height)
{
    private readonly Board board = new();
    private readonly Viewport viewport = new(width, height);
    private readonly uint[] commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    private ulong now;
    private int peakHud, peakFrame;

    private static void Check(bool ok, string message)
    {
        if (!ok) throw new InvalidOperationException(message);
    }

    private ReadOnlySpan<uint> Find(uint tag)
    {
        for (int i = 0; i < commands[2]; ++i)
        {
            var row = commands.AsSpan(GameFrame.HeaderWords + i * GameFrame.SpriteWords, GameFrame.SpriteWords);
            if (row[7] == tag) return row;
        }
        throw new InvalidOperationException($"Missing draw {tag} at {now} ns.");
    }

    private void Frame(int x = 0, int y = 0, bool down = false, bool up = false, ulong elapsed = 0)
    {
        now += elapsed;
        Span<uint> input = stackalloc uint[9 + 64 * 4];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = width;
        input[2] = height;
        input[7] = down && !up ? 2u : 0u;
        for (int kind = 2; kind <= 3; ++kind)
        {
            if (kind == 2 ? !down : !up) continue;
            int n = 9 + (int)input[4]++ * 4;
            input[n] = 256 | (uint)kind;
            input[n + 1] = 1;
            input[n + 2] = (uint)MathF.Round(viewport.Px(x));
            input[n + 3] = (uint)MathF.Round(viewport.Py(y));
        }
        Check(GameHost.ValidInput(input), "Invalid frame fixture");
        commands[2] = 0;
        GameFrame frame = new(default, now, elapsed, input, commands);
        board.Update(ref frame);
        int hud = 0;
        for (int i = 0; i < frame.SpriteCount; ++i)
        {
            var row = commands.AsSpan(GameFrame.HeaderWords + i * GameFrame.SpriteWords, GameFrame.SpriteWords);
            if (row[7] < 3000) continue;
            ++hud;
            Check(row[9] == 0, "HUD acquired a world object");
            float determinant = BitConverter.UInt32BitsToSingle(row[0]) * BitConverter.UInt32BitsToSingle(row[4]) -
                                BitConverter.UInt32BitsToSingle(row[1]) * BitConverter.UInt32BitsToSingle(row[3]);
            Check(float.IsFinite(determinant) && determinant != 0, "Degenerate HUD transform");
        }
        peakFrame = Math.Max(peakFrame, frame.SpriteCount);
        peakHud = Math.Max(peakHud, hud);
        Check(hud is > 0 and <= 40, "HUD sprite budget");
    }

    private void Expect(uint panel, uint button, uint color)
    {
        Check(Find(3006)[8] == button, "Wrong primary action");
        Check(Find(panel == 0 ? 3027u : 3002u)[6] == color, "Wrong state color");
        if (panel != 0) Check(Find(3001)[8] == panel, "Wrong panel");
    }

    private void Run()
    {
        Frame();
        Expect(7, 8, 0x53e5dbff);
        Frame(480, 366, down: true);
        Check(MathF.Abs(BitConverter.UInt32BitsToSingle(Find(3006)[5]) - viewport.Py(333)) < 0.01f,
              "Press feedback");
        Frame(750, 366, up: true);
        Expect(7, 8, 0x53e5dbff);
        Frame(480, 366, down: true);
        Frame(); // loss of capture, no release
        Frame(480, 366, up: true);
        Expect(7, 8, 0x53e5dbff);
        Frame(480, 366, down: true, up: true);
        Expect(0, 12, 0x53e5dbff);

        Frame(902, 45, down: true);
        Frame(902, 45, up: true);
        Expect(15, 13, 0xffd16bff);
        for (int i = 0; i < 260; ++i) Frame(elapsed: 100_000_000);
        Expect(15, 13, 0xffd16bff);
        Frame(480, 366, down: true, up: true);
        Expect(0, 12, 0x53e5dbff);
        Frame(elapsed: 100_000_000);
        Check(Find(2100)[6] == 0x31eedd11u, "Pause press changed the player's lane");

        // Standing still consumes the shield, then the hearts.
        for (int i = 1; i < 70; ++i) Frame(elapsed: 100_000_000);
        Check(Find(3024)[6] == 0x344765ff && Find(3021)[6] == 0xffffffff, "Shield state");
        for (int i = 70; i < 130; ++i) Frame(elapsed: 100_000_000);
        Check(Find(3023)[6] != 0xffffffff, "Heart did not dim");
        for (int i = 130; i < 250; ++i) Frame(elapsed: 100_000_000);
        Expect(10, 11, 0xff6688ff);

        Frame(480, 366, down: true, up: true);
        Expect(0, 12, 0x53e5dbff);
        Check(Find(3024)[6] == 0x53e5dbff && Find(3023)[6] == 0xffffffff, "Retry health");
        for (int i = 0; i < 250; ++i)
        {
            bool steer = i % 30 == 0;
            Frame(i / 30 % 2 == 0 ? 336 : 624, 400, steer, steer, 100_000_000);
        }
        Expect(9, 11, 0x8cfc9fff);
        Check(Find(3015)[6] == 0xffffffff && Find(3017)[8] == 5, "Goal and bonus");
        Frame(480, 366, down: true, up: true);
        Expect(0, 12, 0x53e5dbff);
        Check(Find(3010)[6] != 0xffffffff, "Retry crystals");
        Console.WriteLine($"Starfall HUD {width}x{height} passed, peak HUD={peakHud}, frame={peakFrame}");
    }

    public static void Main()
    {
        new HudTests(960, 540).Run();
        new HudTests(2340, 1080).Run();
        new HudTests(1080, 2400).Run();
        new HudTests(320, 180).Run();
    }
}
