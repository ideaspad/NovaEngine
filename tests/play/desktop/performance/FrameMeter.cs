#if NOVA_DETAILED_PROBE
#nullable enable
using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text.Json;

namespace Nova.Application;

// Diagnostic-only single-threaded player. All records stay in fixed storage
// until the window has closed. Read QPC immediately before the counters.
internal sealed class FrameMeter : IDisposable
{
    private const int Capacity = 32768, Fields = 10, Stages = 7;
    private static readonly string[] Labels = ["Main", "ProbeReady", "Install", "Verified", "Created",
        "Started", "Window", "Play"];
    private static readonly string[] Points = ["Start", "Update", "Submit", "Draw", "Surface", "Presented", "End"];
    private static readonly string[] Names = ["ThreadTicks", "ProcessTicks", "Cycles", "Allocated",
        "UiAllocated", "PauseTicks", "Gen0", "Gen1", "Gen2", "Qpc"];
    private readonly record struct Pointer(int FrameIndex, bool Down, int X, int Y);
    private readonly record struct Row(long Start, long Update, long Submit, long Draw, long Surface,
        long Presented, long End, ulong ClockNs, ulong ElapsedNs, ulong Frame, ulong Completion,
        ulong Device, ulong Epoch, int Attempts, uint Records, uint DrawCalls,
        long Allocated, long UiAllocated, long PauseTicks, long Gen0, long Gen1, long Gen2);
    private static FrameMeter current = null!;
    private readonly Row[] rows = new Row[Capacity];
    private readonly Pointer[] edges = new Pointer[Capacity];
    private readonly long[] samples = new long[Capacity * Stages * Fields];
    private readonly long[] startup = new long[Labels.Length * Fields];
    private readonly int thread = Environment.CurrentManagedThreadId;
    private int count, edgeCount, bootCount, attempts;
    private Receipt last;
    private ulong gameClock, elapsed;

    [DllImport("kernel32.dll")]
    private static extern bool GetThreadTimes(nint thread, out long creation, out long exit,
        out long kernel, out long user);
    [DllImport("kernel32.dll")]
    private static extern bool GetProcessTimes(nint process, out long creation, out long exit,
        out long kernel, out long user);
    [DllImport("kernel32.dll")]
    private static extern bool QueryThreadCycleTime(nint thread, out long cycles);

    private static void Read(Span<long> dst)
    {
        long stamp = Stopwatch.GetTimestamp();
        // Pseudo handles for this thread and this process only.
        if (!GetThreadTimes(-2, out _, out _, out long tk, out long tu) ||
            !GetProcessTimes(-1, out _, out _, out long pk, out long pu) ||
            !QueryThreadCycleTime(-2, out long cycles))
            throw new InvalidOperationException("diagnostic CPU counters unavailable");
        dst[0] = tk + tu;
        dst[1] = pk + pu;
        dst[2] = cycles;
        dst[3] = GC.GetTotalAllocatedBytes(true);
        dst[4] = GC.GetAllocatedBytesForCurrentThread();
        dst[5] = GC.GetTotalPauseDuration().Ticks;
        dst[6] = GC.CollectionCount(0);
        dst[7] = GC.CollectionCount(1);
        dst[8] = GC.CollectionCount(2);
        dst[9] = stamp;
    }

    internal static FrameMeter Open()
    {
        Span<long> first = stackalloc long[Fields];
        Read(first);
        current = new FrameMeter();
        first.CopyTo(current.startup);
        current.bootCount = 1;
        Boot("ProbeReady");
        return current;
    }

    internal static void Boot(string label)
    {
        int index = current.bootCount;
        if (label != Labels[index]) throw new InvalidOperationException("unexpected startup order");
        Read(current.startup.AsSpan(index * Fields, Fields));
        current.bootCount++;
    }

    private Span<long> Point(int slot) => samples.AsSpan((count * Stages + slot) * Fields, Fields);
    internal static void Start()
    {
        var m = current;
        if (m.count == Capacity || Environment.CurrentManagedThreadId != m.thread)
            throw new InvalidOperationException("diagnostic frame limit or thread mismatch");
        m.attempts = 0;
        Read(m.Point(0));
    }
    internal static void Input(bool down, int x, int y)
    {
        var m = current;
        if (m.edgeCount == Capacity) throw new InvalidOperationException("diagnostic edge limit");
        m.edges[m.edgeCount++] = new(m.count, down, x, y);
    }
    internal static void Update(ulong clock, ulong elapsedNs)
    {
        current.gameClock = clock;
        current.elapsed = elapsedNs;
        Read(current.Point(1));
    }
    internal static void Submit() => Read(current.Point(2));
    internal static void Draw(Receipt receipt)
    {
        Read(current.Point(3));
        current.last = receipt;
        current.attempts++;
    }
    internal static void SurfaceDone() => Read(current.Point(4));
    internal static void Presented() => Read(current.Point(5));

    private long Delta(int index) => Point(6)[index] - startup[(Labels.Length-1) * Fields + index];
    internal static void End(Receipt result)
    {
        var m = current;
        Read(m.Point(6));
        if (result != m.last || result.Submitted != 1 || result.Presented != 1 || result.Readback != 1)
            throw new InvalidOperationException("diagnostic native receipt mismatch");
        m.rows[m.count] = new(m.Point(0)[9], m.Point(1)[9], m.Point(2)[9], m.Point(3)[9],
            m.Point(4)[9], m.Point(5)[9], m.Point(6)[9], m.gameClock, m.elapsed, result.Frame,
            result.Completion, result.Device, result.Epoch, m.attempts, result.Records, result.DrawCalls,
            m.Delta(3), m.Delta(4), m.Delta(5), m.Delta(6), m.Delta(7), m.Delta(8));
        m.count++;
    }

    public void Dispose()
    {
        using var process = Process.GetCurrentProcess();
        long workingSet = process.PeakWorkingSet64, paged = process.PeakPagedMemorySize64;
        using var output = new FileStream(Path.Combine(Path.GetTempPath(), "frame-meter.json"),
            FileMode.CreateNew, FileAccess.Write, FileShare.None);
        JsonSerializer.Serialize(output, new
        {
            schema = "nova.diagnostic.frames.v2", pid = process.Id,
            startUtc = process.StartTime.ToUniversalTime(), frequency = Stopwatch.Frequency,
            peakWorkingSetBytes = workingSet, peakPagedBytes = paged, capacity = Capacity,
            startupStages = Labels.AsMemory(0, bootCount), startup = startup.AsMemory(0, bootCount * Fields),
            sampleStages = Points, sampleFields = Names,
            rows = rows.AsMemory(0, count), samples = samples.AsMemory(0, count * Stages * Fields),
            edges = edges.AsMemory(0, edgeCount)
        });
    }
}
#else
#nullable enable
using System;
using System.Diagnostics;
using System.IO;
using System.Text.Json;

namespace Nova.Application;

// Compiled only into the separate diagnostic player. Buffer fixed-size rows,
// then serialize after Play. Time base is the Windows QPC used by Stopwatch.
internal sealed class FrameMeter : IDisposable
{
    private readonly record struct Row(long Start, long Submit, long Draw, long Surface, long End,
        ulong Completion, long Allocated, long UiAllocated, long PauseTicks, int Gen0, int Gen1, int Gen2);
    private readonly Row[] rows = new Row[8192];
    private int count;
    private readonly int thread = Environment.CurrentManagedThreadId;
    private readonly long allocated = GC.GetTotalAllocatedBytes(true);
    private readonly long uiAllocated = GC.GetAllocatedBytesForCurrentThread();
    private readonly long pause = GC.GetTotalPauseDuration().Ticks;
    private readonly int[] collections = [GC.CollectionCount(0), GC.CollectionCount(1), GC.CollectionCount(2)];
    private static long start, submit, draw, surface;
    internal static void Start()
    {
        start = Stopwatch.GetTimestamp();
        submit = draw = surface = 0;
    }
    internal static void Submit() => submit = Stopwatch.GetTimestamp();
    internal static void Draw() => draw = Stopwatch.GetTimestamp();
    internal static void SurfaceDone() => surface = Stopwatch.GetTimestamp();
    internal void End(ulong completion)
    {
        if (count == rows.Length || Environment.CurrentManagedThreadId != thread)
            throw new InvalidOperationException("diagnostic frame limit or thread mismatch");
        rows[count++] = new(start, submit, draw, surface, Stopwatch.GetTimestamp(), completion,
            GC.GetTotalAllocatedBytes(true) - allocated, GC.GetAllocatedBytesForCurrentThread() - uiAllocated,
            GC.GetTotalPauseDuration().Ticks - pause, GC.CollectionCount(0) - collections[0],
            GC.CollectionCount(1) - collections[1], GC.CollectionCount(2) - collections[2]);
    }

    public void Dispose()
    {
        // Peak counters precede JSON serialization. Allocation and pause totals
        // cover the interval to the last completed frame, including frame waits.
        using var process = Process.GetCurrentProcess();
        long workingSet = process.PeakWorkingSet64, paged = process.PeakPagedMemorySize64;
        string path = Path.Combine(Path.GetTempPath(), "frame-meter.json");
        using var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None);
        JsonSerializer.Serialize(output, new
        {
            schema = "nova.diagnostic.frames.v1", pid = process.Id,
            startUtc = process.StartTime.ToUniversalTime(), frequency = Stopwatch.Frequency,
            peakWorkingSetBytes = workingSet, peakPagedBytes = paged,
            capacity = rows.Length, rows = rows.AsMemory(0, count)
        });
    }
}
#endif
