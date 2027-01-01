#nullable enable
using System;
using System.Collections.Generic;
using Nova.Effects;
using Nova.Gameplay;

namespace Live;

public enum BadgeReceipt { Queued, Denied, Invalid, Stale, Duplicate, Disabled }

public readonly record struct BadgeStep(ulong Generation, ulong Substep, ulong ClockUs, ulong EventId,
                                        uint Requested, uint Accepted, uint Dropped, uint Live, bool Advanced)
{
    public string? DropReason => Dropped == 0 ? null : "particle_capacity";
}

public readonly record struct BadgeDraw(int Live, int Submitted, int Clipped, int Hidden, int BudgetDropped)
{
    public string? DropReason => BudgetDropped == 0 ? null : "sprite_budget";
}

// The clip is a half-open rectangle in target pixels. The transform maps
// Starfall's 960 x 540 design coordinates into that same target.
public readonly record struct BadgeView(float X, float Y, float Scale, float Left, float Top, float Right, float Bottom)
{
    public static BadgeView Fit(uint width, uint height)
    {
        float scale = MathF.Min(width / 960f, height / 540f);
        return new((width - 960 * scale) / 2, (height - 540 * scale) / 2, scale, 0, 0, width, height);
    }
}

/// <summary>One presentation group per live Starfall session. Call on the game thread.</summary>
public sealed class BadgeFeedback : IDisposable
{
    public const uint FirstTag = 3500, Spark = 5;
    public const float AnchorX = 712, AnchorY = 171;
    private const ulong Emitter = 9007199254740992;
    private readonly Queue<ulong> pending = new();
    private ulong lastCredit;
    private bool enabled = true;
    private EffectPlayer? player;
    private EffectPlayer Player => player ?? throw new ObjectDisposedException(nameof(BadgeFeedback));

    public ulong Generation => Player.Generation;
    public EffectSnapshot Snapshot { get; private set; }
    public BadgeStep Last { get; private set; }
    public BadgeDraw LastDraw { get; private set; }
    public bool Enabled
    {
        get => enabled;
        set
        {
            enabled = value;
            if (!value) pending.Clear();
        }
    }

    public static EffectPlan Plan(uint seed = 42, uint capacity = 48) =>
        new([new EffectEmitter(Emitter, 0, 0, 12, 500, capacity, seed)], []);

    public BadgeFeedback(uint seed = 42, uint capacity = 48)
    {
        (player, Snapshot) = Prepare(Plan(seed, capacity));
        Last = Idle(0);
    }

    private static (EffectPlayer, EffectSnapshot) Prepare(EffectPlan plan)
    {
        var candidate = new EffectPlayer(plan);
        try
        {
            if (plan.Emitters.Count != 1 || plan.Emitters[0] is not { LocalId: Emitter, Count: 12, LifetimeMs: 500 })
                throw new ArgumentException("Expected one badge emitter", nameof(plan));
            return (candidate, candidate.Read(candidate.Step(1, 0, paused: true)));
        }
        catch { candidate.Dispose(); throw; }
    }

    public void Reopen(uint seed = 42, uint capacity = 48) => Reopen(Plan(seed, capacity));

    public void Reopen(EffectPlan plan)
    {
        var old = Player;
        (player, Snapshot) = Prepare(plan);
        // Pending callbacks belong to the old player. Keep the ledger's high
        // water mark across visual replacements, including a seed-only change.
        pending.Clear();
        Last = Idle(0);
        LastDraw = default;
        old.Dispose();
    }

    public EffectSnapshot Read(EffectReport report) => Player.Read(report);

    // Only an immutable, positive credit serial from this session can queue
    // a burst. Victory, a request and a declined response are not credits.
    public BadgeReceipt Receive(ulong generation, ulong eventId, bool credited)
    {
        if (generation != Generation) return BadgeReceipt.Stale;
        if (!credited) return BadgeReceipt.Denied;
        if (eventId == 0) return BadgeReceipt.Invalid;
        if (eventId <= lastCredit) return BadgeReceipt.Duplicate;
        lastCredit = eventId;
        if (!enabled) return BadgeReceipt.Disabled;
        pending.Enqueue(eventId);
        return BadgeReceipt.Queued;
    }

    private BadgeStep Idle(ulong substep) =>
        new(Generation, substep, Snapshot.Report.ClockUs, 0, 0, 0, 0, Snapshot.Report.Live, false);

    // Advance is independent of the stopped battle clock. A retry, pause or
    // second viewport never advances the player or consumes a second credit.
    public BadgeStep Advance(ulong substep, uint elapsedUs, bool paused = false)
    {
        if (substep == 0 || substep < Last.Substep) throw new ArgumentOutOfRangeException(nameof(substep));
        if (substep == Last.Substep) return Idle(substep);
        if (paused || elapsedUs == 0) return Last = Idle(substep);
        ulong serial = pending.TryPeek(out var first) ? first : 0;
        var report = Player.Step(checked(Snapshot.Report.Tick + 1), elapsedUs, serial, AnchorX, AnchorY);
        Snapshot = Player.Read(report);
        if (serial != 0) pending.Dequeue();
        var state = Snapshot.States.Span[0];
        return Last = new(Generation, substep, report.ClockUs, serial, state.Requested, state.Accepted,
                          state.Dropped, state.Live, true);
    }

    public void Overlay(ref GameFrame frame) => Draw(ref frame);
    public BadgeDraw Draw(ref GameFrame frame) => Draw(ref frame, BadgeView.Fit(frame.Width, frame.Height));

    // The gameplay sprite API has no per-sprite UV clip. Cull a crossing
    // quad in full to prevent bleed into a neighbouring viewport.
    public BadgeDraw Draw(ref GameFrame frame, in BadgeView view)
    {
        ObjectDisposedException.ThrowIf(player == null, this);
        var particles = Snapshot.Particles.Span;
        if (!enabled) return LastDraw = new(particles.Length, 0, 0, particles.Length, 0);
        int sent = 0, clipped = 0, hidden = 0, dropped = 0;
        for (int i = 0; i < particles.Length; ++i)
        {
            ref readonly var p = ref particles[i];
            float w = 2 * p.Width * view.Scale, h = 2 * p.Height * view.Scale;
            float x = view.X + p.X * view.Scale - w * .5f;
            float y = view.Y + p.Y * view.Scale - h * .5f;
            uint alpha = p.Rgba & 255u;
            if (alpha == 0 || w <= 0 || h <= 0) { ++hidden; continue; }
            if (!(x >= MathF.Max(view.Left, 0) && y >= MathF.Max(view.Top, 0)
                  && x + w <= MathF.Min(view.Right, frame.Width) && y + h <= MathF.Min(view.Bottom, frame.Height)))
            {
                ++clipped;
                continue;
            }
            if (frame.RemainingSprites == 0) { ++dropped; continue; }
            uint tint = (i % 3) switch { 0 => 0xffd16b00, 1 => 0x8cfc9f00, _ => 0xfff5cc00 };
            frame.Draw(FirstTag + (uint)i, x, y, w, h, tint | alpha, Spark);
            ++sent;
        }
        return LastDraw = new(particles.Length, sent, clipped, hidden, dropped);
    }

    public void Dispose()
    {
        player?.Dispose();
        player = null;
        pending.Clear();
    }
}
