#nullable enable
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Nova.Gameplay;
using Nova.Language;

namespace Nova.Application;

// A synchronous update can finish much later than its simulation tick. A new
// visual cue has not been visible for any of that time. Never charge it twice.
internal sealed class PresentationClock
{
    private long? shown;
    private ulong interval;
    internal ulong Read() => interval;
    internal void Mark(long timestamp) => shown = timestamp;

    internal void Begin(long timestamp, ulong elapsed)
    {
        interval = shown is long previous
            ? Math.Min(elapsed, checked((ulong)(timestamp - previous) * 100))
            : 0;
    }
}

internal sealed class FrameLoop(Surface window, IApplication game, BusinessBoot boot, PresentationClock timing)
{
    // The installed language bridge owns this type and its packed input ABI.
    // Keep construction on the producer side, private to this paired SDK build.
    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong elapsed,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    private const uint Protocol = 0x4e470002;
    private const int InputLimit = 64;
    private readonly byte[] pixels = new byte[checked(window.Width * window.Height * 4)];
    private readonly List<Edge> pending = new(InputLimit);
    private readonly uint[] commands = new uint[3 + GameFrame.MaxSprites * 10];
    private int words;
    private ulong cancelCount, clock;
    private bool held;
    internal ulong Frames { get; private set; }

    private bool Pump()
    {
        boot.CheckDiagnostic();
        var edges = window.Pump();
        if (window.Closed)
        {
            if (window.StopReason is "Escape" or "WM_CLOSE" or "WM_DESTROY" or "WM_QUIT") return false;
            throw new InvalidOperationException(window.StopReason ?? "window_stopped");
        }
        if (window.CancelCount != cancelCount)
        {
            cancelCount = window.CancelCount;
            pending.Clear();
            held = false;
            game.CancelInput();
        }
        if (pending.Count + edges.Length > InputLimit) throw new InvalidDataException("input_overflow");
        pending.AddRange(edges);
        return true;
    }

    // Once the game has accepted an input, only its draw commands can be retried.
    // Never run the same tick or submit a second business request after occlusion.
    private Receipt Submit()
    {
        do
        {
            if (window.Ready)
            {
                var result = window.Draw(commands.AsSpan(3, words), pixels);
                if (result.Presented == 1) return result;
            }
            Thread.Sleep(8);
        }
        while (Pump());
        return default;
    }

    private Receipt Render(ulong elapsed, Stopwatch? realtime = null)
    {
        Span<uint> input = stackalloc uint[9 + InputLimit * 4];
        input[..9].Clear();
        input[0] = Protocol;
        input[1] = (uint)window.Width;
        input[2] = (uint)window.Height;
        input[4] = (uint)pending.Count;
        int at = 9;
        foreach (var edge in pending)
        {
            if (!edge.HasPosition || edge.Injected || edge.Code != 1 ||
                edge.Kind != (held ? EdgeKind.Uncapture : EdgeKind.Capture))
                throw new InvalidDataException("unexpected_pointer_edge");
            held = !held;
            input[at++] = (uint)edge.Kind | 256u;
            input[at++] = edge.Code;
            input[at++] = unchecked((uint)edge.X);
            input[at++] = unchecked((uint)edge.Y);
        }
        pending.Clear();
        input[7] = held ? 2u : 0u;
        commands[0] = Protocol;
        commands[1] = commands[2] = 0;
        clock = checked(clock + elapsed);
        var frame = Borrow(default, clock, elapsed, input[..at], commands);
        game.Update(ref frame);
        words = checked(frame.SpriteCount * 10);
        var receipt = Submit();
        if (receipt.Presented != 1) return default;
        if (realtime != null) timing.Mark(realtime.Elapsed.Ticks);
        game.Presented(receipt.Completion);
        if (++Frames == 1)
        {
            if (realtime == null) boot.Confirm(receipt.Completion);
            else boot.ConfirmRealtime(receipt.Completion);
        }
        return receipt;
    }

    internal void Play()
    {
        var watch = Stopwatch.StartNew();
        long last = 0;
        while (Pump())
        {
            if (!window.Ready) { Thread.Sleep(8); continue; }
            long now = watch.Elapsed.Ticks;
            if (Frames != 0 && now - last < TimeSpan.TicksPerSecond / 120)
            {
                Thread.Sleep(1);
                continue;
            }
#if !NOVA_PACK_ONLY
            Refresh();
#endif
            ulong elapsed = window.FrameElapsed((ulong)Math.Min(500_000_000, (now - last) * 100));
            timing.Begin(now, elapsed);
            last = now;
            if (Render(elapsed, watch).Presented != 1) return;
        }
    }

#if !NOVA_PACK_ONLY
    private sealed record Request(string Op, ulong Number = 0, ulong Elapsed = 0,
        bool Sample = false, bool DropReadback = false, bool Disconnect = false, long Seq = 0,
        string? Session = null);

    private int refresh;
    private string? reloadError;
    private int changedImages;

    private bool Refresh()
    {
        changedImages = 0;
        reloadError = null;
        if (window.RefreshCount == refresh) return false;
        refresh = window.RefreshCount;
        bool published = false, fatal = false;
        try
        {
            game.Reload(() =>
            {
                if (published) throw new InvalidOperationException("duplicate_publish");
                try { changedImages = window.ReloadImages(); }
                catch (InvalidOperationException) { fatal = true; throw; }
                published = true;
            });
            if (!published) throw new InvalidOperationException("missing_publish");
        }
        catch (Exception error) when (!published && !fatal && error is not OutOfMemoryException)
        {
            reloadError = error.Message.Length <= 512 ? error.Message : error.Message[..512];
        }
        window.ReportReload(reloadError);
        return reloadError == null;
    }

    private (ulong, ulong, ulong, byte[]) Redraw()
    {
        var receipt = window.Draw(commands.AsSpan(3, words), pixels);
        if (receipt.Presented != 1) throw new InvalidOperationException("no_current_display");
        return (receipt.Device, receipt.Epoch, receipt.Completion, pixels);
    }

    private static string NextLine(StreamReader reader)
    {
        var text = new StringBuilder(128);
        while (text.Length < 4096)
        {
            int value = reader.Read();
            if (value == -1) throw new EndOfStreamException();
            if (value == '\n') return text.ToString().TrimEnd('\r');
            text.Append((char)value);
        }
        throw new InvalidDataException("request_limit");
    }

    // Waiting for a command never blocks WndProc. The side channel controls
    // observation and frame timing only. All gameplay input arrives at the HWND.
    internal void Record(Config app, CaptureOptions options, string saveRoot)
    {
        string revision = app.ProjectDigest();
        if (options.Discovery is { } source)
            BusinessFormat.Require(source.SdkId == app.SdkId && source.BuildId == boot.ManifestSha256
                && source.ContentRevision == revision && BusinessFormat.Digest(source.SourceRevision), "stale_discovery");
        string session = Guid.NewGuid().ToString("N");
        long mount = 1;
        ApplicationHistory History() => new(session, boot.ManifestSha256, revision,
            boot.ModuleSha256, Path.Combine(options.Out, session), window.Width, window.Height,
            Redraw, mountGeneration: mount, control: options.Control);
        var history = History();
        ApplicationHistory? previous = null;
        string? previousSession = null;
        var host = new
        {
            kind = "managed", presentation = "device", assembly = BusinessFormat.Host,
            sha256 = BusinessFormat.Hash(File.ReadAllBytes(typeof(FrameLoop).Assembly.Location)),
            boot.ModuleSha256, boot.ManifestSha256, boot.BaselineSha256, imagePins = window.ImagePins
        };
        Launcher.Send(new
        {
            ok = true, pid = Environment.ProcessId, hwnd = window.Handle.ToInt64(),
            width = window.ClientWidth, height = window.ClientHeight, logicalWidth = window.Width,
            logicalHeight = window.Height, window.Divisor, window.PhaseX, window.PhaseY, window.Passive,
            window.Scaled, window.Separate, host, session, history.Identity, options.Discovery,
            saveRoot, boot.Application, boot.Profile, boot.Version, boot.Recovery
        });

        using var stream = new StreamReader(Console.OpenStandardInput(), new UTF8Encoding(false, true), false);
        long budget = 512L << 20;
        for (int attempt = 0; attempt < 32768; ++attempt)
        {
            var timeout = Stopwatch.StartNew();
            var request = Task.Run(() => NextLine(stream));
            while (!request.IsCompleted)
            {
                if (!Pump()) return;
                if (timeout.Elapsed.TotalMinutes > 3) throw new TimeoutException("idle_session");
                Thread.Sleep(1);
            }
            string line = request.GetAwaiter().GetResult();
            if (!Pump() || line == "stop") return;
            var step = JsonSerializer.Deserialize<Request>(line, Config.Json)
                ?? throw new InvalidDataException("missing_request");
            if (step.Op is "query" or "capture")
            {
                if (step.Seq <= 0 || step.Number != 0) throw new InvalidDataException("invalid_query");
                // Sequence numbers are session-local. A remount cannot redirect an
                // old query or turn a stale capture into a redraw of a newer game.
                if (step.Session != session)
                {
                    if (previous != null && step.Session == previousSession && step.Op == "query" &&
                        step.Seq <= previous.LatestSeq && previous.LatestSeq - step.Seq + history.LatestSeq < 32)
                    {
                        Launcher.Send(new { ok = true, reply = previous.Query(step.Seq),
                            previous.LatestSeq, session = previousSession });
                    }
                    else Launcher.Send(new { ok = false, reason = "session_mismatch",
                        reply = (object?)null, history.LatestSeq, session });
                    continue;
                }
                var reply = step.Op == "query" ? history.Query(step.Seq) : history.Capture(step.Seq);
                Launcher.Send(new { ok = true, reply, history.LatestSeq, session });
                continue;
            }
            if (step.Op != "step" || step.Seq != 0 || step.Session != null ||
                step.Number != Frames + 1 || step.Elapsed > 500_000_000)
                throw new InvalidDataException("invalid_step");
            if (!window.Ready) throw new InvalidOperationException("suspended");
            if (Refresh())
            {
                var current = app.ProjectDigest();
                if (current != revision || changedImages != 0)
                {
                    revision = current;
                    previous = history;
                    previousSession = session;
                    session = Guid.NewGuid().ToString("N");
                    ++mount;
                    history = History();
                }
            }
            var edges = pending.ToArray();
            ulong elapsed = window.FrameElapsed(step.Elapsed);
            var receipt = Render(elapsed);
            if (receipt.Presented == 0) return;
            var observation = game.Inspect();
            var rows = commands.AsSpan(3, words).ToArray();
            var records = history.Record(Frames, receipt.Device, receipt.Epoch, receipt.Completion,
                observation, rows, pixels, step.DropReadback, step.Disconnect);
            string? filename = null, sha256 = null;
            if (step.Sample && !step.DropReadback && !step.Disconnect)
            {
                if (budget < pixels.Length) throw new InvalidDataException("sample_budget");
                budget -= pixels.Length;
                filename = Frames.ToString("D5") + ".rgba";
                using var file = new FileStream(Path.Combine(options.Out, filename), FileMode.CreateNew);
                file.Write(pixels);
                sha256 = BusinessFormat.Hash(pixels);
            }
            if (step.DropReadback) receipt = receipt with { Readback = 0 };
            Launcher.Send(new
            {
                ok = true, session, frame = Frames, step.Number, requestedElapsed = step.Elapsed, elapsed, clock,
                edges, held, observation, receipt, gpu = window.LastGpuReceipt, rows, history = records,
                history.LatestSeq, history.SupportsCapture, faulted = false, step.Sample, step.DropReadback,
                step.Disconnect, filename, sha256, cancelCount, refresh, changedImages, imagePins = window.ImagePins,
                reloadError, contentRevision = revision
            });
        }
        throw new InvalidDataException("session_request_limit");
    }
#endif
}
