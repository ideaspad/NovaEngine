using System;
using System.Buffers.Binary;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text.Json;
using System.Threading.Tasks;
using Nova.Gameplay;

namespace Nova.Application;

// Test-only constructor for the owner state, with no native window or device.
internal sealed partial class Surface
{
    private Surface(Viewport view)
    {
        viewport = view;
        procedure = Dispatch;
#if !NOVA_PACK_ONLY
        images = null!;
        originalTitle = "Window";
#endif
    }

    internal static void CheckInput()
    {
        var view = new Viewport(1080, 1800, 540, 900);
        foreach (var (cx, cy) in new[] { (505,765), (510,765), (-1,-2), (-32768,32767), (540,900) })
        {
            var surface = new Surface(view);
            nint xy = unchecked((ushort)cx) | (cy << 16);
            foreach (bool down in new[] { true, false })
                Check.That(surface.Pointer(down, xy) == new Edge(down ? EdgeKind.Capture : EdgeKind.Uncapture,
                    1, true, 2 * cx, 2 * cy, false), "canvas edge");
        }

        // Directly exercise cancellation callbacks in the disconnected state.
        // The only native operation here is DefWindowProcW with a null HWND.
        foreach (var (message, key) in new (uint, nuint)[]
            { (0x0008,0), (0x0006,0), (0x001c,0), (0x0018,0), (0x0005,1), (0x001f,0), (0x0215,0) })
        {
            var surface = new Surface(view);
            surface.access.Observe(true);
            surface.access.Publish(12);
            surface.held = true;
            surface.edges.Add(default);
            surface.Dispatch(0, message, key, 0);
            Check.That(surface.CancelCount == 1 && !surface.held && !surface.Closed &&
                       !surface.access.Displayed && surface.edges.Count == 0, $"loss {message}");
            surface.Dispatch(0, 0x0202, 0, 0);
            Check.That(surface.edges.Count == 0 && surface.CancelCount == 1, "stale up");
            surface.access.Observe(true);
            Check.That(surface.FrameElapsed(999) == 0, "resume clock");
            surface.access.Publish(100);
            Check.That(surface.Ready && surface.FrameElapsed(345) == 345, "resumed");
            surface.Dispatch(0, 0x0010, 0, 0);
            Check.That(surface.Closed && surface.StopReason == "WM_CLOSE", "close");
        }
        var sample = new Surface(view);
        Task.Run(() => Check.Reject<InvalidOperationException>(() => sample.Pump())).GetAwaiter().GetResult();
        Task.Run(() => Check.Reject<InvalidOperationException>(() => sample.FrameElapsed(10))).GetAwaiter().GetResult();
        Task.Run(() => Check.Reject<InvalidOperationException>(() => sample.CancelInput())).GetAwaiter().GetResult();
        var receipt = new Receipt(3, 4, 1, 5, 0, 0, 2, 1, 1, 1, 1);
        Check.That(sample.Submitted(receipt, 2) && !sample.Submitted(receipt, 1), "record count");
        sample.lastFrame = receipt.Frame;
        sample.lastCompletion = receipt.Completion;
        Check.That(!sample.Submitted(receipt with { Frame = 4 }, 2) &&
                   !sample.Submitted(receipt with { Completion = 6 }, 2) &&
                   sample.Submitted(receipt with { Frame = 4, Completion = 6 }, 2), "submission progression");
        sample.LastGpuReceipt = receipt;
        Check.Reject<ArgumentException>(() => sample.Draw([0], []));
        Check.That(sample.LastGpuReceipt == default, "bad draw cannot claim the previous GPU submission");

#if !NOVA_PACK_ONLY
        Check.That(ReloadTitle("窗口", null) == "窗口" &&
                   ReloadTitle("窗口", "a\rb\nc\0d") == "F5 重读失败 · a b c d · 窗口", "reload diagnostic");
        string detail = new string('a', 239) + "\U0001F680";
        Check.That(ReloadTitle("窗口", detail).EndsWith("a… · 窗口", StringComparison.Ordinal), "title boundary");
        Check.That(DirectedButton(true, 1, 1) && DirectedButton(false, 0, 1) &&
            !DirectedButton(true, 0, 1) && !DirectedButton(false, 1, 1), "directed mouse flags");
        foreach (uint state in new uint[] { 0, 2, 4, 8, 9 })
            Check.That(!DirectedButton(true, 1, state) && !DirectedButton(false, 0, state), "not synchronous");
#endif
    }

    // Load both variants through exactly the managed declarations used by the
    // application. No valid HWND is ever supplied, so no GPU is opened.
    internal static void CheckLibrary()
    {
        string pin = new('0', 64);
        Check.That(LiveOpen(0, 1, 1, Environment.CurrentDirectory, pin, pin, 1) == 104, "LiveOpen(null)");
        uint[] commands = new uint[10];
        byte[] pixels = new byte[4];
        Check.That(ViewDraw(ref commands[0], 1, pixels, 4, out var receipt) == 207 && receipt == default,
                   "unopened Draw");
        Check.That(ViewBlit(0, 1, 1, pixels, 4) == 207, "unopened Blit");
#if !NOVA_PACK_ONLY
        Check.That(ViewImages(pixels, 4) == 207, "unopened Images");
#endif
        Check.That(ViewClose() == 0 && ViewClose() == 0, "closed");
    }
}

internal static class Check
{
    internal static void That(bool ok, string label)
    {
        if (!ok) throw new Exception(label);
    }

    internal static T Reject<T>(Action action) where T : Exception
    {
        try { action(); }
        catch (T e) { return e; }
        throw new Exception($"Expected {typeof(T).Name}.");
    }

    private static void Clock()
    {
        var state = new WindowAccess();
        state.Publish(1);
        That(!state.Ready && !state.Displayed && state.Elapsed(10) == 0, "before initialization");
        state.Observe(true);
        That(state.Ready && !state.Displayed && state.Elapsed(99) == 0, "first frame");
        state.Publish(200);
        state.Publish(210);
        That(!state.AcceptQueued(200, 230) && state.AcceptQueued(201, 230), "startup input barrier");
        for (uint i = 1; i <= 2000; ++i)
        {
            state.Observe(false);
            state.Observe(false);
            state.Cancel();
            That(!state.Ready && state.CancelCount == i && !state.Displayed && state.Elapsed(99) == 0, "suspended");
            state.Observe(true);
            That(!state.AcceptQueued(i, 5000) && state.Elapsed(ulong.MaxValue) == 0, "rebase");
            state.Publish(300 + i);
            That(state.Displayed && state.Elapsed(12) == 12 && state.AcceptQueued(301 + i, 400 + i), "new press");
        }
        state.Cancel();
        state.Publish((1UL << 32) - 8);
        That(!state.AcceptQueued(uint.MaxValue - 9, (1UL << 32) + 8) &&
             state.AcceptQueued(1, (1UL << 32) + 8), "MSG rollover");
        state.Cancel();
        state.Publish((1UL << 32) + 3);
        That(!state.AcceptQueued(uint.MaxValue, (1UL << 32) + 8) &&
             state.AcceptQueued(4, (1UL << 32) + 8), "pre-wrap stale press");
    }

    private static long Projection()
    {
        long checkedPixels = 0;
        foreach (var (w,h,d,x,y) in new[] {
            (960,540,1,0,0), (1080,1800,2,0,0), (1080,2400,3,2,1), (768,1024,1,0,0),
            (393,853,1,0,0), (720,1600,2,0,0), (720,1600,2,1,0) })
        {
            var v = new Viewport(w,h,w/d,h/d,0,x,y);
            That(v.Divisor == d && v.ClientWidth == w/d && v.ClientHeight == h/d, "fit");
            var src = new byte[v.CanvasBytes];
            var dst = new byte[v.ClientBytes];
            new Random(w + d + x).NextBytes(src);
            v.Project(src, dst);
            for (int cy = 0; cy < h/d; ++cy)
                for (int cx = 0; cx < w/d; ++cx)
                {
                    int si = ((cy*d+y) * w + (cx*d+x)) * 4, di = (cy*w/d + cx) * 4;
                    That(src[si] == dst[di+2] && src[si+1] == dst[di+1] &&
                         src[si+2] == dst[di] && dst[di+3] == 255, "display sample");
                    ++checkedPixels;
                }
            Reject<ArgumentException>(() => v.Project(src, src.AsSpan(0, dst.Length)));
            Reject<ArgumentException>(() => v.Project(src.AsSpan(1), dst));
            Reject<ArgumentException>(() => v.Project(src, dst.AsSpan(1)));
        }
        Reject<ArgumentException>(() => new Viewport(0,100,200,200));
        Reject<ArgumentException>(() => new Viewport(393,853,300,700));
        Reject<ArgumentException>(() => new Viewport(720,1600,360,800,2,2));
        Reject<ArgumentException>(() => new Viewport(32767,32767,32767,32767));
        return checkedPixels;
    }

    private static void Profile(bool preview)
    {
        const BindingFlags flags = BindingFlags.NonPublic | BindingFlags.Static | BindingFlags.Instance;
        var methods = typeof(Surface).GetMethods(flags);
        foreach (var item in new[] { "ReloadImages", "get_ImagePins", "get_RefreshCount", "ViewImages", "DirectedButton",
                                     "InSendMessageEx", "SetWindowPos", "ReportReload", "SetWindowTextW" })
            That(methods.Any(m => m.Name == item) == preview, $"profile {item}");
        foreach (var method in methods)
        {
            var pinvoke = method.GetCustomAttribute<DllImportAttribute>();
            if (pinvoke == null || !pinvoke.Value.StartsWith("Nova")) continue;
            That(pinvoke.Value == "NovaSurface.dll" && pinvoke.CallingConvention == CallingConvention.Cdecl &&
                 pinvoke.ExactSpelling, method.Name);
        }
        That(Marshal.SizeOf<Receipt>() == 64, "receipt ABI");
        That(Surface.RecordCount(10) == 1 && Surface.RecordCount(GameFrame.MaxSprites*10) == GameFrame.MaxSprites, "draw counts");
        foreach (int n in new[] { 0, -10, 11, GameFrame.MaxSprites*10 + 10, int.MaxValue })
            Reject<ArgumentException>(() => Surface.RecordCount(n));
    }

#if !NOVA_PACK_ONLY
    private static void Source()
    {
        // File input and native upload protocol are tested independently of PNG decoding.
        string dir = Directory.CreateDirectory("中文 test").FullName;
        string[] slots = Enumerable.Range(0,16).Select(i => i.ToString("D2") + ".png").ToArray();
        var bytes = Enumerable.Range(0,16).Select(i => Enumerable.Repeat((byte)i, i*11 + 1).ToArray()).ToArray();
        string FileAt(int slot) => Path.Combine(dir, slots[slot]);
        for (int i = 0; i < slots.Length; i++) File.WriteAllBytes(FileAt(i), bytes[i]);
        Reject<InvalidDataException>(() => new SourceImages(dir, slots[..15]));
        foreach (string invalid in new[] { "01.png", "a/b.png", "..\\b.png", "00", ".png", "c:.png", "b.JPG",
                                           "nul.png", "com1.png", "prn.png", "con.png" })
            Reject<InvalidDataException>(() => new SourceImages(dir, [invalid, ..slots[1..]]));
        var images = new SourceImages(dir, slots);
        int uploads = 0;
        uint Send(byte[] batch, uint length, int[] changed)
        {
            ++uploads;
            int offset = 0;
            for (int i = 0; i < 16; i++)
            {
                int size = BinaryPrimitives.ReadInt32LittleEndian(batch.AsSpan(offset,4));
                offset += 4;
                byte[] expected = changed.Contains(i) ? bytes[i] : [];
                That(size == expected.Length && batch.AsSpan(offset,size).SequenceEqual(expected), "raw uploads");
                offset += size;
            }
            That(offset == length, "length");
            return 0;
        }
        That(images.Reload((b,n) => Send(b,n,Enumerable.Range(0,16).ToArray())) == 16, "initial upload");
        That(images.Reload((_,_) => throw new Exception("unchanged")) == 0, "noop");
        string[] original = images.Pins;
        var detached = images.Pins;
        detached[3] = "";
        That(images.Pins.SequenceEqual(original), "copy of digests");
        DateTime at = File.GetLastWriteTimeUtc(FileAt(4));
        bytes[4][3] ^= 7;
        bytes[15][0] ^= 9;
        File.WriteAllBytes(FileAt(4), bytes[4]);
        File.SetLastWriteTimeUtc(FileAt(4), at);
        File.WriteAllBytes(FileAt(15), bytes[15]);
        string reason = Reject<InvalidDataException>(() => images.Reload((_,_) => 2704)).Message;
        That(reason.Contains("input or decode") && reason.Contains("[slot 4 (04.png), slot 15 (15.png)]") &&
             !reason.Contains(dir), "changed candidates only");
        That(Reject<InvalidDataException>(() => images.Reload((_,_) => 2706)).Message.Contains("capacity"), "capacity");
        Reject<InvalidOperationException>(() => images.Reload((_,_) => 2809));
        That(images.Pins.SequenceEqual(original), "failed replacement");
        That(images.Reload((b,n) => Send(b,n,[4,15])) == 2, "repair after same-size edit");
        That(uploads == 2 && images.Pins.SequenceEqual(bytes.Select(b =>
            Convert.ToHexStringLower(SHA256.HashData(b)))), "accepted digests");
        var accepted = images.Pins;
        File.Delete(FileAt(10));
        Reject<FileNotFoundException>(() => images.Reload((_,_) => throw new Exception("missing")));
        File.WriteAllBytes(FileAt(10), []);
        Reject<InvalidDataException>(() => images.Reload((_,_) => throw new Exception("empty")));
        using (var f = File.OpenWrite(FileAt(10))) f.SetLength((16 << 20) + 1);
        Reject<InvalidDataException>(() => images.Reload((_,_) => throw new Exception("huge")));
        File.WriteAllBytes(FileAt(10), bytes[10]);
        using (var f = File.Open(FileAt(15), FileMode.Open, FileAccess.Write, FileShare.None))
            Reject<IOException>(() => images.Reload((_,_) => throw new Exception("busy")));
        That(images.Pins.SequenceEqual(accepted) && images.Reload((_,_) => throw new Exception("reuse")) == 0, "read repair");
    }
#endif

    internal static void Main(string[] args)
    {
#if NOVA_PACK_ONLY
        const string profile = "pack";
#else
        const string profile = "preview";
        Source();
#endif
        Profile(profile == "preview");
        Clock();
        Surface.CheckInput();
        long pixels = Projection();
        bool native = args is ["--native"];
        if (native) Surface.CheckLibrary();
        Console.WriteLine(JsonSerializer.Serialize(new {ok = true, profile, pixels, resumes = 2000, interruptions = 7, native}));
    }
}
