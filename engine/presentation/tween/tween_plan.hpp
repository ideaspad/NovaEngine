#pragma once

#include <stdint.h>
#include <stddef.h>

#include "tween_types.hpp"
#include "tween_easing.hpp"

namespace nova::tween {

enum class SegmentKind : uint8_t {
    FromTo = 0,          // Explicit start and end values
    To = 1,              // Starts from captured base (or previous segment's end on same channel)
    By = 2,              // Starts from captured base (or previous end), ends at start + delta
    QuadraticBezier = 3, // Vec2 quadratic Bezier (fromValue -> control1 -> toValue)
    CubicBezier = 4,     // Vec2 cubic Bezier (fromValue -> control1 -> control2 -> toValue)
    Jump = 5,            // Base lerp + parabolic Y jump offset 4*h*x*(1-x)
    Punch = 6,           // Endpoint-attenuated Punch offset around base
    Shake = 7,           // Deterministic endpoint-attenuated Shake offset around base
};

struct TweenSegmentSpec {
    PropertyBindingKey binding{};
    SegmentKind kind = SegmentKind::FromTo;
    PropertyValue fromValue{};
    PropertyValue toValue{};
    PropertyValue deltaValue{};
    Vec2 control1{};
    Vec2 control2{};
    float jumpHeight = 0.0f;
    float punchFrequency = 10.0f;
    uint32_t shakeVibrato = 10;
    uint64_t shakeSeed = 1;
    TimeNs delayNs = 0;
    TimeNs durationNs = 0;
    EaseType ease = EaseType::Linear;
    CustomCurveRef customCurve{};
    CubicBezierEaseParams cubicBezierEase{};
    uint64_t onStartTag = 0;
    uint64_t onCompleteTag = 0;

    [[nodiscard]] static TweenSegmentSpec FromTo(PropertyBindingKey binding, PropertyValue from, PropertyValue to,
                                                 TimeNs durationNs, EaseType ease = EaseType::Linear,
                                                 TimeNs delayNs = 0) noexcept {
        TweenSegmentSpec spec{};
        spec.binding = binding;
        spec.kind = SegmentKind::FromTo;
        spec.fromValue = from;
        spec.toValue = to;
        spec.durationNs = durationNs;
        spec.ease = ease;
        spec.delayNs = delayNs;
        return spec;
    }

    [[nodiscard]] static TweenSegmentSpec FromToCubicBezier(PropertyBindingKey binding, PropertyValue from,
                                                            PropertyValue to, TimeNs durationNs,
                                                            CubicBezierEaseParams bezier,
                                                            TimeNs delayNs = 0) noexcept {
        TweenSegmentSpec spec = FromTo(binding, from, to, durationNs, EaseType::CubicBezier, delayNs);
        spec.cubicBezierEase = bezier;
        return spec;
    }

    [[nodiscard]] static TweenSegmentSpec To(PropertyBindingKey binding, PropertyValue to, TimeNs durationNs,
                                             EaseType ease = EaseType::Linear, TimeNs delayNs = 0) noexcept {
        TweenSegmentSpec spec{};
        spec.binding = binding;
        spec.kind = SegmentKind::To;
        spec.toValue = to;
        spec.durationNs = durationNs;
        spec.ease = ease;
        spec.delayNs = delayNs;
        return spec;
    }

    [[nodiscard]] static TweenSegmentSpec By(PropertyBindingKey binding, PropertyValue delta, TimeNs durationNs,
                                             EaseType ease = EaseType::Linear, TimeNs delayNs = 0) noexcept {
        TweenSegmentSpec spec{};
        spec.binding = binding;
        spec.kind = SegmentKind::By;
        spec.deltaValue = delta;
        spec.durationNs = durationNs;
        spec.ease = ease;
        spec.delayNs = delayNs;
        return spec;
    }
};

struct CompiledSegment {
    PropertyBindingKey binding{};
    SegmentKind kind = SegmentKind::FromTo;
    PropertyValue fromValue{};
    PropertyValue toValue{};
    PropertyValue deltaValue{};
    Vec2 control1{};
    Vec2 control2{};
    float jumpHeight = 0.0f;
    float punchFrequency = 10.0f;
    uint32_t shakeVibrato = 10;
    uint64_t shakeSeed = 1;
    TimeNs startNs = 0;
    TimeNs endNs = 0;
    EaseType ease = EaseType::Linear;
    CustomCurveRef customCurve{};
    CubicBezierEaseParams cubicBezierEase{};
    uint32_t declarationOrder = 0;
    uint32_t trackIndex = 0;         // Index into CompiledPlan::tracks
    uint32_t prevOnTrackIndex = kInvalidIndex;
    bool startsFromCaptured = false; // True for first To/By/Punch/Shake on track
    bool reverseTime = false;        // True when flattened from an odd Rewind/ping-pong child cycle
};

// Groups segments targeting the exact same (target, fieldId, channelMask, valueType).
struct CompiledTrack {
    PropertyBindingKey binding{};
    uint32_t segmentOffset = 0;
    uint32_t segmentCount = 0;
};

struct CompiledEvent {
    TimeNs timeNs = 0;
    uint64_t callbackTag = 0;
    uint32_t declarationOrder = 0;
    uint32_t segmentIndex = kInvalidIndex;
    NotificationKind kind = NotificationKind::OnMarker;
};

struct PlanLimits {
    uint32_t maxSegments = 4096;
    uint32_t maxEvents = 256;
    uint32_t maxSubsequenceDepth = 16;
    TimeNs maxSingleDurationNs = kMaxDurationNs;
};

// Immutable flattened tween plan ready for submission (zero recursion during evaluation).
struct TweenPlan {
    TimeDomain domain = TimeDomain::WorldVisual;
    LoopMode loopMode = LoopMode::Once;
    uint32_t repeatCount = 1; // 0 == infinite
    TimeNs singleDurationNs = 0;
    TimeNs totalDurationNs = 0; // 0 when infinite
    Array<CompiledSegment> segments;
    Array<CompiledTrack> tracks;
    Array<CompiledEvent> events;
    bool sealed = false;

    explicit TweenPlan(AllocatorContext allocator) noexcept
        : segments(allocator), tracks(allocator), events(allocator) {}

    TweenPlan() noexcept = default;
    TweenPlan(TweenPlan&&) noexcept = default;
    TweenPlan& operator=(TweenPlan&&) noexcept = default;
    TweenPlan(const TweenPlan&) = delete;
    TweenPlan& operator=(const TweenPlan&) = delete;

    [[nodiscard]] bool IsSealed() const noexcept { return sealed; }
    [[nodiscard]] bool IsInfinite() const noexcept { return repeatCount == 0; }
    [[nodiscard]] uint32_t SegmentCount() const noexcept { return static_cast<uint32_t>(segments.Size()); }
    [[nodiscard]] uint32_t TrackCount() const noexcept { return static_cast<uint32_t>(tracks.Size()); }
    [[nodiscard]] uint32_t EventCount() const noexcept { return static_cast<uint32_t>(events.Size()); }
};

// Mutable sequence/parallel builder. Enforces single-owner attachment when nested
// and validates limits BEFORE expanding finite subsequences.
class TweenPlanBuilder {
public:
    TweenPlanBuilder(AllocatorContext allocator, TimeDomain domain, LoopMode loopMode = LoopMode::Once,
                     uint32_t repeatCount = 1) noexcept;
    ~TweenPlanBuilder() = default;

    TweenPlanBuilder(const TweenPlanBuilder&) = delete;
    TweenPlanBuilder& operator=(const TweenPlanBuilder&) = delete;
    TweenPlanBuilder(TweenPlanBuilder&&) noexcept = default;
    TweenPlanBuilder& operator=(TweenPlanBuilder&&) noexcept = default;

    [[nodiscard]] Result<void> Reserve(uint32_t segmentCapacity, uint32_t eventCapacity) noexcept;

    // Append places segment at current maxEndNs (updates lastEnqueueNs = maxEndNs).
    [[nodiscard]] Result<void> Append(const TweenSegmentSpec& spec) noexcept;
    // Join places segment at lastEnqueueNs (parallel with previous Append/Insert).
    [[nodiscard]] Result<void> Join(const TweenSegmentSpec& spec) noexcept;
    // Insert places segment at absolute root offset insertAtNs (updates lastEnqueueNs = insertAtNs).
    [[nodiscard]] Result<void> Insert(TimeNs insertAtNs, const TweenSegmentSpec& spec) noexcept;
    // Delay advances maxEndNs by delayNs (sets lastEnqueueNs = previous maxEndNs).
    [[nodiscard]] Result<void> Delay(TimeNs delayNs) noexcept;
    // At registers a timed callback marker without altering lastEnqueueNs; extends maxEndNs if later.
    [[nodiscard]] Result<void> At(TimeNs atNs, uint64_t callbackTag) noexcept;

    // Attaches a finite child builder exclusively (marks child attached; rejects reuse, cycles,
    // infinite children, depth overflow, or node count overflow BEFORE expanding).
    [[nodiscard]] Result<void> AppendSubsequence(TweenPlanBuilder& child, const PlanLimits& limits) noexcept;
    [[nodiscard]] Result<void> JoinSubsequence(TweenPlanBuilder& child, const PlanLimits& limits) noexcept;
    [[nodiscard]] Result<void> InsertSubsequence(TimeNs insertAtNs, TweenPlanBuilder& child,
                                                 const PlanLimits& limits) noexcept;

    [[nodiscard]] Result<void> Seal(const PlanLimits& limits, TweenPlan& outPlan) const noexcept;

    [[nodiscard]] TimeDomain Domain() const noexcept { return m_domain; }
    [[nodiscard]] LoopMode Mode() const noexcept { return m_loopMode; }
    [[nodiscard]] uint32_t RepeatCount() const noexcept { return m_repeatCount; }
    [[nodiscard]] TimeNs CurrentMaxEndNs() const noexcept { return m_maxEndNs; }
    [[nodiscard]] TimeNs LastEnqueueNs() const noexcept { return m_lastEnqueueNs; }
    [[nodiscard]] bool IsAttachedToParent() const noexcept { return m_attachedToParent; }
    [[nodiscard]] uint32_t Depth() const noexcept { return m_depth; }

private:
    struct StagedSegment {
        TweenSegmentSpec spec{};
        TimeNs enqueueNs = 0;
        uint32_t declarationOrder = 0;
    };

    struct StagedEvent {
        TimeNs timeNs = 0;
        uint64_t callbackTag = 0;
        uint32_t declarationOrder = 0;
        uint32_t segmentIndex = kInvalidIndex;
        NotificationKind kind = NotificationKind::OnMarker;
    };

    [[nodiscard]] Result<void> AddSegmentAt(TimeNs enqueueNs, const TweenSegmentSpec& spec,
                                            bool updateLastEnqueue) noexcept;
    [[nodiscard]] Result<void> AttachSubsequenceAt(TimeNs baseNs, TweenPlanBuilder& child, const PlanLimits& limits,
                                                   bool updateLastEnqueue) noexcept;

    AllocatorContext m_allocator{};
    TimeDomain m_domain = TimeDomain::WorldVisual;
    LoopMode m_loopMode = LoopMode::Once;
    uint32_t m_repeatCount = 1;
    TimeNs m_maxEndNs = 0;
    TimeNs m_lastEnqueueNs = 0;
    uint32_t m_nextDeclOrder = 0;
    uint32_t m_depth = 0;
    bool m_attachedToParent = false;
    Array<StagedSegment> m_segments;
    Array<StagedEvent> m_events;
};

} // namespace nova::tween
