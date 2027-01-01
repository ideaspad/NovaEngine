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
using Nova.Assets;
using Nova.Gameplay;
using Nova.Language;

namespace Live;

// The harness supplies frame timing and requests a source reopen. Input is
// collected only by the Win32 message pump, never from the command stream.
internal sealed record Options(string Art, string Compatibility, string ArtPin, ulong FirstGuid,
    string Directory, string? ContentPin, string? BuildId, string Out);
internal sealed record Step(int Number, ulong Elapsed, bool Reload);

internal sealed class Program
{
#if STARFALL
    private const int Width = 960, Height = 540;
    private const string Title = "Nova • Starfall / Hangar";
#else
    private const int Width = 432, Height = 720;
    private const string Title = "Nova • Starport / Launch";
#endif
    private const uint Protocol = 0x4e470002;
    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);
    private readonly byte[] pixels = new byte[Width * Height * 4];
    private readonly List<Edge> pending = [];
    private ulong clock;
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

    private object Render(Surface window, Options opt, Step step, GameView game)
    {
        object? rejected = null;
        if (step.Reload)
        {
            try { game.Stage(opt.Directory, opt.ContentPin, opt.BuildId); }
            catch (AssetFault fault)
            {
                rejected = new { fault.Code, fault.File, fault.Path, fault.Offset };
            }
        }
        Pump(window);
        if (!window.Focused) throw new InvalidOperationException("lost focus");
        var edges = pending.ToArray();
        pending.Clear();
        Span<uint> input = stackalloc uint[9 + edges.Length * 4];
        input.Clear();
        input[0] = Protocol;
        input[1] = Width;
        input[2] = Height;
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
        var view = game.Draw(ref frame);
        var rows = commands.Slice(3, frame.SpriteCount * 10);
        var receipt = window.Draw(rows, pixels);
        if (receipt.Submitted != 1 || receipt.Presented != 1 || receipt.Readback != 1 ||
            receipt.Completion == 0 || receipt.Records != frame.SpriteCount)
            throw new InvalidDataException("incomplete display receipt");
        game.Accept();
        string filename = step.Number.ToString("D3") + ".rgba";
        using (var output = new FileStream(Path.Combine(opt.Out, filename), FileMode.CreateNew))
            output.Write(pixels);
        return new { ok = true, step, clock, edges, held, receipt, view, rejected, filename,
                     sha256 = Convert.ToHexStringLower(SHA256.HashData(pixels)), rows = rows.ToArray() };
    }

    private void Run(Options opt, Action<object> emit)
    {
        using var game = new GameView();
        game.Stage(opt.Directory, opt.ContentPin, opt.BuildId);
        using var window = new Surface(Width, Height, Title, opt.Art, opt.Compatibility, opt.ArtPin, opt.FirstGuid);
        emit(new { ok = true, hwnd = window.Handle.ToInt64(), pid = Environment.ProcessId, width = Width, height = Height });
        int sequence = 0;
        for (;;)
        {
            var deadline = Stopwatch.StartNew();
            var request = Task.Run(Console.ReadLine);
            while (!request.IsCompleted)
            {
                Pump(window);
                if (deadline.Elapsed.TotalSeconds > 75) throw new TimeoutException("input stream inactive");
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
            emit(Render(window, opt, step, game));
        }
    }

    private static int Main(string[] args)
    {
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        var log = Console.Out;
        Console.SetOut(Console.Error);
        void Reply(object item) { log.WriteLine(JsonSerializer.Serialize(item, Json)); log.Flush(); }
        try
        {
            var input = JsonSerializer.Deserialize<Options>(File.ReadAllBytes(args[0]), Json)
                ?? throw new InvalidDataException("expected configuration");
            new Program().Run(input, Reply);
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
