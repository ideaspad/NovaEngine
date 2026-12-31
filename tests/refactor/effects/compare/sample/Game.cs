using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Text.Json.Serialization;
using Nova.Composition;
using Nova.Effects;
using Nova.Ui;
using static Host;

internal sealed class Game
{
    private readonly Workload workload;
    private readonly string panel, mode, variant, output;
    private readonly UiBinding[] bindings;
    private readonly ImageSlot[] images;
    private readonly UiStyle theme = new(0xffffffff, "Microsoft YaHei UI", 24, 400);
    private readonly UiAction[] actions = [UiAction.Invoke("claim", 1, _ => throw new InvalidOperationException())];
    private readonly List<object> pictures = [];
    private readonly List<object> queries = [];
    private ulong sequence;
    private Receipt last;

    private static void Check(bool ok, string detail)
    {
        if (!ok) throw new InvalidDataException(detail);
    }

    private Game(Workload workload, string mode, string variant, string output)
    {
        this.workload = workload;
        this.mode = mode;
        this.variant = variant;
        this.output = output;
        var graph = workload.Graph;
        panel = graph.Identities.ResolveKey("game:shop/panel", "", "");
        string scene = graph.Identities.ResolveKey("game:shop/main", "", "");
        FloatSlot Opacity(string side) => new(scene, [side, "4"], "9", "11", "opacity", "d100000000000001", "2");
        ImageSlot Blade(ulong payload, int index)
        {
            string path = $"/children/{index}/children/0/image";
            var image = graph.Assets[panel].GetProperty("children")[index].GetProperty("children")[0].GetProperty("image");
            return new ImageSlot(payload, Convert.ToUInt64(graph.Targets[(panel, path)], 16),
                                 ulong.Parse(image.GetProperty("localId").GetString()!, CultureInfo.InvariantCulture));
        }
        images = [Blade(161, 0), Blade(171, 1)];
        bindings = [
            new(16, Local: new UiStyle(0x183453ff), Clip: true),
            new(161, Opacity: Opacity("16"), Payload: 161),
            new(162, Clip: true), new(163, Payload: 163),
            new(164, Local: new UiStyle(0xffc434ff)),
            new(17, Local: new UiStyle(0x203048ff), Clip: true),
            new(171, Opacity: Opacity("17"), Payload: 171),
            new(172, Clip: true), new(173, Payload: 173),
            new(174, Local: new UiStyle(0xffc434ff))
        ];
    }

    private PaintFrame Compose(UiSession ui, EffectSnapshot left, EffectSnapshot right)
    {
        ++sequence;
        var frame = new UiFrame(41, sequence, sequence, 1, Width, Height, Theme: theme);
        var layout = ui.Prepare(workload.Graph, panel, frame, bindings, actions);
        return Composer.Build(layout, Width, Height, images,
            [new(163, workload.Plan, left), new(173, workload.Plan, right)]);
    }

    private void Capture(UiSession ui, PaintFrame frame, byte[]? pixels, StepInput input, EffectSnapshot left,
                         EffectSnapshot right, ulong phase, ulong fxQuads, ulong fxPixels)
    {
        var shown = ui.Shown!;
        string name = phase.ToString(CultureInfo.InvariantCulture);
        string? file = pixels == null ? null : name + ".rgba";
        var state = new {
            name, file, shown.Version, shown.Submission, published = true, receipt = last,
            right.Report, states = right.States.ToArray(), particles = right.Particles.ToArray(),
            leftLive = left.Report.Live, leftReport = left.Report, leftStates = left.States.ToArray(),
            leftParticles = left.Particles.ToArray(), phase, input.EventId, input.DeltaUs, fxQuads, fxPixels
        };
        if (file == null)
        {
            pictures.Add(state);
            return;
        }
        using var target = new FileStream(Path.Combine(output, file), FileMode.CreateNew, FileAccess.Write);
        target.Write(pixels);
        object Probe(int x, int y, uint row)
        {
            var hit = ui.HitTest(x, y);
            Check(hit.Row == row && hit.Input == UiInput.Receive && hit.Action == 1, "Card hit mismatch");
            return new { x, y, hit.Input, hit.Row, hit.Action };
        }
        pictures.Add(new {
            state.name, state.file, state.Version, state.Submission, state.published, state.receipt,
            state.Report, state.states, state.particles, state.leftLive, state.leftReport, state.leftStates,
            state.leftParticles, phase, input.EventId, input.DeltaUs, fxQuads, fxPixels,
            shown.Rows, frame.Quads, frame.Glyphs, particleDraws = frame.Particles,
            hits = new[] { Probe(704, 262, 5), Probe(224, 262, 0) }
        });
    }

    private sealed class Run
    {
        internal ulong Start, End, Frames, Stamps;
        internal uint StepCalls, ReadCalls;
        internal object? Before, After;
    }

    private void RecordQueries(Run run, RawLog log, ReadOnlySpan<Stamp> results, ulong pollQpc)
    {
        run.Stamps += (ulong)results.Length;
        if (mode == "cost") log.Queries(results, pollQpc);
        else foreach (var q in results) queries.Add(new { stamp = q, pollQpc });
    }

    private void Step(Host host, UiSession ui, Players left, Players right, Run run, RawLog log)
    {
        ulong beginQpc = Qpc();
        ulong tick = ++run.Frames;
        bool fine = mode == "fine";
        ulong phase = fine ? tick - 1 : (tick - 1) % 5;
        StepInput input = workload.Next(tick, fine);
        var idle = left.Step(input with { EventId = 0 });
        var report = right.Step(input);
        ulong stepQpc = Qpc();
        var a = left.Read(idle);
        var b = right.Read(report);
        ulong readQpc = Qpc();
        var paint = Compose(ui, a, b);
        ulong composeQpc = Qpc();
        ulong fxQuads = 0, fxPixels = 0;
        foreach (ref readonly var q in paint.Commands)
        {
            if (q.Row != 8) continue;
            ++fxQuads;
            fxPixels += (ulong)q.Width * (ulong)q.Height;
        }
        last = host.Draw(paint.Commands, out var drawBeginQpc, out var drawQpc);
        var completed = host.Poll(false, out var pollQpc);
        Check(paint.Present(ui, sequence, last.Presented == 1) == UiStatus.Ok, "Presentation mismatch");
        ulong endQpc = Qpc();
        Check(last.Frame == sequence && idle.Live == 0 && report.Tick == tick, "Workload drift");
        RecordQueries(run, log, completed, pollQpc);
        if (mode == "cost")
        {
            var s = b.States.Span[0];
            log.Frame([
                tick, phase, report.ClockUs, input.EventId, report.Duplicate ? 1UL : 0UL,
                s.Requested, s.Accepted, s.Dropped, report.Live, idle.Live, fxQuads, fxPixels,
                last.Records, last.DrawCalls, last.Frame, last.Device, last.Epoch, last.Mount, last.Completion,
                last.Submitted, last.Presented, last.Readback, last.Status, beginQpc, stepQpc, readQpc, composeQpc,
                drawBeginQpc, drawQpc, pollQpc, endQpc, (ulong)GC.GetAllocatedBytesForCurrentThread(),
                (ulong)GC.CollectionCount(0), (ulong)GC.CollectionCount(1), (ulong)GC.CollectionCount(2)
            ]);
        }
        else Capture(ui, paint, host.Pixels, input, a, b, phase, fxQuads, fxPixels);
    }

    private static object ProcessStats()
    {
        using var p = Process.GetCurrentProcess();
        return new {
            qpc = Qpc(), workingSet = p.WorkingSet64, peakWorkingSet = p.PeakWorkingSet64,
            privateBytes = p.PrivateMemorySize64, handles = p.HandleCount, cpuTicks = p.TotalProcessorTime.Ticks,
            managedBytes = GC.GetTotalMemory(false), heapSize = GC.GetGCMemoryInfo().HeapSizeBytes,
            allocated = GC.GetTotalAllocatedBytes(precise: true),
            gc0 = GC.CollectionCount(0), gc1 = GC.CollectionCount(1), gc2 = GC.CollectionCount(2)
        };
    }

    private Run Execute(Host host, UiSession ui, uint seconds, bool warming)
    {
        // Restart both event streams for the measured phase. Display submissions
        // remain monotonic across the warmup boundary.
        using var left = Players.Open(variant, workload.Plan, warming ? 116UL : 16UL);
        using var right = Players.Open(variant, workload.Plan, warming ? 117UL : 17UL);
        using var log = new RawLog(mode == "cost" && !warming ? output : null);
        var run = new Run();
        int cycle = mode == "fine" ? 501 : 5;
        if (!warming) run.Before = ProcessStats();
        run.Start = Qpc();
        ulong deadline = checked(run.Start + seconds * (ulong)Stopwatch.Frequency);
        do
        {
            for (int i = 0; i < cycle; ++i)
                Step(host, ui, left, right, run, log);
            run.End = Qpc();
        } while (run.End < deadline);
        var pending = host.Poll(true, out ulong finish);
        RecordQueries(run, log, pending, finish);
        if (!warming) run.After = ProcessStats();
        run.StepCalls = checked(left.StepCalls + right.StepCalls);
        run.ReadCalls = checked(left.ReadCalls + right.ReadCalls);
        Check(run.StepCalls == 2 * run.Frames && run.ReadCalls == 2 * run.Frames, "Unexpected batch call count");
        return run;
    }

    public static void Main(string[] args)
    {
        ulong begin = Qpc();
        Check(args.Length == 24, "Expected twelve option/value pairs");
        var options = args.Chunk(2).ToDictionary(pair => pair[0], pair => pair[1], StringComparer.Ordinal);
        string mode = options["--mode"], variant = options["--variant"];
        string buildId = options["--build-id"], contentRevision = options["--revision"];
        string output = Path.GetFullPath(options["--out"]);
        uint warmup = uint.Parse(options["--warmup"], CultureInfo.InvariantCulture);
        uint duration = uint.Parse(options["--seconds"], CultureInfo.InvariantCulture);
        Check(options["--timed"] is "0" or "1", "Unknown Direct target");
        bool timed = options["--timed"] == "1";
        Check(variant is "A" or "B" && mode is "cost" or "quality" or "bad" or "fine", "Unknown profile");
        Check(mode != "bad" || variant == "B", "Reduction is a candidate-only test");
        Check(mode == "cost" ? warmup > 0 && duration > 0 : warmup == 0 && duration == 0, "Invalid duration");
        Check(!Path.Exists(output), "Output must be new");
        var workload = Workload.Load(options["--input"], buildId, contentRevision, mode == "bad");
        var game = new Game(workload, mode, variant, output);
        Directory.CreateDirectory(output);
        var host = new Host(options["--content"], options["--compatibility"], options["--delivery"],
                            mode is "quality" or "bad");
        Run setup = new(), sample;
        using (host)
        using (var ui = new UiSession())
        {
            if (warmup > 0) setup = game.Execute(host, ui, warmup, true);
            sample = game.Execute(host, ui, duration, false);
        }
        Check(host.Closed, "GPU host cleanup failed");
        var final = ProcessStats();
        ulong end = Qpc();
        var json = new JsonSerializerOptions {
            IncludeFields = true, PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
            Converters = { new JsonStringEnumConverter() }
        };
        var evidence = new {
            version = 1, processId = Environment.ProcessId, mode, variant, timed, warmup, duration,
            buildId, contentRevision, host.Closed, width = Width, height = Height, game.last.Vendor, game.last.Adapter,
            frequency = Stopwatch.Frequency, begin, warmupStart = setup.Start, warmupEnd = setup.End,
            warmupFrames = setup.Frames, warmupStamps = setup.Stamps,
            warmupStepCalls = setup.StepCalls, warmupReadCalls = setup.ReadCalls,
            sampleStart = sample.Start, sampleEnd = sample.End, end, sample.Before, sample.After, final,
            sample.StepCalls, sample.ReadCalls, RawLog.Fields, RawLog.StampFields,
            frames = mode == "cost" ? (object)sample.Frames : game.pictures, sample.Stamps, game.queries
        };
        using (var file = new FileStream(Path.Combine(output, "evidence.json"), FileMode.CreateNew, FileAccess.Write))
            JsonSerializer.Serialize(file, evidence, json);
        Console.WriteLine(JsonSerializer.Serialize(new { mode, variant, timed, host.Closed, sample.Frames }, json));
    }
}
