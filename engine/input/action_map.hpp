#pragma once
#include "raw_events.hpp"

namespace nova::input {
using ActionId = uint64_t;
using BindingId = uint64_t;
using ContextGroupId = uint32_t;
inline constexpr ContextGroupId kGlobalContextGroup = 0u;
inline constexpr uint32_t kMaxActions = 64;
inline constexpr uint32_t kMaxBindings = 256;
enum class ActionValueType : uint8_t { Button, Axis1D, Axis2D, Pointer };
enum class AggregateMode : uint8_t { MaxMagnitude, SumClamp, LastChanged };
enum class Deadzone : uint8_t { Radial, Axial };
// Logical pointer channels. Raw pointer codes are supplied by the host independently.
// Hover supplies a position, held means a game-surface button is pressed. Wheel Y
// contributes to Axis1D for one step. Touch slots are ordered by active pointer ID.
inline constexpr uint32_t kMouseHoverAndButtons = ControlCode(PhysicalKey::MouseHover);
inline constexpr uint32_t kMouseWheelY = ControlCode(PhysicalKey::MouseWheel);
inline constexpr uint32_t kTouchSlotBase = ControlCode(PhysicalKey::TouchPrimary);
inline constexpr uint32_t kTouchSlotCount = 10u;
struct ActionDef {
    ActionId actionId = 0;
    ActionValueType type = ActionValueType::Button;
    AggregateMode aggregate = AggregateMode::MaxMagnitude;
    uint32_t bufferTicks = 0;
    // Non-zero contextGroup scopes keybinding conflict checks so distinct contexts
    // (e.g. Gameplay=1 vs Menu=2) can reuse the same physical keys cleanly.
    ContextGroupId contextGroup = kGlobalContextGroup;
};
struct Calibration {
    float inner = 0;
    float outer = 1;
    float scale = 1;
    float press = 0.5f;
    float release = 0.4f;
    Deadzone deadzone = Deadzone::Radial;
    float responseGamma = 1.0f;
};
struct AnalogStickConfig {
    float innerDeadzone = 0.15f;
    float outerThreshold = 0.95f;
    float axialDeadzone = 0.0f;
    float responseGamma = 1.0f;
    bool axialSnap = false;
    bool clampToUnitCircle = true;
};
struct AnalogStickResult {
    Vec2 value{};
    float rawMagnitude = 0.0f;
    float shapedMagnitude = 0.0f;
    bool active = false;
    bool valid = true;
};
enum class RebindConflictPolicy : uint8_t { Reject, Swap, Overwrite };
struct RebindChange {
    BindingId stableBindingId = 0;
    uint32_t primaryCode = 0;
    uint32_t negativeCode = 0;
    uint32_t upCode = 0;
    uint32_t downCode = 0;
    uint8_t requiredModifiers = kModNone;
    bool updateDevice = false;
    DeviceKind device = DeviceKind::Keyboard;
    uint32_t padSlot = kNoSlot;
    bool updateSecondaryCodes = false;
    bool updateModifiers = false;
};
struct RebindConflictInfo {
    BindingId targetBindingId = 0;
    BindingId conflictingBindingId = 0;
    ActionId conflictingActionId = 0;
    uint32_t conflictingCode = 0;
    bool swapped = false;
    bool overwritten = false;
};
struct InputBinding {
    BindingId stableBindingId = 0;
    ActionId actionId = 0;
    DeviceKind device = DeviceKind::Keyboard;
    uint32_t primaryCode = 0;
    uint32_t negativeCode = 0;
    uint32_t upCode = 0;
    uint32_t downCode = 0;
    uint32_t padSlot = kNoSlot;
    Calibration calibration{};
    uint8_t requiredModifiers = kModNone;
};
[[nodiscard]] constexpr bool IsTouchSlot(const InputBinding& b) noexcept {
    return b.device == DeviceKind::Touch && b.primaryCode >= kTouchSlotBase &&
           b.primaryCode < kTouchSlotBase + kTouchSlotCount;
}
[[nodiscard]] constexpr bool IsMouseHover(const InputBinding& b) noexcept {
    return b.device == DeviceKind::Mouse && b.primaryCode == kMouseHoverAndButtons;
}
[[nodiscard]] constexpr bool IsMouseWheelY(const InputBinding& b) noexcept {
    return b.device == DeviceKind::Mouse && b.primaryCode == kMouseWheelY;
}
struct BindingOverride {
    BindingId stableBindingId = 0;
    uint32_t code = 0;
};
struct Sample {
    Vec2 value{};
    bool held = false;
    uint64_t changed = 0;
    BindingId binding = 0;
};
// Mapping definitions are copied on successful Load. Diagnostics use
// one-based indices into the offending input list. Overrides affect this copy.
class ActionMap {
public:
    [[nodiscard]] Result<void> Load(AllocatorContext allocator, Span<const ActionDef> actions,
                                    Span<const InputBinding> bindings);
    // Explicitly declares an empty gameplay action map so generic pointer/UI routing works without auto-filled bindings.
    [[nodiscard]] Result<void> LoadEmpty(AllocatorContext allocator);
    // Loads a declarative project ActionMap JSON document (version 1, actions + bindings, W3C code names or numeric).
    // Preserves the existing map and revision on any parse or validation failure.
    [[nodiscard]] Result<void> LoadFromJson(AllocatorContext allocator, StringView jsonText);
    void Clear() noexcept;
    [[nodiscard]] Result<void> Override(BindingOverride change);
    // Transactional runtime rebinding with conflict resolution (Reject, Swap, or Overwrite).
    // Staged edits remain isolated until CommitRebind() or discarded cleanly on RollbackRebind().
    [[nodiscard]] Result<void> BeginRebind();
    [[nodiscard]] Result<RebindConflictInfo> StageRebind(
        const RebindChange& change, RebindConflictPolicy policy = RebindConflictPolicy::Reject);
    [[nodiscard]] Result<void> CommitRebind();
    void RollbackRebind() noexcept;
    [[nodiscard]] bool IsRebindTransactionActive() const noexcept {
        return m_rebindActive;
    }
    [[nodiscard]] Span<const InputBinding> StagedBindings() const noexcept {
        return m_rebindActive ? m_stagedBindings.AsSpan() : Span<const InputBinding>{};
    }
    Span<const ActionDef> Actions() const {
        return m_actions.AsSpan();
    }
    Span<const InputBinding> Bindings() const {
        return m_bindings.AsSpan();
    }
    uint32_t ActionIndex(ActionId id) const;
    uint32_t BindingIndex(BindingId id) const;
    uint64_t Revision() const {
        return m_revision;
    }
    bool IsExplicitEmpty() const noexcept {
        return m_explicitEmpty;
    }

private:
    friend class InputRouter;
    friend struct RouterState;
    [[nodiscard]] Result<void> CopyFromValidated(AllocatorContext allocator, const ActionMap& source);
    Array<ActionDef> m_actions;
    Array<InputBinding> m_bindings;
    Array<InputBinding> m_stagedBindings;
    uint64_t m_revision = 0;
    bool m_explicitEmpty = false;
    bool m_rebindActive = false;
};

// Computes input buffer length in ticks: ceil(bufferSeconds * fixedHz); 0 disables buffering (docs/input.md §3.2).
[[nodiscard]] uint32_t ComputeBufferTicks(float bufferSeconds, uint32_t fixedHz) noexcept;

// Radial & axial 2D analog stick shaping with inner deadzone, outer saturation,
// optional axial snap, and response exponent (gamma >= 1.0). Rejects NaN/Inf fail-closed.
[[nodiscard]] bool IsValidAnalogStickConfig(const AnalogStickConfig& config) noexcept;
[[nodiscard]] AnalogStickResult ShapeAnalogStick2D(Vec2 rawInput, const AnalogStickConfig& config) noexcept;

// Calibrate -> scale -> unit cap -> hysteresis. Input is normalized by RawQueue.
// Binding order is canonical, independent of registry declaration order.
[[nodiscard]] Sample Process(const InputBinding& binding, ActionValueType type, Vec2 value, bool previouslyHeld,
                             uint64_t sequence);
void Aggregate(Sample& result, const Sample& sample, AggregateMode mode);
[[nodiscard]] Vec2 LimitMagnitude(Vec2 value);
} // namespace nova::input
