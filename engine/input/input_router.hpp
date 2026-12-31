#pragma once
#include "action_map.hpp"
#include "screen_adapter.hpp"

namespace nova::input {
enum class InputSource : uint8_t { Live, RawReplay, LogicalReplay };
enum class ContextBlockMode : uint8_t { PassThrough, ConsumeMatched, BlockLower };
enum class RebindState : uint8_t { Idle, WaitingDown, WaitingUp, Applied, Conflict, Canceled };
enum class EdgeKind : uint8_t { Press, Release, Cancel };
enum class StepPhase : uint8_t { Idle, CandidateOpen, RollbackPendingRetry };
inline constexpr uint32_t kMaxCaptures = 32;
inline constexpr uint32_t kMaxContexts = 16;
inline constexpr uint32_t kMaxUiCommands = 64;
inline constexpr uint32_t kMaxBindingProfiles = 8;
inline constexpr uint32_t kMaxProfileNameLength = 32;
inline constexpr uint32_t kDefaultInputBufferCapacity = 32;
using ComboId = uint64_t;
inline constexpr uint32_t kMaxComboPatterns = 32;
inline constexpr uint32_t kMaxComboSteps = 8;
inline constexpr uint32_t kMaxComboMatchesPerStep = 16;
struct BindingProfileDef {
    StringView name{};
    Span<const InputBinding> bindings{};
};
struct Edge {
    ActionId action = 0;
    uint64_t sequence = 0;
    EdgeKind kind{};
    uint8_t timestampNsTop8 = 0;
    uint16_t timestampNsMid16 = 0;
    uint32_t timestampNsLo32 = 0;
    bool operator==(const Edge&) const = default;

    [[nodiscard]] constexpr bool HasTimestamp() const noexcept {
        return (timestampNsTop8 & 0x80u) != 0u;
    }
    [[nodiscard]] constexpr uint64_t TimestampNs() const noexcept {
        return (static_cast<uint64_t>(timestampNsTop8 & 0x7Fu) << 48u) |
               (static_cast<uint64_t>(timestampNsMid16) << 32u) | static_cast<uint64_t>(timestampNsLo32);
    }
    constexpr void SetTimestampNs(uint64_t ns) noexcept {
        constexpr uint64_t kMax55 = (UINT64_C(1) << 55u) - 1u;
        const uint64_t clamped = ns > kMax55 ? kMax55 : ns;
        timestampNsTop8 = static_cast<uint8_t>(0x80u | ((clamped >> 48u) & 0x7Fu));
        timestampNsMid16 = static_cast<uint16_t>((clamped >> 32u) & 0xFFFFu);
        timestampNsLo32 = static_cast<uint32_t>(clamped & 0xFFFFFFFFu);
    }
};
// Pure value-type candidate UI business command staged without linking RmlUi or engine/ui.
struct UiCommandRecord {
    uint64_t world = 0;
    uint64_t targetTick = 0;
    uint64_t sourceSequence = 0;
    uint64_t target = 0;
    uint32_t commandId = 0;
    uint32_t flags = 0;
    int64_t arg0 = 0;
    int64_t arg1 = 0;
    bool operator==(const UiCommandRecord&) const = default;
};
struct RouterMetrics {
    uint64_t bindingsVisited = 0;
    uint64_t lateEvents = 0;
    uint64_t hitTestCalls = 0;
    uint64_t pointerCallbacks = 0;
    uint64_t recordCallbacks = 0;
    uint64_t uiCommandCallbacks = 0;
    uint64_t edgeOverflowResyncs = 0;
    uint64_t captureOverflowResyncs = 0;
    uint64_t uiCommandOverflows = 0;
    uint32_t queueHighWater = 0;
};
struct RouterMemoryReport {
    InputScope scope{};
    uint32_t deviceLimit = kDeviceLimit;
    uint32_t padLimit = kPadLimit;
    uint32_t captureLimit = kMaxCaptures;
    uint32_t contextLimit = kMaxContexts;
    uint32_t actionLimit = kMaxActions;
    uint32_t bindingLimit = kMaxBindings;
    uint32_t edgeLimit = 4096;
    uint32_t uiCommandLimit = kMaxUiCommands;
    uint32_t queueCapacity = 0;
    uint64_t rawEventBytes = sizeof(RawEvent);
    uint64_t queueBufferBytes = 0;
    uint64_t routerStateBytes = 0;
    uint64_t actionFrameBytes = 0;
    uint64_t actionMapBytes = 0;
    uint64_t totalRouterBytes = 0;
    uint32_t peakDeviceCount = 0;
    uint32_t peakCaptureCount = 0;
    uint32_t peakContextCount = 0;
    uint32_t peakEdgeCount = 0;
    uint32_t peakUiCommandCount = 0;
    uint32_t queueHighWater = 0;
};
struct ActionSnapshot {
    ActionId action = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t heldTicks = 0;
    bool held = false;
    bool justPressed = false;
    bool justReleased = false;
    bool buffered = false;
    bool pointer = false;
    bool operator==(const ActionSnapshot&) const = default;
    Vec2 Value() const {
        float scale = pointer ? 256.0f : 32767.0f;
        return {float(x) / scale, float(y) / scale};
    }
};
struct TouchPoint {
    uint64_t pointer = 0;
    uint64_t target = 0; // Zero denotes the game surface.
    int32_t x = 0;       // Quantized Q24.8 design X.
    int32_t y = 0;       // Quantized Q24.8 design Y.
    bool operator==(const TouchPoint&) const = default;
    Vec2 Position() const noexcept {
        return {float(x) / 256.0f, float(y) / 256.0f};
    }
};
struct RouterState;
class ActionFrame {
public:
    static constexpr uint32_t kEdgeCapacity = 4096;
    static constexpr uint32_t kMaxTouchPoints = 10;

    ActionFrame() noexcept = default;
    ~ActionFrame() = default;
    ActionFrame(const ActionFrame&) = delete;
    ActionFrame& operator=(const ActionFrame&) = delete;
    ActionFrame(ActionFrame&&) noexcept = default;
    ActionFrame& operator=(ActionFrame&&) noexcept = default;

    [[nodiscard]] Result<void> ReserveEdges(AllocatorContext allocator, uint32_t capacity = kEdgeCapacity);
    [[nodiscard]] Result<void> CopyFrom(AllocatorContext allocator, const ActionFrame& source);
    void Reset() noexcept;

    InputScope Scope() const {
        return m_scope;
    }
    uint64_t Tick() const {
        return m_tick;
    }
    Span<const ActionSnapshot> Actions() const {
        return {m_actions, m_count};
    }
    Span<const Edge> Edges() const {
        return m_edges.AsSpan();
    }
    Span<const TouchPoint> Touches() const {
        return {m_touches, m_touchCount};
    }
    uint32_t EdgeCapacity() const noexcept {
        return static_cast<uint32_t>(m_edges.Capacity());
    }
    uint8_t Modifiers() const noexcept {
        return m_modifiers;
    }
    Vec2 WheelDelta() const noexcept {
        return {float(m_wheelX) / 256.0f, float(m_wheelY) / 256.0f};
    }
    int32_t WheelXQuantized() const noexcept {
        return m_wheelX;
    }
    int32_t WheelYQuantized() const noexcept {
        return m_wheelY;
    }
    bool HasHover() const noexcept {
        return m_hasHover;
    }
    Vec2 HoverPosition() const noexcept {
        return {float(m_hoverX) / 256.0f, float(m_hoverY) / 256.0f};
    }
    int32_t HoverXQuantized() const noexcept {
        return m_hoverX;
    }
    int32_t HoverYQuantized() const noexcept {
        return m_hoverY;
    }
    uint64_t HoverTarget() const noexcept {
        return m_hoverTarget;
    }
    bool FocusLost() const noexcept {
        return m_focusLost;
    }
    const ActionSnapshot* Find(ActionId id) const;

private:
    friend struct RouterState;
    InputScope m_scope{};
    uint64_t m_tick = 0;
    uint32_t m_count = 0;
    uint32_t m_touchCount = 0;
    int32_t m_wheelX = 0;
    int32_t m_wheelY = 0;
    int32_t m_hoverX = 0;
    int32_t m_hoverY = 0;
    uint64_t m_hoverTarget = 0;
    uint8_t m_modifiers = kModNone;
    bool m_hasHover = false;
    bool m_focusLost = false;
    ActionSnapshot m_actions[kMaxActions]{};
    TouchPoint m_touches[kMaxTouchPoints]{};
    Array<Edge> m_edges;
};
struct PointerEvent {
    DeviceId device{};
    uint64_t pointer = 0;
    uint64_t target = 0; // Zero denotes the game surface.
    Vec2 logical{};
    EventKind kind{};
    uint64_t sequence = 0;
    uint64_t tick = 0;
    uint32_t code = 0;
    bool clickEligible = false;
    Vec2 wheelDelta{};
    uint8_t modifiers = kModNone;
};
struct RouteHooks {
    void* context = nullptr;
    uint64_t (*hitTest)(void*, Vec2) = nullptr;
    void (*pointer)(void*, const PointerEvent&) = nullptr;
    void (*record)(void*, const RawEvent&) = nullptr;
    bool (*emitUiCommand)(void*, const PointerEvent&, UiCommandRecord&) = nullptr;
};
struct InputContext {
    int32_t priority = 0;
    ContextBlockMode mode = ContextBlockMode::PassThrough;
    // A higher explicit PassThrough match permits a system action. Empty
    // BlockLower blocks all. Nonempty lists limit interception to those IDs.
    Span<const ActionId> actions{};
    // When actions is empty and contextGroup != kGlobalContextGroup, applies to
    // every action in the ActionMap belonging to that contextGroup.
    ContextGroupId contextGroup = kGlobalContextGroup;
};
class InputRouter;
class InputSequenceMatcher;
struct ComboMatch;
struct TokenOwner {
    InputRouter* router = nullptr;
};
class ContextToken {
public:
    ContextToken() = default;
    ~ContextToken();
    ContextToken(const ContextToken&) = delete;
    ContextToken& operator=(const ContextToken&) = delete;
    ContextToken(ContextToken&& other) noexcept;
    ContextToken& operator=(ContextToken&& other) noexcept;
    void Reset();
    bool Active() const {
        return m_id && m_owner && m_owner->router;
    }

private:
    friend class InputRouter;
    Shared<TokenOwner> m_owner;
    uint64_t m_id = 0;
};

// One player and world per router. All calls are serialized on the owner
// thread. Screen layout is copied. Hooks are synchronous and non-reentrant.
// Frames are borrowed until successful Step, EnterWorld or Shutdown. Copy to
// allocator-backed storage for replay. Profile registration and replacement may
// allocate. Switching between registered profiles and processing input do not.
class InputRouter {
public:
    InputRouter();
    ~InputRouter();
    InputRouter(const InputRouter&) = delete;
    InputRouter& operator=(const InputRouter&) = delete;
    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, InputScope scope, const ActionMap& mapping,
                                          InputSource source = InputSource::Live, uint32_t capacity = 4096,
                                          RouteHooks hooks = {});
    void Shutdown();
    [[nodiscard]] Result<void> SetRouteHooks(RouteHooks hooks);
    [[nodiscard]] Result<void> SetActionMap(const ActionMap& mapping);
    // Owner only. Call after a successful world replacement. Drops old input and
    // candidates but retains devices, context tokens, binding overrides and tick.
    void EnterWorld(uint64_t world) noexcept;
    // Raw observers see the previous physical state during the record callback.
    [[nodiscard]] bool KeyDown(DeviceId keyboard, uint32_t code) const noexcept;
    [[nodiscard]] Result<void> SetSurface(const camera::ScreenAdapter& adapter);
    [[nodiscard]] Result<DeviceId> Connect(DeviceKind kind, uint64_t hostUs);
    [[nodiscard]] Result<uint32_t> PadSlot(DeviceId device) const;
    [[nodiscard]] Result<void> Collect(HostEvent event, uint64_t hostUs);
    [[nodiscard]] Result<void> CollectForTick(HostEvent event, uint64_t hostUs, uint64_t expectedTick);
    // All-or-nothing explicit batch injection: rejects wrong scope, expired/future tick,
    // dual injection in the same tick, wrong source, or insufficient capacity without partial enqueue.
    [[nodiscard]] Result<void> InjectBatch(InputScope expectedScope, uint64_t expectedTick,
                                           Span<const HostEvent> events, Span<const uint64_t> hostUs);
    [[nodiscard]] Result<void> OnFocusLost(uint64_t hostUs);
    // Host suspend / background / device-loss release (aligned with PAL IInputBridge::ReleaseKeys).
    // Cancels all captures once, clears buffers/rebind, resets clock baseline, and optionally latches held controls.
    [[nodiscard]] Result<void> OnHostSuspend(uint64_t hostUs, bool latchHeldControls = true);
    [[nodiscard]] Result<void> CancelTarget(uint64_t target);
    [[nodiscard]] Result<void> CancelCapture(DeviceId device, uint64_t pointer);
    [[nodiscard]] Result<void> CancelPointerById(uint64_t pointer);
    [[nodiscard]] Result<void> CancelAllCaptures(bool uiOnly = false);
    [[nodiscard]] Result<void> StageUiCommand(const UiCommandRecord& command);
    [[nodiscard]] Result<void> ReplayRaw(const RawEvent& event);
    [[nodiscard]] Result<void> ReplayLogical(const ActionFrame& frame);
    [[nodiscard]] Result<void> ReplayLogicalWithUi(const ActionFrame& frame, Span<const UiCommandRecord> uiCommands);
    [[nodiscard]] Result<void> Pump();
    // Transactional fixed-step lifecycle (docs/input.md §4.3):
    // BeginStep freezes ActionFrame + UiCommandRecord list + consumption cursors at Stage::First.
    // CommitStep publishes and advances Tick() at Stage::PostUpdate success.
    // RollbackStep preserves the previous published frame and restores cursors/buffers for identical retry.
    [[nodiscard]] Result<const ActionFrame*> BeginStep(uint64_t simTick);
    [[nodiscard]] Result<const ActionFrame*> CommitStep(uint64_t simTick);
    [[nodiscard]] Result<void> RollbackStep(uint64_t simTick);
    [[nodiscard]] Result<void> DiscardCandidate();
    // Convenience atomic step (BeginStep + CommitStep).
    [[nodiscard]] Result<const ActionFrame*> Step(uint64_t simTick);
    // A modal barrier owns no ordinary context slot. A nonzero group receives
    // otherwise unhandled input below manual pause. During a fixed step this
    // takes effect only after publication or discard, never between retries.
    void SetModalBarrier(bool active, ContextGroupId group = kGlobalContextGroup) noexcept;
    [[nodiscard]] Result<ContextToken> PushContext(InputContext context);
    void PopContext(ContextToken& token);
    [[nodiscard]] bool ConsumeBuffered(ActionId action);
    [[nodiscard]] bool ConsumeNextUiCommand(UiCommandRecord& outCommand);
    [[nodiscard]] Span<const UiCommandRecord> CandidateUiCommands() const;
    [[nodiscard]] Span<const UiCommandRecord> PublishedUiCommands() const;
    [[nodiscard]] const ActionFrame* CandidateFrame() const;
    [[nodiscard]] const ActionFrame* PublishedFrame() const;
    [[nodiscard]] StepPhase Phase() const;
    // Direct transactional binding to an InputSequenceMatcher so BeginStep / CommitStep /
    // RollbackStep / DiscardCandidate / OnFocusLost / OnHostSuspend / EnterWorld stay in lockstep.
    [[nodiscard]] Result<void> BindSequenceMatcher(InputSequenceMatcher* matcher);
    [[nodiscard]] InputSequenceMatcher* BoundSequenceMatcher() const noexcept;
    // Evaluates a sequence matcher against the open candidate frame and consumes router buffers
    // for any actions consumed by higher-priority consumeOnTrigger matches.
    [[nodiscard]] Result<uint32_t> EvaluateCandidateCombos(InputSequenceMatcher& matcher, uint64_t timestampNs,
                                                           Span<ComboMatch> outMatches);
    [[nodiscard]] Result<void> BeginRebind(BindingId id, uint32_t escapeCode = 27, uint32_t timeoutTicks = 300);
    // Transactional runtime action rebinding without corrupting active held-key edges.
    [[nodiscard]] Result<void> BeginRebind();
    [[nodiscard]] Result<RebindConflictInfo> StageRebind(
        const RebindChange& change, RebindConflictPolicy policy = RebindConflictPolicy::Reject);
    [[nodiscard]] Result<void> CommitRebind();
    void RollbackRebind() noexcept;
    [[nodiscard]] bool IsRebindTransactionActive() const noexcept;
    // Named binding profile registry and runtime profile switching (edge-preserving).
    [[nodiscard]] Result<void> RegisterProfile(StringView name, Span<const InputBinding> bindings);
    // Copies a non-empty registry and optionally switches to one of its profiles atomically.
    // Without an initial name, current bindings remain installed as an unnamed mapping.
    [[nodiscard]] Result<void> ReplaceProfiles(Span<const BindingProfileDef> profiles, StringView initial = {});
    [[nodiscard]] Result<void> UnregisterProfile(StringView name);
    [[nodiscard]] Result<void> SwitchProfile(StringView name);
    [[nodiscard]] StringView ActiveProfile() const noexcept;
    [[nodiscard]] bool HasProfile(StringView name) const noexcept;
    [[nodiscard]] uint32_t ProfileCount() const noexcept;
    [[nodiscard]] Span<const InputBinding> Bindings() const noexcept;
    RebindState Rebinding() const;
    uint32_t BindingCode(BindingId id) const;
    uint32_t CaptureCount() const;
    uint32_t ActiveTouchCount() const;
    uint8_t Modifiers() const;
    QueueStats Stats() const;
    RouterMetrics Metrics() const;
    RouterMemoryReport MemoryReport() const;
    uint64_t Tick() const;

private:
    friend class InputSequenceMatcher;
    void DetachSequenceMatcher(InputSequenceMatcher* matcher) noexcept;
    Unique<RouterState> m_state;
    Shared<TokenOwner> m_owner;
};

struct BufferedActionEntry {
    ActionId actionId = 0;
    uint64_t timestampNs = 0;
    uint64_t tick = 0;
    uint64_t sequence = 0;
    bool consumed = false;
    bool valid = false;
};

struct ActionInputBufferConfig {
    uint64_t defaultWindowNs = 150000000ULL;
    uint32_t defaultWindowTicks = 9u;
};

// Bounded zero-allocation input buffer (coyote / action lookback window) with
// one-shot consumption so early jump/attack inputs never double-trigger.
class ActionInputBuffer {
public:
    static constexpr uint32_t kCapacity = kDefaultInputBufferCapacity;

    explicit ActionInputBuffer(ActionInputBufferConfig config = {}) noexcept;

    void Clear() noexcept;
    void ClearAction(ActionId actionId) noexcept;
    void SetDefaultWindowNs(uint64_t windowNs) noexcept;
    void SetDefaultWindowTicks(uint32_t windowTicks) noexcept;
    [[nodiscard]] uint64_t DefaultWindowNs() const noexcept {
        return m_config.defaultWindowNs;
    }
    [[nodiscard]] uint32_t DefaultWindowTicks() const noexcept {
        return m_config.defaultWindowTicks;
    }

    [[nodiscard]] bool RecordPress(ActionId actionId, uint64_t timestampNs, uint64_t tick = 0) noexcept;
    uint32_t RecordFromFrame(const ActionFrame& frame, uint64_t frameTimestampNs) noexcept;
    void PruneExpiredNs(uint64_t nowNs, uint64_t maxAgeNs) noexcept;
    void PruneExpiredTicks(uint64_t currentTick, uint32_t maxAgeTicks) noexcept;

    [[nodiscard]] bool HasBufferedAction(ActionId actionId, uint64_t nowNs, uint64_t windowNs) const noexcept;
    [[nodiscard]] bool HasBufferedAction(ActionId actionId, uint64_t nowNs) const noexcept;
    [[nodiscard]] bool HasBufferedActionAtTick(ActionId actionId, uint64_t currentTick,
                                               uint32_t windowTicks) const noexcept;
    [[nodiscard]] bool HasBufferedActionAtTick(ActionId actionId, uint64_t currentTick) const noexcept;

    [[nodiscard]] bool ConsumeBufferedAction(ActionId actionId, uint64_t nowNs, uint64_t windowNs,
                                             BufferedActionEntry* outEntry = nullptr) noexcept;
    [[nodiscard]] bool ConsumeBufferedAction(ActionId actionId, uint64_t nowNs,
                                             BufferedActionEntry* outEntry = nullptr) noexcept;
    [[nodiscard]] bool ConsumeBufferedActionAtTick(ActionId actionId, uint64_t currentTick, uint32_t windowTicks,
                                                   BufferedActionEntry* outEntry = nullptr) noexcept;
    [[nodiscard]] bool ConsumeBufferedActionAtTick(ActionId actionId, uint64_t currentTick,
                                                   BufferedActionEntry* outEntry = nullptr) noexcept;

    [[nodiscard]] bool ConsumeWithCoyoteWindow(ActionId actionId, uint64_t nowNs, uint64_t bufferWindowNs,
                                               uint64_t lastEligibleNs, uint64_t coyoteWindowNs,
                                               BufferedActionEntry* outEntry = nullptr) noexcept;

    [[nodiscard]] uint32_t ActiveCount() const noexcept;
    [[nodiscard]] uint64_t DroppedCount() const noexcept {
        return m_dropped;
    }
    [[nodiscard]] uint64_t Sequence() const noexcept {
        return m_sequence;
    }

private:
    ActionInputBufferConfig m_config{};
    BufferedActionEntry m_entries[kCapacity]{};
    uint64_t m_sequence = 0;
    uint64_t m_dropped = 0;
};

enum class ComboKind : uint8_t { Chord, Sequence };

struct ComboPattern {
    ComboId comboId = 0;
    ComboKind kind = ComboKind::Sequence;
    uint32_t stepCount = 0;
    ActionId steps[kMaxComboSteps]{};
    uint8_t requiredModifiers = kModNone;
    uint64_t maxStepGapNs = 300000000ULL;
    uint64_t maxTotalWindowNs = 1000000000ULL;
    bool strictOrder = false;
    bool consumeOnTrigger = true;
    int32_t priority = 0;
};

struct ComboMatch {
    ComboId comboId = 0;
    ComboKind kind = ComboKind::Sequence;
    uint64_t triggeredAtNs = 0;
    uint64_t tick = 0;
    uint64_t triggerSequence = 0;
    bool operator==(const ComboMatch&) const = default;
};

struct ComboActionInput {
    ActionId actionId = 0;
    bool held = false;
    bool justPressed = false;
    bool justReleased = false;
};

// Bounded zero-allocation deterministic chord and ordered timed sequence matcher.
class InputSequenceMatcher {
public:
    static constexpr uint32_t kMaxPatterns = kMaxComboPatterns;
    static constexpr uint32_t kMaxSteps = kMaxComboSteps;
    static constexpr uint32_t kMaxMatches = kMaxComboMatchesPerStep;
    static constexpr uint32_t kMaxConsumedEdges = 64u;

    struct StateSnapshot {
        struct SlotState {
            ComboId comboId = 0;
            uint64_t timesNs[kMaxComboSteps]{};
            uint64_t modSatisfiedNs = 0;
            uint32_t progress = 0;
            bool active = false;
            bool chordActive = false;
            bool prevModsSatisfied = false;
        };
        SlotState slots[kMaxPatterns]{};
        uint64_t triggerSequence = 0;
        uint64_t lastStepEndNs = 0;
        ActionId lastConsumedActions[kMaxComboMatchesPerStep * 2u]{};
        uint16_t lastConsumedEdgeIndices[kMaxConsumedEdges]{};
        uint8_t lastConsumedActionCount = 0;
        uint8_t lastConsumedEdgeCount = 0;
        bool valid = false;
    };

    InputSequenceMatcher() noexcept = default;
    ~InputSequenceMatcher() noexcept;
    InputSequenceMatcher(const InputSequenceMatcher& other) noexcept;
    InputSequenceMatcher& operator=(const InputSequenceMatcher& other) noexcept;
    InputSequenceMatcher(InputSequenceMatcher&& other) noexcept;
    InputSequenceMatcher& operator=(InputSequenceMatcher&& other) noexcept;

    void Clear() noexcept;
    void ResetState() noexcept;
    void OnFocusLost() noexcept;

    [[nodiscard]] StateSnapshot CaptureState() const noexcept;
    [[nodiscard]] bool RestoreState(const StateSnapshot& snapshot) noexcept;

    [[nodiscard]] Result<void> BeginStepTransaction(uint64_t simTick) noexcept;
    [[nodiscard]] Result<void> CommitStepTransaction(uint64_t simTick) noexcept;
    [[nodiscard]] Result<void> RollbackStepTransaction(uint64_t simTick) noexcept;
    void DiscardStepTransaction() noexcept;
    [[nodiscard]] bool HasOpenStepTransaction() const noexcept {
        return m_txActive;
    }
    [[nodiscard]] uint64_t OpenStepTransactionTick() const noexcept {
        return m_txTick;
    }

    [[nodiscard]] Result<void> RegisterPattern(const ComboPattern& pattern) noexcept;
    [[nodiscard]] bool UnregisterPattern(ComboId comboId) noexcept;
    [[nodiscard]] bool HasPattern(ComboId comboId) const noexcept;
    [[nodiscard]] uint32_t PatternCount() const noexcept;

    [[nodiscard]] uint32_t Evaluate(Span<const ComboActionInput> inputs, uint8_t activeModifiers, uint64_t timestampNs,
                                    uint64_t tick, Span<ComboMatch> outMatches) noexcept;
    [[nodiscard]] uint32_t EvaluateFrame(const ActionFrame& frame, uint64_t timestampNs,
                                         Span<ComboMatch> outMatches) noexcept;
    [[nodiscard]] uint32_t RecordActionPress(ActionId actionId, uint8_t activeModifiers, uint64_t timestampNs,
                                             uint64_t tick, Span<ComboMatch> outMatches) noexcept;

    [[nodiscard]] Span<const ActionId> LastConsumedActions() const noexcept {
        return {m_lastConsumedActions, m_lastConsumedActionCount};
    }
    [[nodiscard]] bool WasActionConsumed(ActionId actionId) const noexcept;
    [[nodiscard]] bool WasEdgeConsumed(uint32_t edgeIndex) const noexcept;

private:
    friend class InputRouter;
    friend struct RouterState;

    struct PatternSlot {
        ComboPattern pattern{};
        // Shared per-step/per-member press timestamps (Sequence uses step times; Chord uses member press times).
        uint64_t timesNs[kMaxComboSteps]{};
        uint64_t modSatisfiedNs = 0;
        uint32_t progress = 0;
        bool active = false;
        bool chordActive = false;
        bool prevModsSatisfied = false;
    };

    void CopyStateFrom(const InputSequenceMatcher& other) noexcept;
    uint32_t BuildPriorityOrder(uint32_t (&outOrder)[kMaxPatterns]) const noexcept;
    void RecordConsumedAction(ActionId actionId) noexcept;
    void RecordConsumedEdge(uint32_t edgeIndex) noexcept;

    PatternSlot m_slots[kMaxPatterns]{};
    uint64_t m_triggerSequence = 0;
    uint64_t m_lastStepEndNs = 0;
    ActionId m_lastConsumedActions[kMaxComboMatchesPerStep * 2u]{};
    uint16_t m_lastConsumedEdgeIndices[kMaxConsumedEdges]{};
    uint8_t m_lastConsumedActionCount = 0;
    uint8_t m_lastConsumedEdgeCount = 0;
    StateSnapshot m_txSnapshot{};
    uint64_t m_txTick = 0;
    bool m_txActive = false;
    bool m_txPendingRetry = false;
    InputRouter* m_boundRouter = nullptr;
};
} // namespace nova::input
