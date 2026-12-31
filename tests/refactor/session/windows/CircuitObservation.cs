#if !NOVA_DEV_WINDOW || NOVA_SHIPPING
#error Circuit observations belong in a development build only.
#endif
#nullable enable

using System;
using Nova.Development;
using Nova.Gameplay;

namespace Desktop;

internal sealed partial class Controls
{
    private readonly WindowObservation probe = new(static id => 3000 + id);
    private readonly string? mode = Environment.GetEnvironmentVariable("NOVA_CIRCUIT_PROBE");
    private bool blocked;

    // Space has no gameplay binding. In these two explicit experiments it
    // changes the next drawing, never the hit test that already ran.
    internal void ProbeControl(ref GameFrame frame)
    {
        for (int i = 0; i < frame.EdgeCount; ++i)
        {
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind != EdgeKind.Press || edge.Code != 0) continue;
            if (mode == "overlay") blocked = !blocked;
            if (mode == "swap") frame.ContentVersion ^= 1;
        }
    }

    private static object? Observe(Puzzle p)
    {
        if (p.Level != 1 || p.BoxCount != 1) return null;
        int[]? box = null, socket = null;
        for (int y = 0; y < Puzzle.Height; ++y)
        for (int x = 0; x < Puzzle.Width; ++x)
        {
            if (p.Box(x, y)) box = [x, y];
            if (p.Target(x, y))
            {
                if (socket != null) return null;
                socket = [x, y];
            }
        }
        if (box == null || socket == null) return null;
        return new
        {
            level = p.Level, player = new[] { p.PlayerX, p.PlayerY }, box, socket,
            steps = p.Steps, matched = p.Matched, won = p.Won
        };
    }
}
