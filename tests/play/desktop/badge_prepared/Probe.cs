// Linked only into a private CPU process. Python owns the kill points.
using System;
using System.Collections.Generic;
using System.IO;
using System.Text.Json;
using System.Threading;

namespace Project;

internal static class Probe
{
    private static bool enabled;
    private static int cut, started, flushed;
    private static readonly List<string> moved = new();

    internal static void BeforeFlush()
    {
        if (enabled) Interlocked.Increment(ref started);
    }

    internal static void AfterFlush()
    {
        if (enabled) Interlocked.Increment(ref flushed);
    }

    private static void Stop(string phase)
    {
        Console.WriteLine(JsonSerializer.Serialize(new { phase, started, flushed, moved }));
        Console.Out.Flush();
        if (Console.ReadLine() != "go") throw new IOException("Controller lost.");
    }

    internal static void Moved(string path)
    {
        if (!enabled) return;
        moved.Add(Path.GetFileNameWithoutExtension(path));
        if (moved.Count == cut)
        {
            Stop("cut");
            throw new InvalidOperationException("Cut resumed.");
        }
    }

    private static void Main(string[] args)
    {
        var store = new BadgeAccount(args[0]);
        var initial = store.ReadReceipt();
        if (args[1] == "recover")
        {
            Console.WriteLine(JsonSerializer.Serialize(new[] { initial, store.ReadReceipt() }));
            return;
        }
        if (initial != new BadgeResult("unclaimed", "", 0, 0, false))
            throw new InvalidDataException("Unexpected initial receipt.");
        int prepare = int.Parse(args[1]), click = int.Parse(args[2]);
        cut = int.Parse(args[3]);
        enabled = true;
        Stop("opened");
        BadgeResult? answer = null;
        using (var draft = store.PrepareClaim(prepare) ?? throw new InvalidDataException("No draft."))
        {
            Stop("prepared");
            if (click != 0) answer = store.Claim(click, draft);
        }
        Console.WriteLine(JsonSerializer.Serialize(new { phase = "done", started, flushed, moved, answer }));
    }
}
