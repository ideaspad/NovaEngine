#pragma once

// WEB-01..03 public shell surface. This header stays free of Emscripten, GL
// and STL includes; platform/browser glue lives in web_shell.cpp.

#include <foundation.hpp>

namespace nova::shell {

class WebShell {
public:
    WebShell() noexcept;
    ~WebShell();
    WebShell(const WebShell&) = delete;
    WebShell& operator=(const WebShell&) = delete;

    [[nodiscard]] Result<void> Initialize(StringView canvasSelector, uint32_t logicalWidth, uint32_t logicalHeight,
                                          float dpr) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool Ready() const noexcept;

    // ---- WEB-01: browser animation frames + fixed-step Timeline ----
    void SetVisible(bool visible) noexcept;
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

    // ---- WEB-03: dynamic canvas DPR/resize + pointer mapping ----
    [[nodiscard]] uint64_t CommitSurface(uint32_t logicalWidth, uint32_t logicalHeight, float dpr) noexcept;
    [[nodiscard]] int32_t PointerDown(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept;
    [[nodiscard]] int32_t PointerMove(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept;
    [[nodiscard]] int32_t PointerUp(double cssX, double cssY, int32_t pointerId, uint64_t revision) noexcept;
    void CancelCapture() noexcept;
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

} // namespace nova::shell
