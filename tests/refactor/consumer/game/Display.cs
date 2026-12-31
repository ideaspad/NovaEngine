using System;
using System.IO;
using System.Runtime.InteropServices;
using Nova.Composition;

[StructLayout(LayoutKind.Sequential)]
internal readonly record struct CounterInput(uint Message, int X, int Y, uint Key, ulong Serial, uint Injected);

[StructLayout(LayoutKind.Sequential)]
internal readonly record struct Receipt(ulong Frame, ulong Device, ulong Epoch, ulong Completion,
    ulong Mount, ulong Texture, uint Vendor, uint Adapter, uint Records, uint DrawCalls,
    uint Submitted, uint Readback, uint Presented, uint Status, long BeginQpc, long EndQpc);

internal sealed unsafe class Display : IDisposable
{
    internal const int Width = 960, Height = 540;
    private const string Library = "NovaCounter";
    private readonly int owner = Environment.CurrentManagedThreadId;
    internal byte[] Pixels { get; } = new byte[Width * Height * 4];
    private bool disposed;
    internal bool Closed { get; private set; }

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterOpen(uint visible,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? content,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? compatibility,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string? delivery);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterNext(out CounterInput input);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterSend(uint message, int x, int y, out CounterInput input);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterDraw(PaintQuad* commands, uint count, uint redraw, byte* rgba,
                                           uint bytes, out Receipt receipt);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterClose();

    internal Display(bool visible, string? content = null, string? compatibility = null, string? delivery = null)
    {
        if (sizeof(PaintQuad) != 40 || sizeof(CounterInput) != 32 || sizeof(Receipt) != 96)
            throw new InvalidDataException("Unexpected display ABI");
        Check(CounterOpen(visible ? 1u : 0u, content, compatibility, delivery), "open");
    }

    private static void Check(uint code, string operation)
    {
        if (code != 0) throw new InvalidOperationException($"Display {operation} failed ({code})");
    }

    private void EnsureOwner()
    {
        ObjectDisposedException.ThrowIf(disposed, this);
        if (owner != Environment.CurrentManagedThreadId)
            throw new InvalidOperationException("The window must be used on its creating thread");
    }

    internal CounterInput Next()
    {
        EnsureOwner();
        Check(CounterNext(out var input), "input");
        if (input.Message == 16) Closed = true; // WM_CLOSE leaves the HWND alive through device shutdown.
        return input;
    }

    internal CounterInput Send(uint message, int x, int y)
    {
        EnsureOwner();
        Check(CounterSend(message, x, y, out var input), "window message");
        return input;
    }

#if !NOVA_PACK_ONLY
    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterStage(ulong guid, ulong slice, byte* rgba, ulong size,
        uint width, uint height, uint x, uint y, uint sliceWidth, uint sliceHeight);

    [DllImport(Library, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint CounterDiscard();

    private readonly record struct ImageKey(ulong Guid, ulong Slice, string Digest,
        uint X, uint Y, uint Width, uint Height);
    private ImageKey? active, candidate;

    internal void Stage(PngSource source)
    {
        EnsureOwner();
        var key = new ImageKey(source.Guid, source.LocalId, source.Digest,
            source.X, source.Y, source.SliceWidth, source.SliceHeight);
        if (candidate == key) return;
        if (candidate != null) Discard();
        if (active == key) return;
        var pixels = source.Rgba;
        fixed (byte* data = pixels)
            Check(CounterStage(source.Guid, source.LocalId, data, (ulong)pixels.Length,
                source.Width, source.Height, source.X, source.Y, source.SliceWidth, source.SliceHeight), "stage");
        candidate = key;
    }

    internal void Discard()
    {
        EnsureOwner();
        Check(CounterDiscard(), "discard");
        candidate = null;
    }
#endif

    internal Receipt Draw(ReadOnlySpan<PaintQuad> commands, bool capture = true, bool shortReadback = false)
    {
        if (shortReadback && !capture) throw new ArgumentException("A short readback requires capture.");
#if NOVA_PACK_ONLY
        if (shortReadback) throw new NotSupportedException("Only the development display accepts a short buffer.");
#endif
        return Submit(commands, false, capture, shortReadback);
    }

    // The native host retains the two resources required for a diagnostic retry,
    // the exact ordered commands and their image. There is no game or UI dispatch.
    internal Receipt Redraw(bool capture = true) => Submit(default, true, capture, false);

    private Receipt Submit(ReadOnlySpan<PaintQuad> commands, bool redraw, bool capture, bool shortReadback)
    {
        EnsureOwner();
        uint bytes = capture ? (uint)Pixels.Length : 0;
        if (shortReadback) --bytes;
        fixed (PaintQuad* rows = commands)
        fixed (byte* pixels = capture ? Pixels : null)
        {
            uint code = CounterDraw(rows, (uint)commands.Length, redraw ? 1u : 0u, pixels, bytes, out var receipt);
#if !NOVA_PACK_ONLY
            if (!redraw && receipt.Presented == 1 && candidate.HasValue)
            {
                active = candidate;
                candidate = null;
            }
#endif
            if (code != receipt.Status) throw new InvalidDataException("Inconsistent display receipt");
            return receipt;
        }
    }

    public void Dispose()
    {
        if (disposed) return;
        EnsureOwner();
        Check(CounterClose(), "close");
        Closed = disposed = true;
    }
}
