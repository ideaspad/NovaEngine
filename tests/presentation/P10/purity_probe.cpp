// Standalone header purity probe for P10 (engine/presentation/tween/).
// Verifies all public headers compile cleanly with -fno-exceptions -fno-rtti,
// zero STL container / stream / smart-pointer leakage (ADR-0012),
// frozen ABI / layout / alignment / ownership static_asserts, and zero-leak runtime smoke checks.

#include "tween_types.hpp"
#include "tween_easing.hpp"
#include "tween_plan.hpp"
#include "tween_sequence.hpp"
#include "tween_engine.hpp"
#include "tween.hpp"

// Compile-time purity gate: P10 public headers must NEVER leak STL container/stream/smart-pointer headers (ADR-0012).
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || \
    defined(_STRING_) || defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || \
    defined(_STRING_VIEW_) || defined(_GLIBCXX_STRING_VIEW) || defined(_LIBCPP_STRING_VIEW) || \
    defined(_MAP_) || defined(_GLIBCXX_MAP) || defined(_LIBCPP_MAP) || \
    defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || defined(_LIBCPP_UNORDERED_MAP) || \
    defined(_SET_) || defined(_GLIBCXX_SET) || defined(_LIBCPP_SET) || \
    defined(_UNORDERED_SET_) || defined(_GLIBCXX_UNORDERED_SET) || defined(_LIBCPP_UNORDERED_SET) || \
    defined(_LIST_) || defined(_GLIBCXX_LIST) || defined(_LIBCPP_LIST) || \
    defined(_DEQUE_) || defined(_GLIBCXX_DEQUE) || defined(_LIBCPP_DEQUE) || \
    defined(_MEMORY_) || defined(_GLIBCXX_MEMORY) || defined(_LIBCPP_MEMORY) || \
    defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) || defined(_LIBCPP_FUNCTIONAL) || \
    defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || defined(_LIBCPP_ALGORITHM) || \
    defined(_IOSTREAM_) || defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM) || \
    defined(_SSTREAM_) || defined(_GLIBCXX_SSTREAM) || defined(_LIBCPP_SSTREAM) || \
    defined(_OPTIONAL_) || defined(_GLIBCXX_OPTIONAL) || defined(_LIBCPP_OPTIONAL) || \
    defined(_VARIANT_) || defined(_GLIBCXX_VARIANT) || defined(_LIBCPP_VARIANT)
#error "P10 header purity violation: STL container/stream header leaked into public header include graph"
#endif

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

namespace {

using namespace nova::tween;

// ---------------------------------------------------------------------------
// ABI / Enum Underlying Type & Wire Value Invariants
// ---------------------------------------------------------------------------
static_assert(std::is_same_v<TimeNs, int64_t>, "TimeNs must be int64_t");
static_assert(kNsPerMillisecond == INT64_C(1000000));
static_assert(kNsPerSecond == INT64_C(1000000000));
static_assert(kP05TimeUnitsPerSecond == INT64_C(1440000000));
static_assert(kSpeedScale == UINT64_C(1000000));
static_assert(kMaxSpeedFixed == UINT64_C(1000000000000));
static_assert(kMaxGeneration == UINT32_C(0x00FFFFFF));
static_assert(MillisecondsToNs(1) == kNsPerMillisecond);
static_assert(MillisecondsToNs(1000) == kNsPerSecond);

static_assert(std::is_same_v<std::underlying_type_t<TimeDomain>, uint8_t>);
static_assert(static_cast<uint8_t>(TimeDomain::WorldVisual) == 0u);
static_assert(static_cast<uint8_t>(TimeDomain::UiUnscaled) == 1u);

static_assert(std::is_same_v<std::underlying_type_t<PropertyValueType>, uint8_t>);
static_assert(static_cast<uint8_t>(PropertyValueType::Scalar) == 0u);
static_assert(static_cast<uint8_t>(PropertyValueType::Vec2) == 1u);
static_assert(static_cast<uint8_t>(PropertyValueType::ColorLinear) == 2u);
static_assert(static_cast<uint8_t>(PropertyValueType::Vec4) == 3u);

static_assert(std::is_same_v<std::underlying_type_t<PropertyFlags>, uint16_t>);
static_assert(ToFlagBits(PropertyFlags::None) == 0u);
static_assert(ToFlagBits(PropertyFlags::Clamped01) == 1u);
static_assert(ToFlagBits(PropertyFlags::RotationShortestArc) == 2u);
static_assert(ToFlagBits(PropertyFlags::RotationCumulative) == 4u);
static_assert(ToFlagBits(PropertyFlags::MaterialParam) == 8u);

static_assert(std::is_same_v<std::underlying_type_t<LoopMode>, uint8_t>);
static_assert(static_cast<uint8_t>(LoopMode::Once) == 0u);
static_assert(static_cast<uint8_t>(LoopMode::Restart) == 1u);
static_assert(static_cast<uint8_t>(LoopMode::Yoyo) == 2u);
static_assert(static_cast<uint8_t>(LoopMode::Rewind) == 3u);
static_assert(static_cast<uint8_t>(LoopMode::Incremental) == 4u);

static_assert(std::is_same_v<std::underlying_type_t<ConflictPolicy>, uint8_t>);
static_assert(static_cast<uint8_t>(ConflictPolicy::Reject) == 0u);
static_assert(static_cast<uint8_t>(ConflictPolicy::Replace) == 1u);
static_assert(static_cast<uint8_t>(ConflictPolicy::Additive) == 2u);

static_assert(std::is_same_v<std::underlying_type_t<PlaybackDirection>, uint8_t>);
static_assert(static_cast<uint8_t>(PlaybackDirection::Forward) == 0u);
static_assert(static_cast<uint8_t>(PlaybackDirection::Reverse) == 1u);

static_assert(std::is_same_v<std::underlying_type_t<TweenState>, uint8_t>);
static_assert(static_cast<uint8_t>(TweenState::Invalid) == 0u);
static_assert(static_cast<uint8_t>(TweenState::Active) == 1u);
static_assert(static_cast<uint8_t>(TweenState::Paused) == 2u);
static_assert(static_cast<uint8_t>(TweenState::Completed) == 3u);
static_assert(static_cast<uint8_t>(TweenState::Stopped) == 4u);
static_assert(static_cast<uint8_t>(TweenState::Canceled) == 5u);

static_assert(std::is_same_v<std::underlying_type_t<ResolveStatus>, uint8_t>);
static_assert(static_cast<uint8_t>(ResolveStatus::NotFound) == 0u);
static_assert(static_cast<uint8_t>(ResolveStatus::Pending) == 1u);
static_assert(static_cast<uint8_t>(ResolveStatus::Succeeded) == 2u);
static_assert(static_cast<uint8_t>(ResolveStatus::Failed) == 3u);

static_assert(std::is_same_v<std::underlying_type_t<NotificationKind>, uint8_t>);
static_assert(static_cast<uint8_t>(NotificationKind::OnStart) == 0u);
static_assert(static_cast<uint8_t>(NotificationKind::OnMarker) == 1u);
static_assert(static_cast<uint8_t>(NotificationKind::OnLapComplete) == 2u);
static_assert(static_cast<uint8_t>(NotificationKind::OnComplete) == 3u);

static_assert(std::is_same_v<std::underlying_type_t<EaseType>, uint8_t>);
static_assert(static_cast<uint8_t>(EaseType::Linear) == 0u);

static_assert(std::is_same_v<std::underlying_type_t<SegmentKind>, uint8_t>);
static_assert(static_cast<uint8_t>(SegmentKind::FromTo) == 0u);
static_assert(static_cast<uint8_t>(SegmentKind::Shake) == 7u);

// ---------------------------------------------------------------------------
// ABI / Layout / Alignment / Offset / Triviality Invariants (cross-target x64 & wasm32)
// ---------------------------------------------------------------------------
static_assert(std::is_standard_layout_v<TweenHandle> && std::is_trivially_copyable_v<TweenHandle>);
static_assert(sizeof(TweenHandle) == 32u && alignof(TweenHandle) == 8u);
static_assert(offsetof(TweenHandle, sessionId) == 0u);
static_assert(offsetof(TweenHandle, worldKey) == 8u);
static_assert(offsetof(TweenHandle, slot) == 16u);
static_assert(offsetof(TweenHandle, generation) == 20u);
static_assert(offsetof(TweenHandle, playGeneration) == 24u);
static_assert(offsetof(TweenHandle, reserved) == 28u);

static_assert(std::is_standard_layout_v<RequestTicket> && std::is_trivially_copyable_v<RequestTicket>);
static_assert(sizeof(RequestTicket) == 24u && alignof(RequestTicket) == 8u);
static_assert(offsetof(RequestTicket, sessionId) == 0u);
static_assert(offsetof(RequestTicket, worldKey) == 8u);
static_assert(offsetof(RequestTicket, requestId) == 16u);

static_assert(std::is_standard_layout_v<TargetKey> && std::is_trivially_copyable_v<TargetKey>);
static_assert(sizeof(TargetKey) == 24u && alignof(TargetKey) == 8u);
static_assert(offsetof(TargetKey, entityHandleRaw) == 0u);
static_assert(offsetof(TargetKey, componentStableKey) == 8u);
static_assert(offsetof(TargetKey, leaseGeneration) == 16u);

static_assert(std::is_standard_layout_v<PropertyValue> && std::is_trivially_copyable_v<PropertyValue>);
static_assert(sizeof(PropertyValue) == 16u && alignof(PropertyValue) == 4u);
static_assert(offsetof(PropertyValue, c) == 0u);

static_assert(std::is_standard_layout_v<PropertyBindingKey> && std::is_trivially_copyable_v<PropertyBindingKey>);
static_assert(sizeof(PropertyBindingKey) == 40u && alignof(PropertyBindingKey) == 8u);
static_assert(offsetof(PropertyBindingKey, target) == 0u);
static_assert(offsetof(PropertyBindingKey, fieldId) == 24u);
static_assert(offsetof(PropertyBindingKey, layoutGeneration) == 28u);
static_assert(offsetof(PropertyBindingKey, channelMask) == 32u);
static_assert(offsetof(PropertyBindingKey, valueType) == 33u);
static_assert(offsetof(PropertyBindingKey, flags) == 34u);

static_assert(std::is_standard_layout_v<RepeatConfig> && std::is_trivially_copyable_v<RepeatConfig>);
static_assert(sizeof(RepeatConfig) == 12u && alignof(RepeatConfig) == 4u);
static_assert(offsetof(RepeatConfig, mode) == 0u);
static_assert(offsetof(RepeatConfig, repeatCount) == 4u);
static_assert(offsetof(RepeatConfig, infinite) == 8u);

static_assert(std::is_standard_layout_v<CustomCurveKey> && std::is_trivially_copyable_v<CustomCurveKey>);
static_assert(sizeof(CustomCurveKey) == 12u && alignof(CustomCurveKey) == 4u);
static_assert(offsetof(CustomCurveKey, time) == 0u);
static_assert(offsetof(CustomCurveKey, value) == 4u);
static_assert(offsetof(CustomCurveKey, step) == 8u);

static_assert(std::is_standard_layout_v<CustomCurveRef> && std::is_trivially_copyable_v<CustomCurveRef>);
static_assert(sizeof(CustomCurveRef) == 8u && alignof(CustomCurveRef) == 4u);
static_assert(offsetof(CustomCurveRef, curveIndex) == 0u);
static_assert(offsetof(CustomCurveRef, version) == 4u);

static_assert(std::is_standard_layout_v<CubicBezierEaseParams> && std::is_trivially_copyable_v<CubicBezierEaseParams>);
static_assert(sizeof(CubicBezierEaseParams) == 32u && alignof(CubicBezierEaseParams) == 8u);
static_assert(offsetof(CubicBezierEaseParams, x1) == 0u);
static_assert(offsetof(CubicBezierEaseParams, y1) == 8u);
static_assert(offsetof(CubicBezierEaseParams, x2) == 16u);
static_assert(offsetof(CubicBezierEaseParams, y2) == 24u);

static_assert(std::is_standard_layout_v<StepClock> && std::is_trivially_copyable_v<StepClock>);
static_assert(sizeof(StepClock) == 48u && alignof(StepClock) == 8u);
static_assert(offsetof(StepClock, sessionId) == 0u);
static_assert(offsetof(StepClock, worldKey) == 8u);
static_assert(offsetof(StepClock, updateSequence) == 16u);
static_assert(offsetof(StepClock, visualDtNs) == 24u);
static_assert(offsetof(StepClock, uiUnscaledDtNs) == 32u);
static_assert(offsetof(StepClock, worldPaused) == 40u);
static_assert(offsetof(StepClock, uiPaused) == 41u);
static_assert(offsetof(StepClock, isRedrawOnly) == 42u);

static_assert(std::is_standard_layout_v<PlanLimits> && std::is_trivially_copyable_v<PlanLimits>);
static_assert(sizeof(PlanLimits) == 24u && alignof(PlanLimits) == 8u);
static_assert(offsetof(PlanLimits, maxSegments) == 0u);
static_assert(offsetof(PlanLimits, maxEvents) == 4u);
static_assert(offsetof(PlanLimits, maxSubsequenceDepth) == 8u);
static_assert(offsetof(PlanLimits, maxSingleDurationNs) == 16u);

static_assert(std::is_standard_layout_v<CompiledTrack> && std::is_trivially_copyable_v<CompiledTrack>);
static_assert(sizeof(CompiledTrack) == 48u && alignof(CompiledTrack) == 8u);

static_assert(std::is_standard_layout_v<CompiledEvent> && std::is_trivially_copyable_v<CompiledEvent>);
static_assert(sizeof(CompiledEvent) == 32u && alignof(CompiledEvent) == 8u);

static_assert(std::is_standard_layout_v<TweenEngineConfig> && std::is_trivially_copyable_v<TweenEngineConfig>);
static_assert(std::is_standard_layout_v<TweenPoolStats> && std::is_trivially_copyable_v<TweenPoolStats>);
static_assert(std::is_standard_layout_v<PropertyWriteItem> && std::is_trivially_copyable_v<PropertyWriteItem>);
static_assert(std::is_standard_layout_v<NotificationEvent> && std::is_trivially_copyable_v<NotificationEvent>);
static_assert(std::is_standard_layout_v<TweenInspectInfo> && std::is_trivially_copyable_v<TweenInspectInfo>);
static_assert(std::is_standard_layout_v<SubmitOptions> && std::is_trivially_copyable_v<SubmitOptions>);
static_assert(std::is_standard_layout_v<TweenSegmentSpec> && std::is_trivially_copyable_v<TweenSegmentSpec>);
static_assert(std::is_standard_layout_v<CompiledSegment> && std::is_trivially_copyable_v<CompiledSegment>);

// ---------------------------------------------------------------------------
// Ownership / Move-Only / Interface Contract Invariants
// ---------------------------------------------------------------------------
static_assert(!std::is_copy_constructible_v<TweenPlan> && !std::is_copy_assignable_v<TweenPlan>);
static_assert(std::is_move_constructible_v<TweenPlan> && std::is_move_assignable_v<TweenPlan>);

static_assert(!std::is_copy_constructible_v<TweenPlanBuilder> && !std::is_copy_assignable_v<TweenPlanBuilder>);
static_assert(std::is_move_constructible_v<TweenPlanBuilder> && std::is_move_assignable_v<TweenPlanBuilder>);

static_assert(!std::is_copy_constructible_v<TweenGroup> && !std::is_copy_assignable_v<TweenGroup>);
static_assert(std::is_move_constructible_v<TweenGroup> && std::is_move_assignable_v<TweenGroup>);

static_assert(!std::is_copy_constructible_v<TweenSequencePlan> && !std::is_copy_assignable_v<TweenSequencePlan>);
static_assert(std::is_move_constructible_v<TweenSequencePlan> && std::is_move_assignable_v<TweenSequencePlan>);

static_assert(!std::is_copy_constructible_v<TweenEngine> && !std::is_copy_assignable_v<TweenEngine>);
static_assert(!std::is_move_constructible_v<TweenEngine> && !std::is_move_assignable_v<TweenEngine>);

static_assert(std::is_abstract_v<IPropertyBridge> && std::has_virtual_destructor_v<IPropertyBridge>);
static_assert(std::is_abstract_v<INotificationSink> && std::has_virtual_destructor_v<INotificationSink>);

// ---------------------------------------------------------------------------
// Compile-Time Value & Fail-Closed Contract Proofs
// ---------------------------------------------------------------------------
constexpr bool VerifyP10CompileTimeContracts() noexcept {
    // Channel masks & counts.
    if (FullChannelMaskForType(PropertyValueType::Scalar) != 0x1u || ChannelCountForType(PropertyValueType::Scalar) != 1u) {
        return false;
    }
    if (FullChannelMaskForType(PropertyValueType::Vec2) != 0x3u || ChannelCountForType(PropertyValueType::Vec2) != 2u) {
        return false;
    }
    if (FullChannelMaskForType(PropertyValueType::ColorLinear) != 0xFu ||
        ChannelCountForType(PropertyValueType::ColorLinear) != 4u) {
        return false;
    }
    if (FullChannelMaskForType(PropertyValueType::Vec4) != 0xFu || ChannelCountForType(PropertyValueType::Vec4) != 4u) {
        return false;
    }

    // TargetKey & PropertyBindingKey validation.
    constexpr TargetKey kInvalidTarget0{0u, 1u, 1u};
    constexpr TargetKey kInvalidTarget1{1u, 1u, 0u};
    constexpr TargetKey kValidTarget{10u, 20u, 3u};
    if (kInvalidTarget0.IsValid() || kInvalidTarget1.IsValid() || !kValidTarget.IsValid()) {
        return false;
    }

    constexpr PropertyBindingKey kBadZeroMask{kValidTarget, 1u, 1u, 0x0u, PropertyValueType::Scalar, 0u};
    constexpr PropertyBindingKey kBadScalarBits{kValidTarget, 1u, 1u, 0x2u, PropertyValueType::Scalar, 0u};
    constexpr PropertyBindingKey kBadVec2Bits{kValidTarget, 1u, 1u, 0x4u, PropertyValueType::Vec2, 0u};
    constexpr PropertyBindingKey kGoodVec2{kValidTarget, 1u, 1u, 0x3u, PropertyValueType::Vec2, 0u};
    if (kBadZeroMask.IsValid() || kBadScalarBits.IsValid() || kBadVec2Bits.IsValid() || !kGoodVec2.IsValid()) {
        return false;
    }

    // Handle & ticket validation.
    constexpr TweenHandle kDefaultHandle{};
    constexpr TweenHandle kMissingPlayGen{1u, 1u, 0u, 1u, 0u, 0u};
    constexpr TweenHandle kValidHandle{1u, 2u, 0u, 1u, 1u, 0u};
    if (kDefaultHandle.IsValid() || kMissingPlayGen.IsValid() || !kValidHandle.IsValid()) {
        return false;
    }
    constexpr RequestTicket kDefaultTicket{};
    constexpr RequestTicket kValidTicket{1u, 2u, 3u};
    if (kDefaultTicket.IsValid() || !kValidTicket.IsValid()) {
        return false;
    }

    // RepeatConfig positive & fail-closed negative invariants.
    if (!RepeatConfig::Once().IsValid() || RepeatConfig::Once().EffectiveRepeatCount() != 1u) {
        return false;
    }
    if (!RepeatConfig::Loop(3u).IsValid() || RepeatConfig::Loop(3u).EffectiveRepeatCount() != 3u) {
        return false;
    }
    if (!RepeatConfig::LoopInfinite().IsValid() || RepeatConfig::LoopInfinite().EffectiveRepeatCount() != 0u) {
        return false;
    }
    if (!RepeatConfig::PingPong(2u).IsValid() || !RepeatConfig::PingPongInfinite().IsValid()) {
        return false;
    }
    if (!RepeatConfig::Yoyo(2u).IsValid() || !RepeatConfig::YoyoInfinite().IsValid()) {
        return false;
    }
    constexpr RepeatConfig kBadOnceRepeat{LoopMode::Once, 2u, false};
    constexpr RepeatConfig kBadOnceInf{LoopMode::Once, 0u, true};
    constexpr RepeatConfig kBadIncrInf{LoopMode::Incremental, 0u, true};
    constexpr RepeatConfig kBadZeroCount{LoopMode::Restart, 0u, false};
    constexpr RepeatConfig kBadOverMax{LoopMode::Restart, kMaxBoundedRepeatCount + 1u, false};
    if (kBadOnceRepeat.IsValid() || kBadOnceInf.IsValid() || kBadIncrInf.IsValid() || kBadZeroCount.IsValid() ||
        kBadOverMax.IsValid()) {
        return false;
    }

    // CustomCurveRef & CubicBezier presets.
    constexpr CustomCurveRef kInvalidCurve{};
    constexpr CustomCurveRef kValidCurve{0u, 1u};
    if (kInvalidCurve.IsValid() || !kValidCurve.IsValid()) {
        return false;
    }
    if (CubicBezierEaseParams::Linear().x1 != 0.0 || CubicBezierEaseParams::Linear().x2 != 1.0) {
        return false;
    }
    return true;
}

static_assert(VerifyP10CompileTimeContracts(), "P10 compile-time purity/ABI contracts failed");

int gRuntimeChecks = 0;

bool CheckRuntime(bool cond, const char* expr, int line) noexcept {
    ++gRuntimeChecks;
    if (!cond) {
        fprintf(stderr, "[P10-PURITY FAIL] line %d: %s\n", line, expr);
        return false;
    }
    return true;
}

#define PROBE_EXPECT(expr)                           \
    do {                                             \
        if (!CheckRuntime((expr), #expr, __LINE__))  \
            return 1;                                \
    } while (0)

} // namespace

int main() {
    // 1. Checked time / fixed-point / fraction math helpers (positive + fail-closed negative cases).
    {
        TimeNs ns = 0;
        PROBE_EXPECT(CheckedMillisecondsToNs(250, ns) && ns == INT64_C(250000000));
        PROBE_EXPECT(!CheckedMillisecondsToNs(-1, ns));
        PROBE_EXPECT(CheckedSecondsToNs(0.5, ns) && ns == INT64_C(500000000));
        PROBE_EXPECT(!CheckedSecondsToNs(-0.1, ns));
        PROBE_EXPECT(!CheckedSecondsToNs(NAN, ns));

        uint64_t speedFixed = 0u;
        PROBE_EXPECT(CheckedSpeedToFixed(1.5, speedFixed) && speedFixed == UINT64_C(1500000));
        PROBE_EXPECT(!CheckedSpeedToFixed(-1.0, speedFixed));
        PROBE_EXPECT(!CheckedSpeedToFixed(NAN, speedFixed));

        uint64_t q = 0u;
        uint64_t r = 0u;
        PROBE_EXPECT(CheckedMulAddDivU64(1440000000u, 25u, 0u, 36u, q, r) && q == UINT64_C(1000000000) && r == 0u);
        PROBE_EXPECT(!CheckedMulAddDivU64(1u, 1u, 0u, 0u, q, r));
        PROBE_EXPECT(CompareFractionU64(1u, 3u, 2u, 6u) == 0);
        PROBE_EXPECT(CompareFractionU64(1u, 3u, 1u, 2u) < 0);
        PROBE_EXPECT(CompareFractionU64(2u, 3u, 1u, 2u) > 0);

        PROBE_EXPECT(CheckedP05TimeUnitsToNs(kP05TimeUnitsPerSecond, ns) && ns == kNsPerSecond);
        PROBE_EXPECT(!CheckedP05TimeUnitsToNs(-1, ns));

        StepClock clk{};
        PROBE_EXPECT(StepClock::FromP05Observation(1u, 2u, 3u, kP05TimeUnitsPerSecond / 60,
                                                   kP05TimeUnitsPerSecond / 60, false, false, false, clk));
        PROBE_EXPECT(!StepClock::FromP05Observation(1u, 2u, 3u, -1, 0, false, false, false, clk));
    }

    // 2. Easing & CubicBezier fail-closed checks.
    {
        const double e0 = EvaluateEase(EaseType::InQuad, 0.0);
        const double e1 = EvaluateEase(EaseType::InQuad, 1.0);
        PROBE_EXPECT(e0 == 0.0 && e1 == 1.0);

        const auto cb0 = EvaluateCubicBezierEase(CubicBezierEaseParams::EaseInOut(), 0.0);
        const auto cb1 = EvaluateCubicBezierEase(CubicBezierEaseParams::EaseInOut(), 1.0);
        PROBE_EXPECT(cb0.IsOk() && cb0.Value() == 0.0);
        PROBE_EXPECT(cb1.IsOk() && cb1.Value() == 1.0);
        PROBE_EXPECT(EvaluateCubicBezierEase(-0.1, 0.0, 0.5, 1.0, 0.5).IsErr());
        PROBE_EXPECT(EvaluateCubicBezierEase(0.2, 0.0, 1.1, 1.0, 0.5).IsErr());
        PROBE_EXPECT(EvaluateCubicBezierEase(0.2, 0.0, 0.8, 1.0, NAN).IsErr());
    }

    // 3. Engine + Sequence + Group smoke test with strict zero-leak HeapAllocator audit.
    nova::HeapAllocator alloc;
    {
        TweenEngine engine;
        TweenEngineConfig cfg{};
        cfg.maxRoots = 16;
        cfg.maxSegments = 32;
        cfg.maxBindings = 32;
        cfg.maxNotificationsPerStep = 32;
        cfg.maxWritesPerStep = 32;
        cfg.maxCommandsPerQueue = 32;
        cfg.maxRequestReceipts = 32;

        PROBE_EXPECT(engine.Initialize(cfg, alloc.Context()).IsOk());
        PROBE_EXPECT(engine.IsInitialized());

        PropertyBindingKey key{};
        key.target = TargetKey{101u, 202u, 1u};
        key.fieldId = 1u;
        key.layoutGeneration = 1u;
        key.channelMask = 0x1u;
        key.valueType = PropertyValueType::Scalar;

        TweenSequencePlan seq(alloc.Context(), TimeDomain::WorldVisual);
        PROBE_EXPECT(seq.Append(TweenSegmentSpec::FromTo(key, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(10.0f),
                                                         MillisecondsToNs(100)))
                         .IsOk());
        PROBE_EXPECT(seq.Seal().IsOk());
        PROBE_EXPECT(seq.IsSealed());

        TweenGroup grp(alloc.Context(), TimeDomain::UiUnscaled);
        PROBE_EXPECT(grp.Join(TweenSegmentSpec::FromTo(key, PropertyValue::Scalar(0.0f), PropertyValue::Scalar(1.0f),
                                                       MillisecondsToNs(50)))
                         .IsOk());
        PROBE_EXPECT(grp.Seal().IsOk());
        PROBE_EXPECT(grp.IsSealed());

        const auto subSeq = engine.SubmitSequence(seq, SubmitOptions{});
        PROBE_EXPECT(subSeq.IsOk() && subSeq.Value().IsValid());
        const auto subGrp = engine.SubmitGroup(grp, SubmitOptions{});
        PROBE_EXPECT(subGrp.IsOk() && subGrp.Value().IsValid());

        engine.Shutdown();
        PROBE_EXPECT(!engine.IsInitialized());
    }

    PROBE_EXPECT(alloc.ActiveCount() == 0u);
    PROBE_EXPECT(alloc.ActiveBytes() == 0u);
    PROBE_EXPECT(alloc.InvalidDeallocationCount() == 0u);
    PROBE_EXPECT(alloc.CrossContextDeallocationCount() == 0u);

    printf("[P10-PURITY PASS] %d runtime checks + zero-STL/ABI/layout static_asserts passed (activeBytes=%llu)\n",
           gRuntimeChecks, static_cast<unsigned long long>(alloc.ActiveBytes()));
    return 0;
}
