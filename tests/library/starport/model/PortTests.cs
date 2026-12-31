using System;
using Desktop;
using Nova.Gameplay;

// The installed C# gameplay sources and the actual Port share an assembly, as in a game
// package. Use the host's input layout and inspect only submitted commands, never Port fields.
internal sealed class PortTests(int width, int height)
{
    private const ulong Tick = 16_666_667;
    private readonly Port game = new();
    private readonly float scale = MathF.Min(width / 1080f, height / 1800f);
    private readonly uint[] commands = new uint[GameFrame.HeaderWords + GameFrame.MaxSprites * GameFrame.SpriteWords];
    private readonly int left = width / 4, right = width * 3 / 4, buttonY = (int)(height * .85f);
    private int particles, peak, frames;
    private ulong now;

    private void Check(bool ok, string reason)
    {
        if (!ok) throw new InvalidOperationException($"{width}x{height} frame={frames}: {reason}");
    }

    private static float Float(uint word) => BitConverter.UInt32BitsToSingle(word);
    private static bool Near(float a, float b) => MathF.Abs(a - b) < .01f;

    private ReadOnlySpan<uint> Row(int index) =>
        commands.AsSpan(GameFrame.HeaderWords + index * GameFrame.SpriteWords, GameFrame.SpriteWords);

    private ReadOnlySpan<uint> Find(uint tag)
    {
        for (int i = 0; i < commands[2]; ++i)
            if (Row(i)[7] == tag) return Row(i);
        throw new InvalidOperationException($"Missing sprite {tag}");
    }

    private void Frame(ulong dt = 0, int x = 0, int y = 0, bool down = false, bool up = false,
                       bool positioned = true, bool held = false)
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
        Check(GameHost.ValidInput(input), "invalid input fixture");
        commands[0] = input[0];
        commands[2] = 0;
        GameFrame frame = new(default, now, dt, input, commands);
        game.Update(ref frame);
        Check(frame.ContentVersion == 0, "unexpected catalog change");
        particles = 0;
        for (int i = 0; i < frame.SpriteCount; ++i)
        {
            var row = Row(i);
            uint tag = row[7];
            uint id = tag is 2 or 3 or 4 ? tag : 0;
            Check(row[9] == id, "incorrect persistent object or transient ID");
            Check(Float(row[0]) > 0 && Float(row[4]) > 0 && row[1] == 0 && row[3] == 0, "bad geometry");
            if (tag >= 100)
            {
                Check(tag == 100 + particles && row[8] == 6 && Near(Float(row[0]), Float(row[4])),
                      "exhaust tag, texture or aspect");
                ++particles;
            }
            else if (tag <= 5) Check(row[8] == tag, "incorrect scene texture");
        }
        peak = Math.Max(peak, particles);
        Check(frame.SpriteCount == 8 + particles && particles <= 48, "sprite or exhaust capacity");
        Check(Row(0)[7] == 1 && Row(1)[7] == 2 && Row(2)[7] == 3 &&
              Row(3 + particles)[7] == 5 && Row(4 + particles)[7] == 4 &&
              Row(5 + particles)[7] == 7 && Row(6 + particles)[7] == 9 && Row(7 + particles)[7] == 11,
              "scene or UI draw order");
    }

    private void Tap(int x, int y, ulong dt = 0) => Frame(dt, x, y, down: true, up: true);

    private float ShipY => Float(Find(4)[5]) + Float(Find(4)[4]) / 2;

    private void Rect(uint tag, float centerX, float centerY, float w, float h)
    {
        var row = Find(tag);
        Check(Near(Float(row[0]), w) && Near(Float(row[4]), h) &&
              Near(Float(row[2]) + w / 2, centerX) && Near(Float(row[5]) + h / 2, centerY),
              $"layout or aspect for tag {tag}");
    }

    private void Labels(bool chinese, bool flying)
    {
        uint action = (chinese ? 13u : 11u) + (flying ? 1u : 0u);
        Check(Find(7)[8] == (chinese ? 8 : 7) && Find(9)[8] == (chinese ? 10 : 9) &&
              Find(11)[8] == action, "wrong title, language or flight label");
        Rect(7, width / 2f, height * .123f, (chinese ? 262 : 648) * scale, (chinese ? 140 : 109) * scale);
        Rect(9, width * .25f, height * .85f, 378 * scale, 152 * scale);
        Rect(11, width * .75f, height * .85f, 378 * scale, 152 * scale);
    }

    private void Touches()
    {
        // Missing positions, cross-button drags, capture loss, the gap and a stale
        // release must all leave both actions untouched.
        Frame(x: right, y: buttonY, down: true, up: true, positioned: false);
        Frame(x: left, y: buttonY, down: true);
        Frame(x: right, y: buttonY, up: true);
        Frame(x: right, y: buttonY, down: true);
        Frame();
        Frame(x: right, y: buttonY, up: true);
        Tap(-1, buttonY);
        Tap(width / 2, buttonY);
        Labels(false, false);

        var box = Find(9);
        int x0 = (int)MathF.Ceiling(Float(box[2])), y0 = (int)MathF.Ceiling(Float(box[5]));
        int x1 = (int)MathF.Ceiling(Float(box[2]) + Float(box[0]));
        int y1 = (int)MathF.Ceiling(Float(box[5]) + Float(box[4]));
        Tap(x0 - 1, buttonY);
        Tap(x1, buttonY);
        Tap(left, y0 - 1);
        Tap(left, y1);
        Labels(false, false);
        Tap(x0, y0);
        Labels(true, false);
        Tap(x1 - 1, y1 - 1);
        Labels(false, false);

        Frame(x: left, y: buttonY, down: true);
        Frame(Tick, held: true);
        Labels(false, false);
        Frame(x: left, y: buttonY, up: true);
        Labels(true, false);
    }

    private void ExhaustAt120Hz()
    {
        // 92 births/s at 120 Hz means no frame can produce a multi-particle burst.
        // Inspect the centers, not the sprite bounds: a centered quad spans both sides.
        Tap(right, buttonY);
        int minLeft = int.MaxValue, minRight = int.MaxValue;
        for (int i = 0; i < 240; ++i)
        {
            Frame(i % 3 == 2 ? 8_333_334UL : 8_333_333UL);
            if (i < 120) continue; // Finish lift and replace every particle from the ascent.
            float nozzleY = Float(Find(5)[5]);
            int leftCount = 0, rightCount = 0;
            for (int p = 0; p < particles; ++p)
            {
                var row = Row(3 + p);
                if ((row[6] & 255) < 64) continue;
                float dx = (Float(row[2]) + Float(row[0]) / 2 - width / 2f) / scale;
                Check(Float(row[5]) > nozzleY, "visible exhaust above nozzle");
                // Require visible centers beyond half a full-size spark on both sides.
                if (dx < -14) ++leftCount;
                if (dx > 14) ++rightCount;
            }
            minLeft = Math.Min(minLeft, leftCount);
            minRight = Math.Min(minRight, rightCount);
        }
        Console.WriteLine($"Starport {width}x{height} 120Hz: 120 steady frames, minimum left={minLeft} right={minRight}");
        Check(minLeft >= 3 && minRight >= 3, "120Hz exhaust collapsed onto the centerline or lost a side");
    }

    private void Run()
    {
        Frame();
        Rect(1, width / 2f, height / 2f, width, height);
        Rect(2, .19f * width, .34f * height, 288 * scale, 192 * scale);
        Rect(3, width / 2f, .685f * height, 600 * scale, 84 * scale);
        Rect(4, width / 2f, .51f * height, 240 * scale, 288 * scale);
        Check(particles == 0, "exhaust before launch");
        Labels(false, false);
        Touches();

        float floor = ShipY;
        Tap(right, buttonY, 2_000_000_000);
        Labels(true, true);
        Check(particles == 11 && ShipY < floor && ShipY > .4f * height, "large delta bypassed launch cap");
        var burst = Find(100);
        float nozzle = Float(Find(5)[5]);
        Check(Near(nozzle, ShipY + 111 * scale) && burst[6] == 0xffca78ff, "nozzle or initial color");
        Rect(100, width / 2f, nozzle + 66 * scale, 28 * scale, 28 * scale);
        uint[] frozen = commands.AsSpan(0, GameFrame.HeaderWords + (8 + particles) * GameFrame.SpriteWords).ToArray();
        Frame();
        Check(frozen.AsSpan().SequenceEqual(commands.AsSpan(0, frozen.Length)), "zero-time frame changed");
        Frame(125_000_000);
        Check(particles == 23 && Float(Find(100)[0]) < 28 * scale && (Find(100)[6] & 255) < 255,
              "old particles did not shrink and fade");

        Tap(left, buttonY);
        Labels(false, true);
        for (int i = 0; i < 120; ++i) Frame(Tick);
        Check(Math.Abs(ShipY - .31f * height) <= scale * 6.01f && particles >= 39, "sustained flight");
        Tap(right, buttonY);
        Labels(false, false);
        Check(particles > 0, "landing discarded live particles");
        for (int i = 0; i < 36; ++i) Frame(Tick);
        Check(Math.Abs(ShipY - .51f * height) <= scale * 6.01f && particles == 0, "landing or exhaust drain");

        // Reverse in mid-flight, re-launch without recreating the scene, and
        // interleave another session to expose state leaking across game instances.
        Tap(right, buttonY, 100_000_000);
        float rising = ShipY;
        Tap(right, buttonY, 50_000_000);
        Check(ShipY > rising, "reverse thrust");
        Tap(right, buttonY, 125_000_000);
        Check(ShipY < rising, "second ignition");
        Tap(left, buttonY);
        Labels(true, true);
        var second = new PortTests(width, height);
        second.Frame();
        second.Labels(false, false);
        Check(second.particles == 0 && Near(second.ShipY, .51f * height), "state leaked into new session");
        second.ExhaustAt120Hz();
        Frame(Tick);
        Labels(true, true);
        Tap(right, buttonY);
        Tap(left, buttonY);
        for (int i = 0; i < 5; ++i) Frame(125_000_000);
        Labels(false, false);
        Check(particles == 0 && peak > 0, "exhaust did not settle");
        Console.WriteLine($"Starport {width}x{height}: frames={frames} peakParticles={peak} peakSprites={peak+8}");
    }

    public static void Main()
    {
        Lifecycle.Run();
        new PortTests(1080, 1800).Run();
        new PortTests(1080, 2400).Run();
        new PortTests(720, 1600).Run();
        new PortTests(768, 1024).Run();
        new PortTests(393, 853).Run();
        Console.WriteLine("Starport command regression passed");
    }
}
