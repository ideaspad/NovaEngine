using Nova.Gameplay;

namespace Startup;

// Project code owns the meaning of a valid frame. No external rewards are issued.
internal sealed class GameSession(Launch launch, string fault)
{
    private IRule? rule;
    private int frames;

    internal void Initialize()
    {
        if (fault == "init") throw new InvalidOperationException("init_failed");
        rule = launch.Package.Start();
    }

    internal bool[] Step(int[] points)
    {
        if (rule is null) throw new InvalidOperationException("uninitialized");
        var decisions = points.Select(p => rule.CanClaim(p)).ToArray();
        var marker = new GameObject2D(1) { Visible = decisions[^1] };
        if (fault == "frame" || decisions[0] || !marker.Visible)
            throw new InvalidOperationException("invalid_frame");
        ++frames;
        return decisions;
    }

    internal Health ReportHealth()
    {
        if (fault == "health" || frames == 0) throw new InvalidOperationException("no_health");
        return new Health(launch.Attempt!.Value, launch.Generation, frames);
    }
}
