using System;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using Nova.Composition;
using Nova.Ui;

// Matches the independent consumer host in gpu/host.h.
[StructLayout(LayoutKind.Sequential)]
internal readonly record struct Receipt(ulong Frame, ulong Device, ulong Epoch, ulong Completion, ulong Mount,
    uint Vendor, uint Adapter, uint Records, uint DrawCalls, uint Submitted, uint Readback, uint Presented, uint Status);

internal sealed class Display : IDisposable
{
    internal const int Width = 960, Height = 540;
    private readonly byte[] pixels = new byte[Width * Height * 4];
    private readonly string output;

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposeOpen([MarshalAs(UnmanagedType.LPUTF8Str)] string content,
        [MarshalAs(UnmanagedType.LPUTF8Str)] string compatibility, [MarshalAs(UnmanagedType.LPUTF8Str)] string delivery);

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposeDraw([In] PaintQuad[] quads, uint count, [Out] byte[] rgba, uint bytes,
                                               out Receipt receipt);

    [DllImport("NovaCompose", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint NovaComposeClose();

    internal Display(string output, string content, string compatibility, string delivery)
    {
        this.output = output;
        if (Marshal.SizeOf<Receipt>() != 72 || Marshal.SizeOf<PaintQuad>() != 40)
            throw new InvalidDataException("Unexpected host layout");
        uint code = NovaComposeOpen(content, compatibility, delivery);
        if (code != 0) throw new InvalidOperationException($"Open failed ({code})");
    }

    public void Dispose()
    {
        uint code = NovaComposeClose();
        if (code != 0) throw new InvalidOperationException($"Close failed ({code})");
    }

    internal object Reject(PaintFrame frame, UiSession session)
    {
        ulong version = frame.Layout.Version;
        var before = session.Shown!;
        uint code = NovaComposeDraw(frame.Quads, 0, pixels, (uint)pixels.Length, out var receipt);
        var status = frame.Present(session, version, receipt.Presented == 1);
        var stale = frame.Present(session, version, true);
        var after = session.Shown!;
        var input = session.HitTest(704, 262).Input;
        if (code != 1 || receipt != default || status != UiStatus.NotPresented || stale != UiStatus.Stale ||
            after.Version != before.Version || after.Submission != before.Submission || input != UiInput.Receive)
            throw new InvalidOperationException("Rejected display changed the active layout");
        return new { code, version, status, before = before.Version, after = after.Version, stale, input, receipt };
    }

    internal (string File, Receipt Receipt, PaintQuad[] Quads) Draw(string name, PaintFrame frame,
                                                                   UiSession session, bool publish)
    {
        // Vary only the submitted copy. All four diagnostic draws reuse the same layout and clock.
        var quads = name switch
        {
            "noFx" => frame.Quads.Where(q => q.Row != 8).ToArray(),
            "noText" => frame.Quads.Where(q => q.Row != 9).ToArray(),
            "wrong" => frame.Quads.OrderBy(q => q.Row switch { 8 => 9u, 9 => 8u, _ => q.Row }).ToArray(),
            _ => frame.Quads
        };
        uint code = NovaComposeDraw(quads, (uint)quads.Length, pixels, (uint)pixels.Length, out var receipt);
        if (publish && frame.Present(session, frame.Layout.Version, receipt.Presented == 1) != UiStatus.Ok)
            throw new InvalidOperationException($"Display failed ({name}, {code}, {receipt})");
        if (code != 0 || receipt.Status != 0 || receipt.Submitted != 1 || receipt.Presented != 1 ||
            receipt.Readback != 1 || receipt.Records != quads.Length)
            throw new InvalidOperationException($"Draw failed ({name}, {code}, {receipt})");
        string file = name + ".rgba";
        using var target = new FileStream(Path.Combine(output, file), FileMode.CreateNew, FileAccess.Write);
        target.Write(pixels);
        return (file, receipt, quads);
    }
}
