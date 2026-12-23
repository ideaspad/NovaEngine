#pragma once

#include <stdint.h>

#include "input.hpp"
#include "runtime2d_types.hpp"
#include "screen_adapter.hpp"

namespace nova::runtime2d {

// Explicit mapping policy for InputSystem2D::Initialize (docs/input.md 「14 实施决定」 #2):
// - LegacyDefaultFallback (0): transition default for pre-C22-03 callers when BOTH custom spans are empty;
//   half-specified custom spans (only actions or only bindings) are still rejected.
// - ExplicitRequired (1): production C22-03 contract; requires non-empty customActions and customBindings,
//   never auto-fills built-in gameplay mappings.
// - ExplicitNoBindings (2): caller explicitly declares zero gameplay bindings while retaining generic
//   pointer/UI routing through RouteHooks and InputRouter.
enum class InputMappingPolicy : uint8_t {
    LegacyDefaultFallback = 0u,
    ExplicitRequired = 1u,
    ExplicitNoBindings = 2u,
};

struct InputSystemConfig {
    AllocatorContext allocator{};
    input::InputScope scope{1u, 1u, 0u};
    uint32_t queueCapacity = 4096u;
    input::RouteHooks routeHooks{};
    Span<const input::ActionDef> customActions{};
    Span<const input::InputBinding> customBindings{};
    InputMappingPolicy mappingPolicy = InputMappingPolicy::LegacyDefaultFallback;
};

// Unified 2D input controller built directly on nova::input::ActionMap + InputRouter (C14-01).
// Web, Android, and Headless platform shells feed normalized raw events through the exact
// same API; supports explicit typed bindings, lossless 64-bit hi/lo microsecond timestamps,
// synchronous RouteHooks assembly for UiWindowStack/UI, and transactional BeginStep/CommitStep/RollbackStep.
class InputSystem2D {
public:
    InputSystem2D() noexcept = default;
    ~InputSystem2D() = default;
    InputSystem2D(const InputSystem2D&) = delete;
    InputSystem2D& operator=(const InputSystem2D&) = delete;

    [[nodiscard]] static constexpr uint64_t CombineHostUs(uint32_t hostUsHi, uint32_t hostUsLo) noexcept {
        return input::ComposeHostUs(hostUsHi, hostUsLo);
    }

    [[nodiscard]] Result<void> Initialize(const InputSystemConfig& config) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    // Synchronous non-reentrant RouteHooks assembly point (C22-03 connects UiWindowStack + ordinary UI).
    [[nodiscard]] Result<void> SetRouteHooks(input::RouteHooks hooks) noexcept;
    [[nodiscard]] Result<void> SetSurface(const camera::ScreenAdapter& adapter) noexcept;

    // Platform shell raw event ingestion (Web Emscripten / Android Native / Tests).
    [[nodiscard]] Result<void> FeedKey(uint32_t keyCode, bool down, bool repeat = false,
                                       uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedKeyHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t hostUsHi,
                                           uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedKeyWithModifiers(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                    uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedKeyWithModifiersHiLo(uint32_t keyCode, bool down, bool repeat, uint32_t modifiers,
                                                        uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedWheel(float deltaX, float deltaY, float logicalX, float logicalY,
                                         uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedWheelHiLo(float deltaX, float deltaY, float logicalX, float logicalY,
                                             uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedPointerMove(float logicalX, float logicalY, uint64_t pointerId = 1u,
                                               uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedPointerMoveHiLo(float logicalX, float logicalY, uint64_t pointerId,
                                                   uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedPointerButton(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                 uint64_t pointerId = 1u, uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedPointerButtonHiLo(uint32_t buttonCode, bool down, float logicalX, float logicalY,
                                                     uint64_t pointerId, uint32_t hostUsHi,
                                                     uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> FeedTouch(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                         uint64_t hostUs = 0u, uint32_t code = 1u) noexcept;
    [[nodiscard]] Result<void> FeedTouchHiLo(input::EventKind kind, float logicalX, float logicalY, uint64_t pointerId,
                                             uint32_t hostUsHi, uint32_t hostUsLo, uint32_t code = 1u) noexcept;
    [[nodiscard]] Result<void> FeedPointerCancel(uint64_t pointerId, float logicalX, float logicalY,
                                                 uint64_t hostUs = 0u, bool isTouch = false,
                                                 uint32_t code = 0u) noexcept;
    [[nodiscard]] Result<void> FeedPointerCancelHiLo(uint64_t pointerId, float logicalX, float logicalY,
                                                     uint32_t hostUsHi, uint32_t hostUsLo, bool isTouch = false,
                                                     uint32_t code = 0u) noexcept;

    // Gamepad registration and ingestion.
    [[nodiscard]] Result<input::DeviceId> ConnectGamepad(uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> DisconnectGamepad(input::DeviceId device, uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedGamepadButton(input::DeviceId device, uint32_t code, bool down,
                                                 uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> FeedGamepadAxis(input::DeviceId device, uint32_t code, float x, float y,
                                               uint64_t hostUs = 0u) noexcept;

    // Lifecycle, focus, suspend, and capture cancellation controls (aligned with C05-01 ReleaseKeys & C16-01).
    [[nodiscard]] Result<void> OnFocusLost(uint64_t hostUs = 0u) noexcept;
    [[nodiscard]] Result<void> OnFocusLostHiLo(uint32_t hostUsHi, uint32_t hostUsLo) noexcept;
    [[nodiscard]] Result<void> OnHostSuspend(uint64_t hostUs = 0u, bool latchHeldControls = true) noexcept;
    [[nodiscard]] Result<void> OnHostSuspendHiLo(uint32_t hostUsHi, uint32_t hostUsLo,
                                                 bool latchHeldControls = true) noexcept;
    [[nodiscard]] Result<void> CancelTarget(uint64_t target) noexcept;
    [[nodiscard]] Result<void> CancelCapture(input::DeviceId device, uint64_t pointerId) noexcept;
    [[nodiscard]] Result<void> CancelAllCaptures(bool uiOnly = false) noexcept;

    // Pumps pending raw events through InputRouter without advancing simulation tick (used during pause/modal).
    [[nodiscard]] Result<void> PumpOnly() noexcept;
    void ClearPointerDown() noexcept;
    // is_key_held must not bypass a modal barrier, even for keys that map
    // both to a gameplay action and to a modal shortcut.
    void SetModalKeyBarrier(bool active) noexcept;

    // Transactional fixed-step candidate API (target C22-03 contract, exact caller simTick, zero swallowed errors).
    [[nodiscard]] Result<void> StageUiCommand(const input::UiCommandRecord& command) noexcept;
    [[nodiscard]] Result<const input::ActionFrame*> BeginStep(uint64_t simTick) noexcept;
    [[nodiscard]] Result<const input::ActionFrame*> CommitStep(uint64_t simTick) noexcept;
    [[nodiscard]] Result<void> RollbackStep(uint64_t simTick) noexcept;
    [[nodiscard]] Result<void> DiscardCandidate() noexcept;
    void EnterWorld(uint64_t world) noexcept;

    // Legacy transition convenience step for pre-C22-03 callers (strictly propagates Pump/Step errors).
    [[nodiscard]] Result<const input::ActionFrame*> PumpAndStep(uint64_t simTick) noexcept;

    // Extracts a normalized SimulationInput view from the active candidate (when open) or latest published ActionFrame.
    [[nodiscard]] SimulationInput BuildSimulationInput(uint64_t simTick, float fixedDt,
                                                       bool uiActionTriggered = false) const noexcept;

    [[nodiscard]] bool ConsumeBuffered(input::ActionId action) noexcept;
    [[nodiscard]] bool ConsumeNextUiCommand(input::UiCommandRecord& outCommand) noexcept;
    [[nodiscard]] Result<input::ContextToken> PushContext(input::InputContext ctx) noexcept;
    void PopContext(input::ContextToken& token) noexcept;

    [[nodiscard]] const input::ActionFrame* CandidateFrame() const noexcept { return m_router.CandidateFrame(); }
    [[nodiscard]] const input::ActionFrame* LastFrame() const noexcept { return m_lastFrame; }
    [[nodiscard]] const input::ActionFrame* CurrentFrame() const noexcept {
        return StepPhase() == input::StepPhase::CandidateOpen ? CandidateFrame() : LastFrame();
    }
    [[nodiscard]] Span<const input::UiCommandRecord> CandidateUiCommands() const noexcept {
        return m_router.CandidateUiCommands();
    }
    [[nodiscard]] Span<const input::UiCommandRecord> PublishedUiCommands() const noexcept {
        return m_router.PublishedUiCommands();
    }
    [[nodiscard]] input::StepPhase StepPhase() const noexcept { return m_router.Phase(); }
    [[nodiscard]] const input::ActionMap& Map() const noexcept { return m_actionMap; }
    [[nodiscard]] input::InputRouter& Router() noexcept { return m_router; }
    [[nodiscard]] const input::InputRouter& Router() const noexcept { return m_router; }
    [[nodiscard]] input::DeviceId KeyboardDevice() const noexcept { return m_keyboardDevice; }
    [[nodiscard]] input::DeviceId MouseDevice() const noexcept { return m_mouseDevice; }
    [[nodiscard]] input::DeviceId TouchDevice() const noexcept { return m_touchDevice; }
    [[nodiscard]] InputMappingPolicy ActiveMappingPolicy() const noexcept { return m_mappingPolicy; }
    [[nodiscard]] input::QueueStats Stats() const noexcept { return m_router.Stats(); }
    [[nodiscard]] input::RouterMetrics Metrics() const noexcept { return m_router.Metrics(); }
    [[nodiscard]] input::RouterMemoryReport MemoryReport() const noexcept { return m_router.MemoryReport(); }
    [[nodiscard]] Error LastError() const noexcept { return m_lastError; }
    void ClearLastError() noexcept { m_lastError = Error{}; }
    [[nodiscard]] uint64_t FocusLostCount() const noexcept { return m_focusLostCount; }
    [[nodiscard]] uint64_t SynthesizedCancelEdges() const noexcept { return m_synthesizedCancelEdges; }
    [[nodiscard]] bool AnyActionHeld() const noexcept;
    [[nodiscard]] bool IsKeyCurrentlyHeld(uint32_t keyCode) const noexcept;
    [[nodiscard]] Vec2 LastPointerLogical() const noexcept { return m_lastPointerLogical; }
    [[nodiscard]] bool PrimaryMouseDown() const noexcept { return m_primaryMouseDown; }
    [[nodiscard]] bool SecondaryMouseDown() const noexcept { return m_secondaryMouseDown; }
    [[nodiscard]] bool PrimaryMouseJustPressed() const noexcept { return m_primaryPressed; }
    [[nodiscard]] bool SecondaryMouseJustPressed() const noexcept { return m_secondaryPressed; }
    [[nodiscard]] bool MiddleMouseDown() const noexcept { return m_middleMouseDown; }
    [[nodiscard]] bool MouseHovered() const noexcept { return m_mouseHovered; }
    [[nodiscard]] Vec2 StepWheelDelta() const noexcept { return m_stepWheelDelta; }
    [[nodiscard]] uint32_t ActiveTouchCount() const noexcept { return m_activeTouchCount; }
    struct TrackedTouch {
        uint64_t pointerId = 0u;
        Vec2 logicalPos{};
        bool active = false;
        bool justPressed = false;
    };
    [[nodiscard]] TrackedTouch GetActiveTouch(uint32_t index) const noexcept {
        return index < m_activeTouchCount ? m_activeTouches[index] : TrackedTouch{};
    }

private:
    static constexpr uint32_t kMaxTrackedKeys = 512u;
    static constexpr uint32_t kMaxTrackedTouches = input::ActionFrame::kMaxTouchPoints;

    [[nodiscard]] uint64_t ResolveHostUs(uint64_t hostUs) noexcept;
    void RecordError(Error err) noexcept;
    void CountCancelEdges(const input::ActionFrame* frame) noexcept;
    void ClearTrackedPhysicalState() noexcept;
    void ClearStepEdges() noexcept;
    [[nodiscard]] input::RouteHooks TrackingHooks(input::RouteHooks consumer) noexcept;
    void TrackRaw(const input::RawEvent& raw) noexcept;
    void TrackPointer(const input::PointerEvent& event) noexcept;
    void UpdateTrackedTouch(input::EventKind kind, uint64_t pointerId, Vec2 pos) noexcept;

    bool m_initialized = false;
    InputMappingPolicy m_mappingPolicy = InputMappingPolicy::LegacyDefaultFallback;
    bool m_modalKeyBarrier = false;
    input::ActionMap m_actionMap;
    input::InputRouter m_router;
    input::RouteHooks m_consumer{};
    Vec2 m_rawPointerLogical{};
    input::DeviceId m_keyboardDevice{};
    input::DeviceId m_mouseDevice{};
    input::DeviceId m_touchDevice{};
    const input::ActionFrame* m_lastFrame = nullptr;
    Vec2 m_lastPointerLogical{};
    bool m_pointerDown = false;
    bool m_primaryMouseDown = false;
    bool m_secondaryMouseDown = false;
    bool m_primaryPressed = false;
    bool m_secondaryPressed = false;
    bool m_middleMouseDown = false;
    bool m_mouseHovered = false;
    Vec2 m_stepWheelDelta{};
    uint64_t m_heldKeysBitmap[kMaxTrackedKeys / 64u]{};
    TrackedTouch m_activeTouches[kMaxTrackedTouches]{};
    uint32_t m_activeTouchCount = 0u;
    uint64_t m_lastHostUs = 0u;
    uint64_t m_focusLostCount = 0u;
    uint64_t m_synthesizedCancelEdges = 0u;
    Error m_lastError{};
};

} // namespace nova::runtime2d
