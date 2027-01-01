// Private same-thread host. Reuses the unmodified pack entry ABI and window sources.
using System;
using System.Diagnostics;
using System.IO;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using Nova.Application;
using Nova.Gameplay;
using Nova.Language;

internal static class Reopen
{
    [DllImport("user32.dll")] private static extern nint GetCapture();
    [DllImport("user32.dll")] private static extern bool IsWindow(nint hwnd);
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(nint hwnd);
    [DllImport("user32.dll")] private static extern bool ShowWindow(nint hwnd, int cmd);
    [DllImport("user32.dll")] private static extern nint SendMessageW(nint hwnd, uint msg, nuint key, nint data);
    [DllImport("user32.dll")] private static extern bool GetLastInputInfo(ref LastInput info);
    [StructLayout(LayoutKind.Sequential)]
    private struct LastInput { public uint Size; public uint Stamp; }

    [UnsafeAccessor(UnsafeAccessorKind.Constructor)]
    private static extern GameFrame Borrow(Session session, ulong now, ulong elapsed,
                                           ReadOnlySpan<uint> input, Span<uint> commands);

    private static readonly JsonSerializerOptions Json = new(JsonSerializerDefaults.Web);

    private static void Check(bool ok, string error)
    {
        if (!ok) throw new InvalidDataException(error);
    }

    private static uint InputStamp()
    {
        LastInput info = new() { Size = 8 };
        Check(GetLastInputInfo(ref info), "last input");
        return info.Stamp;
    }

    private static void Focus(Surface window, uint stamp)
    {
        var watch = Stopwatch.StartNew();
        bool restored = false;
        while (true)
        {
            Check(stamp == InputStamp() && !window.Closed && window.Pump().Length == 0, "window interrupted");
            if (window.Ready && window.Focused) return;
            Check(watch.ElapsedMilliseconds < 9500, "no focused window");
            if (watch.ElapsedMilliseconds >= 3500 && !restored)
            {
                ShowWindow(window.Handle, 6);
                ShowWindow(window.Handle, 9);
                restored = true;
            }
            if (watch.ElapsedMilliseconds < 500) SetForegroundWindow(window.Handle);
            Thread.Sleep(100);
        }
    }

    private static void Emit(object item)
    {
        Console.WriteLine(JsonSerializer.Serialize(item, Json));
        Console.Out.Flush();
    }

    [STAThread]
    private static void Main(string[] args)
    {
        Check(args.Length == 2 && args[0] is "cpu" or "window", "explicit mode required");
        bool live = args[0] == "window";
        string path = Path.GetFullPath(args[1]);
        uint stamp = live ? InputStamp() : 0;
        using var doc = JsonDocument.Parse(File.ReadAllBytes(Path.Combine(path, "application.json")));
        string Text(string key) => doc.RootElement.GetProperty(key).GetString()!;
        int width = doc.RootElement.GetProperty("width").GetInt32();
        int height = doc.RootElement.GetProperty("height").GetInt32();
        bool fall = Text("project") == "starfall";
        Check(Text("profile") == "pack", "pack inputs required");
        var entry = Assembly.LoadFrom(Path.Combine(AppContext.BaseDirectory, "Game.Business.dll"));
        using var game = (IApplication)Activator.CreateInstance(entry.GetType("Project.Game", true)!)!;
        game.Start(new StartInfo(Path.Combine(path, Text("content")), Text("contentPin"), Text("buildId"),
                                 Path.GetFullPath("save")));
        ulong clock = 0, sequence = 0;
        var rows = new uint[3 + 10 * GameFrame.MaxSprites];
        var pixels = live ? new byte[width * height * 4] : Array.Empty<byte>();
        Emit(new { mode = args[0], game = Text("project"), pid = Environment.ProcessId,
                   thread = Environment.CurrentManagedThreadId, started = 1 });
        for (int round = 1; round <= 2; ++round)
        {
            Surface? view = live ? new Surface(width, height, Text("title") + " [reopen]",
                Path.Combine(path, Text("art")), Text("compatibility"), Text("artPin"),
                Convert.ToUInt64(Text("firstGuid"), 16)) : null;
            nint hwnd = view?.Handle ?? 0;
            int divisor = view?.Divisor ?? 1;
            bool held = false;
            int x = ((fall ? 480 : 810) + divisor / 2) / divisor;
            int y = ((fall ? 490 : 1530) + divisor / 2) / divisor;
            void Step(string label, int ms = 0, uint message = 0, int edge = 0, bool sample = false)
            {
                if (view != null)
                {
                    Check(view.Focused && stamp == InputStamp(), "lost foreground or external input");
                    if (message != 0)
                        SendMessageW(hwnd, message, message == 513 ? 1u : 0u, x | (y << 16));
                    var edges = view.Pump();
                    Check(view.Ready && view.Focused && edges.Length == (edge == 0 ? 0 : 1), label);
                    if (edge != 0)
                    {
                        var e = edges[0];
                        Check((int)e.Kind == edge && e.HasPosition && e.Code == 1 && !e.Injected &&
                              e.X == x * divisor && e.Y == y * divisor, "wrong pointer");
                    }
                }

                Span<uint> input = stackalloc uint[13];
                input.Clear();
                input[0] = rows[0] = 0x4e470002;
                input[1] = (uint)width;
                input[2] = (uint)height;
                if (edge != 0)
                {
                    held = edge == 2;
                    input[4] = 1;
                    input[9] = (uint)edge | 256u;
                    input[10] = 1;
                    input[11] = (uint)(x * divisor);
                    input[12] = (uint)(y * divisor);
                }
                if (live) Check(GetCapture() == (held ? hwnd : 0), "capture mismatch");
                input[7] = held ? 2u : 0u;
                rows[1] = rows[2] = 0;
                ulong ns = (ulong)ms * 1_000_000;
                if (view != null) Check(view.FrameElapsed(ns) == ns, "unexpected clock reset");
                clock += ns;
                var frame = Borrow(default, clock, ns, input[..(edge == 0 ? 9 : 13)], rows);
                game.Update(ref frame);
                var words = rows.AsSpan(3, (int)frame.SpriteCount * 10);
                Receipt? gpu = view?.Draw(words, pixels);
                if (live) Check(gpu is { Presented: 1, Readback: 1, Submitted: 1 }, "draw incomplete");
                game.Presented(++sequence);
                if (live && sample) File.WriteAllBytes(label + ".rgba", pixels);
                Emit(new { label, round, ms, message, edge, held, sample, sequence, divisor, hwnd = (long)hwnd,
                           x, y, count = frame.SpriteCount, gpu,
                           commands = Convert.ToHexStringLower(SHA256.HashData(MemoryMarshal.AsBytes(words))) });
                if (view != null && sample)
                {
                    var ack = Task.Run(Console.ReadLine);
                    while (!ack.IsCompleted)
                    {
                        Check(view.Pump().Length == 0 && view.Focused && InputStamp() == stamp, "sample interrupted");
                        Thread.Sleep(5);
                    }
                    Check(ack.GetAwaiter().GetResult() == "next", "client sample not acknowledged");
                }
            }
            using (view)
            {
                if (view != null) Focus(view, stamp);
                if (round == 1)
                {
                    Step("initial");
                    Step("idle", 500, sample: true);
                    Step("held", 0, 513, 2, true);
                }
                else
                {
                    Step("reopened", sample: true);
                    Step("late", 0, 514, 0, true);
                    Step("pressed", 0, 513, 2, true);
                    Step("release", 0, 514, 3);
                    Step("duplicate", 0, 514);
                    for (int i = 0; i < 8; ++i)
                    {
                        Thread.Sleep(10);
                        Step("settle" + i);
                    }
                    for (int i = 0; i < 10; ++i)
                        Step(i == 9 ? "playing" : "advance" + i, fall ? 25 : 80, sample: i == 9);
                }
            }
            if (live) Check(!IsWindow(hwnd) && GetCapture() == 0 && InputStamp() == stamp, "incomplete closure");
            if (round == 1) game.CancelInput();
            Emit(new { closed = round, hwnd = (long)hwnd, cancel = round == 1, sequence });
        }
    }
}
