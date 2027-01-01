#nullable enable
using System;
using Desktop;
using Nova.Effects;
using Nova.Gameplay;

namespace Project;

// One simulation per victory. The event serial is the inbox row that was
// credited. A duplicate receipt cannot queue a second burst, even after reset.
internal sealed class BadgeStars(Func<ulong>? sincePresentationNs = null) : IDisposable
{
    private const uint Capacity = 12;
    private static readonly EffectPlan Plan = new([new(9007199254740992, 0, 0, Capacity, 500, Capacity, 42)], []);
    private readonly EffectState[] states = new EffectState[1];
    private readonly EffectParticle[] particles = new EffectParticle[Capacity];
    private EffectPlayer? player;
    private ulong pending, lastCredit, tick, carryNs;
    private bool birthSubmitted, firstInterval;
    private uint live;
#if !NOVA_PACK_ONLY
    private ulong eventId;
    private int clipped, budgetDropped;
    internal int Submitted { get; private set; }
    internal object State => new
    {
        generation = player?.Generation ?? 0, eventId, states[0].Requested, states[0].Accepted,
        states[0].Dropped, live, drawn = Submitted, clipped, budgetDropped
    };
#endif

    internal void Receive(ulong serial)
    {
        if (serial <= lastCredit) return;
        pending = lastCredit = serial;
    }

    internal void Presented()
    {
        if (!birthSubmitted) return;
        birthSubmitted = false;
        firstInterval = true;
    }

    internal void Draw(ref GameFrame frame, in Viewport view)
    {
        states[0] = default;
#if !NOVA_PACK_ONLY
        eventId = 0;
        Submitted = clipped = budgetDropped = 0;
#endif
        if (pending == 0 && live == 0) return;
        // The credit was persisted before the burst could be seen. Only
        // the first interval may contain that cost. Subsequent long frames
        // advance by their actual duration, including their rendering work.
        ulong elapsed = frame.ElapsedNs;
        if (firstInterval && sincePresentationNs != null)
        {
            elapsed = Math.Min(elapsed, sincePresentationNs());
            carryNs = 0;
        }
        firstInterval = false;
        ulong ns = carryNs + Math.Min(elapsed, 1_000_000_000UL);
        carryNs = ns % 1000;
        uint elapsedUs = (uint)(ns / 1000);
        if (elapsedUs > 0)
        {
            player ??= new EffectPlayer(Plan);
            var report = player.Step(++tick, elapsedUs, pending, 712, 171);
            player.Read(report, states, particles);
            birthSubmitted = pending != 0 && states[0].Accepted != 0;
#if !NOVA_PACK_ONLY
            eventId = pending;
#endif
            pending = 0;
            live = report.Live;
        }

        for (int i = 0; i < live; i++)
        {
            ref readonly var p = ref particles[i];
            var rect = view.Rect(p.X - p.Width, p.Y - p.Height, 2 * p.Width, 2 * p.Height);
            if (rect.X < 0 || rect.Y < 0 || rect.X + rect.Width > frame.Width || rect.Y + rect.Height > frame.Height)
            {
#if !NOVA_PACK_ONLY
                ++clipped;
#endif
                continue;
            }
            if (frame.RemainingSprites == 0)
            {
#if !NOVA_PACK_ONLY
                ++budgetDropped;
#endif
                continue;
            }
            uint alpha = p.Rgba & 255;
            if (alpha == 0) continue;
            uint tint = (i % 3) switch { 0 => 0xffd16b00, 1 => 0x8cfc9f00, _ => 0xfff5cc00 };
            frame.Draw(3500u + (uint)i, rect.X, rect.Y, rect.Width, rect.Height, tint | alpha, texture: 5);
#if !NOVA_PACK_ONLY
            ++Submitted;
#endif
        }
    }

    internal void Reset()
    {
        player?.Dispose();
        player = null;
        birthSubmitted = firstInterval = false;
        pending = tick = carryNs = live = 0;
        states[0] = default;
#if !NOVA_PACK_ONLY
        eventId = 0;
        Submitted = clipped = budgetDropped = 0;
#endif
    }

    public void Dispose() => Reset();
}
