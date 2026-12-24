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

enum class UiSceneTransitionPolicy : uint8_t {
    CloseOnSceneChange = 0,
    PersistAcrossScene = 1,
    HideAndRestoreOnScene = 2,
};

enum class UiInterruptionPolicy : uint8_t {
    PreserveState = 0,
    PauseAndCancelCaptures = 1,
    CloseOnInterruption = 2,
};

enum class UiInterruptionReason : uint8_t {
    AppBackground = 0,
    FocusLost = 1,
    SystemOverlay = 2,
    AudioOrCall = 3,
};

// A pointer number is unique only inside a connected device generation. The
// one-argument form reserves the anonymous device for direct UI injection.
struct UiPointerId {
    uint64_t number;
    uint32_t deviceIndex;
    uint32_t deviceGeneration;

    constexpr UiPointerId(uint64_t id = 0u, uint32_t index = UINT32_MAX, uint32_t generation = 0u) noexcept
        : number(id), deviceIndex(index), deviceGeneration(generation) {}
    constexpr bool operator==(const UiPointerId&) const = default;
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
    uint64_t sceneEpoch = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return handle.IsValid() && requestSeq != 0u && documentVersion != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiWindowPrepareTicket& other) const noexcept {
        return handle == other.handle && requestSeq == other.requestSeq &&
               documentVersion == other.documentVersion && sceneEpoch == other.sceneEpoch;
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
    uint64_t sceneEpoch = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return handle.IsValid() && closeRequestSeq != 0u && documentVersion != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const UiWindowCloseTicket& other) const noexcept {
        return handle == other.handle && closeRequestSeq == other.closeRequestSeq &&
               documentVersion == other.documentVersion && sceneEpoch == other.sceneEpoch;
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

// Optional non-owning host callbacks to bridge C14 InputRouter, G13 Runtime2D external texture
// view retirement, and C22-03 without introducing a link dependency from nova_ui onto engine/input.
enum class UiTextureInvalidationReason : uint8_t {
    WindowClosed = 0,
    LocaleChanged = 1,
    FontChanged = 2,
    StackCleared = 3,
    StackShutdown = 4,
    ThemeChanged = 5,
};

struct UiTextureInvalidationEvent {
    UiTextureInvalidationReason reason = UiTextureInvalidationReason::WindowClosed;
    uint64_t invalidationEpoch = 0u;
    uint64_t localeGeneration = 0u;
    uint64_t surfaceVersion = 0u;
    uint64_t worldKey = 0u;
    UiWindowHandle windowHandle{};
    UiFixedText<64> windowId{};
    UiContextHandle context{};
};

// Optional non-owning localization text resolver for SetLocale() auto-relocalization
// (zero link dependency on nova_localization).
struct UiLocaleResolver {
    void* userData = nullptr;
    bool (*resolveText)(void* userData, StringView localeTag, StringView key, StringView& outText) noexcept = nullptr;
};

struct UiWindowStackCallbacks {
    void* userData = nullptr;
    void (*onCancelTarget)(void* userData, uint64_t targetId) noexcept = nullptr;
    void (*onCancelAllCaptures)(void* userData, bool uiOnly) noexcept = nullptr;
    void (*onModalBarrierChanged)(void* userData, bool modalActive, int32_t barrierIndex) noexcept = nullptr;
    void (*onExternalTextureInvalidated)(void* userData, const UiTextureInvalidationEvent& event) noexcept = nullptr;
};

class UiWindowStack;

enum class UiWindowStackObserverEvent : uint8_t {
    ModalBarrierChanged = 0,
    WindowClosed = 1,
    StackCleared = 2,
    StackShutdown = 3,
    SceneOrInterruptionChanged = 4,
};

using UiWindowStackObserverFn = void (*)(void* userData, const UiWindowStack* stack,
                                         UiWindowStackObserverEvent event, UiWindowHandle affectedWindow) noexcept;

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
    // Layer 0 optional base HUD: pinned at index 0 beneath normal windows, automatically hidden by
    // Exclusive layers, receives Overlay fall-through clicks, and blocked by Modal/Exclusive barriers.
    bool isHudLayer = false;
    UiSceneTransitionPolicy sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
    UiInterruptionPolicy interruptionPolicy = UiInterruptionPolicy::PreserveState;
};

struct UiDeclaredView {
    UiWindowHandle window{};
    UiFixedText<64> windowId{};
    UiFixedText<64> viewKey{};
    uint64_t layoutRevision = 0u;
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
    bool isHudLayer = false;
    UiSceneTransitionPolicy sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
    UiInterruptionPolicy interruptionPolicy = UiInterruptionPolicy::PreserveState;
    bool hiddenBySceneTransition = false;
    bool pausedByInterruption = false;
    uint64_t sceneEpoch = 0u;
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
    // Excludes an otherwise unhandled key intercepted only by the modal barrier.
    bool consumedByControl = false;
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

    // WP-09 unified DataModel, auto-relocalization, and external-texture invalidation telemetry.
    uint64_t textureInvalidationCount = 0u;
    uint64_t dynamicModelDirtyNotifications = 0u;
    uint64_t actionEventsDispatched = 0u;
    uint64_t actionEventsDropped = 0u;
    uint64_t autoRelocalizeCount = 0u;
    uint32_t dynamicModelCount = 0u;
    uint32_t dynamicModelFieldCount = 0u;

    // C15/C16 theme switching & reusable game component telemetry.
    uint64_t themeSwitchSuccesses = 0u;
    uint64_t themeSwitchFailures = 0u;
    uint64_t themeRollbacks = 0u;
    uint64_t tabSwitchCount = 0u;
    uint64_t confirmGuardBlockedCount = 0u;

    // C16 cross-scene transition policy & OS/system interruption recovery telemetry.
    uint64_t sceneTransitionBegins = 0u;
    uint64_t sceneTransitionCompletes = 0u;
    uint64_t sceneClosedWindowCount = 0u;
    uint64_t sceneHiddenWindowCount = 0u;
    uint64_t sceneRestoredWindowCount = 0u;
    uint64_t sceneStaleTicketsRejected = 0u;
    uint64_t interruptionBegins = 0u;
    uint64_t interruptionEnds = 0u;
    uint64_t interruptionClosedWindowCount = 0u;
    uint64_t interruptionPausedWindowCount = 0u;
    uint64_t interruptionCaptureCancelCount = 0u;
};

// ---- Reusable Game UI Component Types (Toast Queue, Tabbed Panel, Modal Confirm Guard) ----

enum class UiToastPriority : uint8_t {
    Low = 0,
    Normal = 1,
    High = 2,
    Critical = 3,
};

enum class UiToastQueuePolicy : uint8_t {
    RejectWhenFull = 0,
    DropOldestLowestPriority = 1,
    CoalesceByDedupeKey = 2,
};

struct UiToastConfig {
    uint32_t maxVisible = 3u;
    uint32_t maxQueued = 16u;
    UiToastQueuePolicy overflowPolicy = UiToastQueuePolicy::DropOldestLowestPriority;
    bool pauseTimersDuringModal = false;
};

struct UiToastDesc {
    StringView title{};
    StringView message{};
    StringView dedupeKey{};
    UiToastPriority priority = UiToastPriority::Normal;
    float durationSeconds = 3.0f;
    uint32_t categoryId = 0u;
};

struct UiToastEntry {
    uint64_t toastId = 0u;
    UiFixedText<64> dedupeKey{};
    UiFixedText<64> title{};
    UiFixedText<256> message{};
    UiToastPriority priority = UiToastPriority::Normal;
    float durationSeconds = 0.0f;
    float remainingSeconds = 0.0f;
    uint32_t repeatCount = 1u;
    uint32_t categoryId = 0u;
    bool visible = false;
};

struct UiToastStats {
    uint64_t enqueuedCount = 0u;
    uint64_t coalescedCount = 0u;
    uint64_t droppedCount = 0u;
    uint64_t expiredCount = 0u;
    uint64_t dismissedCount = 0u;
    uint32_t activeVisibleCount = 0u;
    uint32_t queuedCount = 0u;
};

struct UiTabDesc {
    StringView tabId{};
    StringView triggerElementId{};
    StringView panelElementId{};
    StringView defaultFocusElementId{};
    bool enabled = true;
};

struct UiTabGroupDesc {
    StringView windowId{};
    StringView groupId{};
    Span<const UiTabDesc> tabs{};
    uint32_t initialTabIndex = 0u;
    bool wrapNavigation = true;
};

struct UiTabGroupState {
    UiFixedText<64> windowId{};
    UiFixedText<64> groupId{};
    uint32_t tabCount = 0u;
    uint32_t activeTabIndex = 0u;
    UiFixedText<64> activeTabId{};
    UiFixedText<64> activeSavedFocusElementId{};
};

enum class UiConfirmOutcome : uint8_t {
    Pending = 0,
    Confirmed = 1,
    Canceled = 2,
    DismissedByBack = 3,
    DismissedByBackdrop = 4,
    ClosedExternally = 5,
};

struct UiConfirmDialogDesc {
    UiWindowDesc windowDesc{};
    StringView confirmElementId{};
    StringView cancelElementId{};
    uint64_t requestTag = 0u;
    float confirmArmDelaySeconds = 0.0f;
    bool allowCancelBeforeArmed = true;
    bool allowBackToCancel = true;
    bool allowBackdropToCancel = false;
    bool autoCloseOnDecision = true;
};

struct UiConfirmDialogResult {
    UiFixedText<64> windowId{};
    uint64_t requestTag = 0u;
    UiConfirmOutcome outcome = UiConfirmOutcome::Pending;
    bool guardBlockedPrematureConfirm = false;
    uint32_t blockedConfirmAttempts = 0u;
    uint32_t blockedRoutingAttempts = 0u;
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
    UiLocaleResolver localeResolver{};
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
    void SetLocaleResolver(UiLocaleResolver resolver) noexcept;

    // Unified single-context & Layer 0 optional HUD controls (RFC-0012 Pillar 5 / WP-09).
    [[nodiscard]] UiContextHandle GetContext() const noexcept;
    [[nodiscard]] bool HasHudWindow() const noexcept;
    [[nodiscard]] StringView GetHudWindowId() const noexcept;
    [[nodiscard]] Result<void> Update(double advanceSeconds = 0.0) noexcept;
    [[nodiscard]] Result<void> Render(render::Graphics2D* overrideGraphics2D = nullptr) noexcept;

    // Generic dynamic UiDataModel & UiActionEvent(windowId, actionName, sourceElementId, arg) bridge.
    // Models and fields are dynamically heap-backed (zero hardcoded HUD fields, diff-suppressed dirty).
    [[nodiscard]] Result<void> EnsureDataModel(StringView modelName) noexcept;
    [[nodiscard]] Result<void> SetModelInt32(StringView modelName, StringView fieldName, int32_t value) noexcept;
    [[nodiscard]] Result<void> SetModelFloat32(StringView modelName, StringView fieldName, float value) noexcept;
    [[nodiscard]] Result<void> SetModelBool(StringView modelName, StringView fieldName, bool value) noexcept;
    // Make a template name resolvable before preloading RML. This does not
    // overwrite a value or commit a type. The first SetModel* defines it.
    [[nodiscard]] Result<void> DeclareTemplateField(StringView modelName, StringView fieldName) noexcept;
    [[nodiscard]] Result<void> SetModelText(StringView modelName, StringView fieldName, StringView utf8Text) noexcept;
    [[nodiscard]] Result<void> GetModelInt32(StringView modelName, StringView fieldName,
                                             int32_t& outValue) const noexcept;
    [[nodiscard]] Result<void> GetModelFloat32(StringView modelName, StringView fieldName,
                                               float& outValue) const noexcept;
    [[nodiscard]] Result<void> GetModelBool(StringView modelName, StringView fieldName, bool& outValue) const noexcept;
    [[nodiscard]] Result<void> GetModelText(StringView modelName, StringView fieldName,
                                            UiFixedText<256>& outText) const noexcept;
    [[nodiscard]] Result<void> BindModelLocalizedText(StringView modelName, StringView fieldName,
                                                      StringView localeKey) noexcept;
    [[nodiscard]] Result<void> BindModelAction(StringView modelName, StringView actionName,
                                               uint32_t actionId = 0u) noexcept;
    void SetDispatchContext(uint64_t worldKey, uint64_t targetTick, uint64_t entityRef) noexcept;
    void BeginStep(uint64_t targetTick) noexcept;
    [[nodiscard]] Span<const UiActionEvent> PendingActionEvents() const noexcept;
    [[nodiscard]] size_t DrainActionEvents(Span<UiActionEvent> outEvents) noexcept;

    // Explicit external-texture view invalidation hooks for Runtime2D / GPU fence retirement.
    void NotifyFontChanged() noexcept;
    [[nodiscard]] uint64_t GetTextureInvalidationEpoch() const noexcept;
    [[nodiscard]] Span<const UiTextureInvalidationEvent> PendingTextureInvalidations() const noexcept;
    [[nodiscard]] size_t DrainTextureInvalidations(Span<UiTextureInvalidationEvent> outEvents) noexcept;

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
                                                                bool preloadCandidate = false,
                                                                bool allowActiveSameId = false) noexcept;
    [[nodiscard]] Result<void> ValidateWindowCandidate(const UiWindowDesc& desc) noexcept;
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
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerMove(UiPointerId pointerId, int32_t x, int32_t y,
                                                                uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerDown(UiPointerId pointerId, int32_t x, int32_t y,
                                                                uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerDown(UiPointerId pointerId, UiPointerButton button,
                                                                int32_t x, int32_t y, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerUp(UiPointerId pointerId, int32_t x, int32_t y,
                                                              uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerUp(UiPointerId pointerId, UiPointerButton button,
                                                              int32_t x, int32_t y, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerCancel(UiPointerId pointerId, uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerClick(int32_t x, int32_t y,
                                                                 uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiInputRouteResult> ProcessPointerWheel(int32_t x, int32_t y, float deltaX, float deltaY,
                                                                 uint32_t modifiers = 0u,
                                                                 uint64_t sequence = 0u) noexcept;
    void CancelPointerCapture() noexcept;
    void OnWindowFocusLost() noexcept;
    void OnSurfaceChanged(uint64_t newSurfaceVersion) noexcept;
    void OnWorldChanged(uint64_t newWorldKey) noexcept;

    // Transactional cross-scene window lifecycle policy controls.
    [[nodiscard]] Result<void> OnSceneTransitionBegin(uint64_t nextSceneEpoch) noexcept;
    [[nodiscard]] Result<void> OnSceneTransitionComplete(uint64_t nextSceneEpoch) noexcept;
    [[nodiscard]] bool IsInSceneTransition() const noexcept;
    [[nodiscard]] uint64_t CurrentSceneEpoch() const noexcept;

    // OS / system interruption recovery controls (app background, focus lost, system overlay, audio/call).
    [[nodiscard]] Result<void> OnSystemInterruptionBegin(UiInterruptionReason reason) noexcept;
    [[nodiscard]] Result<void> OnSystemInterruptionEnd() noexcept;
    [[nodiscard]] bool IsInterrupted() const noexcept;
    [[nodiscard]] uint32_t GetInterruptionDepth() const noexcept;
    [[nodiscard]] bool IsPointerCaptureActive() const noexcept;
    [[nodiscard]] UiPointerId GetCapturedPointerId() const noexcept;
    [[nodiscard]] bool IsPointerCaptureClickEligible() const noexcept;
    [[nodiscard]] StringView GetCapturedWindowId() const noexcept;
    [[nodiscard]] StringView GetCapturedElementId() const noexcept;
    [[nodiscard]] uint64_t HitTestTargetId(int32_t x, int32_t y) const noexcept;

    [[nodiscard]] Result<UiKeyRouteResult> ProcessKeyEvent(uint32_t keyCode, bool pressed,
                                                           uint64_t sequence = 0u) noexcept;
    [[nodiscard]] Result<UiKeyRouteResult> ProcessKeyEventWithModifiers(
        uint32_t keyCode, bool pressed, uint32_t modifiers, uint64_t sequence = 0u, bool repeat = false) noexcept;
    [[nodiscard]] Result<UiBackActionResult> ProcessBackAction(uint64_t sequence = 0u) noexcept;

    // Input modality tracking & barrier-aware gamepad UI navigation (CORE-46 / GAP-46-01).
    static constexpr uint32_t kGamepadNavKeyCodeBase = 0x1000u;
    [[nodiscard]] static constexpr uint32_t EncodeGamepadNavKeyCode(UiGamepadNavAction action) noexcept {
        return kGamepadNavKeyCodeBase + static_cast<uint32_t>(action);
    }
    [[nodiscard]] static constexpr bool TryDecodeGamepadNavKeyCode(uint32_t keyCode,
                                                                   UiGamepadNavAction& outAction) noexcept {
        if (keyCode < kGamepadNavKeyCodeBase ||
            keyCode > kGamepadNavKeyCodeBase + static_cast<uint32_t>(UiGamepadNavAction::Cancel)) {
            return false;
        }
        outAction = static_cast<UiGamepadNavAction>(keyCode - kGamepadNavKeyCodeBase);
        return true;
    }
    [[nodiscard]] Result<void> SetInputModality(UiInputModality modality) noexcept;
    [[nodiscard]] UiInputModalityState GetInputModalityState() const noexcept;
    [[nodiscard]] Result<UiKeyRouteResult> ProcessGamepadNavigation(UiGamepadNavAction action, bool pressed,
                                                                    uint64_t sequence = 0u) noexcept;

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
    // High-level atomic SetLocale() auto-relocalization of the active window stack:
    // relocalizes data-l10n / data-loc-key / data-i18n elements and localized DataModel fields via
    // UiLocaleResolver (plus optional document/style refresh), cancels active capture, preserves
    // focus/scroll, and emits LocaleChanged external-texture invalidation.
    [[nodiscard]] Result<void> SetLocale(StringView localeTag, uint64_t localeGeneration = 0u,
                                         const UiLocaleRefreshRequest* optionalRefresh = nullptr) noexcept;
    [[nodiscard]] bool HasPendingLocaleRefresh() const noexcept;
    [[nodiscard]] bool IsPendingLocaleRefreshInvalidated() const noexcept;
    [[nodiscard]] StringView GetActiveLocaleTag() const noexcept;
    [[nodiscard]] uint64_t GetActiveLocaleGeneration() const noexcept;

    // Theme token registry & transactional theme switching (Prepare / Commit / Rollback).
    [[nodiscard]] Result<void> RegisterTheme(const UiThemeDescriptor& desc) noexcept;
    [[nodiscard]] Result<void> ReplaceTheme(const UiThemeDescriptor& desc) noexcept;
    [[nodiscard]] Result<void> UnregisterTheme(StringView themeId) noexcept;
    [[nodiscard]] bool HasTheme(StringView themeId) const noexcept;
    [[nodiscard]] Result<void> PrepareThemeSwitch(StringView themeId) noexcept;
    [[nodiscard]] Result<void> CommitThemeSwitch() noexcept;
    void RollbackThemeSwitch() noexcept;
    [[nodiscard]] Result<void> SwitchTheme(StringView themeId) noexcept;
    [[nodiscard]] Result<UiThemeToken> GetActiveThemeToken(StringView tokenName) const noexcept;
    [[nodiscard]] Result<UiThemeColor> GetThemeColor(StringView tokenName) const noexcept;
    [[nodiscard]] Result<float> GetThemeSpacing(StringView tokenName) const noexcept;
    [[nodiscard]] Result<float> GetThemeFontScale(StringView tokenName) const noexcept;
    [[nodiscard]] UiThemeState GetThemeState() const noexcept;

    // Reusable Game UI Component Helpers:
    // 1. Toast / banner queue policy (priority, dedupe coalescing, bounded capacity, modal timer pause).
    [[nodiscard]] Result<void> ConfigureToastQueue(const UiToastConfig& config) noexcept;
    [[nodiscard]] Result<uint64_t> EnqueueToast(const UiToastDesc& desc) noexcept;
    [[nodiscard]] Result<void> DismissToast(uint64_t toastId) noexcept;
    void ClearToasts() noexcept;
    void TickToasts(double deltaSeconds) noexcept;
    [[nodiscard]] size_t GetVisibleToasts(Span<UiToastEntry> outEntries) const noexcept;
    [[nodiscard]] size_t GetQueuedToasts(Span<UiToastEntry> outEntries) const noexcept;
    [[nodiscard]] UiToastStats GetToastStats() const noexcept;

    // 2. Tabbed panel state & per-tab focus restoration.
    [[nodiscard]] Result<void> RegisterTabGroup(const UiTabGroupDesc& desc) noexcept;
    [[nodiscard]] Result<void> UnregisterTabGroup(StringView windowId, StringView groupId) noexcept;
    [[nodiscard]] Result<void> SelectTab(StringView windowId, StringView groupId, uint32_t tabIndex,
                                         bool restoreFocus = true) noexcept;
    [[nodiscard]] Result<void> SelectTabById(StringView windowId, StringView groupId, StringView tabId,
                                             bool restoreFocus = true) noexcept;
    [[nodiscard]] Result<uint32_t> CycleTab(StringView windowId, StringView groupId, int32_t delta,
                                            bool restoreFocus = true) noexcept;
    [[nodiscard]] Result<void> SetTabEnabled(StringView windowId, StringView groupId, StringView tabId,
                                             bool enabled) noexcept;
    [[nodiscard]] Result<UiTabGroupState> GetTabGroupState(StringView windowId, StringView groupId) const noexcept;

    // 3. Modal confirm-dialog routing guard (strict Modal/Exclusive barrier, optional arm delay, single-shot outcome).
    [[nodiscard]] Result<UiWindowHandle> PushConfirmDialog(const UiConfirmDialogDesc& desc) noexcept;
    [[nodiscard]] bool IsConfirmDialogArmed(StringView windowId) const noexcept;
    [[nodiscard]] Result<UiConfirmDialogResult> GetConfirmDialogResult(StringView windowId) const noexcept;
    [[nodiscard]] UiConfirmDialogResult GetLastConfirmDialogResult() const noexcept;

    // Per-window DOM inspection & mutation helpers.
    [[nodiscard]] Result<void> GetWindowElementText(StringView windowId, StringView elementId,
                                                    UiFixedText<256>& outText) const noexcept;
    [[nodiscard]] Result<void> SetWindowElementText(StringView windowId, StringView elementId,
                                                    StringView utf8Text) noexcept;
    [[nodiscard]] Result<void> SetWindowElementRichText(StringView windowId, StringView elementId,
                                                        StringView markupUtf8,
                                                        const UiRichTextParseOptions* options = nullptr) noexcept;
    [[nodiscard]] Result<void> SetWindowElementVisible(StringView windowId, StringView elementId,
                                                       bool visible) noexcept;
    [[nodiscard]] Result<UiRectI> GetWindowElementRect(StringView windowId, StringView elementId) const noexcept;
    // Checks the actual RmlUi document once at script slot mount, including
    // duplicate keys. No third-party DOM pointers escape the stack.
    [[nodiscard]] bool HasUniqueWindowView(StringView windowId, StringView viewKey) const noexcept;
    [[nodiscard]] Result<UiDeclaredView> ResolveDeclaredView(uint64_t windowKey, uint64_t slotKey) const noexcept;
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
    [[nodiscard]] static UiWindowStack* GetCurrentlyRenderingStack() noexcept;
    [[nodiscard]] bool RegisterStackObserver(void* userData, UiWindowStackObserverFn fn) noexcept;
    void UnregisterStackObserver(void* userData, UiWindowStackObserverFn fn) noexcept;
    [[nodiscard]] UiWindowHandle ResolveRenderingNovaViewWindow(StringView viewKey, float originX, float originY,
                                                                float width, float height, bool interactive) noexcept;
    [[nodiscard]] bool IsWindowInputAllowed(UiWindowHandle handle) const noexcept;
    [[nodiscard]] bool IsWindowBlockedByModal(UiWindowHandle handle) const noexcept;
    [[nodiscard]] uint64_t GetInteractionGeneration() const noexcept;
    [[nodiscard]] uint64_t GetSurfaceVersion() const noexcept;
    [[nodiscard]] uint64_t GetWorldKey() const noexcept;
    [[nodiscard]] uint32_t GetLiveRmlDocumentCount() const noexcept;
    [[nodiscard]] UiWindowStackStats GetStats() const noexcept;

private:
    [[nodiscard]] Result<void> BindTextOrDeclare(StringView modelName, StringView fieldName,
                                                 StringView utf8Text, bool declaration) noexcept;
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
