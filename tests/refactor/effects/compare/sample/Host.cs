using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using Nova.Composition;

[StructLayout(LayoutKind.Sequential)]
internal readonly record struct Receipt(ulong Frame, ulong Device, ulong Epoch, ulong Completion, ulong Mount,
    uint Vendor, uint Adapter, uint Records, uint DrawCalls, uint Submitted, uint Readback, uint Presented, uint Status);

[StructLayout(LayoutKind.Sequential)]
internal readonly record struct Stamp(ulong Frame, ulong Device, ulong Epoch, ulong Completion, ulong Begin,
    ulong End, ulong Frequency, uint State, uint PendingPolls);

// Both Direct targets implement native/host.h. The ordinary build returns no GPU queries.
internal sealed unsafe class Host : IDisposable
{
    internal const int Width = 960, Height = 540;
    private readonly Stamp[] completed = new Stamp[16];
    internal readonly byte[]? Pixels;
    internal bool Closed { get; private set; }
    internal static ulong Qpc() => (ulong)Stopwatch.GetTimestamp();

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposeOpen([MarshalAs(UnmanagedType.LPUTF8Str)] string content,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string compatibility, [MarshalAs(UnmanagedType.LPUTF8Str)] string delivery);

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposeDraw(PaintQuad* commands, uint count, byte* rgba, uint bytes, out Receipt receipt);

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposePoll(Stamp* stamps, uint capacity, out uint count, uint drain);

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposeClose();

    internal Host(string content, string compatibility, string delivery, bool readback)
    {
        if (!BitConverter.IsLittleEndian || sizeof(Receipt) != 72 || sizeof(PaintQuad) != 40 || sizeof(Stamp) != 64)
            throw new InvalidDataException("Unexpected host layout");
        Pixels = readback ? new byte[Width * Height * 4] : null;
        uint code = NovaComposeOpen(content, compatibility, delivery);
        if (code != 0) throw new InvalidOperationException($"Open failed ({code})");
    }

    internal Receipt Draw(ReadOnlySpan<PaintQuad> commands, out ulong start, out ulong finish)
    {
        fixed (PaintQuad* quads = commands)
        fixed (byte* pixels = Pixels)
        {
            start = Qpc();
            uint code = NovaComposeDraw(quads, (uint)commands.Length, pixels, (uint)(Pixels?.Length ?? 0), out var result);
            finish = Qpc();
            if (code != 0 || result.Status != 0 || result.Submitted != 1 || result.Presented != 1 ||
                result.Readback != (Pixels == null ? 0u : 1u) || result.Records != commands.Length)
                throw new InvalidOperationException($"Draw failed ({code}, {result})");
            return result;
        }
    }

    internal ReadOnlySpan<Stamp> Poll(bool drain, out ulong finish)
    {
        fixed (Stamp* rows = completed)
        {
            uint code = NovaComposePoll(rows, (uint)completed.Length, out uint count, drain ? 1u : 0u);
            finish = Qpc();
            if (code != 0 || count > completed.Length) throw new InvalidOperationException($"Poll failed ({code})");
            return completed.AsSpan(0, (int)count);
        }
    }

    public void Dispose()
    {
        if (!Closed) Closed = NovaComposeClose() == 0;
    }
}

// Fixed-width little-endian rows keep the long run bounded in memory. Writes
// happen after the frame's last timing mark, inside the measured wall interval.
internal sealed class RawLog : IDisposable
{
    internal static readonly string[] Fields = [
        "tick", "phase", "clockUs", "eventId", "duplicate", "requested", "accepted", "dropped", "live",
        "leftLive", "fxQuads", "fxPixels", "records", "drawCalls", "frame", "device", "epoch", "mount",
        "completion", "submitted", "presented", "readback", "status", "beginQpc", "stepQpc", "readQpc",
        "composeQpc", "drawBeginQpc", "drawQpc", "pollQpc", "endQpc", "allocated", "gc0", "gc1", "gc2"
    ];
    internal static readonly string[] StampFields = [
        "frame", "device", "epoch", "completion", "begin", "end", "frequency", "state", "pendingPolls", "pollQpc"
    ];

    private readonly Stream frames, stamps;

    internal RawLog(string? output)
    {
        Stream Open(string name) => output == null ? Stream.Null :
            new FileStream(Path.Combine(output, name), FileMode.CreateNew, FileAccess.Write, FileShare.Read, 131072);
        frames = Open("frames.bin");
        try { stamps = Open("stamps.bin"); }
        catch { frames.Dispose(); throw; }
    }

    internal void Frame(ReadOnlySpan<ulong> values)
    {
        if (values.Length != Fields.Length) throw new InvalidDataException("Frame layout");
        frames.Write(MemoryMarshal.AsBytes(values));
    }

    internal void Queries(ReadOnlySpan<Stamp> results, ulong pollQpc)
    {
        Span<ulong> data = stackalloc ulong[StampFields.Length];
        foreach (var q in results)
        {
            data[0] = q.Frame;
            data[1] = q.Device;
            data[2] = q.Epoch;
            data[3] = q.Completion;
            data[4] = q.Begin;
            data[5] = q.End;
            data[6] = q.Frequency;
            data[7] = q.State;
            data[8] = q.PendingPolls;
            data[9] = pollQpc;
            stamps.Write(MemoryMarshal.AsBytes(data));
        }
    }

    public void Dispose()
    {
        try { frames.Dispose(); }
        finally { stamps.Dispose(); }
    }
}
