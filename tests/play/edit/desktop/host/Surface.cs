#nullable enable
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Nova.Gameplay;

namespace Live;

[StructLayout(LayoutKind.Sequential)]
internal readonly record struct Receipt(ulong Frame, ulong Device, ulong Epoch, ulong Completion,
    uint Vendor, uint Adapter, uint Records, uint DrawCalls, uint Submitted, uint Readback, uint Presented);

// One synchronous Win32 owner. DXGI can re-enter the window procedure during
// a draw, so the callback records input and cancellation only.
internal sealed partial class Surface : IDisposable
{
    private const string ClassName = "Nova.Play.Live.Surface";
    private const int Stride = 10, MaxEdges = 64;
    private static Surface? current;
    private readonly int owner = Environment.CurrentManagedThreadId;
    private readonly int width, height, pixelBytes;
    private readonly Procedure procedure;
    private readonly List<Edge> edges = [];
    private nint module, previousDpi;
    private bool registered, opened, held, seenFocus, disposed;
    private long deadline;
    private ulong lastFrame;
    private Exception? callbackFailure;
    internal nint Handle { get; private set; }
    internal bool Closed => StopReason != null;
    internal string? StopReason { get; private set; }
    internal bool Focused => !Closed && Handle != 0 && GetForegroundWindow() == Handle && GetFocus() == Handle;

    internal Surface(int width, int height, string title, string artDirectory, string compatibility,
                     string deliverySha256, ulong firstGuid)
    {
        if (!OperatingSystem.IsWindows() || RuntimeInformation.ProcessArchitecture != Architecture.X64)
            throw new PlatformNotSupportedException("LiveDirect requires Windows x64.");
        if (width is <= 0 or > short.MaxValue || height is <= 0 or > short.MaxValue)
            throw new ArgumentException($"Invalid physical viewport {width}x{height}.");
        if (string.IsNullOrWhiteSpace(title) || title.Contains('\0')) throw new ArgumentException(nameof(title));
        if (!ValidDigest(compatibility) || !ValidDigest(deliverySha256) || firstGuid == 0)
            throw new ArgumentException("Expected two SHA-256 hex strings and a nonzero first GUID.");
        string art = Path.GetFullPath(artDirectory);
        if (!Directory.Exists(art)) throw new DirectoryNotFoundException(art);
        this.width = width;
        this.height = height;
        pixelBytes = checked(width * height * 4);
        procedure = Dispatch;
        // Root the callback until both the HWND and its class are gone.
        if (Interlocked.CompareExchange(ref current, this, null) != null)
            throw new InvalidOperationException("Another live surface already owns the renderer.");
        try
        {
            previousDpi = SetThreadDpiAwarenessContext(-4); // Per-monitor v2, this thread only.
            if (previousDpi == 0) throw Error(nameof(SetThreadDpiAwarenessContext));
            if (!SystemParametersInfoW(0x30, 0, out var area, 0)) throw Error("SPI_GETWORKAREA");
            var (x, y) = Center(area, width, height);
            module = GetModuleHandleW(0);
            if (module == 0) throw Error(nameof(GetModuleHandleW));
            nint arrow = LoadCursorW(0, 32512);
            if (arrow == 0) throw Error(nameof(LoadCursorW));
            var windowClass = new WindowClass {
                Instance = module, Name = ClassName, Cursor = arrow,
                Callback = Marshal.GetFunctionPointerForDelegate(procedure)
            };
            if (RegisterClassW(ref windowClass) == 0) throw Error(nameof(RegisterClassW));
            registered = true;
            Handle = CreateWindowExW(0, ClassName, title, 0x80000000, x, y, width, height, 0, 0, module, 0);
            if (Handle == 0) throw Error(nameof(CreateWindowExW));
            ShowWindow(Handle, 1); // SW_SHOWNORMAL. Let the system decide activation.
            deadline = Environment.TickCount64 + 5000;
            ValidateWindow();
            uint status = LiveOpen(Handle, (uint)width, (uint)height, art, compatibility, deliverySha256, firstGuid);
            opened = true; // Native cleanup also covers a partially opened device.
            if (status != 0) throw Failure(nameof(LiveOpen), status, $"art={art}, firstGuid={firstGuid:x16}");
            ValidateWindow();
        }
        catch (Exception failure)
        {
            try { Dispose(); }
            catch (Exception cleanup) { throw new AggregateException(failure, cleanup); }
            throw;
        }
    }

    private static bool ValidDigest(string text)
    {
        if (text is not { Length: 64 }) return false;
        foreach (char digit in text) if (!char.IsAsciiHexDigit(digit)) return false;
        return true;
    }

    private static (int X, int Y) Center(Rect area, int w, int h)
    {
        int dx = checked(area.Right - area.Left - w), dy = checked(area.Bottom - area.Top - h);
        if (dx < 12 || dy < 12)
            throw new InvalidOperationException($"Cannot fit {w}x{h} with a 6 px inset in {dx + w}x{dy + h}.");
        return (area.Left + dx / 2, area.Top + dy / 2);
    }

    private static Win32Exception Error(string operation) => new(Marshal.GetLastPInvokeError(), operation);

    private InvalidOperationException Failure(string operation, uint code, string detail) =>
        new($"{operation} failed (code={code}, stage={code / 100}, status={code % 100}, " +
            $"hwnd=0x{Handle:x}, size={width}x{height}, lastFrame={lastFrame}, {detail}).");

    private void CheckThread()
    {
        if (owner != Environment.CurrentManagedThreadId)
            throw new InvalidOperationException("Only the creating thread can use a live surface.");
    }

    private void Stop(string reason)
    {
        StopReason ??= reason;
        edges.Clear();
    }

    private void Observe()
    {
        if (callbackFailure != null) throw new InvalidOperationException("Win32 callback failed.", callbackFailure);
        if (Closed) return;
        if (!IsWindowVisible(Handle) || IsIconic(Handle)) Stop("hidden or minimized");
        else if (Focused) seenFocus = true;
        else if (seenFocus) Stop("lost foreground");
        else if (Environment.TickCount64 >= deadline) Stop("foreground timeout");
        if (held && GetCapture() != Handle) Stop("lost mouse capture");
    }

    private void ValidateWindow()
    {
        Observe();
        if (Closed) throw new InvalidOperationException($"Window stopped ({StopReason}).");
        if (!GetClientRect(Handle, out var area)) throw Error(nameof(GetClientRect));
        if (area.Left != 0 || area.Top != 0 || area.Right != width || area.Bottom != height)
            throw new InvalidOperationException($"Expected {width}x{height} client, got {area.Right}x{area.Bottom}.");
    }

    internal Edge[] Pump()
    {
        CheckThread();
        if (disposed) return [];
        // Bound posted traffic without dropping input. Synchronous callbacks
        // can also run inside PeekMessageW when the posted queue is empty.
        for (int i = 0; i < 128 && !Closed && PeekMessageW(out var message, Handle, 0, 0, 1); i++)
        {
            if (message.Id == 0x0012) { Stop("WM_QUIT"); break; }
            DispatchMessageW(ref message);
        }
        Observe();
        if (Closed)
        {
            ReleasePointer();
            return [];
        }
        if (!Focused || edges.Count == 0) return [];
        var result = edges.ToArray();
        edges.Clear();
        return result;
    }

    private static Edge Pointer(bool down, nint position) =>
        new(down ? EdgeKind.Capture : EdgeKind.Uncapture, 1, true,
            unchecked((short)position), unchecked((short)(position >> 16)), false);

    private void ReleasePointer()
    {
        held = false; // WM_CAPTURECHANGED can run synchronously inside ReleaseCapture.
        if (Handle != 0 && GetCapture() == Handle && !ReleaseCapture())
            throw Error(nameof(ReleaseCapture));
    }

    private void Button(bool down, nint position)
    {
        if (Closed || !Focused) return;
        seenFocus = true;
        if (edges.Count >= MaxEdges) { Stop("input overflow"); return; }
        if (down)
        {
            if (held) { Stop("duplicate mouse down"); return; }
            SetCapture(Handle);
            if (GetCapture() != Handle) { Stop("SetCapture failed"); return; }
            held = true;
        }
        else
        {
            if (!held) return;
            if (GetCapture() != Handle) { Stop("lost mouse capture"); return; }
            ReleasePointer();
        }
        if (!Closed) edges.Add(Pointer(down, position));
    }

    private nint Dispatch(nint hwnd, uint message, nuint key, nint data)
    {
        try
        {
            switch (message)
            {
                case 0x0010: Stop("WM_CLOSE"); return 0; // Keep HWND alive through LiveClose.
                case 0x0002: Stop("WM_DESTROY"); return 0;
                case 0x0100 or 0x0104 when key == 27: Stop("Escape"); return 0;
                case 0x0007 when GetForegroundWindow() == hwnd: seenFocus = true; break; // WM_SETFOCUS
                case 0x0008: Stop("WM_KILLFOCUS"); break;
                case 0x001c when key == 0 && seenFocus: Stop("deactivated"); break;
                case 0x0005 when key == 1: Stop("minimized"); break;
                case 0x001f: Stop("WM_CANCELMODE"); break;
                case 0x0215 when held: held = false; Stop("WM_CAPTURECHANGED"); break;
                case 0x0201: Button(true, data); return 0;
                case 0x0202: Button(false, data); return 0;
            }
            return DefWindowProcW(hwnd, message, key, data);
        }
        catch (Exception ex)
        {
            callbackFailure ??= ex;
            Stop("callback failed");
            return 0;
        }
    }

    private static bool Complete(Receipt receipt, uint count, ulong previous) =>
        receipt.Frame > previous && receipt.Device != 0 && receipt.Epoch != 0 && receipt.Completion != 0 &&
        receipt.Records == count && receipt.DrawCalls != 0 &&
        receipt.Submitted == 1 && receipt.Readback == 1 && receipt.Presented == 1;

    internal Receipt Draw(ReadOnlySpan<uint> rows, byte[] pixels)
    {
        CheckThread();
        ValidateWindow();
        if (rows.Length == 0 || rows.Length % Stride != 0 || rows.Length > GameFrame.MaxSprites * Stride)
            throw new ArgumentException($"Expected 1..128 headerless ten-word records, got {rows.Length} words.");
        if (pixels.Length != pixelBytes)
            throw new ArgumentException($"Expected {pixelBytes} RGBA bytes, got {pixels.Length}.");
        uint count = (uint)(rows.Length / Stride);
        uint status = LiveDraw(ref MemoryMarshal.GetReference(rows), count, pixels, (ulong)pixelBytes, out var receipt);
        if (status != 0 || !Complete(receipt, count, lastFrame))
            throw Failure(nameof(LiveDraw), status, $"requested={count}, {receipt}");
        ValidateWindow();
        lastFrame = receipt.Frame;
        return receipt;
    }

    public void Dispose()
    {
        CheckThread();
        if (disposed) return;
        Stop("disposed");
        var errors = new List<Exception>();
        try { ReleasePointer(); }
        catch (Exception ex) { errors.Add(ex); }
        if (opened)
        {
            uint status = LiveClose();
            if (status != 0)
            {
                // 2301 means the runtime still owns the HWND after its drain
                // timeout. Retry once on the owner thread. A second failure
                // leaves this object rooted and allows a later Dispose retry.
                var first = Failure(nameof(LiveClose), status, StopReason!);
                uint retry = LiveClose();
                if (retry != 0)
                {
                    errors.Add(first);
                    errors.Add(Failure(nameof(LiveClose), retry, "retry, HWND retained"));
                    throw new AggregateException("Native shutdown incomplete.", errors);
                }
                if (status != 2301) errors.Add(first);
            }
            opened = false;
        }
        disposed = true;
        if (Handle != 0 && !DestroyWindow(Handle)) errors.Add(Error(nameof(DestroyWindow)));
        else Handle = 0;
        if (registered && !UnregisterClassW(ClassName, module)) errors.Add(Error(nameof(UnregisterClassW)));
        else Interlocked.CompareExchange(ref current, null, this);
        if (previousDpi != 0 && SetThreadDpiAwarenessContext(previousDpi) == 0)
            errors.Add(Error("restore thread DPI"));
        if (errors.Count != 0) throw new AggregateException("Live surface cleanup failed.", errors);
    }
}
