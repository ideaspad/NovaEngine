#pragma once

// Industrial multi-document UI window stack lifecycle manager (C16-01):
// - Formal 5-transition lifecycle state machine:
//     Idle -> Preparing -> Active -> Closing -> Idle, plus Active -> Active (layout/locale refresh)
// - Layering & modal modes (Overlay / Modal / Exclusive) with cached barrier recomputation
// - Async & sync prepare/close/reopen queueing with 4-tuple stale callback validation
// - Deterministic focus stack save/restore with safe fallback & middle-layer restoration chain repair
// - Barrier-aware pointer/button/key/back routing aligned with C14-01 (single-capture anti-takeover,
//   secondary button isolation, drag-out permanent click revocation, clip-boundary rejection)
// - Atomic two-phase checked locale/style refresh aligned with C13-01 / C15-01
//   (IsHitTarget validation, ValidateBeforeCommit, no-fail commit exchange, mid-refresh invalidation)
//
// Public header is 100% zero-STL and zero-RmlUi per ADR-0012.

#include <stddef.h>
#include <stdint.h>

#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"
#include "ui_dom.hpp"
#include "ui_system.hpp"

namespace nova::ui {

enum class UiWindowMode : uint8_t {
    // Non-modal: hits inside this window are consumed; hits outside fall through to lower visible windows
    // (unless blocked by a lower Modal/Exclusive barrier).
    Overlay = 0,
    // Modal: renders above lower windows (lower windows remain visible underneath), intercepts all pointer,
    // keyboard, and back input so nothing penetrates to underlying windows or gameplay.
    Modal = 1,
    // Exclusive: hides all underlying windows while active and intercepts all pointer, keyboard, and back input.
    Exclusive = 2,
};

enum class UiWindowState : uint8_t {
    Idle = 0,
    Preparing = 1,
    Active = 2,
    Closing = 3,
};

enum class UiWindowCloseReason : uint8_t {
    Completed = 0,
    Canceled = 1,
    TimedOut = 2,
};

enum class UiPointerButton : uint8_t {
    Primary = 0,
    Secondary = 1,
    Middle = 2,
};

struct UiWindowHandle {
    uint32_t slot = 0u;
    uint32_t generation = 0u;
    uint32_t stackGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return slot != 0u && generation != 0u && stackGeneration != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiWindowHandle& other) const noexcept {
        return slot == other.slot && generation == other.generation && stackGeneration == other.stackGeneration;
    }
    [[nodiscard]] constexpr bool operator!=(const UiWindowHandle& other) const noexcept { return !(*this == other); }
};

// Opaque identity ticket for Idle -> Preparing -> Active completion.
// Validated against stackGeneration, slot + windowGeneration, requestSeq, and documentVersion.
struct UiWindowPrepareTicket {
    UiWindowHandle handle{};
    uint64_t requestSeq = 0u;
    uint64_t documentVersion = 0u;
    UiFixedText<64> windowId{};

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return handle.IsValid() && requestSeq != 0u && documentVersion != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiWindowPrepareTicket& other) const noexcept {
        return handle == other.handle && requestSeq == other.requestSeq &&
               documentVersion == other.documentVersion;
    }
    [[nodiscard]] constexpr bool operator!=(const UiWindowPrepareTicket& other) const noexcept {
        return !(*this == other);
    }
};

// Opaque identity ticket for Active -> Closing -> Idle completion.
struct UiWindowCloseTicket {
    UiWindowHandle handle{};
    uint64_t closeRequestSeq = 0u;
    uint64_t documentVersion = 0u;
    UiFixedText<64> windowId{};

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return handle.IsValid() && closeRequestSeq != 0u && documentVersion != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiWindowCloseTicket& other) const noexcept {
        return handle == other.handle && closeRequestSeq == other.closeRequestSeq &&
               documentVersion == other.documentVersion;
    }
    [[nodiscard]] constexpr bool operator!=(const UiWindowCloseTicket& other) const noexcept {
        return !(*this == other);
    }
};

// Optional owned payload delivered on UI thread when completing an async prepare.
struct UiWindowPreparedPayload {
    StringView rmlPath{};
    StringView rmlContent{};
    bool useOverrideRml = false;
    bool isInlineRml = false;
    StringView stylePathOrContent{};
    bool applyStyle = false;
    bool isInlineStyle = false;
    Span<const StringView> requiredHitElementIds{};
};

// Optional non-owning host callbacks to bridge C14 InputRouter and C22-03 Runtime2D without
// introducing a link dependency from nova_ui onto engine/input.
struct UiWindowStackCallbacks {
    void* userData = nullptr;
    void (*onCancelTarget)(void* userData, uint64_t targetId) noexcept = nullptr;
    void (*onCancelAllCaptures)(void* userData, bool uiOnly) noexcept = nullptr;
    void (*onModalBarrierChanged)(void* userData, bool modalActive, int32_t barrierIndex) noexcept = nullptr;
};

struct UiWindowDesc {
    StringView windowId{};
    UiWindowMode mode = UiWindowMode::Overlay;
    StringView rmlPath{};
    StringView rmlContent{};
    bool isInlineRml = false;
    StringView stylePathOrContent{};
    bool applyInitialStyle = false;
    bool isInlineStyle = false;
    StringView defaultFocusElementId{};
    StringView backdropElementId{};
    bool handleBackAction = true;
    bool closeOnBackdropClick = false;
    Span<const StringView> requiredHitElementIds{};
};

struct UiWindowInfo {
    UiFixedText<64> windowId{};
    UiWindowHandle handle{};
    UiWindowMode mode = UiWindowMode::Overlay;
    uint32_t stackIndex = 0u;
    uint32_t documentGeneration = 0u;
    bool visible = false;
    bool isTop = false;
    bool blockedByModal = false;
    bool handleBackAction = true;
    bool closeOnBackdropClick = false;
    UiFixedText<64> savedFocusElementId{};
    UiFixedText<128> rmlSource{};
    UiFixedText<128> styleSource{};
    UiWindowState state = UiWindowState::Idle;
    uint64_t requestSeq = 0u;
    uint64_t documentVersion = 0u;
    uint64_t targetId = 0u;
    bool acceptingActions = false;
    bool subscriptionsActive = false;
    float savedScrollLeft = 0.0f;
    float savedScrollTop = 0.0f;
};

struct UiInputRouteResult {
    bool consumed = false;
    bool blockedByModal = false;
    bool hitBackdrop = false;
    bool triggeredClick = false;
    bool captureStarted = false;
    bool captureCanceled = false;
    bool backdropClosedWindow = false;
    UiFixedText<64> hitWindowId{};
    UiFixedText<64> hitElementId{};
    bool secondaryButtonIgnored = false;
    bool secondPointerBlocked = false;
    bool clippedOut = false;
    uint64_t hitTargetId = 0u;
};

struct UiKeyRouteResult {
    bool consumedByUi = false;
    bool blockedByModal = false;
    bool gameplayKeyEdge = false;
    UiFixedText<64> targetWindowId{};
    UiFixedText<64> focusedElementId{};
};

struct UiBackActionResult {
    bool handled = false;
    bool blockedByModal = false;
    bool closedWindow = false;
    UiFixedText<64> handledByWindowId{};
    UiFixedText<64> closedWindowId{};
    UiFixedText<64> newTopWindowId{};
    UiFixedText<64> restoredFocusElementId{};
    bool consumedWhileClosing = false;
};

struct UiWindowReloadSpec {
    StringView windowId{};
    StringView rmlPath{};
    StringView rmlContent{};
    bool isInlineRml = false;
    bool reloadDocument = false;
    StringView stylePathOrContent{};
    bool applyStyle = false;
    bool isInlineStyle = false;
    Span<const StringView> requiredHitElementIds{};
};

struct UiLocaleRefreshRequest {
    StringView localeTag{};
    uint64_t localeGeneration = 0u;
    StringView globalStylePathOrContent{};
    bool applyGlobalStyle = false;
    bool isInlineGlobalStyle = false;
    bool reloadAllDocuments = false;
    Span<const UiWindowReloadSpec> overrides{};
    bool verifyCriticalHitTargets = true;
};

struct UiWindowStackStats {
    uint64_t pushCount = 0u;
    uint64_t popCount = 0u;
    uint64_t closeMiddleCount = 0u;
    uint64_t clearAllCount = 0u;
    uint64_t focusTransitions = 0u;
    uint64_t focusRestoredFromSaved = 0u;
    uint64_t focusFallbackToFirstFocusable = 0u;
    uint64_t focusFallbackToRoot = 0u;
    uint64_t modalBlockedPointers = 0u;
    uint64_t modalBlockedKeys = 0u;
    uint64_t modalBlockedBackActions = 0u;
    uint64_t pointerCaptureCancellations = 0u;
    uint64_t canceledPointerReleases = 0u;
    uint64_t localeRefreshSuccesses = 0u;
    uint64_t localeRefreshFailures = 0u;
    uint64_t localeRollbacks = 0u;
    uint64_t backActionsHandled = 0u;

    // C16-01 state machine, input contract, and cost telemetry.
    uint64_t prepareStartedCount = 0u;
    uint64_t prepareCompletedCount = 0u;
    uint64_t prepareCanceledCount = 0u;
    uint64_t closeStartedCount = 0u;
    uint64_t closeCompletedCount = 0u;
    uint64_t duplicateCloseConsumed = 0u;
    uint64_t reopenQueuedCount = 0u;
    uint64_t staleAsyncCompletionsRejected = 0u;
    uint64_t staleCloseCompletionsRejected = 0u;
    uint64_t secondaryButtonIgnoredCount = 0u;
    uint64_t secondPointerTakeoverBlockedCount = 0u;
    uint64_t clippedHitRejections = 0u;
    uint64_t hiddenCandidateHitRejections = 0u;
    uint64_t localeMidCloseInvalidations = 0u;
    uint64_t barrierRecomputeCount = 0u;
    uint64_t fullTreeScanCount = 0u;
    uint64_t documentRebuildCount = 0u;
    uint32_t activeDocuments = 0u;
    uint32_t peakActiveDocuments = 0u;
    uint32_t activeSubscriptions = 0u;
    uint32_t peakActiveSubscriptions = 0u;
    uint32_t pendingRequests = 0u;
    uint32_t peakPendingRequests = 0u;
    uint32_t inFlightCandidateDocs = 0u;
    uint32_t peakInFlightCandidateDocs = 0u;
};

struct UiWindowStackConfig {
    AllocatorContext allocator{};
    UiSystem* uiSystem = nullptr;
    UiContextHandle context{};
    StringView initialLocaleTag{};
    uint64_t initialLocaleGeneration = 0u;
    uint64_t initialSurfaceVersion = 1u;
    uint64_t initialWorldKey = 1u;
    UiWindowStackCallbacks callbacks{};
};

struct UiWindowStackImpl;

class UiWindowStack {
public:
    static constexpr uint32_t kMaxWindowStackDepth = 32u;
    static constexpr uint32_t kMaxPendingRequests = 16u;

    UiWindowStack() noexcept = default;
    ~UiWindowStack();
    UiWindowStack(const UiWindowStack&) = delete;
    UiWindowStack& operator=(const UiWindowStack&) = delete;

    [[nodiscard]] Result<void> Initialize(const UiWindowStackConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    void SetCallbacks(UiWindowStackCallbacks callbacks) noexcept;

    // Synchronous window stack lifecycle operations (routed through the same formal state machine).
    [[nodiscard]] Result<UiWindowHandle> PushWindow(const UiWindowDesc& desc) noexcept;
    [[nodiscard]] Result<void> PopWindow() noexcept;
    [[nodiscard]] Result<uint32_t> PopTo(StringView windowId) noexcept;
    [[nodiscard]] Result<void> CloseWindow(StringView windowId) noexcept;
    [[nodiscard]] Result<void> CloseWindow(UiWindowHandle handle) noexcept;
    void ClearAll() noexcept;

    // Explicit async state machine transitions:
    //   Idle -> Preparing -> Active -> Closing -> Idle
    [[nodiscard]] Result<UiWindowPrepareTicket> BeginPushWindow(const UiWindowDesc& desc,
                                                                bool preloadCandidate = false) noexcept;
    [[nodiscard]] Result<UiWindowHandle> CompletePushWindow(UiWindowPrepareTicket ticket,
                                                            const UiWindowPreparedPayload* payload = nullptr) noexcept;
    [[nodiscard]] Result<void> CancelPreparingWindow(UiWindowPrepareTicket ticket) noexcept;
    [[nodiscard]] Result<void> FailPreparingWindow(UiWindowPrepareTicket ticket) noexcept;

    [[nodiscard]] Result<UiWindowCloseTicket> BeginCloseWindow(StringView windowId) noexcept;
    [[nodiscard]] Result<UiWindowCloseTicket> BeginCloseWindow(UiWindowHandle handle) noexcept;
    [[nodiscard]] Result<void> CompleteCloseWindow(UiWindowCloseTicket ticket,
                                                   UiWindowCloseReason reason = UiWindowCloseReason::Completed) noexcept;

    // Focus stack operations.
    [[nodiscard]] Result<void> FocusWindowElement(StringView windowId, StringView elementId) noexcept;
    [[nodiscard]] StringView GetFocusedWindowId() const noexcept;
    [[nodiscard]] StringView GetFocusedElementId() const noexcept;
    [[nodiscard]] bool IsFocusedOnWindowRoot() const noexcept;

    // Input routing, modal anti-penetration, button/capture discipline & release/blur/surface/world cancellation.
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerMove(int32_t x, int32_t y, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerMove(uint32_t pointerId, int32_t x, int32_t y,
                                                                uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerDown(uint32_t pointerId, int32_t x, int32_t y,
                                                                uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerDown(uint32_t pointerId, UiPointerButton button,
                                                                int32_t x, int32_t y, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerUp(uint32_t pointerId, int32_t x, int32_t y,
                                                              uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerUp(uint32_t pointerId, UiPointerButton button,
                                                              int32_t x, int32_t y, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerCancel(uint32_t pointerId, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerClick(int32_t x, int32_t y,
                                                                 uint64_t sequence = 0u) noexcept;
    void CancelPointerCapture() noexcept;
    void OnWindowFocusLost() noexcept;
    void OnSurfaceChanged(uint64_t newSurfaceVersion) noexcept;
    void OnWorldChanged(uint64_t newWorldKey) noexcept;
    [[nodiscard]] bool IsPointerCaptureActive() const noexcept;
    [[nodiscard]] uint32_t GetCapturedPointerId() const noexcept;
    [[nodiscard]] bool IsPointerCaptureClickEligible() const noexcept;
    [[nodiscard]] StringView GetCapturedWindowId() const noexcept;
    [[nodiscard]] StringView GetCapturedElementId() const noexcept;
    [[nodiscard]] uint64_t HitTestTargetId(int32_t x, int32_t y) const noexcept;

    [[nodiscard]] Result<UiKeyRouteResult> ProcessKeyEvent(uint32_t keyCode, bool pressed,
                                                           uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiBackActionResult> ProcessBackAction(uint64_t sequence = 0u) noexcept;

    // Atomic two-phase checked hot locale & stylesheet refresh (C13-01 / C15-01 contract):
    // 1. BeginLocaleRefresh stages isolated candidates & checks IsHitTarget on critical interactive elements.
    // 2. ValidateBeforeCommitLocaleRefresh performs ALL fallible checks before the commit barrier.
    // 3. CommitValidatedLocaleRefreshNoFail performs the guaranteed no-fail swap inside C13 CommitLocale.
    [[nodiscard]] Result<void> BeginLocaleRefresh(const UiLocaleRefreshRequest& request) noexcept;
    [[nodiscard]] Result<void> ValidateBeforeCommitLocaleRefresh(uint64_t expectedLocaleGeneration = 0u,
                                                                 uint64_t expectedSurfaceVersion = 0u) noexcept;
    void CommitValidatedLocaleRefreshNoFail() noexcept;
    [[nodiscard]] Result<void> CommitLocaleRefresh() noexcept;
    void RollbackLocaleRefresh() noexcept;
    [[nodiscard]] Result<void> RefreshLocaleAndStyles(const UiLocaleRefreshRequest& request) noexcept;
    [[nodiscard]] bool HasPendingLocaleRefresh() const noexcept;
    [[nodiscard]] bool IsPendingLocaleRefreshInvalidated() const noexcept;
    [[nodiscard]] StringView GetActiveLocaleTag() const noexcept;
    [[nodiscard]] uint64_t GetActiveLocaleGeneration() const noexcept;

    // Per-window DOM inspection & mutation helpers.
    [[nodiscard]] Result<void> GetWindowElementText(StringView windowId, StringView elementId,
                                                    UiFixedText<256>& outText) const noexcept;
    [[nodiscard]] Result<void> SetWindowElementText(StringView windowId, StringView elementId,
                                                    StringView utf8Text) noexcept;
    [[nodiscard]] Result<void> SetWindowElementVisible(StringView windowId, StringView elementId,
                                                       bool visible) noexcept;
    [[nodiscard]] Result<UiRectI> GetWindowElementRect(StringView windowId, StringView elementId) const noexcept;
    [[nodiscard]] bool IsWindowElementHitTarget(StringView windowId, StringView elementId) const noexcept;
    [[nodiscard]] Result<void> SetWindowElementScroll(StringView windowId, StringView elementId,
                                                      float scrollLeft, float scrollTop) noexcept;
    [[nodiscard]] Result<void> GetWindowElementScroll(StringView windowId, StringView elementId,
                                                      float& outScrollLeft, float& outScrollTop) const noexcept;
    [[nodiscard]] Result<void> RemoveWindowElement(StringView windowId, StringView elementId) noexcept;
    [[nodiscard]] Result<void> CaptureWindowDomSnapshot(StringView windowId, AllocatorContext allocator,
                                                        UiDomSnapshot& outSnapshot) const noexcept;

    // Stack introspection & diagnostics.
    [[nodiscard]] uint32_t GetStackDepth() const noexcept;
    [[nodiscard]] StringView GetWindowIdAt(uint32_t stackIndex) const noexcept;
    [[nodiscard]] StringView GetTopWindowId() const noexcept;
    [[nodiscard]] UiWindowState GetWindowState(StringView windowId) const noexcept;
    [[nodiscard]] UiWindowState GetWindowState(UiWindowHandle handle) const noexcept;
    [[nodiscard]] bool IsWindowAlive(StringView windowId) const noexcept;
    [[nodiscard]] bool IsWindowHandleAlive(UiWindowHandle handle) const noexcept;
    [[nodiscard]] bool IsWindowVisible(StringView windowId) const noexcept;
    [[nodiscard]] Result<void> GetWindowInfo(StringView windowId, UiWindowInfo& outInfo) const noexcept;
    [[nodiscard]] bool HasActiveModalBarrier() const noexcept;
    [[nodiscard]] int32_t GetModalBarrierIndex() const noexcept;
    [[nodiscard]] uint64_t GetInteractionGeneration() const noexcept;
    [[nodiscard]] uint64_t GetSurfaceVersion() const noexcept;
    [[nodiscard]] uint64_t GetWorldKey() const noexcept;
    [[nodiscard]] uint32_t GetLiveRmlDocumentCount() const noexcept;
    [[nodiscard]] UiWindowStackStats GetStats() const noexcept;

private:
    UiWindowStackImpl* m_impl = nullptr;
};

// Reusable C13 ICheckedLocaleConsumer adapter for UiWindowStack (zero link dependency on engine/localization).
// Host/C22-03 instantiates with nova::i18n::ICheckedLocaleConsumer and nova::i18n::LocaleSnapshot,
// implements BuildRefreshRequest, and attaches via LocalizationServer::AttachCheckedConsumer.
template <class CheckedConsumer, class Snapshot>
class UiWindowStackLocaleConsumer : public CheckedConsumer {
public:
    explicit UiWindowStackLocaleConsumer(UiWindowStack& stack) noexcept : m_stack(stack) {}
    UiWindowStackLocaleConsumer(const UiWindowStackLocaleConsumer&) = delete;
    UiWindowStackLocaleConsumer& operator=(const UiWindowStackLocaleConsumer&) = delete;

    [[nodiscard]] uint64_t AppliedGeneration() const noexcept final { return m_appliedGeneration; }
    [[nodiscard]] Error RecoveryError() const noexcept final { return m_recoveryError; }

    [[nodiscard]] Result<void> PrepareLocale(const Snapshot& candidate, const Snapshot& current) noexcept final {
        m_recoveryError = Error{};
        m_pendingGeneration = 0u;
        m_pendingSurfaceVersion = m_stack.GetSurfaceVersion();
        UiLocaleRefreshRequest req{};
        Result<void> buildRes = BuildRefreshRequest(candidate, current, req);
        if (buildRes.IsErr()) {
            return buildRes;
        }
        Result<void> beginRes = m_stack.BeginLocaleRefresh(req);
        if (beginRes.IsErr()) {
            return beginRes;
        }
        m_pendingGeneration = candidate.generation;
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> ValidateBeforeCommit(const Snapshot& candidate) noexcept final {
        if (m_pendingGeneration == 0u || candidate.generation != m_pendingGeneration) {
            return Result<void>::Failure(
                Error{ErrorCode::StaleLease, StringView("UI.WindowStack"), StringView("locale candidate mismatch"), 1});
        }
        Result<void> stackValid =
            m_stack.ValidateBeforeCommitLocaleRefresh(candidate.generation, m_pendingSurfaceVersion);
        if (stackValid.IsErr()) {
            return stackValid;
        }
        return ValidateOwner(candidate);
    }

    // Guaranteed no-fail exchange after ValidateBeforeCommit succeeded.
    void CommitLocale(const Snapshot& candidate) noexcept final {
        m_stack.CommitValidatedLocaleRefreshNoFail();
        m_appliedGeneration = candidate.generation;
        m_pendingGeneration = 0u;
    }

    void RollbackLocale(const Snapshot& /*previous*/) noexcept final {
        m_stack.RollbackLocaleRefresh();
        m_pendingGeneration = 0u;
    }

protected:
    [[nodiscard]] virtual Result<void> BuildRefreshRequest(const Snapshot& candidate, const Snapshot& current,
                                                           UiLocaleRefreshRequest& outRequest) noexcept = 0;
    [[nodiscard]] virtual Result<void> ValidateOwner(const Snapshot& /*candidate*/) noexcept {
        return Result<void>::Success();
    }

    UiWindowStack& m_stack;
    uint64_t m_appliedGeneration = 0u;
    uint64_t m_pendingGeneration = 0u;
    uint64_t m_pendingSurfaceVersion = 0u;
    Error m_recoveryError{};
};

} // namespace nova::ui
