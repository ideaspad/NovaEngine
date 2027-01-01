using System;

namespace Desktop;

internal enum BodyKind { Crystal, Rock, Drone, Bolt }
internal readonly record struct Body(uint Id, BodyKind Kind, float X, float Y);
internal enum EffectKind { Crystal, Destroyed, Shield, Damage }
internal readonly record struct Effect(EffectKind Kind, float X, float Y);

// The game owns its clock, collision rules and entity identities. Coordinates are
// sprite centers on the 960 x 540 playfield, independent of the host viewport.
internal sealed class Simulation
{
    public const int Goal = 6, MaxLives = 3, MaxBodies = 12;
    public const float Duration = 25f, PlayerY = 446f;
    private const int TicksPerSecond = 100, SwitchTicks = 20;
    private const int Waves = 8, WaveTicks = 300, Crossing = 200;
    private const int DroneDelay = 60, FirePeriod = 48;

    // At most one crystal/rock pair, two drones and two bolts overlap.
    // A pair and its drone each produce at most one event, even on a 25s Step.
    private readonly Body[] bodies = new Body[MaxBodies];
    private readonly Effect[] effects = new Effect[Waves * 2];
    private int bodyCount, effectCount, tick, steering;
    private double clock;
    private uint lastId;

    public int Lane { get; private set; }
    public int Lives { get; private set; }
    public int Gems { get; private set; }
    public int Kills { get; private set; }
    public int Score => Gems * 100 + Kills * 50;
    public float Elapsed => tick / (float)TicksPerSecond;
    public uint PlayerId { get; private set; }
    public float PlayerX => LaneX(0) + (LaneX(1) - LaneX(0)) * steering / SwitchTicks;
    public bool Shield { get; private set; }
    public bool Won { get; private set; }
    public bool Lost { get; private set; }
    public int SafeLane
    {
        get
        {
            int next = (tick + WaveTicks - Crossing) / WaveTicks;
            return next < Waves ? next % 2 : -1;
        }
    }

    public ReadOnlySpan<Body> Bodies => bodies.AsSpan(0, bodyCount);
    public ReadOnlySpan<Effect> Effects => effects.AsSpan(0, effectCount);
    public static float LaneX(int lane) => lane == 0 ? 336f : 624f;

    public Simulation() => Reset();

    public void Reset()
    {
        clock = 0;
        tick = steering = Lane = Gems = Kills = bodyCount = effectCount = 0;
        Shield = true;
        Lives = MaxLives;
        Won = Lost = false;
        // A restart can replace objects in a single rendered frame.
        PlayerId = checked(++lastId);
        SpawnPair(0);
    }

    public void Select(int lane)
    {
        if (!Won && !Lost && (lane == 0 || lane == 1))
            Lane = lane;
    }

    public void Step(float seconds)
    {
        effectCount = 0;
        if (Won || Lost || !float.IsFinite(seconds) || seconds <= 0)
            return;

        // Accumulate fractional ticks across host frames. Allow one microsecond
        // for rounding of floats such as 30 x 1/30 on a tick boundary.
        clock = Math.Min(Duration, clock + seconds);
        int target = (int)((clock + 0.000001) * TicksPerSecond);
        while (tick < target && !Lost)
        {
            ++tick;
            steering += Math.Sign(Lane * SwitchTicks - steering);
            int wave = tick / WaveTicks;
            int phase = tick % WaveTicks;
            if (wave < Waves)
            {
                if (phase == 0)
                    SpawnPair(wave % 2);
                if (phase == DroneDelay)
                    Spawn(BodyKind.Drone, LaneX(wave % 2), -30);
            }
            if (tick % FirePeriod == 14)
                Spawn(BodyKind.Bolt, PlayerX, PlayerY - 36);
            Advance(phase);
            if (Lives == 0)
                Lost = true;
            else if (tick == Duration * TicksPerSecond)
            {
                Won = Gems >= Goal;
                Lost = !Won;
            }
        }
    }

    private void SpawnPair(int lane)
    {
        Spawn(BodyKind.Crystal, LaneX(lane), -34);
        Spawn(BodyKind.Rock, LaneX(1 - lane), -34);
    }

    private void Spawn(BodyKind kind, float x, float y) =>
        bodies[bodyCount++] = new Body(checked(++lastId), kind, x, y);

    private void Advance(int phase)
    {
        for (int i = 0; i < bodyCount; ++i)
        {
            Body body = bodies[i];
            float y = body.Kind switch
            {
                BodyKind.Bolt => body.Y - 5,
                BodyKind.Drone => body.Y + 2,
                _ => PlayerY + (phase - Crossing) * 2.4f
            };
            bodies[i] = body with { Y = y };
        }

        // Resolve shots before hull impacts. Mark consumed bodies and compact
        // once, so a bolt cannot hit twice and survivors retain draw order.
        for (int i = 0; i < bodyCount; ++i)
        {
            Body drone = bodies[i];
            if (drone.Kind != BodyKind.Drone)
                continue;
            for (int j = 0; j < bodyCount; ++j)
            {
                Body shot = bodies[j];
                if (shot.Kind != BodyKind.Bolt || Math.Abs(shot.X - drone.X) > 31 ||
                    Math.Abs(shot.Y - drone.Y) > 32)
                    continue;
                bodies[i] = bodies[j] = default;
                ++Kills;
                effects[effectCount++] = new Effect(EffectKind.Destroyed, drone.X, drone.Y);
                break;
            }
        }

        int kept = 0;
        for (int i = 0; i < bodyCount; ++i)
        {
            Body body = bodies[i];
            if (body.Id == 0 || body.Y > 574 || (body.Kind == BodyKind.Bolt && body.Y < -15))
                continue;
            // Each falling body crosses the ship's line exactly once. Steering
            // through the middle dodges both lanes but forfeits the crystal.
            if (body.Kind != BodyKind.Bolt && body.Y == PlayerY && Math.Abs(body.X - PlayerX) <= 48)
            {
                EffectKind kind;
                if (body.Kind == BodyKind.Crystal)
                {
                    ++Gems;
                    kind = EffectKind.Crystal;
                }
                else if (Shield)
                {
                    Shield = false;
                    kind = EffectKind.Shield;
                }
                else
                {
                    --Lives;
                    kind = EffectKind.Damage;
                }
                effects[effectCount++] = new Effect(kind, body.X, body.Y);
                continue;
            }
            bodies[kept++] = body;
        }
        bodyCount = kept;
    }
}
