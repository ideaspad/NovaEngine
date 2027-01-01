#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.CompilerServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Nova.Gameplay;
using Nova.Language;

namespace Live;

// The driver can vary timing, project state and presentation. Pointer events
// always come from the WndProc of this process's own visible window.
internal sealed record Options(string Art, string Compatibility, string ArtPin, ulong FirstGuid,
    string Directory, string? ContentPin, string? BuildId, string Out, string Title, int Width, int Height,
    int Divisor, int PhaseX, int PhaseY, string? Types, bool Passive = false, bool Separate = false);
internal sealed record Step(int Number, ulong Elapsed, bool Sample = false, string Op = "",
    int Value = 0, bool Reject = false, JsonElement? Discovery = null);
internal sealed record Batch(object View, uint[]? Payload = null);

internal sealed class Program(Options opt)
{
    private const uint Protocol = 0x4e470002;
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly byte[] pixels = new byte[checked(opt.Width * opt.Height * 4)];
    private readonly List<Edge> pending = [];
    private ulong clock, lastTicket;
    private bool held;

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame NewFrame(Session session, ulong now, ulong elapsed,
                                            ReadOnlySpan<uint> input, Span<uint> commands);

    private void Pump(Surface window)
    {
        pending.AddRange(window.Pump());
        if (window.Closed || pending.Count > 64)
            throw new InvalidOperationException(window.StopReason ?? "input interrupted");
    }

    private object? Render(Surface window, Step step, Scenario game, bool recording)
    {
        Pump(window);
        if (!window.Ready) throw new InvalidOperationException("lost focus");
        var edges = pending.ToArray();
        pending.Clear();
        Span<uint> input = stackalloc uint[9 + edges.Length * 4];
        input.Clear();
        input[0] = Protocol;
        input[1] = (uint)opt.Width;
        input[2] = (uint)opt.Height;
        input[4] = (uint)edges.Length;
        for (var i = 0; i < edges.Length; i++)
        {
            var edge = edges[i];
            if (!edge.HasPosition || edge.Injected || edge.Code != 1 ||
                edge.Kind != (held ? EdgeKind.Uncapture : EdgeKind.Capture))
                throw new InvalidOperationException("unexpected mouse edge");
            held = !held;
            input[9 + 4*i] = (uint)edge.Kind | 256u;
            input[10 + 4*i] = edge.Code;
            input[11 + 4*i] = unchecked((uint)edge.X);
            input[12 + 4*i] = unchecked((uint)edge.Y);
        }
        input[7] = held ? 2u : 0u;
        Span<uint> commands = stackalloc uint[3 + 10 * GameFrame.MaxSprites];
        commands.Clear();
        commands[0] = Protocol;
        clock = checked(clock + step.Elapsed);
        var frame = NewFrame(default, clock, step.Elapsed, input, commands);
        Batch batch = game.Render(ref frame, step, edges);
        ReadOnlySpan<uint> rows = batch.Payload != null ? batch.Payload : commands.Slice(3, frame.SpriteCount * 10);
        if (batch.Payload != null && frame.SpriteCount != 0) throw new InvalidDataException("duplicate row source");
        // Explicitly reject at the producer boundary, before submitting to
        // Direct. Never issue a success ticket or replace the previous pixels.
        bool withhold = step.Op == "withhold";
        if (withhold && (step.Reject || !window.Separate)) throw new InvalidOperationException("invalid isolation");
        Receipt receipt = default;
        if (!step.Reject)
        {
            receipt = window.Draw(rows, pixels, withhold);
            if (receipt.Submitted != 1 || receipt.Presented != 1 || receipt.Readback != 1 ||
                receipt.Completion <= lastTicket || receipt.Records * 10 != rows.Length)
                throw new InvalidDataException("invalid display receipt");
            lastTicket = receipt.Completion;
        }
        else if (lastTicket == 0) throw new InvalidDataException("need a previous presentation");
        object confirmation = game.After(receipt, rows);
        if (!recording) return null;
        string? filename = null, sha256 = null;
        if (step.Sample && !step.Reject)
        {
            filename = step.Number.ToString("D4") + ".rgba";
            using var output = new FileStream(Path.Combine(opt.Out, filename), FileMode.CreateNew);
            output.Write(pixels);
            sha256 = Convert.ToHexStringLower(SHA256.HashData(pixels));
        }
        return new { ok = true, step.Number, step.Elapsed, step.Sample, step.Op, step.Value, step.Reject,
                     clock, edges, held, receipt, lastTicket, clientUpdated = !step.Reject && !withhold, batch.View, confirmation, filename, sha256, rows = rows.ToArray() };
    }

    private static bool ManualExit(Surface window, InvalidOperationException error)
    {
        // A held pointer can lose capture before the focus messages arrive.
        // Accept only the explicit stop reported by Pump or ValidateWindow.
        if (window.StopReason is not ("Escape" or "WM_CLOSE" or "WM_KILLFOCUS" or "deactivated"
            or "lost foreground" or "minimized" or "hidden or minimized" or "WM_CANCELMODE"
            or "WM_CAPTURECHANGED" or "lost mouse capture")) return false;
        return error.InnerException == null &&
            (error.Message == window.StopReason || error.Message == $"Window stopped ({window.StopReason}).");
    }

    private void Run(Action<object> emit, int? play)
    {
        if (play == 0 && opt.Passive) throw new InvalidDataException("manual play requires foreground");
        using var game = new Scenario(opt);
        using var window = new Surface(opt.Width, opt.Height, opt.Title, opt.Art, opt.Compatibility, opt.ArtPin,
                                       opt.FirstGuid, opt.Divisor, opt.PhaseX, opt.PhaseY, opt.Passive, opt.Separate);
        emit(new { ok = true, hwnd = window.Handle.ToInt64(), pid = Environment.ProcessId,
                   width = window.ClientWidth, height = window.ClientHeight, logicalWidth = opt.Width,
                   logicalHeight = opt.Height, window.Divisor, window.PhaseX, window.PhaseY, window.Scaled, window.Passive, window.Separate });
        int sequence = 0;
        if (play.HasValue)
        {
            var watch = Stopwatch.StartNew();
            long previous = 0;
            try
            {
                while (play == 0 || sequence < play)
                {
                    Pump(window);
                    if (!window.Ready) { Thread.Sleep(2); continue; }
                    long now = watch.Elapsed.Ticks;
                    if (sequence > 0 && now - previous < TimeSpan.TicksPerSecond / 120)
                    {
                        Thread.Sleep(1);
                        continue;
                    }
                    // The two games apply their own limits (150 ms and 125 ms).
                    ulong ns = previous == 0 ? 0 : (ulong)Math.Min(150_000_000, (now - previous) * 100);
                    previous = now;
                    Render(window, new Step(++sequence, ns), game, false);
                }
            }
            catch (InvalidOperationException error) when (play == 0 && ManualExit(window, error)) { }
            emit(new { ok = true, frames = sequence, lastTicket, window.StopReason });
            return;
        }
        for (;;)
        {
            var deadline = Stopwatch.StartNew();
            var request = Task.Run(Console.ReadLine);
            while (!request.IsCompleted)
            {
                Pump(window);
                if (deadline.Elapsed.TotalSeconds > 180) throw new TimeoutException("input stream inactive");
                Thread.Sleep(2);
            }
            string line = request.GetAwaiter().GetResult() ?? throw new EndOfStreamException();
            if (line == "stop")
            {
                Pump(window);
                if (held || pending.Count != 0) throw new InvalidDataException("unconsumed input");
                break;
            }
            Step step = JsonSerializer.Deserialize<Step>(line, Json) ?? throw new InvalidDataException("missing step");
            if (step.Number != ++sequence || step.Elapsed > 500_000_000)
                throw new InvalidDataException("invalid step");
            emit(Render(window, step, game, true)!);
        }
    }

    private static int Main(string[] args)
    {
        bool bundled = args.Length == 0 || (args.Length == 1 && args[0] == "--check-play");
        if (bundled)
        {
            // A double click can have a completely unrelated working directory.
            Directory.SetCurrentDirectory(AppContext.BaseDirectory);
            args = args.Length == 0 ? ["play.json", "--play"] : ["play.json", "--play", "120"];
        }
        if (!bundled) Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        var log = Console.Out;
        Console.SetOut(Console.Error);
        void Reply(object item) { log.WriteLine(JsonSerializer.Serialize(item, Json)); log.Flush(); }
        try
        {
            var input = JsonSerializer.Deserialize<Options>(File.ReadAllBytes(args[0]), Json)
                ?? throw new InvalidDataException("expected configuration");
            int? play = args.Length == 1 ? null : args[1] == "--play" ? args.Length == 2 ? 0
                : int.Parse(args[2]) : throw new ArgumentException("expected --play [limit]");
            if (play < 0) throw new ArgumentOutOfRangeException(nameof(play));
            if (bundled && play > 0) input = input with { Passive = true };
            new Program(input).Run(Reply, play);
            Reply(new { ok = true, closed = true });
            return 0;
        }
        catch (Exception error)
        {
            Reply(new { ok = false, reason = error.ToString() });
            return 2;
        }
    }
}
