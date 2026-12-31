// Build with -p:NovaSdkDir=<installed share/NovaLanguage> --artifacts-path <outside the checkout>.
using System;
using Nova.Gameplay;

internal static class Program
{
    private const int Header = 3, Stride = 10;
    private static readonly uint[] Commands = new uint[Header + Stride * GameFrame.MaxSprites];

    private static GameFrame Fresh()
    {
        Commands[2] = 0;
        return new GameFrame(default, 0, 0, default, Commands);
    }

    private static void Check(bool condition, string name)
    {
        if (!condition) throw new InvalidOperationException(name);
    }

    private static void Quad(int index, float x, float y, float size, uint color, uint tag, uint texture)
    {
        ReadOnlySpan<uint> row = Commands.AsSpan(Header + index * Stride, Stride);
        Check(BitConverter.UInt32BitsToSingle(row[0]) == size && row[1] == 0 &&
              BitConverter.UInt32BitsToSingle(row[2]) == x && row[3] == 0 &&
              BitConverter.UInt32BitsToSingle(row[4]) == size &&
              BitConverter.UInt32BitsToSingle(row[5]) == y, "geometry");
        Check(row[6] == color && row[7] == tag && row[8] == texture && row[9] == 0, "transient sprite");
    }

    private static void Motion()
    {
        var pool = new VfxPool(3);
        var style = new VfxStyle(Texture: 2, StartColor: 0x0040ff00, EndColor: 0xff0000ff,
                                 Size: 10, EndSize: 2, Lifetime: 2, Speed: 10, Gravity: 8,
                                 VelocityX: 1, VelocityY: -2);
        Check(pool.Burst(10, 20, 1, style) == 1, "first emitter");
        Check(pool.Burst(20, 30, 1, new VfxStyle()) == 1, "short life");
        Check(pool.Burst(30, 40, 5, style with { Texture = 15 }) == 1, "partial grant");
        Check(pool.Burst(0, 0, 1, style) == 0 && pool.Count == pool.Capacity, "full");
        pool.Update(0.25f);
        pool.Update(0.75f);
        Check(pool.Count == 2, "middle expired");
        var frame = Fresh();
        Check(pool.Draw(ref frame, 20, 1) == 1, "view budget");
        Quad(0, 18, 19, 6, 0x80208080, 20, 2);
        Check(pool.Draw(ref frame, 30, scale: 2, offsetX: -4, offsetY: 5) == 2, "multiview");
        Quad(1, 32, 43, 12, 0x80208080, 30, 2);
        Quad(2, 72, 83, 12, 0x80208080, 31, 15);
        Check(pool.Burst(1, 2, 1, style) == 1, "slot reused");
        pool.Update(1);
        Check(pool.Count == 1, "lifetime boundary");
        pool.Reset();
        Check(pool.Count == 0 && pool.Draw(ref frame, 40) == 0 && frame.SpriteCount == 3, "reset");
        Check(pool.Burst(5, 6, 1, new VfxStyle()) == 1, "restart");
        pool.Update(0);
        Check(pool.Draw(ref frame, 40) == 1, "freeze");
        Quad(3, 1, 2, 8, 0xffffffff, 40, 0);
    }

    private static void Limits()
    {
        var pool = new VfxPool(200);
        var frame = Fresh();
        frame.Draw(10, 0, 0, 1, 1);
        Check(pool.Burst(0, 0, int.MaxValue, new VfxStyle()) == 200, "burst bound");
        Check(pool.Draw(ref frame, 20, 0) == 0, "zero budget");
        Check(pool.Draw(ref frame, 20) == GameFrame.MaxSprites - 1, "remaining frame slots");
        Check(pool.Draw(ref frame, 20) == 0 && pool.Count == 200, "full frame");
        pool.Update(float.MaxValue);
        Check(pool.Count == 0, "expired all");
    }

    private static void Reject()
    {
        var pool = new VfxPool(2);
        var frame = Fresh();
        var style = new VfxStyle();
        int caught = 0;
        try { pool.Burst(0, 0, 1, default); } catch (ArgumentOutOfRangeException) { ++caught; }
        try { pool.Burst(0, 0, 1, style with { Texture = 16 }); } catch (ArgumentOutOfRangeException) { ++caught; }
        try { pool.Burst(0, 0, 1, style with { Gravity = float.NaN }); } catch (ArgumentOutOfRangeException) { ++caught; }
        try { pool.Update(float.PositiveInfinity); } catch (ArgumentOutOfRangeException) { ++caught; }
        try { pool.Update(-1); } catch (ArgumentOutOfRangeException) { ++caught; }
        Check(caught == 5 && pool.Count == 0, "bad simulation data");
        pool.Burst(1, 1, 1, style);
        pool.Burst(float.MaxValue, 2, 1, style);
        try { pool.Draw(ref frame, uint.MaxValue); } catch (ArgumentOutOfRangeException) { ++caught; }
        try { pool.Draw(ref frame, 1, scale: 2); } catch (OverflowException) { ++caught; }
        Check(caught == 7 && frame.SpriteCount == 0 && pool.Count == 2, "no partial command");
    }

    private static void Cycle(VfxPool pool)
    {
        var frame = Fresh();
        pool.Reset();
        Check(pool.Burst(1, 2, 24, new VfxStyle()) == 24, "emit");
        pool.Update(0.125f);
        Check(pool.Draw(ref frame, 0) == 24, "draw");
        Check(Commands[Header + 2] != Commands[Header + Stride + 2], "spread");
    }

    private static void Continuous()
    {
        var pool = new VfxPool(92);
        var style = new VfxStyle(Angle: MathF.PI / 2, Spread: 1.6f);
        VfxEmitter single = default, split = default;
        Check(single.Emit(pool, 0, 0, 1_000_000_000, 92, style) == new VfxEmission(92, 0), "one second");
        // Age all births uniformly so only the angular sequence is compared.
        pool.Update(.25f);
        var frame = Fresh();
        Check(pool.Draw(ref frame, 1) == 92, "reference stream");
        uint[] expected = Commands.AsSpan(Header, 92 * Stride).ToArray();
        pool.Reset();
        for (int i = 0; i < 120; ++i)
        {
            ulong elapsed = i % 3 == 2 ? 8_333_334UL : 8_333_333UL;
            VfxEmission result = split.Emit(pool, 0, 0, elapsed, 92, style);
            Check(result.Emitted is 0 or 1 && result.Dropped == 0, "single birth at 120 Hz");
        }
        pool.Update(.25f);
        frame = Fresh();
        Check(pool.Draw(ref frame, 1) == 92 && Commands.AsSpan(Header, expected.Length).SequenceEqual(expected),
              "partition-independent count and angles");
        int left = 0, right = 0;
        for (int i = 0; i < 92; ++i)
        {
            float center = BitConverter.UInt32BitsToSingle(expected[i * Stride + 2]) +
                           .5f * BitConverter.UInt32BitsToSingle(expected[i * Stride]);
            if (center < -8) ++left;
            if (center > 8) ++right;
        }
        Check(left >= 20 && right >= 20, "continuous spread collapsed");
        split.Reset();
        Check(pool.Count == 92, "cursor reset must not affect shared particles");
        pool.Reset();
        Check(split.Emit(pool, 0, 0, 500_000_000, 1, style) == default, "half birth");
        Check(split.Emit(pool, 0, 0, ulong.MaxValue, 0, style) == default, "zero rate");
        Check(split.Emit(pool, 0, 0, 0, uint.MaxValue, style) == default, "frozen");
        int caught = 0;
        try { split.Emit(pool, 0, 0, 1, 1, default); } catch (ArgumentOutOfRangeException) { ++caught; }
        try { split.Emit(pool, 0, 0, ulong.MaxValue, uint.MaxValue, style); } catch (OverflowException) { ++caught; }
        Check(caught == 2 && pool.Count == 0, "invalid input and birth overflow");
        Check(split.Emit(pool, 0, 0, 250_000_000, 2, style) == new VfxEmission(1, 0), "rate change");
        pool.Update(.25f);
        frame = Fresh();
        Check(pool.Draw(ref frame, 1) == 1 && Commands.AsSpan(Header, Stride).SequenceEqual(expected.AsSpan(0, Stride)),
              "reset and failed calls preserve first angle");

        var limited = new VfxPool(1);
        VfxEmitter capped = default;
        // Skip an entire phase cycle while full without creating a backlog.
        Check(capped.Emit(limited, 0, 0, 1_000_000_000, 4, style) == new VfxEmission(1, 3), "partial stream");
        Check(capped.Emit(limited, 0, 0, 1UL << 32, 1_000_000_000, style) == new VfxEmission(0, 1UL << 32),
              "skip while full");
        limited.Reset();
        Check(capped.Emit(limited, 0, 0, 0, 1, style) == default, "no backlog");
        Check(capped.Emit(limited, 0, 0, 1_000_000_000, 1, style) == new VfxEmission(1, 0), "resume");
        limited.Update(.25f);
        frame = Fresh();
        Check(limited.Draw(ref frame, 5) == 1 &&
              Commands.AsSpan(Header, Stride).SequenceEqual(expected.AsSpan(4 * Stride, Stride)),
              "dropped births still advance phase");
    }

    private static void StreamCycle(ref VfxEmitter cursor, VfxPool pool)
    {
        var frame = Fresh();
        pool.Reset();
        Check(cursor.Emit(pool, 1, 2, 125_000_000, 192, new VfxStyle()) == new VfxEmission(24, 0), "rate");
        pool.Update(.125f);
        Check(pool.Draw(ref frame, 1) == 24, "continuous draw");
    }

    public static void Main()
    {
        Motion();
        Limits();
        Reject();
        var pool = new VfxPool(24);
        for (int i = 0; i < 1000; ++i) Cycle(pool);
        long start = GC.GetAllocatedBytesForCurrentThread();
        for (int i = 0; i < 10000; ++i) Cycle(pool);
        long allocated = GC.GetAllocatedBytesForCurrentThread() - start;
        Console.WriteLine($"VfxPool cycles=10000 sprites=240000 managedBytes={allocated}");
        Check(allocated == 0, "steady state allocations");
        Continuous();
        VfxEmitter cursor = default;
        for (int i = 0; i < 1000; ++i) StreamCycle(ref cursor, pool);
        start = GC.GetAllocatedBytesForCurrentThread();
        for (int i = 0; i < 10000; ++i) StreamCycle(ref cursor, pool);
        allocated = GC.GetAllocatedBytesForCurrentThread() - start;
        Console.WriteLine($"VfxEmitter cycles=10000 sprites=240000 managedBytes={allocated}");
        Check(allocated == 0, "steady state stream allocations");
    }
}
