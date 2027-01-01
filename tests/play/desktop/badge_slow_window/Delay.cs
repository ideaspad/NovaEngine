// Appended only to each staged BadgeAccount.cs. Use the QPC clock of FrameMeter.
internal static class BadgeDelay
{
    private static long armed, blocked, resumed, flushed, prepared, claim, adopted, moved, published;
    private static int arms, delays, moves, minimum;
    private static string? request, claimed, committed, file;
    private static long Now => System.Diagnostics.Stopwatch.GetTimestamp();

    internal static void Arm(string id, int rule)
    {
        if (Interlocked.Increment(ref arms) != 1) return;
        request = id;
        minimum = rule;
        AppDomain.CurrentDomain.ProcessExit += Save;
        armed = Now;
    }

    internal static void Wait(string temp)
    {
        if (Interlocked.Increment(ref delays) != 1) return;
        file = temp;
        blocked = Now;
        Thread.Sleep(3800);
        while ((Now - blocked) * 10 < 38 * System.Diagnostics.Stopwatch.Frequency)
            Thread.Sleep(1);
        resumed = Now;
    }

    internal static void Flushed() => flushed = Now;
    internal static void Prepared() => prepared = Now;

    internal static void Claim(string? id)
    {
        claim = Now;
        claimed = id;
    }

    internal static void Adopt(string temp)
    {
        if (temp == file) adopted = Now;
    }

    internal static void Move(string temp)
    {
        if (claim == 0) return;
        if (temp == file) moved = Now;
        ++moves;
    }

    internal static void Published(string id)
    {
        published = Now;
        committed = id;
    }

    // No file I/O by this observer during play. An absent exit record fails the audit.
    private static void Save(object? sender, EventArgs args)
    {
        using var process = System.Diagnostics.Process.GetCurrentProcess();
        using var stream = new FileStream(Path.Combine(Path.GetTempPath(), "badge-delay.json"),
            FileMode.CreateNew, FileAccess.Write, FileShare.None);
        JsonSerializer.Serialize(stream, new
        {
            schema = "nova.starfall.badge-delay.v1", pid = process.Id,
            startUtc = process.StartTime.ToUniversalTime(), frequency = System.Diagnostics.Stopwatch.Frequency,
            arms, delays, moves, minimum, request, claimed, committed, name = Path.GetFileName(file),
            armed, blocked, resumed, flushed, prepared, claim, adopted, moved, published
        });
    }
}
