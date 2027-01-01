#nullable enable
using System;
using Desktop;
using Nova.Gameplay;

namespace Live;

// Only the handoff between GameFrame and Behaviour changes. Simulation, Flight,
// Hud and Viewport are compiled from the game. cpu/ compares to Board.Update.
internal sealed class Mission : Behaviour
{
    private readonly Flight flight = new();
    private readonly Hud hud = new();
    private float clock, drawDelta;
    internal readonly Simulation Sim = new();
    internal Transition Load = null!;
    internal Action<bool>? Finished;
    internal Screen State { get; private set; }
    internal bool Ready { get; private set; }
    internal int Updates { get; private set; }

    protected override void Awake()
    {
        ++Load.Activations;
        if (Load.Fault == "awake") throw new InvalidOperationException("Flight.Awake");
        Restart();
        Ready = true;
    }

    private void Restart()
    {
        Sim.Reset();
        flight.Reset();
        State = Screen.Playing;
    }

    internal bool ReadControls(ref GameFrame frame, float dt)
    {
        drawDelta = 0;
        if (!Ready) return false;
        clock = (clock + dt) % 60f;
        var view = new Desktop.Viewport(frame.Width, frame.Height);
        bool action = hud.Action(ref frame, view, State);
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            if (hud.Consumed(i)) continue;
            var edge = frame.ReadEdge(i);
            if (edge.Kind == EdgeKind.Press && edge.Code == 0) action = true;
            if (!action && State == Screen.Playing && edge.HasPosition && edge.Kind == EdgeKind.Capture)
                Sim.Select(edge.X < frame.Width * 0.5f ? 0 : 1);
        }
        if (action)
        {
            if (State == Screen.Playing) State = Screen.Paused;
            else if (State == Screen.Paused) State = Screen.Playing;
            else Restart();
            hud.Reset();
        }
        return !action && State != Screen.Paused;
    }

    protected override void Update(float dt)
    {
        ++Updates;
        if (!Ready || State != Screen.Playing || dt <= 0) return;
        Sim.Step(dt);
        drawDelta = dt;
        if (!Sim.Lost && !Sim.Won) return;
        State = Sim.Won ? Screen.Won : Screen.Lost;
        hud.Reset();
        Finished?.Invoke(Sim.Won);
    }

    internal void Draw(ref GameFrame frame)
    {
        var view = new Desktop.Viewport(frame.Width, frame.Height);
        frame.Draw(1, 0, 0, frame.Width, frame.Height, texture: 6);
        if (!Ready)
        {
            // Keep the failed scene visible, but offer only an explicit return.
            frame.Draw(3200, 380, 124, 200, 200, 0xff7f8fff, 1);
            frame.Draw(3201, 460, 320, 40, 40, 0xffbd77ff, 5);
            return;
        }
        if (State is Screen.Playing or Screen.Paused)
            flight.Draw(ref frame, view, Sim, State == Screen.Playing ? drawDelta : 0);
        else
        {
            float hover = 5 * MathF.Sin(clock * 2.2f);
            frame.Draw(10, view.Px(438), view.Py(425 + hover), 84 * view.S, 84 * view.S, texture: 1);
        }
        hud.Draw(ref frame, view, State, Sim);
    }

    protected override void OnDestroy()
    {
        Finished = null;
        ++Load.Destroyed;
    }
}
