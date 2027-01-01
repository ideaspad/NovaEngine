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

// Keep the S2 owner-thread and cancellation protocol. The optional second HWND
// serves as a full-size DXGI target only. Only the visible client gets input.
internal sealed partial class Surface : IDisposable
{
    private const string ClassName = "Nova.Play.Live.Surface";
    private const int Stride = 10, MaxEdges = 64;
    private const uint InactiveToolWindow = 0x08000080; // WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW
    internal const int MaxRecords = 65536;
    private static Surface? current;
    private readonly int owner = Environment.CurrentManagedThreadId;
    private readonly Viewport viewport;
    private readonly byte[]? preview;
    private nint gpuWindow;
    private bool repaint, hasPreview;
    internal int Width => viewport.Width;
    internal int Height => viewport.Height;
    internal int ClientWidth => viewport.ClientWidth;
    internal int ClientHeight => viewport.ClientHeight;
    internal int Divisor => viewport.Divisor;
    internal int PhaseX => viewport.PhaseX;
    internal int PhaseY => viewport.PhaseY;
    internal bool Scaled => Divisor != 1;
    internal bool Separate => preview != null;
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
    internal bool Passive { get; }
    internal bool Focused => !Closed && Handle != 0 && GetForegroundWindow() == Handle && GetFocus() == Handle;
    private bool UnexpectedFocus => GetForegroundWindow() == Handle || GetFocus() == Handle;
    // Readiness of a passive capture never proves foreground input or focus recovery.
    internal bool Ready => Passive
        ? !Closed && Handle != 0 && IsWindowVisible(Handle) && !IsIconic(Handle) && !UnexpectedFocus
        : Focused;

    internal Surface(int width, int height, string title, string artDirectory, string compatibility,
                     string deliverySha256, ulong firstGuid,
                     int divisor = 0, int phaseX = 0, int phaseY = 0, bool passive = false, bool separate = false)
    {
        if (!OperatingSystem.IsWindows() || RuntimeInformation.ProcessArchitecture != Architecture.X64)
            throw new PlatformNotSupportedException("LiveDirect requires Windows x64.");
        if (string.IsNullOrWhiteSpace(title) || title.Contains('\0')) throw new ArgumentException(nameof(title));
        if (!ValidDigest(compatibility) || !ValidDigest(deliverySha256) || firstGuid == 0)
            throw new ArgumentException("Expected two SHA-256 hex strings and a nonzero first GUID.");
        string art = Path.GetFullPath(artDirectory);
        if (!Directory.Exists(art)) throw new DirectoryNotFoundException(art);
        Passive = passive;
        procedure = Dispatch;
        // Root the callback until both the HWND and its class are gone.
        if (Interlocked.CompareExchange(ref current, this, null) != null)
            throw new InvalidOperationException("Another live surface already owns the renderer.");
        try
        {
            previousDpi = SetThreadDpiAwarenessContext(-4); // Per-monitor v2, this thread only.
            if (previousDpi == 0) throw Error(nameof(SetThreadDpiAwarenessContext));
            if (!SystemParametersInfoW(0x30, 0, out var area, 0)) throw Error("SPI_GETWORKAREA");
            int availableWidth = checked(area.Right - area.Left);
            int availableHeight = checked(area.Bottom - area.Top);
            viewport = new Viewport(width, height, availableWidth, availableHeight, divisor, phaseX, phaseY);
            int x = area.Left + (availableWidth - ClientWidth) / 2;
            int y = area.Top + (availableHeight - ClientHeight) / 2;
            preview = CreatePreview(viewport, separate);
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
            Handle = CreateWindowExW(Passive ? InactiveToolWindow : 0, ClassName, title, 0x80000000, x, y,
                                     ClientWidth, ClientHeight, 0, 0, module, 0);
            if (Handle == 0) throw Error(nameof(CreateWindowExW));
            if (Separate)
            {
                // Never show, activate, or route input from the DXGI backing window.
                // STATIC has its own procedure, independent of our input callback.
                gpuWindow = CreateWindowExW(InactiveToolWindow, "STATIC", "", 0x80000000,
                                            0, 0, width, height, 0, 0, module, 0);
                if (gpuWindow == 0) throw Error("CreateWindowExW (GPU target)");
            }
            if (Passive)
            {
                // HWND_TOP in the ordinary window band. No topmost style or activation.
                const uint showOnly = 0x0001 | 0x0002 | 0x0010 | 0x0040 | 0x0200;
                if (!SetWindowPos(Handle, 0, 0, 0, 0, 0, showOnly)) throw Error(nameof(SetWindowPos));
            }
            else ShowWindow(Handle, 1); // SW_SHOWNORMAL. Let the system decide activation.
            deadline = Environment.TickCount64 + 5000;
            ValidateWindow();
            uint status = LiveOpen(Separate ? gpuWindow : Handle, (uint)width, (uint)height,
                                   art, compatibility, deliverySha256, firstGuid);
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

    [DllImport(User, ExactSpelling = true, SetLastError = true)]
    private static extern bool SetWindowPos(nint hwnd, nint after, int x, int y, int width, int height, uint flags);

    [DllImport(User, ExactSpelling = true)]
    private static extern uint InSendMessageEx(nint reserved);

    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewDraw([In] ref uint rows, uint count, [Out] byte[] rgba,
                                        ulong bytes, out Receipt receipt);

    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewBlit(nint hwnd, int width, int height, [In] byte[] bgra, int bytes);

    [DefaultDllImportSearchPaths(LocalDll)]
    [DllImport(Direct, ExactSpelling = true, CallingConvention = CallingConvention.Cdecl)]
    private static extern uint ViewClose();

    private static Win32Exception Error(string operation) => new(Marshal.GetLastPInvokeError(), operation);

    private InvalidOperationException Failure(string operation, uint code, string detail) =>
        new($"{operation} failed (code={code}, stage={code / 100}, status={code % 100}, " +
            $"hwnd=0x{Handle:x}, canvas={Width}x{Height}, client={ClientWidth}x{ClientHeight}, lastFrame={lastFrame}, {detail}).");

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
        else if (Passive)
        {
            if (UnexpectedFocus) Stop("passive window acquired focus");
        }
        else if (Focused) seenFocus = true;
        else if (seenFocus) Stop("lost foreground");
        else if (Environment.TickCount64 >= deadline) Stop("foreground timeout");
        if (held && GetCapture() != Handle) Stop("lost mouse capture");
    }

    private void ValidateWindow()
    {
        Observe();
        if (Closed) throw new InvalidOperationException($"Window stopped ({StopReason}).");
        CheckExtent(Handle, ClientWidth, ClientHeight);
        if (Separate)
        {
            if (IsWindowVisible(gpuWindow) || IsIconic(gpuWindow))
                throw new InvalidOperationException("Backing window state changed.");
            CheckExtent(gpuWindow, Width, Height);
        }
    }

    private static void CheckExtent(nint hwnd, int width, int height)
    {
        if (!GetClientRect(hwnd, out var area)) throw Error(nameof(GetClientRect));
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
        if (repaint && hasPreview && Ready) Blit();
        if (!Ready || edges.Count == 0) return [];
        var result = edges.ToArray();
        edges.Clear();
        return result;
    }

    private Edge Pointer(bool down, nint position) =>
        new(down ? EdgeKind.Capture : EdgeKind.Uncapture, 1, true,
            viewport.CanvasX(unchecked((short)position)),
            viewport.CanvasY(unchecked((short)(position >> 16))), false);

    private void ReleasePointer()
    {
        held = false; // WM_CAPTURECHANGED can run synchronously inside ReleaseCapture.
        if (Handle != 0 && GetCapture() == Handle && !ReleaseCapture())
            throw Error(nameof(ReleaseCapture));
    }

    // The S2 harness uses synchronous SendMessageTimeoutW with exactly these
    // flags. Queued hardware events, posts, callbacks and late replies cannot
    // count as test edges. The driver separately verifies each requested edge.
    private static bool DirectedButton(bool down, nuint flags, uint sendState) =>
        sendState == 1 && flags == (down ? 1u : 0u); // ISMEX_SEND, MK_LBUTTON

    private void Button(bool down, nuint flags, nint position)
    {
        if (Passive && !DirectedButton(down, flags, InSendMessageEx(0))) return;
        if (!Ready) return;
        if (!Passive) seenFocus = true;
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
                case 0x000f when hasPreview: repaint = true; break; // WM_PAINT, never advance gameplay
                case 0x0010: Stop("WM_CLOSE"); return 0; // Keep HWND alive through ViewClose.
                case 0x0002: Stop("WM_DESTROY"); return 0;
                case 0x0100 or 0x0104 when key == 27: Stop("Escape"); return 0;
                case 0x0021 when Passive: return 4; // WM_MOUSEACTIVATE: MA_NOACTIVATEANDEAT
                case 0x024b when Passive: return 3; // WM_POINTERACTIVATE: PA_NOACTIVATE
                case 0x0006 when Passive && (key & 0xffff) != 0: // WM_ACTIVATE
                case 0x0007 when Passive: Stop("passive window acquired focus"); return 0;
                case 0x0007 when GetForegroundWindow() == hwnd: seenFocus = true; break; // WM_SETFOCUS
                case 0x0008: Stop("WM_KILLFOCUS"); break;
                case 0x001c when key == 0 && seenFocus: Stop("deactivated"); break;
                case 0x0005 when key == 1: Stop("minimized"); break;
                case 0x001f: Stop("WM_CANCELMODE"); break;
                case 0x0215 when held: held = false; Stop("WM_CAPTURECHANGED"); break;
                case 0x0201: Button(true, key, data); return 0;
                case 0x0202: Button(false, key, data); return 0;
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

    private static byte[]? CreatePreview(Viewport view, bool separate) =>
        view.Divisor != 1 || separate ? new byte[view.ClientBytes] : null;

    // Withholding leaves the previous image intact, including its WM_PAINT
    // eligibility. Nothing from the new readback may reach the visible HWND.
    private bool ProjectPreview(byte[] pixels, bool withhold)
    {
        if (preview == null || withhold) return false;
        hasPreview = false;
        viewport.Project(pixels, preview);
        return true;
    }

    private void Blit()
    {
        if (preview == null) throw new InvalidOperationException("No separate client.");
        repaint = false;
        uint status = ViewBlit(Handle, ClientWidth, ClientHeight, preview, preview.Length);
        if (status != 0) throw Failure(nameof(ViewBlit), status, "visible preview failed");
    }

    internal static uint RecordCount(int words)
    {
        if (words <= 0 || words % Stride != 0 || words > MaxRecords * Stride)
            throw new ArgumentException($"Expected 1..{MaxRecords} headerless ten-word records, got {words} words.");
        return (uint)(words / Stride);
    }

    internal Receipt Draw(ReadOnlySpan<uint> rows, byte[] pixels, bool withhold = false)
    {
        CheckThread();
        if (withhold && (!Separate || !hasPreview))
            throw new InvalidOperationException("Withholding requires an earlier visible preview on a separate client.");
        ValidateWindow();
        if (!Ready) throw new InvalidOperationException("Window unavailable for presentation.");
        uint count = RecordCount(rows.Length);
        if (pixels.Length != viewport.CanvasBytes)
            throw new ArgumentException($"Expected {viewport.CanvasBytes} RGBA bytes, got {pixels.Length}.");
        uint status = ViewDraw(ref MemoryMarshal.GetReference(rows), count, pixels, (ulong)pixels.Length, out var receipt);
        if (status != 0 || !Complete(receipt, count, lastFrame))
            throw Failure(nameof(ViewDraw), status, $"requested={count}, {receipt}");
        lastFrame = receipt.Frame;
        ValidateWindow();
        // The receipt always describes the actual GPU work. A withheld
        // preview still advances the GPU frame, never the visible version.
        if (ProjectPreview(pixels, withhold))
        {
            Blit();
            hasPreview = true;
            ValidateWindow();
        }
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
            uint status = ViewClose();
            if (status != 0)
            {
                // 2301 means the runtime still owns the HWND after its drain
                // timeout. Retry once on the owner thread. A second failure
                // leaves this object rooted and allows a later Dispose retry.
                var first = Failure(nameof(ViewClose), status, StopReason!);
                uint retry = ViewClose();
                if (retry != 0)
                {
                    errors.Add(first);
                    errors.Add(Failure(nameof(ViewClose), retry, "retry, HWND retained"));
                    throw new AggregateException("Native shutdown incomplete.", errors);
                }
                if (status != 2301) errors.Add(first);
            }
            opened = false;
        }
        disposed = true;
        if (gpuWindow != 0 && !DestroyWindow(gpuWindow)) errors.Add(Error("DestroyWindow (GPU target)"));
        else gpuWindow = 0;
        if (Handle != 0 && !DestroyWindow(Handle)) errors.Add(Error(nameof(DestroyWindow)));
        else Handle = 0;
        if (registered && !UnregisterClassW(ClassName, module)) errors.Add(Error(nameof(UnregisterClassW)));
        else Interlocked.CompareExchange(ref current, null, this);
        if (previousDpi != 0 && SetThreadDpiAwarenessContext(previousDpi) == 0)
            errors.Add(Error("restore thread DPI"));
        if (errors.Count != 0) throw new AggregateException("Live surface cleanup failed.", errors);
    }
}
