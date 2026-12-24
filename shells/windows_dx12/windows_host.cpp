#include "windows_host.hpp"

#include "internal/win32_glyph.hpp"
#include "key_codes.hpp"
#include "internal/host_frame_wait.hpp"
#include "runtime_app.hpp"
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
#include "windows_frame_timing.hpp"
#endif
#include "windows_device.hpp"
#include "windows_display_haptics.hpp"
#include "windows_manifest_wiring.hpp"
#include "windows_startup.hpp"
#include "windows_vfx.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <imm.h>
#include "windows_ime.hpp"

#include <stdio.h>

namespace nova::windows {
namespace {
void Report(const char* stage, const Error& error) noexcept;

using runtime2d::Runtime2DApp;
using runtime2d::RuntimeFrameResultCode;

struct Clock {
    LARGE_INTEGER frequency{};
    uint64_t NowNs() const noexcept {
        LARGE_INTEGER value{};
        if (!QueryPerformanceCounter(&value) || value.QuadPart < 0) {
            return 0u;
        }
        const auto q = static_cast<uint64_t>(value.QuadPart);
        const auto f = static_cast<uint64_t>(frequency.QuadPart);
        return (q / f) * 1000000000u + ((q % f) * 1000000000u) / f;
    }
    uint64_t Now() const noexcept { return NowNs() / 1000u; }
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

// ABI-compatible XInput state mirror so windows_host.cpp never requires static xinput.lib (CORE-46 / GAP-46-01).
struct Win32XInputGamepad {
    uint16_t buttons = 0u;
    uint8_t leftTrigger = 0u;
    uint8_t rightTrigger = 0u;
    int16_t thumbLX = 0;
    int16_t thumbLY = 0;
    int16_t thumbRX = 0;
    int16_t thumbRY = 0;
};

struct Win32XInputState {
    uint32_t packetNumber = 0u;
    Win32XInputGamepad gamepad{};
};

using Win32XInputGetStateFn = uint32_t(__stdcall*)(uint32_t userIndex, Win32XInputState* state);

// Dynamically polls connected XInput controllers for UI/navigation edges without blocking or
// leaking keys on disconnect/focus loss.
struct Win32GamepadPoller {
    static constexpr uint32_t kMaxSlots = 4u;
    static constexpr uint16_t kBitUp = 1u << 0u;
    static constexpr uint16_t kBitDown = 1u << 1u;
    static constexpr uint16_t kBitLeft = 1u << 2u;
    static constexpr uint16_t kBitRight = 1u << 3u;
    static constexpr uint16_t kBitConfirm = 1u << 4u;
    static constexpr uint16_t kBitCancel = 1u << 5u;
    static constexpr uint16_t kBitPrev = 1u << 6u;
    static constexpr uint16_t kBitNext = 1u << 7u;

    static constexpr uint16_t kXInputDpadUp = 0x0001u;
    static constexpr uint16_t kXInputDpadDown = 0x0002u;
    static constexpr uint16_t kXInputDpadLeft = 0x0004u;
    static constexpr uint16_t kXInputDpadRight = 0x0008u;
    static constexpr uint16_t kXInputLeftShoulder = 0x0100u;
    static constexpr uint16_t kXInputRightShoulder = 0x0200u;
    static constexpr uint16_t kXInputButtonA = 0x1000u;
    static constexpr uint16_t kXInputButtonB = 0x2000u;
    static constexpr int16_t kStickPressThreshold = 12000;
    static constexpr int16_t kStickReleaseThreshold = 7849;

    HMODULE module = nullptr;
    Win32XInputGetStateFn getState = nullptr;
    uint16_t heldMask = 0u;
    uint8_t stickMask = 0u;
    bool connected[kMaxSlots]{};

    void Initialize() noexcept {
        if (getState != nullptr) {
            return;
        }
        static constexpr const wchar_t* kDlls[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
        for (const wchar_t* dll : kDlls) {
            HMODULE loaded = LoadLibraryW(dll);
            if (!loaded) {
                continue;
            }
            const auto fn = reinterpret_cast<Win32XInputGetStateFn>(GetProcAddress(loaded, "XInputGetState"));
            if (fn != nullptr) {
                module = loaded;
                getState = fn;
                return;
            }
            FreeLibrary(loaded);
        }
    }

    void Shutdown() noexcept {
        heldMask = 0u;
        stickMask = 0u;
        for (bool& slot : connected) {
            slot = false;
        }
        getState = nullptr;
        if (module != nullptr) {
            FreeLibrary(module);
            module = nullptr;
        }
    }

    void ReleaseAll(Runtime2DApp& app, uint64_t nowUs) noexcept {
        if (heldMask == 0u) {
            stickMask = 0u;
            return;
        }
        if (app.IsInitialized() && !app.IsDeviceLost()) {
            using input::ControlCode;
            using input::PhysicalKey;
            if (heldMask & kBitUp) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::ArrowUp), false, false, 0u, nowUs);
            if (heldMask & kBitDown) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::ArrowDown), false, false, 0u, nowUs);
            if (heldMask & kBitLeft) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::ArrowLeft), false, false, 0u, nowUs);
            if (heldMask & kBitRight) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::ArrowRight), false, false, 0u, nowUs);
            if (heldMask & kBitConfirm) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::Enter), false, false, 0u, nowUs);
            if (heldMask & kBitPrev) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::Tab), false, false, input::kModShift, nowUs);
            if (heldMask & kBitNext) (void)app.FeedKeyWithModifiers(ControlCode(PhysicalKey::Tab), false, false, 0u, nowUs);
        }
        heldMask = 0u;
        stickMask = 0u;
    }

    void Poll(Runtime2DApp& app, WindowsDisplayHapticsBridge& displayHaptics, uint64_t nowUs,
              bool allowDispatch) noexcept {
        if (getState == nullptr) {
            return;
        }
        uint16_t nextMask = 0u;
        uint8_t nextStick = 0u;
        bool anyConnected = false;
        for (uint32_t slot = 0u; slot < kMaxSlots; ++slot) {
            Win32XInputState state{};
            const uint32_t err = getState(slot, &state);
            const bool isConnected = (err == kWin32ErrorSuccess);
            if (isConnected != connected[slot]) {
                connected[slot] = isConnected;
                if (app.IsInitialized()) {
                    (void)app.SyncGamepadConnection(slot, isConnected, static_cast<uint64_t>(slot + 1u), true);
                }
                if (isConnected) {
                    (void)displayHaptics.ConnectGamepad(slot, static_cast<uint64_t>(slot + 1u), true);
                } else {
                    (void)displayHaptics.DisconnectGamepad(slot);
                }
            }
            if (!isConnected) {
                continue;
            }
            anyConnected = true;
            const uint16_t b = state.gamepad.buttons;
            const bool upStick = (stickMask & kBitUp) ? (state.gamepad.thumbLY >= kStickReleaseThreshold)
                                                      : (state.gamepad.thumbLY >= kStickPressThreshold);
            const bool downStick = (stickMask & kBitDown) ? (state.gamepad.thumbLY <= -kStickReleaseThreshold)
                                                          : (state.gamepad.thumbLY <= -kStickPressThreshold);
            const bool leftStick = (stickMask & kBitLeft) ? (state.gamepad.thumbLX <= -kStickReleaseThreshold)
                                                          : (state.gamepad.thumbLX <= -kStickPressThreshold);
            const bool rightStick = (stickMask & kBitRight) ? (state.gamepad.thumbLX >= kStickReleaseThreshold)
                                                            : (state.gamepad.thumbLX >= kStickPressThreshold);
            if (upStick) nextStick |= kBitUp;
            if (downStick) nextStick |= kBitDown;
            if (leftStick) nextStick |= kBitLeft;
            if (rightStick) nextStick |= kBitRight;

            if ((b & kXInputDpadUp) || upStick) nextMask |= kBitUp;
            if ((b & kXInputDpadDown) || downStick) nextMask |= kBitDown;
            if ((b & kXInputDpadLeft) || leftStick) nextMask |= kBitLeft;
            if ((b & kXInputDpadRight) || rightStick) nextMask |= kBitRight;
            if (b & kXInputButtonA) nextMask |= kBitConfirm;
            if (b & kXInputButtonB) nextMask |= kBitCancel;
            if (b & kXInputLeftShoulder) nextMask |= kBitPrev;
            if (b & kXInputRightShoulder) nextMask |= kBitNext;
        }
        stickMask = nextStick;
        if (!allowDispatch || !anyConnected) {
            ReleaseAll(app, nowUs);
            return;
        }
        using input::ControlCode;
        using input::PhysicalKey;
        const uint16_t changed = static_cast<uint16_t>(heldMask ^ nextMask);
        if (changed == 0u) {
            return;
        }
        auto emitKey = [&](uint16_t bit, PhysicalKey key, uint32_t mods) noexcept {
            if (changed & bit) {
                const bool down = (nextMask & bit) != 0u;
                (void)app.FeedKeyWithModifiers(ControlCode(key), down, false, mods, nowUs);
            }
        };
        emitKey(kBitUp, PhysicalKey::ArrowUp, 0u);
        emitKey(kBitDown, PhysicalKey::ArrowDown, 0u);
        emitKey(kBitLeft, PhysicalKey::ArrowLeft, 0u);
        emitKey(kBitRight, PhysicalKey::ArrowRight, 0u);
        emitKey(kBitConfirm, PhysicalKey::Enter, 0u);
        emitKey(kBitPrev, PhysicalKey::Tab, input::kModShift);
        emitKey(kBitNext, PhysicalKey::Tab, 0u);
        if ((changed & kBitCancel) && (nextMask & kBitCancel)) {
            (void)app.ProcessBackAction();
        }
        heldMask = nextMask;
    }
};

struct Host {
    Clock clock{};
    runtime2d::WindowsVfxBackend vfxBackend;
    bool vfxBound = false;
    Runtime2DApp app;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    FrameTiming frameTiming{};
#endif
    WindowsColdStartState coldStart{};
    Win32XInputHapticsSink hapticsSink{};
    Win32GamepadPoller gamepadPoller{};
    WindowsDisplayHapticsBridge displayHaptics{};
    uint32_t pendingDpi = 0u;
    ui::Win32GlyphRasterizer glyphs;
    wchar_t composition[1024]{};
    char utf8[3072]{};
    wchar_t highSurrogate = 0;
    uint64_t surrogateOwner = 0;
    ImeSession ime{};
    ImeCaret lastCaret{};
    bool caretSet = false;
    bool quit = false;
    bool dirty = true;
    bool hidden = false;
    bool redraw = true;
    bool hostError = false;
    bool focused = false;
    bool retry = false;
    runtime2d::detail::HostFrameWait frameWait{};
    bool capturing = false;
    uint64_t previousUs = 0;
#if defined(NOVA_WIN32_HOST_TRACE)
    bool sampleTrace = false;
    uint64_t nextTraceUs = 0;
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
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    bool removeDevice = false;
    bool warnOnClose = false;
    rhi::SubmissionToken retiredToken{};
#endif

    [[nodiscard]] Result<void> BindVfx(Graphics& graphics) noexcept {
        const auto bound = app.SetPresentationVfxBackend(vfxBackend.Bind(*graphics.Device()));
        if (!bound) {
            vfxBackend.Shutdown();
            return bound;
        }
        vfxBound = true;
        return {};
    }

    void UnbindVfx() noexcept {
        if (vfxBound) {
            // InitializeWithPackage already shut the app down on any startup
            // failure. Still retire the host's own backend before the device.
            if (app.IsInitialized()) {
                const auto unbound = app.SetPresentationVfxBackend({});
                if (!unbound) {
                    Report("unbind_vfx", unbound.GetError());
                    hostError = true;
                }
            }
            vfxBound = false;
            vfxBackend.Shutdown();
        }
    }

    [[nodiscard]] bool AcceptsInput(UINT message) const noexcept {
        // A resize invalidates hit testing, not the preceding key-down. Do not
        // drop the release while waiting for the new surface's first present.
        const bool release = message == WM_KEYUP || message == WM_SYSKEYUP ||
                             message == WM_LBUTTONUP || message == WM_RBUTTONUP ||
                             message == WM_MBUTTONUP || message == WM_XBUTTONUP;
        return app.IsInitialized() && focused && !hidden &&
               (release || (!dirty && !redraw && !app.IsHostBlocked()));
    }

    void Observe(Result<void> result) noexcept {
        if (!result && result.GetError().code != ErrorCode::DeviceLost) {
            Report("input", result.GetError());
            hostError = true;
        }
    }

    void CancelIme(HWND window) noexcept {
        // ImmNotifyIME can send composition messages synchronously.
        ime.Cancel();
        caretSet = false;
        if (app.WantsTextInput()) {
            Observe(app.ImeCancelComposition());
        } else if (app.IsInitialized()) {
            // Clear any lingering UI preedit if focus left the editable control before cancel arrived.
            (void)app.ImeCancelComposition();
        }
        if (const HIMC context = ImmGetContext(window)) {
            ImmNotifyIME(context, NI_COMPOSITIONSTR, CPS_CANCEL, 0);
            ImmReleaseContext(window, context);
        }
    }

    void UpdateIme(HWND window) noexcept {
        if (!ime.owner)
            return;
        if (ime.owner != app.TextInputGeneration()) {
            CancelIme(window);
            return;
        }
        if (dirty || hidden)
            return;
        float x{}, y{}, lineHeight{};
        RECT client{};
        ImeCaret caret{};
        // Both the RmlUi context and this per-monitor-aware client use pixels.
        if (!app.QueryTextCaret(x, y, lineHeight) || !GetClientRect(window, &client) ||
            !caret.Set(x, y, lineHeight, client.right, client.bottom)) {
            caretSet = false;
            return;
        }
        if (caretSet && caret.left == lastCaret.left && caret.top == lastCaret.top && caret.bottom == lastCaret.bottom)
            return;
        if (const HIMC context = ImmGetContext(window)) {
            caretSet = PositionIme(context, caret);
            ImmReleaseContext(window, context);
            lastCaret = caret;
        }
    }

    [[nodiscard]] bool Text(const wchar_t* text, int units, DWORD kind) noexcept {
        if (!units || !app.WantsTextInput())
            return false;
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, units, utf8, sizeof(utf8),
                                              nullptr, nullptr);
        const StringView value(utf8, static_cast<size_t>(bytes));
        if (!bytes || value.ContainsEmbeddedNul())
            return false;
        if (!kind) {
            Observe(app.FeedTextInput(value));
            return true;
        }
        auto result = kind == GCS_COMPSTR ? app.ImeSetComposition(value) : app.ImeCommitComposition(value);
        switch (ime.Resolve(result.Code())) {
            case ImeSession::Action::Continue: return true;
            case ImeSession::Action::Retry:
            case ImeSession::Action::Cancel: return false;
            case ImeSession::Action::Report: Observe(result); return false;
        }
        return false;
    }

    void Ime(HWND window, LPARAM flags) noexcept {
        const HIMC context = ImmGetContext(window);
        if (!context) {
            return;
        }
        const DWORD kinds[]{GCS_RESULTSTR, GCS_COMPSTR};
        for (const DWORD kind : kinds) {
            if (flags & kind) {
                if (!ime.Accept(app.TextInputGeneration()))
                    break;
                const LONG bytes = ImmGetCompositionStringW(context, kind, nullptr, 0);
                if (bytes < 0 || bytes > static_cast<LONG>(sizeof(composition)) || (bytes & 1) ||
                    (bytes && ImmGetCompositionStringW(context, kind, composition, sizeof(composition)) != bytes)) {
                    break;
                }
                if (!bytes) {
                    if (kind == GCS_COMPSTR)
                        Observe(app.ImeCancelComposition());
                    continue;
                }
                if (!Text(composition, bytes / 2, kind))
                    break;
            }
        }
        ImmReleaseContext(window, context);
        if (ime.canceled)
            CancelIme(window);
    }

    void Character(wchar_t ch) noexcept {
        // Never allow stray WM_CHAR echo to duplicate text while an IMM32 composition session is active.
        if (ime.IsActive()) {
            highSurrogate = 0;
            return;
        }
        if (ch >= 0xd800u && ch <= 0xdbffu) {
            highSurrogate = ch;
            surrogateOwner = app.TextInputGeneration();
            return;
        }
        const wchar_t pair[]{highSurrogate, ch};
        highSurrogate = 0;
        if (ch >= 0xdc00u && ch <= 0xdfffu) {
            if (pair[0] && surrogateOwner && surrogateOwner == app.TextInputGeneration()) {
                (void)Text(pair, 2, 0);
            }
        } else if (ch >= 32 && ch != 127) {
            (void)Text(&ch, 1, 0);
        }
    }

    void SyncDisplayHapticsDiagnostics() noexcept {
        RecordWindowsDisplayHapticsDiagnostics(coldStart, displayHaptics);
    }

    void Focus(bool active) noexcept {
        displayHaptics.OnFocusLost(!active);
        SyncDisplayHapticsDiagnostics();
        if (focused == active) {
            return;
        }
        focused = active;
        frameWait.Reset();
#if defined(NOVA_WIN32_HOST_TRACE)
        if (!active) {
            ++focusLosses;
        }
#endif
        redraw = true;
        highSurrogate = 0;
        if (!active) {
            surrogateOwner = 0;
            caretSet = false;
            gamepadPoller.ReleaseAll(app, clock.Now());
        }
        if (app.IsInitialized()) {
            if (!active && app.WantsTextInput()) {
                Observe(app.ImeCancelComposition());
            }
            const auto changed = active ? app.OnFocusGained(clock.Now()) : app.OnFocusLost(clock.Now());
            if (!changed && !app.CanDeferInputRelease(!active, changed)) {
                Observe(changed);
            }
        }
    }

    void DropCapture(HWND window) noexcept {
        // ReleaseCapture may dispatch WM_CAPTURECHANGED synchronously.
        const bool ours = capturing && GetCapture() == window;
        capturing = false;
        if (ours) {
            ReleaseCapture();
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
        if (!down && (dirty || redraw || app.IsHostBlocked())) {
            Observe(app.FeedPointerCancel(1u, x, y, now, false, input::ControlCode(button)));
        } else {
            Observe(app.FeedPointerButton(input::ControlCode(button), down, x, y, 1u, now));
        }
#if defined(NOVA_WIN32_HOST_TRACE)
        down ? ++buttonDowns : ++buttonUps;
#endif
        if (!down && capturing && !(keys & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON | MK_XBUTTON1 | MK_XBUTTON2))) {
            DropCapture(window);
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
            case WM_CLOSE:
                host->quit = true;
                host->displayHaptics.Shutdown();
                host->SyncDisplayHapticsDiagnostics();
                return 0;
            case WM_DESTROY:
                host->quit = true;
                host->displayHaptics.Shutdown();
                host->SyncDisplayHapticsDiagnostics();
                return 0;
            case WM_SIZE:
                host->dirty = true;
                host->displayHaptics.OnWin32Size(static_cast<uint32_t>(w),
                                                 static_cast<uint32_t>(LOWORD(l)),
                                                 static_cast<uint32_t>(HIWORD(l)));
                host->SyncDisplayHapticsDiagnostics();
                break;
            case WM_SHOWWINDOW:
                host->dirty = true;
                if (w == FALSE) {
                    host->displayHaptics.OnOccluded(true);
                    host->SyncDisplayHapticsDiagnostics();
                }
                break;
            case WM_ACTIVATE:
                host->displayHaptics.OnWin32Activate(static_cast<uint16_t>(LOWORD(w)), HIWORD(w) != 0);
                host->SyncDisplayHapticsDiagnostics();
                break;
            case WM_DPICHANGED: {
                const uint32_t dpiX = static_cast<uint32_t>(LOWORD(w));
                const uint32_t dpiY = static_cast<uint32_t>(HIWORD(w));
                const auto* bounds = reinterpret_cast<const RECT*>(l);
                if (dpiX > 0u && dpiY > 0u) {
                    host->pendingDpi = dpiX;
                }
                host->dirty = true;
                if (bounds) {
                    SetWindowPos(window, nullptr, bounds->left, bounds->top, bounds->right - bounds->left,
                                 bounds->bottom - bounds->top, SWP_NOZORDER | SWP_NOACTIVATE);
                }
                return 0;
            }
            case WM_SETFOCUS: host->Focus(true); break;
            case WM_KILLFOCUS:
                host->DropCapture(window);
                if (host->ime.owner)
                    host->CancelIme(window);
                host->Focus(false);
                break;
            case WM_IME_STARTCOMPOSITION:
                if (host->app.IsInitialized() && host->focused) {
                    host->ime.Start(host->app.TextInputGeneration());
                    host->caretSet = false;
                    host->UpdateIme(window);
                }
                break;
            case WM_IME_COMPOSITION:
                if (!host->ime.canceled && host->app.IsInitialized() && host->focused)
                    host->Ime(window, l);
                return 0;
            case WM_IME_ENDCOMPOSITION:
                if (host->ime.owner && host->app.WantsTextInput())
                    host->Observe(host->app.ImeCancelComposition());
                else if (host->ime.owner && host->app.IsInitialized())
                    (void)host->app.ImeCancelComposition();
                host->ime.Cancel();
                host->caretSet = false;
                break;
#if defined(NOVA_WIN32_HOST_TRACE)
            case WM_APP + 0x101: {
                // Synchronously deliver a real resize and release in the same
                // message turn. Two separately posted messages would race Draw.
                RECT rect{};
                if (!w || w > 255 || !host->AcceptsInput(WM_KEYDOWN) ||
                    !GetWindowRect(window, &rect) ||
                    !SetWindowPos(window, nullptr, 0, 0, rect.right - rect.left == 960 ? 1024 : 960, 640,
                                  SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE) || !host->dirty) {
                    host->hostError = true;
                    return 0;
                }
                SendMessageW(window, WM_KEYUP, w, 0xc0000001u);
                return 0;
            }
#endif
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
            case WM_APP + 0x102:
                host->removeDevice = true;
                host->warnOnClose = w != 0;
                return 0;
#endif
            case WM_CAPTURECHANGED:
                if (host->capturing && host->app.IsInitialized() && !host->app.IsDeviceLost()) {
                    host->Observe(host->app.FeedPointerCancel(1, 0, 0, host->clock.Now()));
                }
                host->capturing = false;
                break;
            default: break;
        }
        if (host->AcceptsInput(message)) {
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
    host.displayHaptics.CancelAllHaptics();
    host.SyncDisplayHapticsDiagnostics();
    host.UnbindVfx();
    host.app.OnDeviceLost();
    const auto& log = graphics.Diagnostics();
    if (!host.frameWait.Expired()) {
        fprintf(stderr, "windows/D3D12 device lost adapter=%s reason=%lx breadcrumbs=%u\n", log.adapter,
                static_cast<unsigned long>(log.removedReason), log.dredBreadcrumbs);
    }
    host.frameWait.Reset();
    graphics.Close();
    const auto opened = graphics.Open();
    if (!opened) {
        Report("reopen", opened.GetError());
        graphics.Close();
        return false;
    }
    const auto rebound = host.app.RebindDevice(graphics.Device());
    if (!rebound) {
        Report("rebind", rebound.GetError());
        host.app.OnDeviceLost();
        graphics.Close();
        return false;
    }
    const auto bound = host.BindVfx(graphics);
    if (!bound) {
        Report("bind_vfx", bound.GetError());
        host.app.OnDeviceLost();
        graphics.Close();
        return false;
    }
    const auto reboundPres = RebindWindowsColdStartPresentation(host.app, host.coldStart, graphics.Device());
    if (!reboundPres) {
        Report("rebind_presentation", reboundPres.GetError());
        host.UnbindVfx();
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
    host.displayHaptics.OnPaused(host.app.IsManualPaused());
    host.displayHaptics.ReconcileSinkDisconnects(host.hapticsSink);
    if (host.previousUs != 0u && now >= host.previousUs) {
        (void)host.displayHaptics.TickHaptics(static_cast<double>(now - host.previousUs) * 1e-6);
    }
    host.SyncDisplayHapticsDiagnostics();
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
        if (host.frameWait.ObserveBusy(host.clock.NowNs())) {
            fprintf(stderr, "windows/D3D12 frame wait timeout stage=render count=%u elapsedNs=%llu\n",
                    host.frameWait.Count(), static_cast<unsigned long long>(host.frameWait.ElapsedNs()));
        }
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
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
        if (host.retiredToken.IsValid()) {
            uint64_t begin{}, end{}, frequency{};
            if (graphics.Device()->PollTimestamps(host.retiredToken, begin, end, frequency) !=
                rhi::D3D12Device::TimestampStatus::Expired) {
                return Error{ErrorCode::InvalidState, "Win32", "retired GPU timestamp survived device replacement"};
            }
            host.retiredToken = {};
        }
#endif
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
        host.frameTiming.Record(host.app, *graphics.Device(), replay);
#endif
        host.frameWait.Reset();
        host.redraw = false;
        host.retry = false;
#if defined(NOVA_WIN32_HOST_TRACE)
        if (host.sampleTrace && now < host.nextTraceUs)
            return presented;
        host.nextTraceUs = now + 500000u;
        const auto frame = host.app.Snapshot();
        const auto visibility = host.app.LastFixedStepVisibilityStats();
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
               "\"presSpine\":%d,\"presCompute\":%d,\"manifestLoaded\":%d,\"rebindCount\":%u,"
               "\"activeUiTheme\":\"%s\",\"uiThemeMounted\":%d,\"loadedPlugins\":%u,"
               "\"workerPolicy\":%d,\"workerThreads\":%u,\"workerFromManifest\":%d,\"workerClamped\":%d,"
               "\"spineWorldDraws\":%u,\"spinePoseEvaluations\":%llu,"
               "\"sampled\":%d,\"hostUs\":%llu,\"level\":%u,\"world\":%llu,\"paused\":%d,"
               "\"actors\":%u,\"visible\":%u,\"boundsHash\":%llu,"
               "\"uiNovaViewRenderCallbacks\":%u,\"uiSlotDrawsLastFrame\":%u,\"uiMountedDocuments\":%u,"
               "\"computeRoutedEffects\":%u,\"extractedComputeVfxImages\":%u,"
               "\"activeTweenRoots\":%u,\"tweenStepsExecuted\":%llu,"
               "\"presentationSceneNodeCount\":%u,\"activeReceipts\":%u,\"committedPresentationOps\":%llu,"
               "\"rolledBackPresentationBatches\":%llu,\"worldVisualAdvances\":%llu,"
               "\"dpiScale\":%.4f,\"metricsGen\":%llu,\"hapticsMuted\":%d,\"hapticsMuteMask\":%u,"
               "\"hapticsActive\":%u}\n",
               stats.presents, token.value, token.epoch, frame.lastRenderStats.drawCalls, frame.simTick,
               committed.simTick, replay, host.app.SurfaceVersion(), host.width, host.height, host.dpi, host.observedKey,
               input && input->IsKeyCurrentlyHeld(host.observedKey), host.buttonDowns, host.buttonUps, host.wheelEvents,
               host.focusLosses, host.busy, frame.uiGlyphsRasterized, frame.uiRasterizerBackend, frame.uiWindowStackDepth,
               frame.uiDrawCommands, static_cast<double>(frame.primaryActorX), static_cast<double>(frame.primaryActorY),
               frame.hasFatalError, stats.errors,
               presTel.catalogMounted ? 1 : 0, presTel.catalogRecordCount, presTel.materialActiveCount,
               host.coldStart.spineEnabled ? 1 : 0, host.coldStart.computeEnabled ? 1 : 0,
               host.coldStart.manifestLoaded ? 1 : 0, host.coldStart.rebindCount,
               host.coldStart.activeUiTheme, host.coldStart.uiThemeMounted ? 1 : 0,
               static_cast<unsigned>(host.coldStart.loadedPluginCount),
               static_cast<int>(host.coldStart.requestedWorkerPolicy),
               static_cast<unsigned>(host.coldStart.resolvedWorkerThreads),
               host.coldStart.workerConfigFromManifest ? 1 : 0,
               host.coldStart.workerClampedForPlatform ? 1 : 0,
               presTel.spineWorldDraws, presTel.spinePoseEvaluations, host.sampleTrace, now,
               frame.levelId, host.app.ActiveWorldKey(), frame.paused, frame.activeActorCount,
               visibility.visibleCount, visibility.visibilityHash,
               presTel.uiNovaViewRenderCallbacks, presTel.uiSlotDrawsLastFrame, presTel.uiMountedDocuments,
               presTel.computeRoutedEffects, presTel.extractedComputeVfxImages,
               presTel.activeTweenRoots, presTel.tweenStepsExecuted, presTel.presentationSceneNodeCount,
               presTel.activeReceipts, presTel.committedPresentationOps, presTel.rolledBackPresentationBatches,
               presTel.worldVisualAdvances,
               static_cast<double>(host.coldStart.dpiScale),
               static_cast<unsigned long long>(host.coldStart.displayMetricsGeneration),
               host.coldStart.hapticsMuted ? 1 : 0,
               static_cast<unsigned>(host.coldStart.hapticsMuteReasons),
               static_cast<unsigned>(host.coldStart.hapticsActiveRumbles));
        fflush(stdout);
#endif
    }
    return presented;
}

[[nodiscard]] Result<void> UpdateSize(HWND window, Host& host, Graphics& graphics) noexcept {
    RECT rect{};
    if (!GetClientRect(window, &rect)) {
        return Error{ErrorCode::InvalidState, "Win32", "client rectangle unavailable"};
    }
    const bool hidden = !IsWindowVisible(window) || IsIconic(window) || rect.right <= 0 || rect.bottom <= 0;
    host.displayHaptics.OnOccluded(hidden);
    if (host.hidden != hidden) {
        const auto changed = host.app.SetSuspendReason(runtime2d::HostSuspendReason::Hidden, hidden, host.clock.Now());
        if (!changed && !host.app.CanDeferInputRelease(hidden, changed)) {
            host.SyncDisplayHapticsDiagnostics();
            return changed;
        }
        if (hidden) {
            host.DropCapture(window);
        }
        host.hidden = hidden;
        host.frameWait.Reset();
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
        const uint32_t windowDpi = static_cast<uint32_t>(GetDpiForWindow(window));
        const uint32_t effectiveDpi = windowDpi > 0u ? windowDpi : host.pendingDpi;
        host.pendingDpi = 0u;
        const pal::DisplaySafeAreaInsets activeSafeArea = host.displayHaptics.ActiveSafeArea();
        const auto staged = host.displayHaptics.StageWin32DpiMetrics(
            width, height, effectiveDpi, effectiveDpi, activeSafeArea);
        if (!staged) {
            host.SyncDisplayHapticsDiagnostics();
            return staged.GetError();
        }
        const pal::DisplayMetricsSnapshot* pending = host.displayHaptics.PendingDisplayMetrics();
        const auto resized = graphics.Resize(pending->physicalWidth, pending->physicalHeight);
        if (!resized) {
            (void)host.displayHaptics.RollbackDisplayMetrics();
            host.SyncDisplayHapticsDiagnostics();
            return resized;
        }
        host.frameWait.SetExtent(pending->physicalWidth, pending->physicalHeight);
        const camera::SafeAreaInsets camSafeArea{
            pending->safeArea.top, pending->safeArea.bottom, pending->safeArea.left, pending->safeArea.right};
        const auto updated = host.app.UpdateSurface(
            pending->physicalWidth, pending->physicalHeight, pending->dpiScale, camSafeArea);
        if (!updated) {
            (void)host.displayHaptics.RollbackDisplayMetrics();
            host.SyncDisplayHapticsDiagnostics();
            return updated;
        }
        const auto committed = host.displayHaptics.CommitDisplayMetrics();
        if (!committed) {
            host.SyncDisplayHapticsDiagnostics();
            return committed.GetError();
        }
#if defined(NOVA_WIN32_HOST_TRACE)
        host.width = committed.Value().physicalWidth;
        host.height = committed.Value().physicalHeight;
        host.dpi = effectiveDpi;
#endif
    }
    host.SyncDisplayHapticsDiagnostics();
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
        if (host.hostError) {
            return 21;
        }
#if defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
        if (host.removeDevice && graphics.Device() && !host.retry && !host.redraw && !host.dirty) {
            host.removeDevice = false;
            host.retiredToken = host.app.LastSubmissionToken();
            if (!host.retiredToken.IsValid()) {
                return 27;
            }
            ShowWindow(window, SW_HIDE);
            const auto removed = graphics.Device()->RemoveLocalTestDevice(host.warnOnClose);
            if (!removed) {
                Report("remove test device", removed.GetError());
                return 25;
            }
            const ULONGLONG start = GetTickCount64();
            do {
                graphics.Device()->Poll();
                if (graphics.Device()->IsLost()) {
                    break;
                }
                Sleep(1);
            } while (GetTickCount64() - start < 2000);
            if (!graphics.Device()->IsLost()) {
                return 26;
            }
            uint64_t begin{}, end{}, frequency{};
            if (graphics.Device()->PollTimestamps(host.retiredToken, begin, end, frequency) !=
                rhi::D3D12Device::TimestampStatus::Lost) {
                return 28;
            }
            ShowWindow(window, SW_SHOW);
        }
#endif
        // A stalled frame requests a host-initiated rebuild without declaring API device loss.
        if (!graphics.Device() || graphics.Device()->IsLost() || host.app.IsDeviceLost() ||
            host.frameWait.Expired()) {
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
                host.gamepadPoller.ReleaseAll(host.app, host.clock.Now());
                MsgWaitForMultipleObjectsEx(0, nullptr, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                continue;
            }
            host.gamepadPoller.Poll(host.app, host.displayHaptics, host.clock.Now(),
                                    host.AcceptsInput(WM_KEYDOWN));
            result = Draw(host, graphics);
            if (result)
                host.UpdateIme(window);
        }
        if (!result) {
            const auto& error = result.GetError();
            if (graphics.Device()->IsLost() || error.code == ErrorCode::DeviceLost) {
                host.UnbindVfx();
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
    return 0;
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
    (void)host.hapticsSink.Initialize();
    host.gamepadPoller.Initialize();
    host.displayHaptics.SetHapticsSink(&host.hapticsSink);
    const uint32_t initialDpi = static_cast<uint32_t>(GetDpiForWindow(window));
    const auto stagedInitial = host.displayHaptics.StageWin32DpiMetrics(
        static_cast<uint32_t>(area.right), static_cast<uint32_t>(area.bottom), initialDpi, initialDpi, {});
    if (!stagedInitial) {
        Report("display_metrics", stagedInitial.GetError());
        return 12;
    }
    const pal::DisplayMetricsSnapshot* pendingInitial = host.displayHaptics.PendingDisplayMetrics();
    auto config = MakeUnique<runtime2d::ProjectConfig>(allocator);
    if (!config) {
        (void)host.displayHaptics.RollbackDisplayMetrics();
        return 13;
    }
    config->allocator = allocator;
    config->device = graphics.Device();
    config->glyphRasterizer = static_cast<ui::IGlyphRasterizer*>(&host.glyphs);
    config->width = pendingInitial->physicalWidth;
    config->height = pendingInitial->physicalHeight;
    config->dpr = pendingInitial->dpiScale;
    config->colorFormat = rhi::Format::RGBA8Unorm;
    config->createOffscreenTarget = false;
    config->sessionId = host.clock.Now() | 1u;
    config->monotonicClockNs = [](void* context) noexcept {
        return static_cast<Clock*>(context)->NowNs();
    };
    config->monotonicClockContext = &host.clock;
    if (!package.prepare(*config)) {
        (void)host.displayHaptics.RollbackDisplayMetrics();
        Report("prepare", package.error());
        return 14;
    }
    const auto startup = InitializeWindowsPackage(host.app, *config, package, host.coldStart,
        [&](Runtime2DApp&) noexcept { return host.BindVfx(graphics); });
    if (startup.exitCode) {
        (void)host.displayHaptics.RollbackDisplayMetrics();
        Report(startup.stage, startup.error);
        return startup.exitCode;
    }
    const auto committedInitial = host.displayHaptics.CommitDisplayMetrics();
    if (!committedInitial) {
        Report("display_metrics_commit", committedInitial.GetError());
        return 15;
    }
    ShowWindow(window, SW_SHOW);
    const bool initialFocused = GetFocus() == window;
    const bool initialHidden = !IsWindowVisible(window) || IsIconic(window);
    host.displayHaptics.SyncLifecycle(initialFocused, initialHidden, host.app.IsManualPaused(), false);
    host.SyncDisplayHapticsDiagnostics();
    {
        char workerDiag[160]{};
        char displayHapticsDiag[256]{};
        (void)FormatDisplayHapticsDiagnostics(displayHapticsDiag, sizeof(displayHapticsDiag),
                                              host.displayHaptics.SnapshotDiagnostics());
        if (FormatWorkerStartupDiagnostics(workerDiag, sizeof(workerDiag), host.coldStart.requestedWorkerPolicy,
                                           host.coldStart.resolvedWorkerThreads, host.coldStart.hardwareConcurrency,
                                           host.coldStart.workerConfigFromManifest,
                                           host.coldStart.workerClampedForPlatform) > 0u) {
            fprintf(stderr,
                    "windows/D3D12 startup %s uiTheme=%s uiThemeMounted=%d pluginsLoaded=%u pluginStatus=%d %s\n",
                    workerDiag,
                    host.coldStart.activeUiTheme[0] != '\0' ? host.coldStart.activeUiTheme : "none",
                    host.coldStart.uiThemeMounted ? 1 : 0,
                    static_cast<unsigned>(host.coldStart.loadedPluginCount),
                    static_cast<int>(host.coldStart.pluginLastStatus),
                    displayHapticsDiag);
        }
    }
    host.Focus(initialFocused);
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
    if (!host || !QueryPerformanceFrequency(&host->clock.frequency) || host->clock.frequency.QuadPart <= 0 ||
        static_cast<uint64_t>(host->clock.frequency.QuadPart) > UINT64_MAX / 1000000000u) {
        return 3;
    }
#if defined(NOVA_WIN32_HOST_TRACE) && !defined(NOVA_D3D12_LOCAL_RECOVERY_TEST)
    wchar_t sample[2]{};
    host->sampleTrace = GetEnvironmentVariableW(L"NOVA_WINDOWS_SOAK_TRACE", sample, 2) == 1u && sample[0] == L'1';
#endif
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
                host->gamepadPoller.ReleaseAll(host->app, host->clock.Now());
                host->gamepadPoller.Shutdown();
                host->displayHaptics.Shutdown();
                host->hapticsSink.Shutdown();
                host->SyncDisplayHapticsDiagnostics();
                host->UnbindVfx();
                if (!status && host->hostError) {
                    status = 21;
                }
                host->app.Shutdown();
                UnloadWindowsManifestPlugins(host->coldStart);
                package.shutdown();
                graphics.Close();
                if (!status && !graphics.ClosedCleanly()) {
                    status = 24;
                }
            }
            DestroyWindow(window);
        }
    }
    UnregisterClassW(type.lpszClassName, type.hInstance);
    return status;
}

} // namespace nova::windows
