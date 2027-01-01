using System;
using System.Diagnostics;
using System.IO;
using System.Runtime;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;
using System.Security.Cryptography;
using System.Text.Json;
using Nova.Application;
using Nova.Authoring;
using Nova.Gameplay;
using Nova.Language;

// A direct, CPU-only call into the supplied application. No boot selection,
// update confirmation, native graphics host, or player directory is involved.
internal sealed class ApplicationProbe
{
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong elapsed,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    private readonly uint[] input = [0x4e470002, 960, 540, 0, 0, 0, 0, 0, 0, 0, 1, 480, 490];
    private readonly uint[] words = new uint[3 + 10 * GameFrame.MaxSprites];
    private ulong now, submission;

    private readonly record struct Sample(long ElapsedNs, long JitNs, long Methods, long Bytes);
    private Sample Tick(IApplication game, ulong elapsed, EdgeKind? edge = null)
    {
        input[4] = edge.HasValue ? 1u : 0u;
        input[7] = edge == EdgeKind.Capture ? 2u : 0u;
        input[9] = 256 + (uint)edge.GetValueOrDefault();
        words[0] = input[0];
        words[1] = words[2] = 0;
        now += elapsed;
        var frame = Borrow(default, now, elapsed, input.AsSpan(0, edge.HasValue ? 13 : 9), words);
        long methods = JitInfo.GetCompiledMethodCount(true);
        long bytes = GC.GetAllocatedBytesForCurrentThread();
        var jit = JitInfo.GetCompilationTime(true);
        long start = Stopwatch.GetTimestamp();
        game.Update(ref frame);
        long end = Stopwatch.GetTimestamp();
        var result = new Sample(Stopwatch.GetElapsedTime(start, end).Ticks * 100,
            (JitInfo.GetCompilationTime(true) - jit).Ticks * 100,
            JitInfo.GetCompiledMethodCount(true) - methods, GC.GetAllocatedBytesForCurrentThread() - bytes);
        game.Presented(++submission);
        return result;
    }

    private bool Has(uint tag, uint texture)
    {
        for (int i = 3; i < 3 + words[2] * 10; i += 10)
            if (words[i + 7] == tag && words[i + 8] == texture) return true;
        return false;
    }

    private string Commands() => Convert.ToHexStringLower(SHA256.HashData(
        MemoryMarshal.AsBytes(words.AsSpan(0, checked(3 + (int)words[2] * 10)))));

    private static void Main(string[] args)
    {
        // Optional hybrid-CPU control for this diagnostic process alone.
        // Leave unpinned for the normal, OS-scheduled comparison.
        bool blocked = args.Length == 4 && args[3] == "blocked";
        if (args.Length == 4 && !blocked)
        {
            if (!OperatingSystem.IsWindows()) throw new PlatformNotSupportedException();
            using var process = Process.GetCurrentProcess();
            int cpu = int.Parse(args[3]);
            nint mask = (nint)1 << cpu;
            if (cpu < 0 || cpu >= IntPtr.Size * 8 || (process.ProcessorAffinity & mask) == 0)
                throw new ArgumentOutOfRangeException(nameof(cpu));
            process.ProcessorAffinity = mask;
            if (process.ProcessorAffinity != mask) throw new InvalidOperationException("Affinity mismatch.");
        }
        var config = JsonSerializer.Deserialize<JsonElement>(File.ReadAllBytes(Path.Combine(args[0], "application.json")));
        string Field(string key) => config.GetProperty(key).GetString()!;
        if (Field("profile") is not ("pack" or "preview") || Field("project") != "starfall")
            throw new InvalidDataException("Expected Starfall application.");
        var info = new StartInfo(Path.Combine(args[0], Field("content")), config.GetProperty("contentPin").GetString(),
                                 config.GetProperty("buildId").GetString(), args[2]);
        var probe = new ApplicationProbe();
        long begin = Stopwatch.GetTimestamp();
        var business = AssemblyLoadContext.Default.LoadFromAssemblyPath(args[1]);
        using var game = (IApplication)Activator.CreateInstance(business.GetType("Project.Game", true)!)!;
        long created = Stopwatch.GetTimestamp();
        game.Start(info);
        var first = probe.Tick(game, 0);
        long shown = Stopwatch.GetTimestamp();
        if (!probe.Has(3101, 8)) throw new InvalidDataException("Missing hangar.");
        Console.WriteLine("ready");
        var press = probe.Tick(game, 12_445_000, EdgeKind.Capture);
        if (blocked)
        {
            // In a private copy, make the source unreadable after the hangar
            // was drawn. A prepared method must not bypass the live check.
            string source = Field("profile") == "pack" ? "startup.pack" : "nova.project.json";
            using (File.Open(Path.Combine(info.Content, source), FileMode.Open, FileAccess.Read, FileShare.None))
                probe.Tick(game, 2_635_700, EdgeKind.Uncapture);
            if (!probe.Has(3101, 8) || probe.Has(2000, 1))
                throw new InvalidDataException("A stale hangar was allowed to launch.");
            probe.Tick(game, 12_445_000, EdgeKind.Capture);
        }
        var launch = probe.Tick(game, 2_635_700, EdgeKind.Uncapture);
        if (probe.words[2] != 55 || !probe.Has(2000, 1) || probe.Has(3101, 8))
            throw new InvalidDataException("Missing first flight.");
        string flight = probe.Commands();
        var next = probe.Tick(game, 358_140_400);
        string delayed = probe.Commands();

        // Estimate repeat preparation separately, after the measurements.
        // This is not subtracted from the launch sample.
        long bytes = GC.GetAllocatedBytesForCurrentThread();
        long read = Stopwatch.GetTimestamp();
        _ = ProjectScene.Prepare(info.Content, "starfall:hangar", info.ContentPin, info.BuildId);
        var readNs = Stopwatch.GetElapsedTime(read).Ticks * 100;
        var readBytes = GC.GetAllocatedBytesForCurrentThread() - bytes;
        Console.WriteLine(JsonSerializer.Serialize(new {
            createNs = Stopwatch.GetElapsedTime(begin, created).Ticks * 100,
            firstShownNs = Stopwatch.GetElapsedTime(begin, shown).Ticks * 100,
            first, press, launch, next, flight, delayed, readNs, readBytes, blocked
        }));
    }
}
