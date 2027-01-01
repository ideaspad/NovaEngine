#nullable enable
namespace Nova.Application;

// A window can accept GPU work before it can accept pointer events.
// One owner calls Elapsed only when beginning new game logic.
internal sealed class WindowAccess
{
    internal bool Ready { get; private set; }
    internal bool Displayed { get; private set; }
    internal ulong CancelCount { get; private set; }
    private bool resetTime = true;
    private ulong publishedAt;

    internal void Observe(bool available)
    {
        if (Ready && !available) Cancel();
        Ready = available;
    }

    internal void Cancel()
    {
        // Capture, focus and minimize messages often describe the same loss.
        if (Displayed || !resetTime) CancelCount = checked(CancelCount + 1);
        Displayed = false;
        resetTime = true;
    }

    internal ulong Elapsed(ulong raw)
    {
        if (!Ready) return 0;
        if (!resetTime) return raw;
        resetTime = false;
        return 0;
    }

    internal void Publish(ulong ticks)
    {
        if (!Ready || Displayed) return;
        publishedAt = ticks;
        Displayed = true;
    }

    // MSG.time stores only the low 32 bits of uptime. Compare ages so a
    // click queued while minimized cannot leak through after a wraparound.
    // Equal timestamps are ambiguous. Synchronous calls have no queue age.
    internal bool AcceptQueued(uint time, ulong now) =>
        Displayed && now > publishedAt && unchecked((uint)now - time) < now - publishedAt;
}
