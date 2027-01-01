// Appended to the diagnostic copy only. No file access or serialization in a frame.
internal static class LaunchClock
{
    private static readonly long[] stamps = new long[18];
    private static int position;
    private static long begin;
    private static ulong completion;
    private static long Now => System.Diagnostics.Stopwatch.GetTimestamp();

    internal static void Open() => AppDomain.CurrentDomain.ProcessExit += Save;

    internal static void Begin()
    {
        if (position == 0) begin = Now;
    }

    internal static void Navigate()
    {
        if (position != 0) return;
        stamps[position++] = begin;
        Stamp(1);
    }

    // Reject missing, repeated or reordered anchors in the offline check.
    internal static void Stamp(int i)
    {
        if (position == 0 || position == stamps.Length) return;
        if (position != i) { position = -1; return; }
        stamps[position++] = Now;
    }

    internal static void Presented(ulong submitted)
    {
        if (position != 17) return;
        completion = submitted;
        Stamp(17);
    }

    private static void Save(object? sender, EventArgs args)
    {
        using var process = System.Diagnostics.Process.GetCurrentProcess();
        using var output = new FileStream(Path.Combine(Path.GetTempPath(), "launch-clock.json"),
            FileMode.CreateNew, FileAccess.Write, FileShare.None);
        System.Text.Json.JsonSerializer.Serialize(output, new
        {
            schema = "nova.starfall.launch-clock.v1", pid = process.Id,
            startUtc = process.StartTime.ToUniversalTime(), frequency = System.Diagnostics.Stopwatch.Frequency,
            position, stamps, completion
        });
    }
}
