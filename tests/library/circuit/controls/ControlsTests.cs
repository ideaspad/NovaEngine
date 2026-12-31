using System;
using Desktop;
using Nova.Gameplay;

// LBFRAME-02. Exercise the UI capture and release contract at non-native scales.
// The separate Circuit frame test covers the board's presentation and route.
internal sealed class ControlsTests(uint width, uint height)
{
    private readonly Controls controls = new();
    private readonly Puzzle puzzle = new();
    private readonly Viewport2D v = new(width, height, 960, 540);
    private readonly uint[] commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    private int peak;

    private static void Check(bool pass, string message)
    {
        if (!pass) throw new InvalidOperationException(message);
    }

    private readonly record struct Input(float X, float Y, bool Down, int Slot = 1, bool Keyboard = false);
    private ulong held;

    private void Frame(params Input[] events)
    {
        Span<uint> input = stackalloc uint[9 + 4 * 64];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = width;
        input[2] = height;
        input[4] = (uint)events.Length;
        for (int i = 0; i < events.Length; ++i)
        {
            var edge = events[i];
            int n = 9 + 4 * i;
            if (edge.Keyboard)
            {
                input[n] = (uint)(edge.Down ? EdgeKind.Press : EdgeKind.Release);
                input[n + 1] = (uint)edge.Slot;
                continue;
            }
            ulong pointer = 1UL << edge.Slot;
            held = edge.Down ? held | pointer : held & ~pointer;
            input[n] = 256u | (uint)(edge.Down ? EdgeKind.Capture : EdgeKind.Uncapture);
            input[n + 1] = (uint)edge.Slot;
            input[n + 2] = (uint)MathF.Round(v.Px(edge.X));
            input[n + 3] = (uint)MathF.Round(v.Py(edge.Y));
        }
        input[7] = (uint)held;
        input[8] = (uint)(held >> 32);
        Check(GameHost.ValidInput(input), "Malformed test edges");
        commands[2] = 0;
        GameFrame frame = new(default, 0, 0, input, commands);

        controls.Update(ref frame, v, puzzle);
        controls.Draw(ref frame, v, puzzle);
        peak = Math.Max(peak, frame.SpriteCount);
        Check(frame.SpriteCount <= 38, "Panel sprite budget");
        for (int i = 0; i < frame.SpriteCount; ++i)
        {
            var row = commands.AsSpan(GameFrame.HeaderWords + i * GameFrame.SpriteWords, GameFrame.SpriteWords);
            Check(row[9] == 0 && row[8] < 16, "Unexpected world object or texture");
            for (int j = 0; j < i; ++j)
                Check(row[7] != commands[GameFrame.HeaderWords + j * GameFrame.SpriteWords + 7], "Duplicate tag");
        }
    }

    private ReadOnlySpan<uint> Find(uint tag)
    {
        for (int i = 0; i < commands[2]; ++i)
        {
            var row = commands.AsSpan(GameFrame.HeaderWords + i * GameFrame.SpriteWords, GameFrame.SpriteWords);
            if (row[7] == tag) return row;
        }
        return default;
    }

    private static Input Key(int code, bool down = true) => new(0, 0, down, code, true);

    private void Tap(int x, int y) => Frame(new Input(x, y, true), new Input(x, y, false));

    private void Solve(string path)
    {
        foreach (char move in path)
        {
            switch (move)
            {
                case 'U': Tap(780, 186); break;
                case 'D': Tap(780, 338); break;
                case 'L': Tap(704, 262); break;
                case 'R': Tap(856, 262); break;
                default: throw new ArgumentException("Unexpected direction");
            }
        }
        Check(puzzle.Won && puzzle.Steps == path.Length, "Unexpected route outcome");
    }

    private void Run()
    {
        Input right = new(856, 262, true);
        Input released = right with { Down = false };
        Frame();
        Check(Find(3010)[6] == 0xffd56bff && Find(3011)[6] == 0x314866ff, "Level progress");
        Tap(55, 80);
        Check(!controls.Consumed(0) && !controls.Consumed(1), "Board gesture intercepted");
        Tap(700, 433);
        Check(controls.Consumed(0) && controls.Consumed(1) && !puzzle.CanUndo, "Disabled undo clicked through");
        Frame(right);
        Check(puzzle.Steps == 0 && Find(3002)[6] != 0xffffffff, "Acted on press");
        Frame(new Input(704, 262, false));
        Check(puzzle.Steps == 0 && controls.Consumed(0), "Release on different button");
        Frame(right);
        held = 0;
        Frame();
        Frame(released);
        Check(puzzle.Steps == 0, "Late release after capture loss");
        Frame(right, released, right, released);
        Check(puzzle.Steps == 2 && puzzle.Box(5, 3), "Two taps in one frame");
        Tap(700, 433);
        Check(puzzle.Steps == 1 && puzzle.Box(4, 3), "Undo push");
        Tap(860, 433);
        Check(puzzle.Steps == 0, "Reset");
        Frame(Key(7), Key(0), Key(2, false));
        Check(puzzle.Steps == 0 && puzzle.Level == 1 && !controls.Consumed(1), "Ignored input");
        Frame(right, Key(3), released); // wall to right of (2,2)
        Check(puzzle.PlayerY == 2 && puzzle.PlayerX == 2 && controls.Consumed(1), "Key/click order");
        Frame(Key(4), Key(1), Key(2), Key(5));
        Check(puzzle.PlayerX == 1 && puzzle.PlayerY == 3 && puzzle.Steps == 3, "Arrow keys and undo");
        Frame(Key(6), Key(8), Key(10), Key(9), Key(11));
        Check(puzzle.Steps == 4 && puzzle.PlayerX == 2 && puzzle.PlayerY == 3, "Reset and WASD");
        Frame(Key(6));
        Frame(right, released, right, released, right, released,
              new Input(860, 433, true), new Input(860, 433, false));
        Check(puzzle.Won && Find(3007)[8] == 10 && Find(3001).IsEmpty && Find(3010)[6] == 0x46e0b6ff,
              "Stale click crossed victory");
        Tap(700, 433);
        Check(!puzzle.Won && puzzle.Steps == 2, "Undo after victory");
        Frame(right, released, Key(7));
        Check(puzzle.Level == 2 && puzzle.Steps == 0 && Find(3011)[6] == 0xffd56bff, "Next level");
        Solve("DRRDRULLLUURRR");
        Tap(780, 262);
        Check(puzzle.Level == 3 && puzzle.Steps == 0, "Next button");
        Solve("ULLDLURDDRRRLUURRDDRUU");
        Check(Find(3007)[8] == 11 && Find(3012)[6] == 0x46e0b6ff, "Replay button");
        Tap(780, 262);
        Check(puzzle.Level == 1 && puzzle.Steps == 0 && !puzzle.CanUndo, "Replay state");
        Frame(right, Key(6));
        Frame(released);
        Check(puzzle.Steps == 0 && controls.Consumed(0), "Interrupted gesture after reset");

        // Exercise every decimal digit, including the densest display and the overflow sign.
        for (int step = 1; step <= 1000; ++step)
        {
            Check(puzzle.Move(step % 2 == 0 ? 1 : -1, 0), "Counter setup");
            Frame();
            if (step == 888)
                for (uint tag = 3020; tag <= 3040; ++tag)
                    Check(!Find(tag).IsEmpty, "Missing segment in 888");
            Check(Find(3041).IsEmpty == (step <= 999), "Overflow sign");
        }
        Console.WriteLine($"Circuit UI {width}x{height} passed, peak {peak} sprites");
    }

    public static void Main()
    {
        new ControlsTests(960, 540).Run();
        new ControlsTests(2400, 1080).Run();
        new ControlsTests(1080, 2400).Run();
        new ControlsTests(320, 180).Run();
    }
}
