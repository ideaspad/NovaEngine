using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Nova.Gameplay;
using Nova.Language;

namespace Desktop;

public static unsafe class Game
{
    [UnmanagedCallersOnly(CallConvs = new[] { typeof(CallConvCdecl) })]
    public static uint Enter(nint bind, NovaLangGame* output) =>
        GameHost.Bind(bind, output, static () => new Board());
}

internal enum Screen { Title, Playing, Paused, Won, Lost }

public readonly struct Viewport
{
    public readonly float S, X, Y;

    public Viewport(uint width, uint height)
    {
        S = MathF.Min(width / 960f, height / 540f);
        X = (width - 960 * S) / 2;
        Y = (height - 540 * S) / 2;
    }

    public float Px(float x) => X + x * S;
    public float Py(float y) => Y + y * S;
    public UiRect Rect(float x, float y, float w, float h) => new(Px(x), Py(y), w * S, h * S);
}

internal sealed class Board : Game2D
{
    private readonly Simulation sim = new();
    private readonly Flight flight = new();
    private readonly Hud hud = new();
    private Screen screen;
    private float clock;

    private void Toggle()
    {
        if (screen == Screen.Playing) screen = Screen.Paused;
        else if (screen == Screen.Paused) screen = Screen.Playing;
        else
        {
            sim.Reset();
            flight.Reset();
            screen = Screen.Playing;
        }
        hud.Reset();
    }

    public override void Update(ref GameFrame frame)
    {
        Viewport v = new(frame.Width, frame.Height);
        float dt = MathF.Min((float)(frame.ElapsedNs * 1e-9), 0.15f);
        clock = (clock + dt) % 60f;
        bool action = hud.Action(ref frame, v, screen);
        for (int i = 0; i < frame.EdgeCount; i++)
        {
            if (hud.Consumed(i)) continue;
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind == EdgeKind.Press && edge.Code == 0) action = true;
            if (!action && screen == Screen.Playing && edge.HasPosition && edge.Kind == EdgeKind.Capture)
                sim.Select(edge.X < frame.Width * 0.5f ? 0 : 1);
        }
        if (action)
        {
            Toggle();
            dt = 0;
        }
        if (screen == Screen.Playing && dt > 0)
        {
            sim.Step(dt);
            if (sim.Lost || sim.Won)
            {
                screen = sim.Won ? Screen.Won : Screen.Lost;
                hud.Reset();
            }
        }

        frame.Draw(1, 0, 0, frame.Width, frame.Height, texture: 6);
        if (screen is Screen.Playing or Screen.Paused)
            flight.Draw(ref frame, v, sim, screen == Screen.Playing ? dt : 0);
        else
        {
            float hover = 5 * MathF.Sin(clock * 2.2f);
            frame.Draw(10, v.Px(438), v.Py(425 + hover), 84 * v.S, 84 * v.S, texture: 1);
        }
        hud.Draw(ref frame, v, screen, sim);
    }
}
