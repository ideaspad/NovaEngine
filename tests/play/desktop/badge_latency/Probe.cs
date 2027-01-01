// Linked only into the CPU harness, never into a game or player archive.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Threading;

namespace Project;

internal static class Probe
{
    private static int delay, fail, cut, started, flushed, active, peak;
    private static bool enabled;
    private static readonly List<string> published = new();

    internal static void BeforeFlush()
    {
        if (!enabled) return;
        int index = Interlocked.Increment(ref started);
        int count = Interlocked.Increment(ref active);
        lock (published) peak = Math.Max(peak, count);
        if (index == fail)
        {
            Interlocked.Decrement(ref active);
            throw new IOException("Interrupted temporary write.");
        }
        if (delay != 0) Thread.Sleep(delay);
    }

    internal static void AfterFlush()
    {
        if (!enabled) return;
        Interlocked.Decrement(ref active);
        Interlocked.Increment(ref flushed);
    }

    internal static void Moved(string path)
    {
        if (!enabled) return;
        published.Add(Path.GetFileNameWithoutExtension(path));
        if (published.Count == cut) Environment.Exit(71);
    }

    private static void Main(string[] args)
    {
        var account = new BadgeAccount(args[0]);
        if (args[1] == "recover")
        {
            Console.WriteLine(JsonSerializer.Serialize(new[] { account.ReadReceipt(), account.ReadReceipt() }));
            return;
        }
        int gems = int.Parse(args[1]);
        delay = int.Parse(args[2]);
        fail = int.Parse(args[3]);
        cut = int.Parse(args[4]);
        if (account.ReadReceipt().Status != "unclaimed") throw new InvalidDataException("Not an empty account.");
        enabled = true;
        long begin = Stopwatch.GetTimestamp();
        var answer = account.Claim(gems);
        double ms = Stopwatch.GetElapsedTime(begin).TotalMilliseconds;
        enabled = false;
        Console.WriteLine(JsonSerializer.Serialize(new { answer, ms, started, flushed, active, peak, published }));
    }
}
