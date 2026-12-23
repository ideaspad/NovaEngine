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
    Array<ActionDef> m_actions;
    Array<InputBinding> m_bindings;
    uint64_t m_revision = 0;
    bool m_explicitEmpty = false;
};

// Computes input buffer length in ticks: ceil(bufferSeconds * fixedHz); 0 disables buffering (docs/input.md §3.2).
[[nodiscard]] uint32_t ComputeBufferTicks(float bufferSeconds, uint32_t fixedHz) noexcept;

// Calibrate -> scale -> unit cap -> hysteresis. Input is normalized by RawQueue.
// Binding order is canonical, independent of registry declaration order.
[[nodiscard]] Sample Process(const InputBinding& binding, ActionValueType type, Vec2 value, bool previouslyHeld,
                             uint64_t sequence);
void Aggregate(Sample& result, const Sample& sample, AggregateMode mode);
[[nodiscard]] Vec2 LimitMagnitude(Vec2 value);
} // namespace nova::input
