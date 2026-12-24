#pragma once

// WEB-01..03 public shell surface. This header stays free of Emscripten, GL
// and STL includes; platform/browser glue lives in web_shell.cpp.

#include <foundation.hpp>

namespace nova::shell {

// Pure header-level boundary contracts shared between JS/WASM callers and WebShell.
struct WebShellContracts {
    static constexpr uint32_t kMaxSurfaceDimension = 16384u;
    static constexpr float kMaxSurfaceDpr = 16.0f;
    static constexpr uint32_t kMaxBridgeCapacity = 64u * 1024u * 1024u;
    static constexpr uint32_t kMaxHeldKeys = 64u;
    static constexpr uint32_t kMaxActiveTouches = 16u;
    static constexpr uint32_t kMaxCanvasSelectorLength = 256u;
    static constexpr uint32_t kValidSuspendMask = 0x3Fu;
    static constexpr double kMaxSafeJsRevision = 9007199254740991.0;

    [[nodiscard]] static constexpr bool IsValidSurfaceExtent(uint32_t logicalWidth, uint32_t logicalHeight,
                                                             float dpr) noexcept {
        return logicalWidth >= 1u && logicalWidth <= kMaxSurfaceDimension && logicalHeight >= 1u &&
               logicalHeight <= kMaxSurfaceDimension && dpr > 0.0f && dpr <= kMaxSurfaceDpr;
    }

    [[nodiscard]] static constexpr bool IsValidSafeArea(float top, float bottom, float left, float right) noexcept {
        const float limit = static_cast<float>(kMaxSurfaceDimension);
        return top >= 0.0f && top <= limit && bottom >= 0.0f && bottom <= limit && left >= 0.0f && left <= limit &&
               right >= 0.0f && right <= limit;
    }

    [[nodiscard]] static constexpr uint32_t RoundPhysicalDimension(uint32_t logicalSize, float dpr) noexcept {
        if (logicalSize == 0u || logicalSize > kMaxSurfaceDimension || !(dpr > 0.0f && dpr <= kMaxSurfaceDpr)) {
            return 0u;
        }
        const double scaled = static_cast<double>(logicalSize) * static_cast<double>(dpr) + 0.5;
        const uint32_t rounded = static_cast<uint32_t>(scaled);
        return rounded == 0u ? 1u : rounded;
    }

    [[nodiscard]] static constexpr bool IsSingleSuspendReason(uint32_t bit) noexcept {
        return bit != 0u && (bit & (bit - 1u)) == 0u && (bit & kValidSuspendMask) == bit;
    }

    [[nodiscard]] static constexpr bool IsValidCanvasSelector(StringView selector) noexcept {
        if (selector.IsEmpty() || selector.Size() > kMaxCanvasSelectorLength || selector.Data() == nullptr) {
            return false;
        }
        for (size_t i = 0; i < selector.Size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(selector[i]);
            if (c < 0x20u || c == 0x7Fu) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] static constexpr bool IsValidBridgeCapacity(uint32_t capacity) noexcept {
        return capacity > 0u && capacity <= kMaxBridgeCapacity;
    }

    [[nodiscard]] static constexpr bool IsValidRevision(double raw) noexcept {
        return raw >= 0.0 && raw <= kMaxSafeJsRevision;
    }
};

class WebShell {
public:
    WebShell() noexcept;
    ~WebShell();
    WebShell(const WebShell&) = delete;
    WebShell& operator=(const WebShell&) = delete;
    WebShell(WebShell&&) = delete;
    WebShell& operator=(WebShell&&) = delete;

    [[nodiscard]] Result<void> Initialize(StringView canvasSelector, uint32_t logicalWidth, uint32_t logicalHeight,
                                          float dpr, bool preserveDrawingBuffer = false) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool Ready() const noexcept;

    // ---- WEB-01: browser animation frames + fixed-step Timeline ----
    void SetVisible(bool visible) noexcept;
    void SetSuspendReason(uint32_t reasonBit, bool active) noexcept;
    void SetManualPaused(bool paused) noexcept;
    [[nodiscard]] uint32_t ActiveSuspendReasons() const noexcept;
    [[nodiscard]] bool IsHostBlocked() const noexcept;
    [[nodiscard]] bool IsManualPaused() const noexcept;
    [[nodiscard]] bool IsPaused() const noexcept;
    [[nodiscard]] bool IsAwaitingFirstFrame() const noexcept;
    [[nodiscard]] bool CanAcceptInput() const noexcept;
    [[nodiscard]] uint64_t DeviceGeneration() const noexcept;
    void OnContextLost() noexcept;
    [[nodiscard]] bool OnContextRestored() noexcept;
    [[nodiscard]] bool RedrawAndConfirmFirstFrame() noexcept;

    void Tick(double nowMs, bool visible) noexcept;
    void ConfigureSimulation(uint32_t hz, uint64_t seed) noexcept;
    [[nodiscard]] bool ScheduleInput(uint64_t targetTick, int32_t amount) noexcept;
    void RunDeterministicWeb01Tests() noexcept;
    [[nodiscard]] uint64_t SimulationTick() const noexcept;
    [[nodiscard]] int32_t SimulationTotal() const noexcept;
    [[nodiscard]] double SimulationDropped() const noexcept;
    [[nodiscard]] double LastDeltaSeconds() const noexcept;
    [[nodiscard]] uint32_t RenderCalls() const noexcept;
    [[nodiscard]] uint64_t TickCalls() const noexcept;
    [[nodiscard]] bool CapturePixel() noexcept;
    [[nodiscard]] const uint8_t* LastPixel() const noexcept;

    // ---- WEB-02: linear WASM memory view refresh bridge ----
    [[nodiscard]] int32_t BridgeBegin(uint32_t capacity) noexcept;
    [[nodiscard]] int32_t BridgeGrow(uint32_t bytes) noexcept;
    [[nodiscard]] int32_t BridgeCommit(int32_t ticket, uint32_t length) noexcept;
    [[nodiscard]] int32_t BridgeRelease(int32_t ticket) noexcept;
    [[nodiscard]] uint32_t BridgeNewSession() noexcept;
    [[nodiscard]] int32_t BridgeReentrant(int32_t ticket, uint32_t length) noexcept;
    [[nodiscard]] uint32_t BridgeTicketOffset(int32_t ticket) const noexcept;
    [[nodiscard]] uint32_t BridgeTicketCapacity(int32_t ticket) const noexcept;
    [[nodiscard]] uint32_t BridgeSession() const noexcept;
    [[nodiscard]] uint32_t BridgeResultSize() const noexcept;
    [[nodiscard]] uint32_t BridgeResultDigest() const noexcept;
    [[nodiscard]] int32_t BridgeResultByte(uint32_t index) const noexcept;
    [[nodiscard]] uint64_t BridgeStaleRejects() const noexcept;
    [[nodiscard]] uint64_t BridgeStagingFrees() const noexcept;
    [[nodiscard]] uint64_t BridgeSafeReleases() const noexcept;
    void BridgeReleaseRetained() noexcept;

    // ---- WEB-03: dynamic canvas DPR/resize + SafeArea + pointer/input mapping ----
    [[nodiscard]] uint64_t CommitSurface(uint32_t logicalWidth, uint32_t logicalHeight, float dpr) noexcept;
    [[nodiscard]] uint64_t CommitSurfaceWithSafeArea(uint32_t logicalWidth, uint32_t logicalHeight, float dpr,
                                                     float safeTop, float safeBottom, float safeLeft,
                                                     float safeRight) noexcept;
    [[nodiscard]] int32_t PointerDown(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept;
    [[nodiscard]] int32_t PointerMove(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept;
    [[nodiscard]] int32_t PointerUp(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept;
    [[nodiscard]] int32_t PointerCancel(int32_t pointerId, uint64_t revision) noexcept;
    void CancelCapture() noexcept;

    // ---- WP-05 aligned input: W3C physical keys, modifiers, wheel, multitouch & blur release ----
    [[nodiscard]] static uint32_t KeyCodeFromW3c(StringView w3cCode) noexcept;
    [[nodiscard]] int32_t KeyDown(uint32_t keyCode, bool repeat, uint8_t modifiers) noexcept;
    [[nodiscard]] int32_t KeyUp(uint32_t keyCode, uint8_t modifiers) noexcept;
    [[nodiscard]] int32_t Wheel(double deltaX, double deltaY, double cssX, double cssY, uint8_t modifiers,
                                uint64_t revision) noexcept;
    [[nodiscard]] int32_t TouchDown(int32_t touchId, double cssX, double cssY, uint64_t revision) noexcept;
    [[nodiscard]] int32_t TouchMove(int32_t touchId, double cssX, double cssY, uint64_t revision) noexcept;
    [[nodiscard]] int32_t TouchUp(int32_t touchId, double cssX, double cssY, uint64_t revision) noexcept;
    [[nodiscard]] int32_t TouchCancel(int32_t touchId, uint64_t revision) noexcept;
    void ReleaseAllInputs() noexcept;

    [[nodiscard]] bool IsKeyHeld(uint32_t keyCode) const noexcept;
    [[nodiscard]] uint32_t HeldKeyCount() const noexcept;
    [[nodiscard]] uint8_t ActiveModifiers() const noexcept;
    [[nodiscard]] uint64_t KeyEvents() const noexcept;
    [[nodiscard]] uint64_t KeyReleasesOnSuspend() const noexcept;
    [[nodiscard]] uint64_t WheelEvents() const noexcept;
    [[nodiscard]] double LastWheelDeltaX() const noexcept;
    [[nodiscard]] double LastWheelDeltaY() const noexcept;
    [[nodiscard]] uint32_t ActiveTouchCount() const noexcept;
    [[nodiscard]] bool IsTouchActive(int32_t touchId) const noexcept;
    [[nodiscard]] double TouchDesignX(int32_t touchId) const noexcept;
    [[nodiscard]] double TouchDesignY(int32_t touchId) const noexcept;
    [[nodiscard]] uint64_t TouchEvents() const noexcept;

    [[nodiscard]] uint64_t SurfaceRevision() const noexcept;
    [[nodiscard]] double LastDesignX() const noexcept;
    [[nodiscard]] double LastDesignY() const noexcept;
    [[nodiscard]] int32_t ActivePointerId() const noexcept;
    [[nodiscard]] uint64_t CaptureCleared() const noexcept;
    [[nodiscard]] uint64_t StaleRejects() const noexcept;
    [[nodiscard]] uint64_t AcceptedClicks() const noexcept;
    [[nodiscard]] uint32_t LogicalWidth() const noexcept;
    [[nodiscard]] uint32_t LogicalHeight() const noexcept;
    [[nodiscard]] uint32_t PhysicalWidth() const noexcept;
    [[nodiscard]] uint32_t PhysicalHeight() const noexcept;

    // Typed error code value -> stable negative status code for JS callers.
    static constexpr int32_t StatusFromError(ErrorCode code) noexcept {
        return -static_cast<int32_t>(code);
    }

private:
    struct Impl;
    Impl* m_impl = nullptr;
};

static_assert(WebShell::StatusFromError(ErrorCode::Ok) == 0);
static_assert(WebShell::StatusFromError(ErrorCode::InvalidArgument) < 0);
static_assert(WebShellContracts::IsValidSurfaceExtent(640u, 480u, 2.0f));
static_assert(!WebShellContracts::IsValidSurfaceExtent(0u, 480u, 1.0f));
static_assert(!WebShellContracts::IsValidSurfaceExtent(640u, 480u, 0.0f));
static_assert(WebShellContracts::RoundPhysicalDimension(333u, 1.5f) == 500u);
static_assert(WebShellContracts::IsSingleSuspendReason(1u << 4));
static_assert(!WebShellContracts::IsSingleSuspendReason(0u));
static_assert(!WebShellContracts::IsSingleSuspendReason(3u));
static_assert(WebShellContracts::IsValidBridgeCapacity(4096u));
static_assert(!WebShellContracts::IsValidBridgeCapacity(0u));

} // namespace nova::shell
