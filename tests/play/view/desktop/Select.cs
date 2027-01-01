#nullable enable
using System;
using Nova.Gameplay;

namespace Live;

internal sealed class Scenario : IDisposable
{
    private readonly World world = new();
    private readonly SourcePreview game;
    private Edge? hit;

    internal Scenario(Options opt)
    {
#if STARFALL
        const string key = "starfall:hangar";
#else
        const string key = "starport:port";
#endif
        game = new SourcePreview(world, opt.Directory, key, opt.Width, opt.Height);
    }

    internal Batch Render(ref GameFrame frame, Step step, Edge[] edges)
    {
        if (step.Discovery.HasValue) game.Reload(step.Discovery.Value, step.Value);
        hit = edges.Length == 1 && edges[0].Kind == EdgeKind.Uncapture ? edges[0] : null;
        return new(game.Step(ref frame));
    }

    internal object After(Receipt receipt, ReadOnlySpan<uint> rows)
    {
        var observation = game.Present(receipt.Frame, receipt.Completion, receipt.Submitted == 1,
                                       receipt.Presented == 1, rows);
        return hit is Edge edge ? new { observation, selection = game.Select(edge.X, edge.Y) }
                                : new { observed = true };
    }

    public void Dispose()
    {
        try { game.Dispose(); }
        finally { world.Dispose(); }
    }
}
