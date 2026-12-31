using System;
using System.Collections.Generic;
using Desktop;
using Nova.Gameplay;

// TEST-010-02/05/06/13. Use the same SDK input words and sprite rows as the native host.
// Observe only draw commands. No access to game fields or mutation of puzzle state.
internal sealed class Frames(int width, int height)
{
    private const ulong Tick = 16_666_667;
    private Viewport2D View => new((uint)width, (uint)height, 960, 540);
    private readonly Game2D game = new Board();
    private readonly uint[] commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    private readonly HashSet<uint> objects = new();
    private int frames, peak, peakSparks, peakUi, sparks;
    private uint textures;
    private ulong now;

    private void Check(bool ok, string reason)
    {
        if (!ok) throw new InvalidOperationException($"{width}x{height} frame {frames}: {reason}");
    }

    private ReadOnlySpan<uint> Row(int i) =>
        commands.AsSpan(GameFrame.HeaderWords + i * GameFrame.SpriteWords, GameFrame.SpriteWords);

    private static float F(uint word) => BitConverter.UInt32BitsToSingle(word);
    private static Affine2D Transform(ReadOnlySpan<uint> row) =>
        new(F(row[0]), F(row[1]), F(row[2]), F(row[3]), F(row[4]), F(row[5]));

    private ReadOnlySpan<uint> Find(uint tag)
    {
        for (int i = 0; i < commands[2]; ++i)
            if (Row(i)[7] == tag) return Row(i);
        throw new InvalidOperationException($"Missing sprite {tag} at frame {frames}");
    }

    private void Frame(ulong dt = Tick, int x = 0, int y = 0, bool down = false, bool up = false,
                       bool positioned = true, bool held = false, string? taps = null, string? keys = null)
    {
        ++frames;
        now += dt;
        Span<uint> input = stackalloc uint[9 + 4 * 64];
        input.Clear();
        input[0] = 0x4e470002;
        input[1] = (uint)width;
        input[2] = (uint)height;
        if (held || (down && !up)) input[7] = 2;
        for (int k = 2; k <= 3; ++k)
        {
            if (k == 2 ? !down : !up) continue;
            int offset = 9 + (int)input[4]++ * 4;
            input[offset] = (positioned ? 256u : 0u) | (uint)k;
            input[offset + 1] = 1;
            input[offset + 2] = unchecked((uint)x);
            input[offset + 3] = unchecked((uint)y);
        }
        if (taps != null)
        {
            foreach (char key in taps)
            {
                var target = Point(key);
                for (uint kind = 2; kind <= 3; ++kind)
                {
                    int offset = 9 + (int)input[4]++ * 4;
                    input[offset] = 256 | kind;
                    input[offset + 1] = 1;
                    input[offset + 2] = (uint)target.X;
                    input[offset + 3] = (uint)target.Y;
                }
            }
        }
        if (keys != null)
        {
            foreach (char key in keys)
            {
                uint code = key switch
                {
                    'L' => 1, 'R' => 2, 'U' => 3, 'D' => 4,
                    'Z' => 5, 'X' => 6, 'N' => 7,
                    _ => throw new ArgumentOutOfRangeException(nameof(keys))
                };
                for (uint kind = 0; kind <= 1; ++kind)
                {
                    int offset = 9 + (int)input[4]++ * 4;
                    input[offset] = kind;
                    input[offset + 1] = code;
                }
            }
        }
        Check(GameHost.ValidInput(input), "invalid input fixture");
        commands[0] = input[0];
        commands[2] = 0;
        GameFrame frame = new(default, now, dt, input, commands);
        game.Update(ref frame);
        Check(frame.ContentVersion == 0 && frame.ActiveContentVersion == 0, "single catalog changed");
        Check(frame.SpriteCount > 0 && frame.SpriteCount <= 128, "sprite budget");
        peak = Math.Max(peak, frame.SpriteCount);
        objects.Clear();
        int tiles = 0, ui = 0;
        sparks = 0;
        for (int i = 0; i < frame.SpriteCount; ++i)
        {
            var row = Row(i);
            Check(row[9] == 0 || objects.Add(row[9]), "duplicate object ID");
            Check(row[8] < GameFrame.MaxTextures, "invalid texture");
            textures |= 1u << (int)row[8];
            if (row[7] is >= 100 and <= 162) ++tiles;
            if (row[7] is >= 3000 and < 3100) ++ui;
            if (row[8] == 14) ++sparks;
            if (row[8] is 4 or 5 or 6)
                Check(row[7] == row[9] && (row[8] == 4 ? row[9] == 1 : row[9] is >= 11 and <= 13),
                      "occupant lost identity");
            else Check(row[9] == 0, "transient draw claimed object identity");
            var matrix = Transform(row);
            matrix.Map(.25f, .75f, out float sx, out float sy);
            Check(matrix.TryInverse(sx, sy, out float u, out float v) &&
                  Math.Abs(u - .25f) < .005f && Math.Abs(v - .75f) < .005f, "noninvertible draw");
        }
        Check(tiles == 63 && objects.Count is >= 2 and <= 4 && objects.Contains(1), "board coverage");
        Check(ui is > 0 and <= 40 && sparks <= 16, "UI or effects budget");
        peakUi = Math.Max(peakUi, ui);
        peakSparks = Math.Max(peakSparks, sparks);
    }

    // Golden routes are independent of Puzzle internals. Final battery positions
    // follow the original identity of each box, including the lower box in level 2.
    private static readonly string[] Solutions =
    {
        "RRR", "DRRDRULLLUURRR", "ULLDLURDDRRRLUURRDDRUU"
    };
    private static readonly (int X, int Y)[][] Starts =
    {
        new[] { (2, 3), (4, 3) },
        new[] { (2, 3), (3, 2), (3, 4) },
        new[] { (4, 3), (3, 2), (5, 2), (4, 4) }
    };
    private static readonly (int X, int Y)[][] Goals =
    {
        new[] { (5, 3), (6, 3) },
        new[] { (5, 2), (6, 2), (5, 3) },
        new[] { (7, 2), (1, 1), (7, 1), (6, 5) }
    };

    private static (int X, int Y, uint Tag) Button(char key) => key switch
    {
        'U' => (780, 186, 3001), 'R' => (856, 262, 3002),
        'D' => (780, 338, 3003), 'L' => (704, 262, 3004),
        'Z' => (700, 433, 3005), 'X' => (860, 433, 3006),
        'N' => (780, 262, 3007),
        _ => throw new ArgumentOutOfRangeException(nameof(key))
    };

    // Independent physical pixel calculation, then use the actual affine rows to
    // check that the pixel maps to the visible control, including rotated arrows.
    private (int X, int Y) Point(char key)
    {
        var (x, y, tag) = Button(key);
        double scale = Math.Min(width / 960.0, height / 540.0);
        int px = (int)Math.Round(width / 2.0 + (x - 480) * scale);
        int py = (int)Math.Round(height / 2.0 + (y - 270) * scale);
        Check(View.TryUnproject(px, py, out float dx, out float dy) &&
              Math.Abs(dx - x) * scale <= .501 && Math.Abs(dy - y) * scale <= .501,
              $"viewport inverse for {key}");
        var m = Transform(Find(tag));
        Check(m.TryInverse(px, py, out float u, out float v) &&
              Math.Abs(u - .5f) < .08f && Math.Abs(v - .5f) < .08f, $"button UV for {key}");
        if (key is 'U' or 'R' or 'D' or 'L')
        {
            // Arrow artwork points at the midpoint of the top edge before rotation.
            m.Map(.5f, 0, out float tipX, out float tipY);
            int offsetX = key == 'L' ? -34 : key == 'R' ? 34 : 0;
            int offsetY = key == 'U' ? -34 : key == 'D' ? 34 : 0;
            Check(View.TryUnproject(tipX, tipY, out dx, out dy) &&
                  Math.Abs(dx - x - offsetX) < .01f && Math.Abs(dy - y - offsetY) < .01f,
                  $"incorrect arrow rotation for {key}");
        }
        return (px, py);
    }

    private void Settle()
    {
        for (int i = 0; i < 12; ++i) Frame();
    }

    private void Press(char key)
    {
        var tap = Point(key);
        Frame(x: tap.X, y: tap.Y, down: true, up: true);
        Settle();
    }

    private void Cell(uint tag, int x, int y, uint texture)
    {
        var row = Find(tag);
        var m = Transform(row);
        m.Map(.5f, .5f, out float sx, out float sy);
        Check(View.TryUnproject(sx, sy, out float cx, out float cy) &&
              Math.Abs(cx - (68 + 60 * x)) < .01f && Math.Abs(cy - (90 + 60 * y)) < .01f,
              $"tag {tag} at ({cx},{cy}) instead of cell ({x},{y})");
        Check(row[8] == texture, $"tag {tag} texture {row[8]}, expected {texture}");
    }

    private void BoardState(int level, (int X, int Y)[] occupants, bool won = false)
    {
        Check(objects.Count == occupants.Length, $"level {level + 1} stale or missing identity");
        for (int i = 0; i < 3; ++i)
        {
            uint color = i < level || (i == level && won) ? 0x46e0b6ffu
                         : i == level ? 0xffd56bffu : 0x314866ffu;
            Check(Find((uint)(3010 + i))[6] == color, "progress light");
        }
        for (int i = 0; i < occupants.Length; ++i)
        {
            var (x, y) = occupants[i];
            bool lit = Array.IndexOf(Goals[level], (x, y), 1) >= 1;
            Cell(i == 0 ? 1u : (uint)(10 + i), x, y, i == 0 ? 4u : lit ? 6u : 5u);
        }
        for (int i = 0; i < 63; ++i)
        {
            int x = i % 9, y = i / 9;
            uint texture = Find((uint)(100 + i))[8];
            Check(texture is 1 or 2 or 3, "terrain texture");
            if (x == 0 || x == 8 || y == 0 || y == 6) Check(texture == 2, "open border");
            bool target = Array.IndexOf(Goals[level], (x, y), 1) >= 1;
            Check((texture == 3) == target, "socket moved");
            Cell((uint)(100 + i), x, y, texture);
        }
        if (won) Check(Find(3007)[8] == (level == 2 ? 11u : 10u), "incorrect completion button");
        else Check(Find(3002)[8] == 7, "direction not restored");
    }

    private void Interaction()
    {
        var r = Point('R');
        var l = Point('L');
        Frame(x: r.X, y: r.Y, down: true);
        Frame(x: l.X, y: l.Y, up: true);
        Frame(x: r.X, y: r.Y, down: true, up: true, positioned: false);
        Frame(x: r.X, y: r.Y, down: true);
        Frame(); // Focus loss clears pointer ownership without a release event.
        Frame(x: r.X, y: r.Y, up: true);
        Check(!View.TryUnproject(-1, r.Y, out _, out _), "negative pixel accepted");
        Frame(x: -1, y: r.Y, down: true, up: true);
        if (View.OffsetX > 1 || View.OffsetY > 1)
        {
            int px = View.OffsetX > 1 ? 0 : r.X;
            int py = View.OffsetY > 1 ? 0 : r.Y;
            Check(!View.TryUnproject(px, py, out _, out _), "letterbox accepted");
            Frame(x: px, y: py, down: true, up: true);
        }
        Settle();
        BoardState(0, Starts[0]);

        // Releasing on the same control after a rotation must not resume the old press.
        Frame(x: r.X, y: r.Y, down: true);
        (width, height) = (height, width);
        Frame(held: true);
        var rotated = Point('R');
        Frame(x: rotated.X, y: rotated.Y, up: true);
        Settle();
        BoardState(0, Starts[0]);
        Press('R');
        BoardState(0, [(3, 3), (4, 3)]);
        (width, height) = (height, width);
        Frame();
        BoardState(0, [(3, 3), (4, 3)]);
        Press('Z');
        BoardState(0, Starts[0]);

        Frame(x: l.X, y: l.Y, down: true);
        for (int i = 0; i < 12; ++i) Frame(held: true);
        BoardState(0, Starts[0]); // no action until release
        Frame(x: l.X, y: l.Y, up: true);
        Settle();
        BoardState(0, [(1, 3), (4, 3)]);
        Press('L'); // wall does not consume undo
        BoardState(0, [(1, 3), (4, 3)]);
        Press('Z');
        BoardState(0, Starts[0]);

        Frame(taps: "RR"); // move and push in one host frame
        Settle();
        BoardState(0, [(4, 3), (5, 3)]);
        Press('Z');
        BoardState(0, [(3, 3), (4, 3)]);
        Press('X');
        BoardState(0, Starts[0]);
        // Input capacity reached exactly. The order matters at the left wall.
        Frame(taps: new string('L', 31) + "R");
        Settle();
        BoardState(0, Starts[0]);
        Press('X');
    }

    private void CounterStress()
    {
        // Three batteries, all 21 bars lit at 888, and 32 clicks per frame.
        // The path returns to its starting cell, but the counter must retain every move.
        const string batch = "UDUDUDUDUDUDUDUDUDUDUDUDUDUDUDUD";
        for (int i = 0; i < 27; ++i) Frame(taps: batch);
        Frame(taps: batch[..24]);
        Settle();
        BoardState(2, Starts[2]);
        for (uint tag = 3020; tag <= 3040; ++tag)
            Check(Find(tag)[8] == 0, "incomplete 888 step counter");
        Press('X');
        BoardState(2, Starts[2]);
        Check(Find(3005)[6] == 0x7887aaff, "undo still active after reset");
    }

    // Count only newborn sparks: older bursts are allowed to finish fading.
    // Attribute each new burst to an actual battery by inverse-mapping its center.
    private void Births(int level, int newlyLit)
    {
        Span<int> counts = stackalloc int[4];
        counts.Clear();
        for (int i = 0; i < commands[2]; ++i)
        {
            var row = Row(i);
            if (row[8] != 14 || (row[6] & 255) != 255) continue;
            Transform(row).Map(.5f, .5f, out float x, out float y);
            int owner = 0;
            for (int id = 1; id <= level + 1; ++id)
            {
                if (Transform(Find((uint)(10 + id))).TryInverse(x, y, out float u, out float v) &&
                    Math.Abs(u - .5f) < .001f && Math.Abs(v - .5f) < .001f) owner = id;
            }
            Check(owner != 0, "new spark did not start at a battery center");
            ++counts[owner];
        }
        for (int id = 1; id <= level + 1; ++id)
        {
            int expected = (newlyLit & (1 << id)) == 0 ? 0 : 5;
            Check(counts[id] == expected, $"level {level + 1} box {id} emitted {counts[id]}, expected {expected}");
        }
    }

    private void Solve(int level)
    {
        var occupants = ((int X, int Y)[])Starts[level].Clone();
        string route = Solutions[level];
        for (int i = 0; i < route.Length; ++i)
        {
            char key = route[i];
            int dx = key == 'R' ? 1 : key == 'L' ? -1 : 0;
            int dy = key == 'D' ? 1 : key == 'U' ? -1 : 0;
            occupants[0].X += dx;
            occupants[0].Y += dy;
            int pushed = Array.IndexOf(occupants, occupants[0], 1);
            if (pushed >= 1)
            {
                occupants[pushed].X += dx;
                occupants[pushed].Y += dy;
            }
            bool powered = pushed > 0 && Array.IndexOf(Goals[level], occupants[pushed], 1) >= 1;
            Frame(taps: key.ToString());
            Births(level, powered ? 1 << pushed : 0);
            Settle();
            Births(level, 0);
            BoardState(level, occupants, i + 1 == route.Length);
        }
        BoardState(level, Goals[level], true);
    }

    private void KeyboardReplay()
    {
        // Commit a whole solution in one frame. All batteries should light at once.
        for (int level = 0; level < 3; ++level)
        {
            Frame(keys: Solutions[level]);
            Births(level, (1 << (level + 2)) - 2);
            Settle();
            BoardState(level, Goals[level], true);
            Check(sparks == (level + 1) * 5, "completion feedback");
            Frame(keys: "X");
            Check(sparks == 0, "reset kept old sparks");
            Settle();
            BoardState(level, Starts[level]);
            Frame(keys: Solutions[level]);
            Births(level, (1 << (level + 2)) - 2);
            Frame(keys: "N");
            Check(sparks == 0, "next level kept old sparks");
            Settle();
            BoardState((level + 1) % 3, Starts[(level + 1) % 3]);
        }
    }

    private void Run()
    {
        Frame(dt: 0);
        BoardState(0, Starts[0]);
        Interaction();
        for (int level = 0; level < 3; ++level)
        {
            BoardState(level, Starts[level]);
            Press(Solutions[level][0]);
            Press('X');
            BoardState(level, Starts[level]);
            if (level == 2) CounterStress();
            Solve(level);
            Press('N');
        }
        BoardState(0, Starts[0]);
        KeyboardReplay();
        Press('R');
        BoardState(0, [(3, 3), (4, 3)]);
        Check(textures == 0xffff, $"missing textures, used mask={textures:x}");
        Console.WriteLine($"Circuit {width}x{height} frames={frames} peakSprites={peak} peakSparks={peakSparks} peakUI={peakUi}");
    }

    public static void Main()
    {
        new Frames(960, 540).Run();
        new Frames(2340, 1080).Run();
        new Frames(1080, 2400).Run();
        new Frames(1024, 768).Run();
        new Frames(853, 393).Run();
        new Frames(320, 180).Run();
        Console.WriteLine("Circuit GameFrame regression passed");
    }
}
