using System;
using Nova.Assets;
using Nova.Gameplay;

namespace PreviewSample;

// One effect per card generation. The caller replaces this object only when
// publishing a rebuilt card. Evidence here concerns CPU births, not pixels.
internal sealed partial class PreviewBurst
{
    private const int StepMs = 125;
    private readonly VfxPool pool;
    private readonly VfxStyle style;
    private readonly string emitter;
    private readonly int count;
    private readonly uint seed, lifetimeMs;
    private readonly float x, y;
    private readonly ulong owner;
    private bool started;
    private ulong lastEvent, clockMs;

    internal PreviewBurst(Card card)
    {
        var graph = card.Source.Graph;
        var emitters = graph.Assets[card.Effect].GetProperty("emitters");
        var source = emitters[0];
        uint capacity = source.GetProperty("capacity").GetUInt32();
        // This consumer has one texture slot and one frame's worth of particle
        // storage per card. Reject unsupported bindings before allocating.
        if (emitters.GetArrayLength() != 1 || capacity > GameFrame.MaxSprites ||
            card.Count > int.MaxValue || card.Count != source.GetProperty("count").GetUInt32() ||
            !graph.Targets.TryGetValue((card.Effect, "/emitters/0/texture"), out string? image) ||
            image != card.Image.Guid ||
            !source.GetProperty("texture").TryGetProperty("localId", out var slice) ||
            slice.GetString() != card.Image.LocalId)
            throw new AssetFault("bad_emitter_binding", graph.Identities.Paths[card.Effect], "/emitters/0");

        owner = card.Generation;
        emitter = source.GetProperty("localId").GetString()!;
        count = (int)card.Count;
        seed = source.GetProperty("seed").GetUInt32();
        lifetimeMs = source.GetProperty("lifetimeMs").GetUInt32();
        // VfxPool emits a uniform arc. Map the project's seed to its phase
        // deterministically without modifying the SDK or using a global RNG.
        float angle = (float)(unchecked(seed * 0x9e3779b9u) * (Math.Tau / 4294967296.0));
        style = new VfxStyle(Texture: 0, Lifetime: lifetimeMs / 1000f, Angle: angle);
        var bounds = card.Button.Bounds;
        x = bounds.X + bounds.Width * .5f;
        y = bounds.Y + bounds.Height * .5f;
        pool = new VfxPool((int)capacity);
    }

    // Ordered control sequences may skip requests that failed before Update.
    // A retry never advances the simulation or dispatches a second burst.
    internal object Step(ulong generation, ulong eventId, bool success)
    {
        bool stale = generation != owner;
        bool duplicate = started && !stale && eventId <= lastEvent;
        int requested = 0, accepted = 0, expired = 0;
        if (!stale && !duplicate)
        {
            if (started)
            {
                int before = pool.Count;
                pool.Update(StepMs / 1000f);
                clockMs += StepMs;
                expired = before - pool.Count;
            }
            lastEvent = eventId;
            started = true;
            if (success)
            {
                requested = count;
                accepted = pool.Burst(x, y, requested, style);
            }
        }
        return new
        {
            generation, eventId, success, stale, duplicate, emitter, seed, lifetimeMs,
            clockMs, angle = style.Angle, capacity = pool.Capacity,
            requested, accepted, dropped = requested - accepted, live = pool.Count, expired
        };
    }
}
