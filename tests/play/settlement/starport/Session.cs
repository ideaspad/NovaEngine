using System;

namespace StarportEvidence;

public readonly record struct Pose(float Height, bool Launched, bool Chinese)
{
    internal bool Ground => Height == 0 && !Launched;
}

// Test-only observer. It never controls a Port or writes a player profile.
public sealed class LandingSession
{
    private readonly ulong owner;
    private readonly bool requireSwitch;
    private ulong last;
    private bool leftGround, closed, needsDisplay;
    private Pose? pendingSwitch;
    public bool Landed { get; private set; }
    public bool Locked { get; private set; }
    public bool SwitchPending => pendingSwitch.HasValue;
    public bool Suspended { get; private set; }
    public Pose Current { get; private set; }

    public LandingSession(ulong instance, bool requireSwitch)
    {
        if (instance == 0) throw new ArgumentOutOfRangeException(nameof(instance));
        owner = instance;
        this.requireSwitch = requireSwitch;
    }

    private bool Owns(ulong instance) => instance == owner && !closed;

    public bool CanLaunch(ulong instance) =>
        Owns(instance) && !Suspended && !needsDisplay && !Locked && !Current.Launched;

    public bool Observe(ulong instance, ulong frame, Pose before, Pose after, uint clicked,
                        bool submitted, bool presented)
    {
        if (!Owns(instance) || Suspended || frame <= last || before != Current || clicked > 2 ||
            (clicked == 2 && !before.Launched && !CanLaunch(instance)) ||
            (presented && !submitted) || !(after.Height >= 0 && after.Height <= 1) ||
            after.Chinese != (before.Chinese ^ (clicked == 1)) ||
            after.Launched != (before.Launched ^ (clicked == 2)) ||
            (after.Launched ? after.Height < before.Height : after.Height > before.Height))
            return false;

        // Only a switch made on an already confirmed ground frame counts.
        // Keep simulation progress when submission or presentation fails.
        // A successful click is not replayed when presentation fails. Only
        // this instance's matching resulting pose can complete its receipt.
        if (Locked && before.Ground && clicked == 1 && !needsDisplay)
            pendingSwitch = after;
        else if (pendingSwitch != after)
            pendingSwitch = null;
        last = frame;
        Current = after;
        leftGround |= after.Height > 0;
        if (!presented)
        {
            needsDisplay = true;
            return true;
        }
        needsDisplay = false;
        if (!Landed && leftGround && after.Ground)
        {
            Landed = true;
            Locked = requireSwitch;
        }
        else if (pendingSwitch == after)
        {
            pendingSwitch = null;
            Locked = false;
        }
        return true;
    }

    public bool Suspend(ulong instance)
    {
        if (!Owns(instance) || Suspended) return false;
        Suspended = needsDisplay = true;
        return true;
    }

    public bool Resume(ulong instance)
    {
        if (!Owns(instance) || !Suspended) return false;
        Suspended = false;
        return true;
    }

    public bool Close(ulong instance)
    {
        if (!Owns(instance)) return false;
        pendingSwitch = null;
        closed = true;
        return true;
    }
}
