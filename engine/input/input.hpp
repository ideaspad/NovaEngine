#pragma once

#include "action_map.hpp"
#include "input_router.hpp"
#include "key_codes.hpp"
#include "raw_events.hpp"

namespace nova::input {

inline constexpr uint32_t kInputHeaderAbiVersion = 1u;

// Cross-header ABI & contract assertions (strict zero-STL, ABI-preserving).
static_assert(kInputHeaderAbiVersion == 1u && kKeyCodesHeaderAbiVersion == 1u && kRawEventsHeaderAbiVersion == 1u,
              "Input public header ABI versions must remain aligned");

// Logical control code space non-overlap and cross-header capacity alignment.
static_assert(kMouseHoverAndButtons == ControlCode(PhysicalKey::MouseHover) &&
                  IsMouseControlCode(kMouseHoverAndButtons),
              "kMouseHoverAndButtons must match PhysicalKey::MouseHover");
static_assert(kMouseWheelY == ControlCode(PhysicalKey::MouseWheel) && IsMouseControlCode(kMouseWheelY),
              "kMouseWheelY must match PhysicalKey::MouseWheel");
static_assert(kTouchSlotBase == ControlCode(PhysicalKey::TouchPrimary) && kTouchSlotBase > kMaxMouseControlCode,
              "Touch slot control codes must not overlap mouse control codes");
static_assert(kTouchSlotCount == ActionFrame::kMaxTouchPoints && kTouchSlotCount == 10u,
              "kTouchSlotCount must match ActionFrame::kMaxTouchPoints");
static_assert(kMaxActions == 64u && kMaxBindings == 256u && kMaxBindings >= kMaxActions,
              "ActionMap limits must remain stable");
static_assert(kMaxCaptures == 32u && kMaxContexts == 16u && kMaxUiCommands == 64u && kMaxBindingProfiles == 8u &&
                  kMaxProfileNameLength == 32u && kDefaultInputBufferCapacity == 32u,
              "InputRouter fixed limits must remain stable");
static_assert(kMaxComboPatterns == 32u && kMaxComboSteps == 8u && kMaxComboMatchesPerStep == 16u,
              "InputSequenceMatcher fixed limits must remain stable");
static_assert(ActionFrame::kEdgeCapacity == kDefaultRawQueueCapacity,
              "ActionFrame default edge capacity must match kDefaultRawQueueCapacity");

// Enum wire sizes and anchor values across action_map.hpp and input_router.hpp.
static_assert(sizeof(ActionValueType) == 1u && static_cast<uint8_t>(ActionValueType::Button) == 0u &&
                  static_cast<uint8_t>(ActionValueType::Pointer) == 3u,
              "ActionValueType wire layout must remain stable");
static_assert(sizeof(AggregateMode) == 1u && static_cast<uint8_t>(AggregateMode::MaxMagnitude) == 0u &&
                  static_cast<uint8_t>(AggregateMode::LastChanged) == 2u,
              "AggregateMode wire layout must remain stable");
static_assert(sizeof(Deadzone) == 1u && static_cast<uint8_t>(Deadzone::Radial) == 0u &&
                  static_cast<uint8_t>(Deadzone::Axial) == 1u,
              "Deadzone wire layout must remain stable");
static_assert(sizeof(RebindConflictPolicy) == 1u && static_cast<uint8_t>(RebindConflictPolicy::Reject) == 0u &&
                  static_cast<uint8_t>(RebindConflictPolicy::Overwrite) == 2u,
              "RebindConflictPolicy wire layout must remain stable");
static_assert(sizeof(InputSource) == 1u && static_cast<uint8_t>(InputSource::Live) == 0u &&
                  static_cast<uint8_t>(InputSource::LogicalReplay) == 2u,
              "InputSource wire layout must remain stable");
static_assert(sizeof(ContextBlockMode) == 1u && static_cast<uint8_t>(ContextBlockMode::PassThrough) == 0u &&
                  static_cast<uint8_t>(ContextBlockMode::BlockLower) == 2u,
              "ContextBlockMode wire layout must remain stable");
static_assert(sizeof(RebindState) == 1u && static_cast<uint8_t>(RebindState::Idle) == 0u &&
                  static_cast<uint8_t>(RebindState::Canceled) == 5u,
              "RebindState wire layout must remain stable");
static_assert(sizeof(EdgeKind) == 1u && static_cast<uint8_t>(EdgeKind::Press) == 0u &&
                  static_cast<uint8_t>(EdgeKind::Cancel) == 2u,
              "EdgeKind wire layout must remain stable");
static_assert(sizeof(StepPhase) == 1u && static_cast<uint8_t>(StepPhase::Idle) == 0u &&
                  static_cast<uint8_t>(StepPhase::RollbackPendingRetry) == 2u,
              "StepPhase wire layout must remain stable");
static_assert(sizeof(ComboKind) == 1u && static_cast<uint8_t>(ComboKind::Chord) == 0u &&
                  static_cast<uint8_t>(ComboKind::Sequence) == 1u,
              "ComboKind wire layout must remain stable");

// Standard-layout and trivial-copyability invariants for ABI value records.
static_assert(__is_standard_layout(ActionDef) && __is_trivially_copyable(ActionDef),
              "ActionDef must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(Calibration) && __is_trivially_copyable(Calibration),
              "Calibration must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(AnalogStickConfig) && __is_trivially_copyable(AnalogStickConfig),
              "AnalogStickConfig must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(AnalogStickResult) && __is_trivially_copyable(AnalogStickResult),
              "AnalogStickResult must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(RebindChange) && __is_trivially_copyable(RebindChange),
              "RebindChange must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(RebindConflictInfo) && __is_trivially_copyable(RebindConflictInfo),
              "RebindConflictInfo must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(InputBinding) && __is_trivially_copyable(InputBinding),
              "InputBinding must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(BindingOverride) && __is_trivially_copyable(BindingOverride),
              "BindingOverride must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(Sample) && __is_trivially_copyable(Sample),
              "Sample must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(Edge) && __is_trivially_copyable(Edge),
              "Edge must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(UiCommandRecord) && __is_trivially_copyable(UiCommandRecord),
              "UiCommandRecord must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(RouterMetrics) && __is_trivially_copyable(RouterMetrics),
              "RouterMetrics must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(RouterMemoryReport) && __is_trivially_copyable(RouterMemoryReport),
              "RouterMemoryReport must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(ActionSnapshot) && __is_trivially_copyable(ActionSnapshot),
              "ActionSnapshot must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(TouchPoint) && __is_trivially_copyable(TouchPoint),
              "TouchPoint must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(PointerEvent) && __is_trivially_copyable(PointerEvent),
              "PointerEvent must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(RouteHooks) && __is_trivially_copyable(RouteHooks),
              "RouteHooks must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(BufferedActionEntry) && __is_trivially_copyable(BufferedActionEntry),
              "BufferedActionEntry must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(ActionInputBufferConfig) && __is_trivially_copyable(ActionInputBufferConfig),
              "ActionInputBufferConfig must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(ComboPattern) && __is_trivially_copyable(ComboPattern),
              "ComboPattern must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(ComboMatch) && __is_trivially_copyable(ComboMatch),
              "ComboMatch must remain standard-layout and trivially copyable");
static_assert(__is_standard_layout(ComboActionInput) && __is_trivially_copyable(ComboActionInput),
              "ComboActionInput must remain standard-layout and trivially copyable");

// Cross-header constexpr binding channel classification sanity checks.
static_assert(IsTouchSlot(InputBinding{1u, 1u, DeviceKind::Touch, kTouchSlotBase}),
              "Primary touch slot binding must classify as touch slot");
static_assert(IsTouchSlot(InputBinding{1u, 1u, DeviceKind::Touch, kTouchSlotBase + kTouchSlotCount - 1u}),
              "Upper-bound touch slot binding must classify as touch slot");
static_assert(!IsTouchSlot(InputBinding{1u, 1u, DeviceKind::Touch, kTouchSlotBase + kTouchSlotCount}),
              "Out-of-range touch slot must be rejected");
static_assert(!IsTouchSlot(InputBinding{1u, 1u, DeviceKind::Mouse, kTouchSlotBase}),
              "Non-touch device must not classify as touch slot");
static_assert(IsMouseHover(InputBinding{1u, 1u, DeviceKind::Mouse, kMouseHoverAndButtons}) &&
                  !IsMouseHover(InputBinding{1u, 1u, DeviceKind::Touch, kMouseHoverAndButtons}),
              "Mouse hover classification must require Mouse device");
static_assert(IsMouseWheelY(InputBinding{1u, 1u, DeviceKind::Mouse, kMouseWheelY}) &&
                  !IsMouseWheelY(InputBinding{1u, 1u, DeviceKind::Keyboard, kMouseWheelY}),
              "Mouse wheel classification must require Mouse device");

} // namespace nova::input
