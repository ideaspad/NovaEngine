#nullable enable

using System;

namespace Nova.Gameplay;

/// <summary>
/// Distances in game units, time in seconds. Positive Y points down. Angle and
/// Spread are radians clockwise from +X. Colors are 0xRRGGBBAA.
/// Texture must reference a slot in the game's texture table.
/// </summary>
public readonly record struct VfxStyle(
    uint Texture = 0, uint StartColor = 0xffffffff, uint EndColor = 0xffffff00,
    float Size = 8, float EndSize = 0, float Lifetime = 0.5f, float Speed = 100,
    float Gravity = 0, float Angle = 0, float Spread = MathF.Tau,
    float VelocityX = 0, float VelocityY = 0)
{
    public VfxStyle() : this(Texture: 0) { }
}

/// <summary>Births accepted by the pool and births skipped for lack of space in this step.</summary>
public readonly record struct VfxEmission(int Emitted, ulong Dropped);

/// <summary>
/// Keep one mutable field per continuous source. Copying this value creates an
/// independent cursor. Update the shared pool once per step, then call Emit for
/// each active source. New particles start at age zero. Drawing never emits.
/// </summary>
public struct VfxEmitter
{
    private const ulong NsPerSecond = 1_000_000_000;
    // Golden ratio conjugate in unsigned turns. Addition wraps exactly, including
    // when advancing over skipped births. No random generator or global state.
    private const uint AngleStep = 0x9e3779b9;
    private uint phase;
    private uint remainder;

    /// <summary>Restart the frequency and angle sequence without clearing live particles.</summary>
    public void Reset() => this = default;

    /// <summary>
    /// Integrate the rate over elapsedNs, carrying fractional births between calls.
    /// Zero rate pauses this cursor. At a constant rate the same total time yields
    /// the same count and angle sequence regardless of step sizes. Pool pressure
    /// drops excess births immediately and advances their angles without a backlog.
    /// </summary>
    /// <exception cref="OverflowException">The requested births exceed UInt64 in one call.</exception>
    public VfxEmission Emit(VfxPool pool, float x, float y, ulong elapsedNs,
                            uint particlesPerSecond, VfxStyle style)
    {
        ArgumentNullException.ThrowIfNull(pool);
        // Reuse all burst preconditions even if no particle is due or the pool is full.
        pool.Burst(x, y, 0, style);
        ulong partial = elapsedNs % NsPerSecond * particlesPerSecond + remainder;
        ulong due = checked(elapsedNs / NsPerSecond * particlesPerSecond + partial / NsPerSecond);
        int accepted = (int)Math.Min(due, (ulong)(pool.Capacity - pool.Count));
        for (int i = 0; i < accepted; ++i)
        {
            phase = unchecked(phase + AngleStep);
            float angle = (float)(style.Angle + (phase / 4294967296.0 - 0.5) * style.Spread);
            pool.Burst(x, y, 1, style with { Angle = angle });
        }
        ulong dropped = due - (ulong)accepted;
        phase = unchecked(phase + (uint)dropped * AngleStep);
        remainder = (uint)(partial % NsPerSecond);
        return new VfxEmission(accepted, dropped);
    }
}

/// <summary>
/// Game-owned CPU particles. Allocate once per game, then call Burst at each
/// emission point, Update once per simulation step, and Draw per view.
/// Use on the owning thread. No borrowed frame is retained.
/// </summary>
public sealed class VfxPool
{
    private struct Particle
    {
        public VfxStyle Style;
        public float X, Y;
        public double Vx, Vy, Age;
    }

    private readonly Particle[] particles;
    public int Capacity => particles.Length;
    public int Count { get; private set; }

    public VfxPool(int capacity)
    {
        if (capacity <= 0) throw new ArgumentOutOfRangeException(nameof(capacity));
        particles = new Particle[capacity];
    }

    public void Reset() => Count = 0;

    /// <summary>
    /// Emit around Angle from the given center. Returns the number accepted.
    /// Distribute the accepted particles across the full arc without evicting live ones.
    /// </summary>
    public int Burst(float x, float y, int count, VfxStyle style)
    {
        if (!float.IsFinite(x)) throw new ArgumentOutOfRangeException(nameof(x));
        if (!float.IsFinite(y)) throw new ArgumentOutOfRangeException(nameof(y));
        if (count < 0) throw new ArgumentOutOfRangeException(nameof(count));
        if (style.Texture >= GameFrame.MaxTextures ||
            !(style.Lifetime > 0 && float.IsFinite(style.Lifetime)) ||
            !(style.Size >= 0 && float.IsFinite(style.Size)) ||
            !(style.EndSize >= 0 && float.IsFinite(style.EndSize)) ||
            !(style.Speed >= 0 && float.IsFinite(style.Speed)) ||
            !(style.Spread >= 0 && style.Spread <= MathF.Tau) ||
            !float.IsFinite(style.Gravity) || !float.IsFinite(style.Angle) ||
            !float.IsFinite(style.VelocityX) || !float.IsFinite(style.VelocityY))
            throw new ArgumentOutOfRangeException(nameof(style));

        int accepted = Math.Min(count, Capacity - Count);
        for (int i = 0; i < accepted; ++i)
        {
            double angle = style.Angle + ((i + 0.5) / accepted - 0.5) * style.Spread;
            particles[Count++] = new Particle
            {
                Style = style, X = x, Y = y,
                Vx = style.VelocityX + Math.Cos(angle) * style.Speed,
                Vy = style.VelocityY + Math.Sin(angle) * style.Speed
            };
        }
        return accepted;
    }

    /// <summary>Reclaim expired slots and preserve emission order for alpha blending.</summary>
    public void Update(float dtSeconds)
    {
        if (dtSeconds < 0 || !float.IsFinite(dtSeconds))
            throw new ArgumentOutOfRangeException(nameof(dtSeconds));
        if (dtSeconds == 0) return;
        int live = 0;
        for (int i = 0; i < Count; ++i)
        {
            ref Particle p = ref particles[i];
            p.Age += dtSeconds;
            if (p.Age >= p.Style.Lifetime) continue;
            if (live != i) particles[live] = p;
            ++live;
        }
        Count = live;
    }

    private static uint Blend(uint start, uint end, double fraction)
    {
        uint packed = 0;
        for (int shift = 0; shift < 32; shift += 8)
        {
            double a = (start >> shift) & 255;
            double b = (end >> shift) & 255;
            packed |= (uint)(a + (b - a) * fraction + 0.5) << shift;
        }
        return packed;
    }

    /// <summary>
    /// Draw transient sprites oldest first and return the number submitted, limited
    /// by budget and available frame slots. Scale before applying pixel offsets.
    /// Drawing does not advance time or retire undrawn particles.
    /// </summary>
    public int Draw(ref GameFrame frame, uint firstTag, int budget = GameFrame.MaxSprites,
                    float scale = 1, float offsetX = 0, float offsetY = 0)
    {
        if (budget < 0) throw new ArgumentOutOfRangeException(nameof(budget));
        if (!(scale > 0 && float.IsFinite(scale))) throw new ArgumentOutOfRangeException(nameof(scale));
        if (!float.IsFinite(offsetX)) throw new ArgumentOutOfRangeException(nameof(offsetX));
        if (!float.IsFinite(offsetY)) throw new ArgumentOutOfRangeException(nameof(offsetY));
        int n = Math.Min(Count, Math.Min(budget, frame.RemainingSprites));
        if (n == 0) return 0;
        if (firstTag > uint.MaxValue - (uint)(n - 1)) throw new ArgumentOutOfRangeException(nameof(firstTag));

        // Validate the full projection before appending to the shared command buffer.
        Span<(float X, float Y, float Size, uint Color)> quads =
            stackalloc (float, float, float, uint)[n];
        for (int i = 0; i < n; ++i)
        {
            ref readonly Particle p = ref particles[i];
            double t = p.Age;
            double fraction = t / p.Style.Lifetime;
            double size = ((1 - fraction) * p.Style.Size + fraction * p.Style.EndSize) * scale;
            double x = (p.X + p.Vx * t) * scale + offsetX - size * 0.5;
            double y = (p.Y + (p.Vy + 0.5 * p.Style.Gravity * t) * t) * scale + offsetY - size * 0.5;
            if (!float.IsFinite((float)x) || !float.IsFinite((float)y) || !float.IsFinite((float)size) ||
                !float.IsFinite((float)x + (float)size) || !float.IsFinite((float)y + (float)size))
                throw new OverflowException("Projected particle exceeds the sprite coordinate range.");
            quads[i] = ((float)x, (float)y, (float)size, Blend(p.Style.StartColor, p.Style.EndColor, fraction));
        }
        for (int i = 0; i < n; ++i)
        {
            var q = quads[i];
            frame.Draw(firstTag + (uint)i, q.X, q.Y, q.Size, q.Size, q.Color, particles[i].Style.Texture);
        }
        return n;
    }
}
