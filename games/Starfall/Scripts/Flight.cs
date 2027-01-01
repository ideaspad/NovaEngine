#nullable enable
using System;
using Nova.Gameplay;

namespace Desktop;

internal sealed class Flight
{
    private const uint White = 0, Ship = 1, Gem = 2, Rock = 3, Drone = 4, Spark = 5;
    // Rails cost 9 each. The player has three exhaust sprites and eight shield
    // segments. Each body needs at most two draws. Leave 40 for HUD and 10 for sky.
    private const int ParticleBudget = 78 - 18 - 2 * Simulation.MaxBodies - 12;
    private readonly VfxPool sparks = new(ParticleBudget);
    private GameObject2D? ship;
    private float damageFlash;

    public void Reset()
    {
        ship = null;
        damageFlash = 0;
        sparks.Reset();
    }

    public void Draw(ref GameFrame frame, in Viewport v, Simulation sim, float dt)
    {
        // Pausing retains the last simulation events. Never emit them twice.
        if (dt > 0)
        {
            sparks.Update(dt);
            damageFlash = MathF.Max(0, damageFlash - dt);
            foreach (Effect hit in sim.Effects) Emit(hit);
        }
        for (int lane = 0; lane < 2; ++lane)
            Rail(ref frame, v, lane, sim.Lane == lane, sim.Elapsed);

        uint tag = 2200;
        foreach (Body body in sim.Bodies)
        {
            DrawBody(ref frame, v, body, tag, sim.Elapsed);
            tag += 2;
        }
        DrawPlayer(ref frame, v, sim);
        sparks.Draw(ref frame, 2800, ParticleBudget, v.S, v.X, v.Y);
    }

    private void Emit(Effect hit)
    {
        uint color = hit.Kind switch
        {
            EffectKind.Crystal => 0x65fff1ff,
            EffectKind.Destroyed => 0xffb34aff,
            EffectKind.Shield => 0x8fdcffff,
            _ => 0xff497eff
        };
        if (hit.Kind == EffectKind.Damage) damageFlash = 0.34f;
        bool pickup = hit.Kind == EffectKind.Crystal;
        sparks.Burst(hit.X, hit.Y, pickup ? 10 : 12, new VfxStyle(
            Texture: Spark, StartColor: color, EndColor: color & 0xffffff00,
            Size: pickup ? 18 : 24, EndSize: 3, Lifetime: 0.54f,
            Speed: pickup ? 130 : 186, Gravity: 170, VelocityY: pickup ? -85 : -32));
    }

    private static void Rail(ref GameFrame frame, in Viewport v, int lane, bool selected, float time)
    {
        float x = Simulation.LaneX(lane);
        uint tag = 2100u + 10u * (uint)lane;
        uint line = selected ? 0x73ffef6au : 0x96bdfe42u;
        uint dash = selected ? 0x97fff8e0u : 0xbcdfff7cu;
        frame.Draw(tag++, v.Px(x - 80), v.Py(68), 160 * v.S, 452 * v.S,
                   selected ? 0x31eedd11u : 0x509bff09u, White);
        for (int side = -1; side <= 1; side += 2)
        {
            float edge = x + side * 80;
            frame.Draw(tag++, v.Px(edge - 1), v.Py(68), 2 * v.S, 452 * v.S, line, White);
            // Trim both ends of the streak as it wraps around the rail.
            for (int i = 0; i < 2; ++i)
            {
                float top = (time * 172 + lane * 97 + i * 240) % 480 - 28;
                float start = MathF.Max(0, top);
                float height = MathF.Min(452, top + 28) - start;
                if (height > 0)
                    frame.Draw(tag, v.Px(edge - 2), v.Py(68 + start), 4 * v.S, height * v.S, dash, White);
                ++tag;
            }
            Quad(ref frame, v, tag++, edge - side * 8, 511, 24, 3, -side * 0.76f, dash, White);
        }
    }

    private static void DrawBody(ref GameFrame frame, in Viewport v, Body b, uint tag, float time)
    {
        float wave = MathF.Sin(time * 5 + (b.Id % 31));
        switch (b.Kind)
        {
            case BodyKind.Crystal:
                Quad(ref frame, v, tag, b.X, b.Y, 50, 50, wave * 0.12f, 0xffffffff, Gem, b.Id);
                float glint = 20 + 7 * wave;
                Quad(ref frame, v, tag + 1, b.X + 12, b.Y - 14, glint, glint, time, 0xe4ffffff, Spark);
                break;
            case BodyKind.Rock:
                Quad(ref frame, v, tag, b.X, b.Y - 25, 31, 76, 0, 0xff87558f, Spark);
                float spin = (b.Id & 1) == 0 ? 1.3f : -1.3f;
                Quad(ref frame, v, tag + 1, b.X, b.Y, 66, 66, spin * time, 0xffffffff, Rock, b.Id);
                break;
            case BodyKind.Drone:
                Quad(ref frame, v, tag, b.X, b.Y, 62, 54, wave * 0.13f, 0xffffffff, Drone, b.Id);
                Quad(ref frame, v, tag + 1, b.X, b.Y + 5, 28 + 8 * wave, 18, 0, 0xff497ed0, Spark);
                break;
            case BodyKind.Bolt:
                Quad(ref frame, v, tag, b.X, b.Y + 6, 12, 30, 0, 0x46fff5ff, Spark, b.Id);
                Quad(ref frame, v, tag + 1, b.X, b.Y, 3, 15, 0, 0xeaffffff, White);
                break;
        }
    }

    private void DrawPlayer(ref GameFrame frame, in Viewport v, Simulation sim)
    {
        float x = sim.PlayerX, y = Simulation.PlayerY;
        float flicker = MathF.Sin(sim.Elapsed * 36);
        Quad(ref frame, v, 2001, x, y + 39, 26, 55 + 10 * flicker, 0, 0x67fff5ff, Spark);
        Quad(ref frame, v, 2002, x - 16, y + 30, 12, 32 - 6 * flicker, 0, 0x46e9ffff, Spark);
        Quad(ref frame, v, 2003, x + 16, y + 30, 12, 32 - 6 * flicker, 0, 0x46e9ffff, Spark);
        if (ship == null || ship.ObjectId != sim.PlayerId)
            ship = new GameObject2D(sim.PlayerId, Ship) { Tag = 2000 };
        ship.X = v.Px(x - 34);
        ship.Y = v.Py(y - 36);
        ship.Width = 68 * v.S;
        ship.Height = 72 * v.S;
        ship.Rgba = damageFlash > 0 && MathF.Sin(damageFlash * 45) > 0 ? 0xff638eff : 0xffffffff;
        ship.Draw(ref frame);

        if (!sim.Shield) return;
        for (uint i = 0; i < 8; ++i)
        {
            float a = sim.Elapsed * 0.48f + i * MathF.Tau / 8;
            Quad(ref frame, v, 2010 + i, x + 43 * MathF.Cos(a), y + 43 * MathF.Sin(a),
                 28, 2, a + MathF.PI / 2, (i & 1) == 0 ? 0x93f8ffdcu : 0x73ddffaa, White);
        }
    }

    // Rotate around the sprite centre. GameFrame transforms map the unit square
    // from its top left, while the simulation and VfxPool use centre positions.
    private static void Quad(ref GameFrame frame, in Viewport v, uint tag, float x, float y,
                             float w, float h, float angle, uint color, uint texture, uint objectId = 0)
    {
        float c = MathF.Cos(angle) * v.S, s = MathF.Sin(angle) * v.S;
        frame.Transform(tag, w * c, -h * s, v.Px(x) - (w * c - h * s) * 0.5f,
                        w * s, h * c, v.Py(y) - (w * s + h * c) * 0.5f, color, texture, objectId);
    }
}
