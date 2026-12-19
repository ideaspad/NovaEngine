#include "windows_host.hpp"

#include "internal/win32_glyph.hpp"
#include "key_codes.hpp"
#include "runtime_app.hpp"
#include "windows_device.hpp"
#include "windows_manifest_wiring.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <imm.h>

#include <stdio.h>

namespace nova::windows {
namespace {
void Report(const char* stage, const Error& error) noexcept;

using runtime2d::Runtime2DApp;
using runtime2d::RuntimeFrameResultCode;

struct Clock {
    LARGE_INTEGER frequency{};
    uint64_t Now() const noexcept {
        LARGE_INTEGER value{};
        QueryPerformanceCounter(&value);
        const auto q = static_cast<uint64_t>(value.QuadPart);
        const auto f = static_cast<uint64_t>(frequency.QuadPart);
        return (q / f) * 1000000u + ((q % f) * 1000000u) / f;
    }
};

[[nodiscard]] uint32_t KeyCode(WPARAM key, LPARAM flags) noexcept {
    using input::ControlCode;
    using input::PhysicalKey;
    const bool extended = (flags & (1u << 24u)) != 0;
    switch (key) {
        case VK_SHIFT:
            return ControlCode(((flags >> 16) & 0xff) == 0x36 ? PhysicalKey::ShiftRight : PhysicalKey::ShiftLeft);
        case VK_CONTROL: return ControlCode(extended ? PhysicalKey::ControlRight : PhysicalKey::ControlLeft);
        case VK_MENU: return ControlCode(extended ? PhysicalKey::AltRight : PhysicalKey::AltLeft);
        case VK_RETURN: return ControlCode(extended ? PhysicalKey::NumpadEnter : PhysicalKey::Enter);
        case VK_LWIN: return ControlCode(PhysicalKey::MetaLeft);
        case VK_RWIN: return ControlCode(PhysicalKey::MetaRight);
        case VK_APPS: return ControlCode(PhysicalKey::ContextMenu);
        case VK_PROCESSKEY:
        case VK_PACKET: return 0;
        default: return key < 256 ? static_cast<uint32_t>(key) : 0;
    }
}

[[nodiscard]] uint32_t Modifiers() noexcept {
    return (GetKeyState(VK_SHIFT) < 0 ? input::kModShift : 0u) |
           (GetKeyState(VK_CONTROL) < 0 ? input::kModCtrl : 0u) |
           (GetKeyState(VK_MENU) < 0 ? input::kModAlt : 0u) |
           (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0 ? input::kModMeta : 0u) |
           ((GetKeyState(VK_CAPITAL) & 1) ? input::kModCapsLock : 0u) |
           ((GetKeyState(VK_NUMLOCK) & 1) ? input::kModNumLock : 0u);
}

struct Host {
    Clock clock{};
    Runtime2DApp app;
    WindowsColdStartState coldStart{};
    ui::Win32GlyphRasterizer glyphs;
    wchar_t composition[1024]{};
    char utf8[3072]{};
    wchar_t highSurrogate = 0;
    bool quit = false;
    bool dirty = true;
    bool hidden = false;
    bool redraw = true;
    bool inputError = false;
    bool focused = false;
    bool retry = false;
    bool capturing = false;
    uint64_t previousUs = 0;
#if defined(NOVA_WIN32_HOST_TRACE)
    uint32_t observedKey = 0;
    uint32_t buttonDowns = 0;
    uint32_t buttonUps = 0;
    uint32_t wheelEvents = 0;
    uint32_t focusLosses = 0;
    uint32_t busy = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    unsigned dpi = 0;
#endif

    [[nodiscard]] bool AcceptsInput() const noexcept {
        return app.IsInitialized() && focused && !dirty && !redraw && !hidden && !app.IsHostBlocked();
    }

    void Observe(Result<void> result) noexcept {
        if (!result && result.GetError().code != ErrorCode::DeviceLost) {
            Report("input", result.GetError());
            inputError = true;
        }
    }

    void Text(const wchar_t* text, int units, DWORD kind) noexcept {
        if (!app.WantsTextInput()) {
            return;
        }
        if (!units) {
            Observe(app.ImeCancelComposition());
            return;
        }
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, units, utf8, sizeof(utf8),
                                              nullptr, nullptr);
        if (!bytes) {
            Observe(app.ImeCancelComposition());
            return;
        }
        const StringView value(utf8, static_cast<size_t>(bytes));
        if (kind == GCS_COMPSTR) {
            Observe(app.ImeSetComposition(value));
        } else if (kind == GCS_RESULTSTR) {
            Observe(app.ImeCommitComposition(value));
        } else {
            Observe(app.FeedTextInput(value));
        }
    }

    void Ime(HWND window, LPARAM flags) noexcept {
        const HIMC context = ImmGetContext(window);
        if (!context) {
            return;
        }
        const DWORD kinds[]{GCS_RESULTSTR, GCS_COMPSTR};
        for (const DWORD kind : kinds) {
            if (flags & kind) {
                const LONG bytes = ImmGetCompositionStringW(context, kind, nullptr, 0);
                if (bytes < 0 || bytes > static_cast<LONG>(sizeof(composition)) || (bytes & 1) ||
                    (bytes && ImmGetCompositionStringW(context, kind, composition, sizeof(composition)) != bytes)) {
                    Observe(app.ImeCancelComposition());
                    break;
                }
                Text(composition, bytes / 2, kind);
            }
        }
        ImmReleaseContext(window, context);
    }

    void Character(wchar_t ch) noexcept {
        if (ch >= 0xd800u && ch <= 0xdbffu) {
            highSurrogate = ch;
            return;
        }
        const wchar_t pair[]{highSurrogate, ch};
        highSurrogate = 0;
        if (ch >= 0xdc00u && ch <= 0xdfffu) {
            if (pair[0]) {
                Text(pair, 2, 0);
            }
        } else if (ch >= 32 && ch != 127) {
            Text(&ch, 1, 0);
        }
    }

    void Focus(bool active) noexcept {
        if (focused == active) {
            return;
        }
        focused = active;
#if defined(NOVA_WIN32_HOST_TRACE)
        if (!active) {
            ++focusLosses;
        }
#endif
        redraw = true;
        highSurrogate = 0;
        if (app.IsInitialized()) {
            if (!active && app.WantsTextInput()) {
                Observe(app.ImeCancelComposition());
            }
            Observe(active ? app.OnFocusGained(clock.Now()) : app.OnFocusLost(clock.Now()));
        }
    }

    void Pointer(HWND window, UINT message, WPARAM keys, LPARAM packed) noexcept {
        using input::PhysicalKey;
        // Per-monitor V2 supplies physical client pixels. Runtime2D takes the same
        // coordinate system as UpdateSurface, so no second DPI scaling here.
        POINT p{GET_X_LPARAM(packed), GET_Y_LPARAM(packed)};
        const uint64_t now = clock.Now();
        if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) {
            if (ScreenToClient(window, &p)) {
#if defined(NOVA_WIN32_HOST_TRACE)
                ++wheelEvents;
#endif
                const float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(keys));
                Observe(app.FeedWheel(message == WM_MOUSEHWHEEL ? delta : 0.0f,
                                      message == WM_MOUSEWHEEL ? -delta : 0.0f,
                                      static_cast<float>(p.x), static_cast<float>(p.y), now));
            }
            return;
        }
        const float x = static_cast<float>(p.x);
        const float y = static_cast<float>(p.y);
        if (message == WM_MOUSEMOVE) {
            Observe(app.FeedPointerMove(x, y, 1u, now));
            return;
        }
        const bool down = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN ||
                          message == WM_MBUTTONDOWN || message == WM_XBUTTONDOWN;
        PhysicalKey button = PhysicalKey::MouseLeft;
        if (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) {
            button = PhysicalKey::MouseRight;
        } else if (message == WM_MBUTTONDOWN || message == WM_MBUTTONUP) {
            button = PhysicalKey::MouseMiddle;
        } else if (message == WM_XBUTTONDOWN || message == WM_XBUTTONUP) {
            button = GET_XBUTTON_WPARAM(keys) == XBUTTON1 ? PhysicalKey::MouseBack : PhysicalKey::MouseForward;
        }
        if (down && !capturing) {
            SetCapture(window);
            capturing = GetCapture() == window;
        }
        Observe(app.FeedPointerButton(input::ControlCode(button), down, x, y, 1u, now));
#if defined(NOVA_WIN32_HOST_TRACE)
        down ? ++buttonDowns : ++buttonUps;
#endif
        if (!down && capturing && !(keys & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2))) {
            capturing = false;
            ReleaseCapture();
        }
    }
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(l);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* host = reinterpret_cast<Host*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (host) {
        switch (message) {
            case WM_CLOSE: host->quit = true; return 0;
            case WM_DESTROY: host->quit = true; return 0;
            case WM_SIZE:
            case WM_SHOWWINDOW: host->dirty = true; break;
            case WM_DPICHANGED: {
                const auto* bounds = reinterpret_cast<const RECT*>(l);
                host->dirty = true;
                SetWindowPos(window, nullptr, bounds->left, bounds->top, bounds->right - bounds->left,
                             bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            case WM_SETFOCUS: host->Focus(true); break;
            case WM_KILLFOCUS: host->Focus(false); break;
            case WM_CAPTURECHANGED:
                if (host->capturing && host->app.IsInitialized() && !host->app.IsDeviceLost()) {
                    host->Observe(host->app.FeedPointerCancel(1, 0, 0, host->clock.Now()));
                }
                host->capturing = false;
                break;
            default: break;
        }
        if (host->AcceptsInput()) {
            switch (message) {
                case WM_KEYDOWN:
                case WM_KEYUP:
                case WM_SYSKEYDOWN:
                case WM_SYSKEYUP: {
                    const uint32_t code = KeyCode(w, l);
                    if (code) {
#if defined(NOVA_WIN32_HOST_TRACE)
                        host->observedKey = code;
#endif
                        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
                        const bool repeat = down && (l & (1u << 30)) != 0;
                        host->Observe(host->app.FeedKeyWithModifiers(code, down, repeat, Modifiers(), host->clock.Now()));
                    }
                    break;
                }
                case WM_CHAR: host->Character(static_cast<wchar_t>(w)); return 0;
                case WM_IME_COMPOSITION:
                    if (host->app.WantsTextInput()) {
                        host->Ime(window, l);
                        return 0;
                    }
                    break;
                case WM_IME_ENDCOMPOSITION:
                    if (host->app.WantsTextInput()) {
                        host->Observe(host->app.ImeCancelComposition());
                    }
                    break;
                case WM_LBUTTONDOWN:
                case WM_LBUTTONUP:
                case WM_RBUTTONDOWN:
                case WM_RBUTTONUP:
                case WM_MBUTTONDOWN:
                case WM_MBUTTONUP:
                case WM_XBUTTONDOWN:
                case WM_XBUTTONUP:
                case WM_MOUSEMOVE:
                case WM_MOUSEWHEEL:
                case WM_MOUSEHWHEEL:
                    host->Pointer(window, message, w, l);
                    return message == WM_XBUTTONDOWN || message == WM_XBUTTONUP ? TRUE : 0;
                default: break;
            }
        }
    }
    return DefWindowProcW(window, message, w, l);
}

void Report(const char* stage, const Error& error) noexcept {
    fprintf(stderr, "windows/D3D12 %s error=%u source=%.*s message=%.*s detail=%u\n", stage,
            static_cast<unsigned>(error.code), static_cast<int>(error.sourceTag.Size()),
            error.sourceTag.Data() ? error.sourceTag.Data() : "", static_cast<int>(error.message.Size()),
            error.message.Data() ? error.message.Data() : "", error.position);
}

[[nodiscard]] bool RecoverDevice(Host& host, Graphics& graphics) noexcept {
    host.redraw = true;
    host.retry = false;
    host.app.OnDeviceLost();
    const auto& log = graphics.Diagnostics();
    fprintf(stderr, "windows/D3D12 device lost adapter=%s reason=%lx breadcrumbs=%u\n", log.adapter,
            static_cast<unsigned long>(log.removedReason), log.dredBreadcrumbs);
    graphics.Close();
    const auto opened = graphics.Open();
    if (!opened) {
        Report("reopen", opened.GetError());
        return false;
    }
    const auto rebound = host.app.RebindDevice(graphics.Device());
    if (!rebound) {
        Report("rebind", rebound.GetError());
        host.app.OnDeviceLost();
        graphics.Close();
        return false;
    }
    const auto reboundPres = RebindWindowsColdStartPresentation(host.app, host.coldStart, graphics.Device());
    if (!reboundPres) {
        Report("rebind_presentation", reboundPres.GetError());
        host.app.OnDeviceLost();
        graphics.Close();
        return false;
    }
    host.dirty = true;
    return true;
}

[[nodiscard]] Result<void> Draw(Host& host, Graphics& graphics) noexcept {
    const auto acquired = graphics.Acquire();
    if (!acquired) {
        return acquired.GetError();
    }
    const uint64_t now = host.clock.Now();
    const bool replay = host.retry || host.redraw;
    const auto committed = host.app.LastFrameResult();
    host.app.SetOverrideColorView(acquired.Value());
    const auto code = replay ? host.app.RenderFrameWithResult(acquired.Value()) :
                              host.app.AdvanceFrameWithResult(static_cast<double>(now - host.previousUs) * 1e-6);
    host.app.SetOverrideColorView({});
    if (!host.retry || host.redraw) {
        host.previousUs = now;
    }
    if (code == RuntimeFrameResultCode::FrameSlotBusy) {
#if defined(NOVA_WIN32_HOST_TRACE)
        ++host.busy;
#endif
        host.retry = true;
        return Result<void>::Success();
    }
    if (code == RuntimeFrameResultCode::Failed) {
        const auto error = host.app.LastFrameResult().firstError;
        if (!error.IsOk()) {
            return error;
        }
    }
    if (code != RuntimeFrameResultCode::Presented) {
        return Error{ErrorCode::InvalidState, "Win32", "no submitted output for acquired back buffer"};
    }
    if (replay && committed.frameId != 0u && host.app.LastFrameResult().simTick != committed.simTick) {
        return Error{ErrorCode::InvalidState, "Win32", "redraw advanced the committed simulation tick"};
    }
    const auto presented = graphics.Present(host.app.LastSubmissionToken());
    if (presented) {
#if defined(NOVA_WIN32_HOST_TRACE)
        const auto frame = host.app.Snapshot();
        const auto token = host.app.LastSubmissionToken();
        const auto& stats = graphics.Diagnostics();
        const auto* input = host.app.Input();
        const auto presTel = runtime2d::presentation::QueryRuntimePresentationTelemetry(host.app);
        const StringView top = host.app.TopUiWindowId();
        printf("NOVA_FRAME {\"top\":\"");
        for (size_t i = 0; i < top.Size(); ++i) {
            printf("%02x", static_cast<unsigned>(static_cast<uint8_t>(top.Data()[i])));
        }
        printf("\",\"present\":%u,\"token\":%llu,\"epoch\":%u,\"draws\":%u,\"tick\":%llu,"
               "\"before\":%llu,\"replay\":%d,\"surface\":%llu,\"width\":%u,\"height\":%u,\"dpi\":%u,"
               "\"key\":%u,\"held\":%d,\"down\":%u,\"up\":%u,\"wheel\":%u,\"focusLosses\":%u,"
               "\"busy\":%u,\"glyphs\":%llu,\"font\":%u,\"windows\":%u,\"uiDraws\":%u,"
               "\"x\":%.6f,\"y\":%.6f,\"fatal\":%d,\"errors\":%u,"
               "\"presCatalogMounted\":%d,\"presRecords\":%u,\"presMaterials\":%u,"
               "\"presSpine\":%d,\"presCompute\":%d}\n",
               stats.presents, token.value, token.epoch, frame.lastRenderStats.drawCalls, frame.simTick,
               committed.simTick, replay, host.app.SurfaceVersion(), host.width, host.height, host.dpi, host.observedKey,
               input && input->IsKeyCurrentlyHeld(host.observedKey), host.buttonDowns, host.buttonUps, host.wheelEvents,
               host.focusLosses, host.busy, frame.uiGlyphsRasterized, frame.uiRasterizerBackend, frame.uiWindowStackDepth,
               frame.uiDrawCommands, static_cast<double>(frame.primaryActorX), static_cast<double>(frame.primaryActorY),
               frame.hasFatalError, stats.errors,
               presTel.catalogMounted ? 1 : 0, presTel.catalogRecordCount, presTel.materialActiveCount,
               host.coldStart.spineEnabled ? 1 : 0, host.coldStart.computeEnabled ? 1 : 0);
        fflush(stdout);
#endif
        host.redraw = false;
        host.retry = false;
    }
    return presented;
}

[[nodiscard]] Result<void> UpdateSize(HWND window, Host& host, Graphics& graphics) noexcept {
    RECT rect{};
    if (!GetClientRect(window, &rect)) {
        return Error{ErrorCode::InvalidState, "Win32", "client rectangle unavailable"};
    }
    const bool hidden = !IsWindowVisible(window) || IsIconic(window) || rect.right <= 0 || rect.bottom <= 0;
    if (host.hidden != hidden) {
        const auto changed = host.app.SetSuspendReason(runtime2d::HostSuspendReason::Hidden, hidden, host.clock.Now());
        if (!changed) {
            return changed;
        }
        host.hidden = hidden;
#if defined(NOVA_WIN32_HOST_TRACE)
        printf("NOVA_HIDDEN %d\n", hidden);
        fflush(stdout);
#endif
    }
    host.redraw = true;
    host.retry = false;
    if (!hidden) {
        const auto width = static_cast<uint32_t>(rect.right);
        const auto height = static_cast<uint32_t>(rect.bottom);
        const float dpr = static_cast<float>(GetDpiForWindow(window)) / 96.0f;
#if defined(NOVA_WIN32_HOST_TRACE)
        host.width = width;
        host.height = height;
        host.dpi = GetDpiForWindow(window);
#endif
        const auto resized = graphics.Resize(width, height);
        if (!resized) {
            return resized;
        }
        const auto updated = host.app.UpdateSurface(width, height, dpr, {});
        if (!updated) {
            return updated;
        }
    }
    host.dirty = false;
    return Result<void>::Success();
}

int Pump(HWND window, Host& host, Graphics& graphics) noexcept {
    unsigned recoveryAttempts = 0;
    while (!host.quit) {
        MSG message{};
        for (unsigned i = 0; i < 256 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
            if (message.message == WM_QUIT) {
                host.quit = true;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (host.quit) {
            break;
        }
        if (host.inputError) {
            return 21;
        }
        if (!graphics.Device() || graphics.Device()->IsLost() || host.app.IsDeviceLost()) {
            if (IsIconic(window) || !IsWindowVisible(window)) {
                MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            if (++recoveryAttempts > 3u) {
                return 22;
            }
            if (!RecoverDevice(host, graphics)) {
                MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
        }
        auto result = host.dirty ? UpdateSize(window, host, graphics) : Result<void>::Success();
        if (result) {
            if (host.hidden || !host.focused) {
                MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            result = Draw(host, graphics);
        }
        if (!result) {
            const auto& error = result.GetError();
            if (graphics.Device()->IsLost() || error.code == ErrorCode::DeviceLost) {
                host.app.OnDeviceLost();
                continue;
            }
            if (error.code != ErrorCode::SurfaceLost) {
                Report("frame", error);
                return 23;
            }
            host.dirty = true;
            MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        } else if (host.retry) {
            MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        } else if (!host.redraw) {
            recoveryAttempts = 0;
        }
    }
    return graphics.Diagnostics().errors ? 24 : 0;
}

int Start(HWND window, Host& host, Graphics& graphics, const GamePackage& package, AllocatorContext allocator) noexcept {
    const auto opened = graphics.Open();
    if (!opened) {
        Report("open", opened.GetError());
        return 11;
    }
    RECT area{};
    if (!GetClientRect(window, &area) || !host.glyphs.Open()) {
        return 12;
    }
    auto config = MakeUnique<runtime2d::ProjectConfig>(allocator);
    if (!config) {
        return 13;
    }
    config->allocator = allocator;
    config->device = graphics.Device();
    config->glyphRasterizer = static_cast<ui::IGlyphRasterizer*>(&host.glyphs);
    config->width = static_cast<uint32_t>(area.right);
    config->height = static_cast<uint32_t>(area.bottom);
    config->dpr = static_cast<float>(GetDpiForWindow(window)) / 96.0f;
    config->colorFormat = rhi::Format::RGBA8Unorm;
    config->createOffscreenTarget = false;
    config->sessionId = host.clock.Now() | 1u;
    if (!package.prepare(*config)) {
        Report("prepare", package.error());
        return 14;
    }
    const auto init = host.app.Initialize(*config);
    if (!init) {
        Report("initialize", init.GetError());
        return 15;
    }
    if (!package.ready(host.app)) {
        Report("ready", package.error());
        return 16;
    }
    const auto wired = LoadAndWireWindowsPackagePresentation(host.app, package.packageDir, host.coldStart, allocator);
    if (!wired) {
        Report("presentation", wired.GetError());
        return 17;
    }
    ShowWindow(window, SW_SHOW);
    host.Focus(GetFocus() == window);
    return Pump(window, host, graphics);
}

} // namespace

int RunWindowsGame(const GamePackage& package, bool validation) noexcept {
    const auto profile = rhi::ResolveGraphicsProfile(package.target, package.backend);
    if (profile != rhi::GraphicsProfile::WindowsD3D12 || !package.prepare || !package.ready ||
        !package.shutdown || !package.error) {
        return 1;
    }
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        return 2;
    }
    HeapAllocator allocator;
    auto host = MakeUnique<Host>(allocator.Context());
    if (!host || !QueryPerformanceFrequency(&host->clock.frequency) || host->clock.frequency.QuadPart <= 0) {
        return 3;
    }
    WNDCLASSW type{};
    type.lpfnWndProc = WindowProc;
    type.hInstance = GetModuleHandleW(nullptr);
    type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    type.lpszClassName = L"NovaEngine.D3D12";
    if (!RegisterClassW(&type)) {
        return 4;
    }
    int status = 5;
    RECT rect{0, 0, 1280, 768};
    if (AdjustWindowRectExForDpi(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForSystem())) {
        const HWND window = CreateWindowExW(0, type.lpszClassName, L"NovaEngine", WS_OVERLAPPEDWINDOW,
                                            CW_USEDEFAULT, CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                            nullptr, nullptr, type.hInstance, host.Get());
        if (window) {
            {
                Graphics graphics(window, allocator.Context(), profile, validation);
                status = Start(window, *host, graphics, package, allocator.Context());
                host->app.Shutdown();
                package.shutdown();
            }
            DestroyWindow(window);
        }
    }
    UnregisterClassW(type.lpszClassName, type.hInstance);
    return status;
}

} // namespace nova::windows
