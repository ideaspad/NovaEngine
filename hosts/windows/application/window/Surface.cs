#nullable enable
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Nova.Gameplay;

namespace Nova.Application;

[StructLayout(LayoutKind.Sequential)]
internal readonly record struct Receipt(ulong Frame, ulong Device, ulong Epoch, ulong Completion,
    uint Vendor, uint Adapter, uint Records, uint DrawCalls, uint Submitted, uint Readback, uint Presented);

// Only the visible window receives input. Preview can use a separate full-size GPU target.
internal sealed partial class Surface : IDisposable
{
    private const string ClassName = "Nova.Application.Surface";
    private const int Stride = 10, MaxEdges = 64;
    private const uint InactiveToolWindow = 0x08000080; // WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW
    internal const int MaxRecords = GameFrame.MaxSprites;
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
    private readonly WindowAccess access = new();
    private nint module, previousDpi;
    private bool registered, opened, held, disposed;
    private ulong lastFrame, lastCompletion;
    private Exception? callbackFailure;
    internal nint Handle { get; private set; }
    internal bool Closed => StopReason != null;
    internal string? StopReason { get; private set; }
    internal bool Focused => !Closed && Handle != 0 && GetForegroundWindow() == Handle && GetFocus() == Handle;
    internal bool Ready => !Closed && access.Ready;
    internal bool IsSuspended => !Closed && !access.Ready;
    internal ulong CancelCount => access.CancelCount;
    internal Receipt LastGpuReceipt { get; private set; }

#if NOVA_PACK_ONLY
    internal bool Passive => false;
#else
    private readonly SourceImages images;
    private readonly string originalTitle;
    internal bool Passive { get; }
    internal int RefreshCount { get; private set; }
    internal string[] ImagePins => images.Pins;

    private static string ReloadTitle(string title, string? reason)
    {
        if (reason == null) return title;
        int size = Math.Min(240, reason.Length);
        if (size > 0 && char.IsHighSurrogate(reason[size - 1])) --size;
        Span<char> summary = stackalloc char[size];
        for (int i = 0; i < size; ++i)
            summary[i] = char.IsControl(reason[i]) ? ' ' : reason[i];
        string tail = size < reason.Length ? "…" : "";
        return $"F5 重读失败 · {summary}{tail} · {title}";
    }

    // Keep diagnostics out of gameplay pixels and leave the current focus intact.
    internal void ReportReload(string? reason)
    {
        CheckThread();
        if (!Closed && !SetWindowTextW(Handle, ReloadTitle(originalTitle, reason)))
            throw Error(nameof(SetWindowTextW));
    }

    internal int ReloadImages()
    {
        CheckThread();
        if (!opened || Closed) throw new InvalidOperationException("No open window.");
        return images.Reload(ViewImages);
    }
#endif

    internal Surface(int width, int height, string title, string artDirectory, string compatibility,
                     string deliverySha256, ulong firstGuid,
                     int divisor = 0, int phaseX = 0, int phaseY = 0, bool passive = false, bool separate = false,
#if !NOVA_PACK_ONLY
                     bool realtimePreview = false,
#endif
                     string[]? slots = null)
    {
        if (!OperatingSystem.IsWindows() || RuntimeInformation.ProcessArchitecture != Architecture.X64)
            throw new PlatformNotSupportedException("NovaSurface requires Windows x64.");
        if (string.IsNullOrWhiteSpace(title) || title.Contains('\0')) throw new ArgumentException(nameof(title));
        if (!ValidDigest(compatibility) || !ValidDigest(deliverySha256) || firstGuid == 0)
            throw new ArgumentException("Expected two SHA-256 hex strings and a nonzero first GUID.");
        string art = Path.GetFullPath(artDirectory);
        if (!Directory.Exists(art)) throw new DirectoryNotFoundException(art);
#if NOVA_PACK_ONLY
        if (passive || separate || slots != null || phaseX != 0 || phaseY != 0)
            throw new ArgumentException("Unexpected player window options.");
#else
        Passive = passive;
        originalTitle = title;
        images = new SourceImages(art, slots ?? throw new ArgumentNullException(nameof(slots)));
#endif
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
#if NOVA_PACK_ONLY
            // Present directly to the client. The player adapter samples phase (0, 0).
            preview = null;
#else
            // An explicit session still owns its projection, even with default sampling options.
            bool direct = realtimePreview && !passive && !separate && phaseX == 0 && phaseY == 0;
            preview = direct ? null : CreatePreview(viewport, separate);
#endif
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
            Handle = CreateWindowExW(passive ? InactiveToolWindow : 0, ClassName, title, 0x80000000, x, y,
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
#if !NOVA_PACK_ONLY
            if (Passive)
            {
                // HWND_TOP in the ordinary window band. No topmost style or activation.
                const uint showOnly = 0x0001 | 0x0002 | 0x0010 | 0x0040 | 0x0200;
                if (!SetWindowPos(Handle, 0, 0, 0, 0, 0, showOnly)) throw Error(nameof(SetWindowPos));
            }
            else
#endif
                ShowWindow(Handle, 1); // SW_SHOWNORMAL. Let the system decide activation.

            uint status = LiveOpen(Separate ? gpuWindow : Handle, (uint)width, (uint)height,
                                   art, compatibility, deliverySha256, firstGuid);
            opened = true; // Native cleanup also covers a partially opened device.
            if (status != 0) throw Failure(nameof(LiveOpen), status, $"art={art}, firstGuid={firstGuid:x16}");
#if !NOVA_PACK_ONLY
            ReloadImages();
#endif
            Observe();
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

    internal void CancelInput()
    {
        CheckThread();
        access.Cancel();
        edges.Clear();
        ReleasePointer();
    }

    internal ulong FrameElapsed(ulong raw)
    {
        CheckThread();
        return Closed ? 0 : access.Elapsed(raw);
    }

    private void Suspend()
    {
        access.Observe(false);
        edges.Clear();
        if (held) ReleasePointer();
    }

    private bool Available()
    {
        if (Closed || Handle == 0 || !IsWindowVisible(Handle) || IsIconic(Handle)) return false;
#if !NOVA_PACK_ONLY
        if (Passive)
        {
            if (GetForegroundWindow() != Handle && GetFocus() != Handle) return true;
            Stop("passive window acquired focus");
            return false;
        }
#endif
        return Focused;
    }

    private void Observe()
    {
        if (callbackFailure != null) throw new InvalidOperationException("Win32 callback failed.", callbackFailure);
        if (!Available())
        {
            Suspend();
            return;
        }
        if (held && GetCapture() != Handle) CancelInput();
        access.Observe(true);
    }

    private bool ValidateWindow()
    {
        Observe();
        if (!Ready) return false;
        CheckExtent(Handle, ClientWidth, ClientHeight);
        if (Separate)
        {
            if (IsWindowVisible(gpuWindow) || IsIconic(gpuWindow))
                throw new InvalidOperationException("Backing window state changed.");
            CheckExtent(gpuWindow, Width, Height);
        }
        return true;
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
        Observe();
        // Bound posted traffic. Synchronous messages can also run inside
        // PeekMessageW, even when there is no posted message to dispatch.
        for (int i = 0; i < 128 && !Closed && PeekMessageW(out var message, Handle, 0, 0, 1); i++)
        {
            if (message.Id == 0x0012) { Stop("WM_QUIT"); break; }
            bool input = message.Id is 0x0201 or 0x0202;
#if !NOVA_PACK_ONLY
            input |= message.Id == 0x0100 && message.Key == 0x74;
#endif
            if (input && !access.AcceptQueued(message.Time, GetTickCount64())) continue;
            DispatchMessageW(ref message);
        }
        Observe();
        if (!Ready) return [];
        if (repaint && hasPreview && access.Displayed && !Blit()) return [];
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

#if !NOVA_PACK_ONLY
    private static bool DirectedButton(bool down, nuint flags, uint sendState) =>
        sendState == 1 && flags == (down ? 1u : 0u); // ISMEX_SEND, MK_LBUTTON
#endif

    private bool CanInteract()
    {
        if (!access.Displayed) return false;
        if (Available()) return true;
        Suspend();
        return false;
    }

    private void Button(bool down, nuint flags, nint position)
    {
#if !NOVA_PACK_ONLY
        if (Passive && !DirectedButton(down, flags, InSendMessageEx(0))) return;
#endif
        if (!CanInteract()) return;
        if (edges.Count >= MaxEdges) { Stop("input overflow"); return; }
        if (down)
        {
            if (held) { CancelInput(); return; }
            SetCapture(Handle);
            if (GetCapture() != Handle) { CancelInput(); return; }
            held = true;
        }
        else
        {
            if (!held) return;
            if (GetCapture() != Handle) { CancelInput(); return; }
            ReleasePointer();
        }
        // Capture changes can synchronously enter this window procedure.
        if (CanInteract()) edges.Add(Pointer(down, position));
        else if (held) ReleasePointer();
    }

    private nint Dispatch(nint hwnd, uint message, nuint key, nint data)
    {
        try
        {
            switch (message)
            {
                case 0x000f when hasPreview: repaint = true; break; // WM_PAINT
                case 0x0010: Stop("WM_CLOSE"); return 0; // Retain HWND through ViewClose.
                case 0x0002: Stop("WM_DESTROY"); return 0;
                case 0x0100 or 0x0104 when key == 27: Stop("Escape"); return 0;
#if !NOVA_PACK_ONLY
                case 0x0021 when Passive: return 4; // MA_NOACTIVATEANDEAT
                case 0x024b when Passive: return 3; // PA_NOACTIVATE
                case 0x0006 when Passive && (key & 0xffff) != 0:
                case 0x0007 when Passive: Stop("passive window acquired focus"); return 0;
                case 0x0100 when key == 0x74: // F5, ignore auto-repeat
                    if ((data & (1 << 30)) == 0 && (!Passive || InSendMessageEx(0) == 1) && CanInteract())
                        RefreshCount = checked(RefreshCount + 1);
                    return 0;
#endif
                case 0x0008: // WM_KILLFOCUS
                case 0x0006 when (key & 0xffff) == 0: // WA_INACTIVE
                case 0x001c when key == 0: // WM_ACTIVATEAPP
                case 0x0018 when key == 0: // WM_SHOWWINDOW
                case 0x0005 when key == 1: // SIZE_MINIMIZED
                    Suspend();
                    break;
                case 0x001f: // WM_CANCELMODE
                case 0x0215 when held: // WM_CAPTURECHANGED
                    CancelInput();
                    break;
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

    private bool Submitted(Receipt receipt, uint count) =>
        receipt.Frame > lastFrame && receipt.Device != 0 && receipt.Epoch != 0 && receipt.Completion > lastCompletion &&
        receipt.Records == count && receipt.DrawCalls != 0 && receipt.Submitted == 1;

    private static byte[]? CreatePreview(Viewport view, bool separate) =>
        view.Divisor != 1 || separate ? new byte[view.ClientBytes] : null;

    private bool Blit()
    {
        if (preview == null) throw new InvalidOperationException("No separate client.");
        repaint = false;
        uint status = ViewBlit(Handle, ClientWidth, ClientHeight, preview, preview.Length);
        if (status == 104 && !Available())
        {
            // A minimize can land between checking the client and copying it.
            Suspend();
            return false;
        }
        if (status != 0) throw Failure(nameof(ViewBlit), status, "visible preview failed");
        return true;
    }

    internal static uint RecordCount(int words)
    {
        if (words <= 0 || words % Stride != 0 || words > MaxRecords * Stride)
            throw new ArgumentException($"Expected 1..{MaxRecords} headerless ten-word records, got {words} words.");
        return (uint)(words / Stride);
    }

    internal Receipt Draw(ReadOnlySpan<uint> rows, byte[] pixels)
    {
        CheckThread();
        LastGpuReceipt = default;
        ObjectDisposedException.ThrowIf(disposed, this);
        uint count = RecordCount(rows.Length);
        if (pixels.Length != viewport.CanvasBytes)
            throw new ArgumentException($"Expected {viewport.CanvasBytes} RGBA bytes, got {pixels.Length}.");

        if (!ValidateWindow()) return default;
        ulong generation = CancelCount;
        uint status = ViewDraw(ref MemoryMarshal.GetReference(rows), count, pixels, (ulong)pixels.Length, out var receipt);
        LastGpuReceipt = receipt;
        if (!Submitted(receipt, count))
            throw Failure(nameof(ViewDraw), status, $"requested={count}, {receipt}");
        lastFrame = receipt.Frame;
        lastCompletion = receipt.Completion;
        if (status == 1701 && receipt.Presented == 0)
        {
            // DXGI occlusion consumed the GPU sequence. The owner can submit
            // the same records again after pumping, without repeating game logic.
            CancelInput();
            return receipt;
        }
        if (status != 0 || receipt.Readback != 1 || receipt.Presented != 1)
            throw Failure(nameof(ViewDraw), status, $"requested={count}, {receipt}");

        if (!ValidateWindow() || generation != CancelCount)
            return receipt with { Presented = 0 };
        if (preview != null)
        {
            hasPreview = false;
            viewport.Project(pixels, preview);
            if (!ValidateWindow() || generation != CancelCount)
                return receipt with { Presented = 0 };
            if (!Blit() || !ValidateWindow() || generation != CancelCount)
                return receipt with { Presented = 0 };
            hasPreview = true;
        }
        access.Publish(GetTickCount64());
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
            // The preview display can still own a pending fence. Keep both
            // HWNDs rooted while waiting, with a bounded retry interval.
            if (status == 2401)
            {
                ulong start = GetTickCount64();
                do
                {
                    Thread.Sleep(2);
                    status = ViewClose();
                }
                while (status == 2401 && GetTickCount64() - start < 3000);
            }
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
                if (status is not (2301 or 2401)) errors.Add(first);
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
