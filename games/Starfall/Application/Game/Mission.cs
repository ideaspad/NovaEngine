#nullable enable
using System;
using Desktop;
using Nova.Gameplay;

namespace Project;

/// <summary>The original 100 Hz simulation belongs to a single committed Flight scene.</summary>
internal sealed class Mission : Behaviour
{
    private readonly Flight flight = new();
    private readonly Hud hud = new();
    private float clock, drawDelta;
    internal Simulation Sim { get; } = new();
    internal Screen Screen { get; private set; }

    protected override void Awake() => Restart();

    private void Restart()
    {
        Sim.Reset();
        flight.Reset();
        Screen = Screen.Playing;
    }

    internal void CancelInput() => hud.Reset();

    // The game samples controls before the World traverses its behaviours.
    // A pause, resume or retry edge consumes the transition frame.
    internal bool ReadControls(ref GameFrame frame, float dt)
    {
        drawDelta = 0;
        clock = (clock + dt) % 60f;
        var viewport = new Viewport(frame.Width, frame.Height);
        bool action = hud.Action(ref frame, viewport, Screen);
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            if (hud.Consumed(i)) continue;
            var edge = frame.ReadEdge(i);
            if (edge.Kind == EdgeKind.Press && edge.Code == 0) action = true;
            if (Screen == Screen.Playing && !action && edge.HasPosition && edge.Kind == EdgeKind.Capture)
                Sim.Select(edge.X < frame.Width * .5f ? 0 : 1);
        }
        if (!action) return Screen == Screen.Playing;
        if (Screen == Screen.Playing) Screen = Screen.Paused;
        else if (Screen == Screen.Paused) Screen = Screen.Playing;
        else Restart();
        hud.Reset();
        return false;
    }

    protected override void Update(float dt)
    {
        if (Screen != Screen.Playing || dt <= 0) return;
        Sim.Step(dt);
        drawDelta = dt;
        if (!Sim.Lost && !Sim.Won) return;
        Screen = Sim.Won ? Screen.Won : Screen.Lost;
        hud.Reset();
    }

    internal void Draw(ref GameFrame frame)
    {
        var viewport = new Viewport(frame.Width, frame.Height);
        frame.Draw(1, 0, 0, frame.Width, frame.Height, texture: 6);
        if (Screen is Screen.Playing or Screen.Paused)
            flight.Draw(ref frame, viewport, Sim, Screen == Screen.Playing ? drawDelta : 0);
        else
            frame.Draw(10, viewport.Px(438), viewport.Py(425 + 5 * MathF.Sin(clock * 2.2f)),
                       84 * viewport.S, 84 * viewport.S, texture: 1);
        hud.Draw(ref frame, viewport, Screen, Sim);
    }
}
