using System;
using Nova.Gameplay;

namespace Desktop;

internal sealed class Hud
{
    private const uint White = 0xffffffff, Mint = 0x53e5dbff, Gold = 0xffd16bff;
    private const uint Gem = 2, Spark = 5, Heart = 14;
    private readonly UiContext ui = new();

    // Separate identities keep an old press from restarting a just-ended run.
    private static UiButton Button(Screen screen) => new((uint)screen + 1,
        screen == Screen.Playing ? new(876, 19, 52, 52) : new(360, 330, 240, 72));

    public bool Action(ref GameFrame frame, in Viewport v, Screen screen)
    {
        UiButton button = Button(screen);
        ui.Update(ref frame, [button], v.S, v.X, v.Y);
        return ui.Clicked(button.Id);
    }

    public bool Consumed(int edge) => ui.Consumed(edge);
    public void Reset() => ui.Reset();

    private static void Paint(ref GameFrame frame, in Viewport v, uint tag, UiRect r,
                              uint texture = 0, uint color = White)
    {
        frame.Draw(tag, v.Px(r.X), v.Py(r.Y), r.Width * v.S, r.Height * v.S, color, texture);
    }

    public void Draw(ref GameFrame frame, in Viewport v, Screen screen, Simulation sim)
    {
        (uint panel, uint icon, uint accent) = screen switch
        {
            Screen.Title   => (7u, 8u, Mint),
            Screen.Playing => (0u, 12u, Mint),
            Screen.Paused  => (15u, 13u, Gold),
            Screen.Won     => (9u, 11u, 0x8cfc9fffU),
            Screen.Lost    => (10u, 11u, 0xff6688ffU),
            _ => throw new ArgumentOutOfRangeException(nameof(screen))
        };
        if (screen == Screen.Playing)
        {
            Instruments(ref frame, v, sim);
        }
        else
        {
            if (screen == Screen.Paused)
                Paint(ref frame, v, 3000, new(0, 0, 960, 540), color: 0x030820b8);
            Paint(ref frame, v, 3001, new(192, 78, 576, 224), panel);
            Paint(ref frame, v, 3002, new(424, 308, 112, 6), color: accent);
            Paint(ref frame, v, 3003, new(393, 301, 20, 20), Spark, accent);
            Paint(ref frame, v, 3004, new(547, 301, 20, 20), Spark, accent);
            if (screen != Screen.Title) Crystals(ref frame, v, sim.Gems, 50);
        }

        UiButton button = Button(screen);
        UiRect box = button.Bounds;
        Paint(ref frame, v, 3005, box with { Y = box.Y + 6 }, icon, 0x020722b0);
        if (ui.Held(button.Id)) box = box with { Y = box.Y + 3 };
        Paint(ref frame, v, 3006, box, icon);
    }

    private static void Crystals(ref GameFrame frame, in Viewport v, int gems, float y)
    {
        // The six large sockets are the goal. Extra crystals earn bonus stars.
        for (int i = 0; i < Simulation.Goal; ++i)
        {
            float center = 480 + (i - (Simulation.Goal - 1) * 0.5f) * 38;
            Paint(ref frame, v, 3010u + (uint)i, new(center - 17, y - 17, 34, 34),
                  Gem, i < gems ? White : 0x637b9fc0);
        }
        for (int i = 0; i < gems - Simulation.Goal; ++i)
            Paint(ref frame, v, 3016u + (uint)i, new(600 + 22 * i, y - 11, 22, 22), Spark, Gold);
    }

    private static void Instruments(ref GameFrame frame, in Viewport v, Simulation sim)
    {
        Paint(ref frame, v, 3020, new(20, 19, 188, 52), color: 0x07152edc);
        for (int i = 0; i < Simulation.MaxLives; ++i)
            Paint(ref frame, v, 3021u + (uint)i, new(30 + 39 * i, 28, 34, 34),
                  Heart, i < sim.Lives ? White : 0x685275aa);

        // A charged shield is a luminous diamond with a bright star at its core.
        float d = 20 * v.S;
        frame.Transform(3024, d, -d, v.Px(175), d, d, v.Py(25), sim.Shield ? Mint : 0x344765ff);
        Paint(ref frame, v, 3025, new(163, 33, 24, 24), Spark, sim.Shield ? White : 0x607493ff);

        Paint(ref frame, v, 3026, new(356, 19, 248, 54), color: 0x07152edc);
        Paint(ref frame, v, 3027, new(364, 23, 232, 6), color: Mint);
        Crystals(ref frame, v, sim.Gems, 50);

        UiRect track = new(274, 511, 412, 8);
        Paint(ref frame, v, 3028, track, color: 0x233553ff);
        UiRect progress = track.Fill(sim.Elapsed / Simulation.Duration);
        if (progress.Width > 0) Paint(ref frame, v, 3029, progress, color: Gold);
        Paint(ref frame, v, 3030, new(track.X + progress.Width - 12, 503, 24, 24), Spark);

        // The safe side pulses. Both chevrons remain visible as steering hints.
        for (int lane = 0; lane < 2; ++lane)
        {
            bool safe = lane == sim.SafeLane;
            float direction = lane == 0 ? -1 : 1;
            float pulse = safe ? 5 * MathF.Sin(sim.Elapsed * 7) : 0;
            float x = v.Px(480 + direction * (384 + pulse));
            uint color = safe ? Gold : 0x98d5ef85;
            for (int arm = 0; arm < 2; ++arm)
            {
                float dy = arm == 0 ? -1 : 1;
                frame.Transform(3040u + (uint)(2 * lane + arm), -direction * 24 * v.S, -direction * 11 * v.S,
                                x, dy * 24 * v.S, 0, v.Py(446), color);
            }
        }
    }
}
