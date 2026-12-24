#pragma once

#include <stdint.h>
#include <stddef.h>

#include "tween_types.hpp"
#include "tween_easing.hpp"
#include "tween_plan.hpp"

namespace nova::tween {

class TweenSequencePlan;

namespace detail {

struct StagedTimelineSegment {
    TweenSegmentSpec spec{};
    TimeNs startNs = 0;
    TimeNs endNs = 0;
    uint32_t declarationOrder = 0;
    bool reverseTime = false;
};

struct StagedTimelineEvent {
    TimeNs timeNs = 0;
    uint64_t callbackTag = 0;
    uint32_t declarationOrder = 0;
    uint32_t segmentIndex = kInvalidIndex;
    NotificationKind kind = NotificationKind::OnMarker;
};

} // namespace detail

// Bounded-capacity parallel fan-out group of tween segments, nested sequences, and nested groups.
// All mutations are fail-closed with atomic rollback on invalid inputs or capacity overflow.
// Once sealed, submits to TweenEngine with zero heap allocations in the hot update loop.
class TweenGroup {
public:
    TweenGroup(AllocatorContext allocator, TimeDomain domain = TimeDomain::WorldVisual,
               PlanLimits limits = PlanLimits{}) noexcept;
    ~TweenGroup() = default;

    TweenGroup(const TweenGroup&) = delete;
    TweenGroup& operator=(const TweenGroup&) = delete;
    TweenGroup(TweenGroup&&) noexcept = default;
    TweenGroup& operator=(TweenGroup&&) noexcept = default;

    [[nodiscard]] Result<void> Reserve(uint32_t segmentCapacity, uint32_t eventCapacity) noexcept;

    // Adds a segment running in parallel starting at offset 0 of the group.
    [[nodiscard]] Result<void> Join(const TweenSegmentSpec& spec) noexcept;
    // Adds a segment running in parallel starting at localOffsetNs inside the group.
    [[nodiscard]] Result<void> JoinAt(TimeNs localOffsetNs, const TweenSegmentSpec& spec) noexcept;
    // Composes a nested finite parallel group at offset 0 (preflighted, atomic rollback on failure).
    [[nodiscard]] Result<void> JoinGroup(const TweenGroup& child) noexcept;
    // Composes a nested finite sequence at offset 0 (preflighted, atomic rollback on failure).
    [[nodiscard]] Result<void> JoinSequence(const TweenSequencePlan& child) noexcept;
    // Extends the group's minimum duration by an interval (atomic rollback on invalid/overflow).
    [[nodiscard]] Result<void> AppendInterval(TimeNs durationNs) noexcept;
    // Registers a deterministic timed callback marker at atNs inside the group.
    [[nodiscard]] Result<void> At(TimeNs atNs, uint64_t callbackTag) noexcept;
    // Configures bounded repeat / infinite loop / ping-pong (fail-closed, atomic rollback).
    [[nodiscard]] Result<void> SetRepeat(const RepeatConfig& repeat) noexcept;

    // Seals in-place into an immutable TweenPlan ready for zero-alloc TweenEngine::SubmitGroup().
    // Atomic rollback: on failure, IsSealed() remains false and previous state is untouched.
    [[nodiscard]] Result<void> Seal() noexcept;
    // Seals into an external TweenPlan without mutating this group (atomic rollback on outPlan).
    [[nodiscard]] Result<void> Seal(TweenPlan& outPlan) const noexcept;
    // Clears all staged items and unseals for reuse (retains existing allocator).
    void Clear() noexcept;

    [[nodiscard]] bool IsSealed() const noexcept { return m_sealed; }
    [[nodiscard]] const TweenPlan& Plan() const noexcept { return m_sealedPlan; }
    [[nodiscard]] TimeDomain Domain() const noexcept { return m_domain; }
    [[nodiscard]] const RepeatConfig& Repeat() const noexcept { return m_repeat; }
    [[nodiscard]] const PlanLimits& Limits() const noexcept { return m_limits; }
    [[nodiscard]] TimeNs DurationNs() const noexcept { return m_maxEndNs; }
    [[nodiscard]] uint32_t SegmentCount() const noexcept { return static_cast<uint32_t>(m_segments.Size()); }
    [[nodiscard]] uint32_t EventCount() const noexcept { return static_cast<uint32_t>(m_events.Size()); }
    [[nodiscard]] uint32_t Depth() const noexcept { return m_depth; }

private:
    friend class TweenSequencePlan;

    [[nodiscard]] Result<void> AttachChildAt(TimeNs baseNs,
                                             TimeDomain childDomain,
                                             const RepeatConfig& childRepeat,
                                             TimeNs childDurationNs,
                                             uint32_t childDepth,
                                             Span<const detail::StagedTimelineSegment> childSegments,
                                             Span<const detail::StagedTimelineEvent> childEvents) noexcept;

    AllocatorContext m_allocator{};
    TimeDomain m_domain = TimeDomain::WorldVisual;
    PlanLimits m_limits{};
    RepeatConfig m_repeat = RepeatConfig::Once();
    TimeNs m_maxEndNs = 0;
    uint32_t m_nextDeclOrder = 0;
    uint32_t m_depth = 0;
    bool m_sealed = false;
    Array<detail::StagedTimelineSegment> m_segments;
    Array<detail::StagedTimelineEvent> m_events;
    TweenPlan m_sealedPlan;
};

// Bounded-capacity composed sequence timeline supporting sequential chains (Append),
// parallel fan-out (Join), time delays (AppendInterval), nested TweenGroup/TweenSequencePlan,
// and bounded/infinite/ping-pong repeat modes.
// Every mutating operation enforces PlanLimits and rolls back atomically on failure.
class TweenSequencePlan {
public:
    TweenSequencePlan(AllocatorContext allocator, TimeDomain domain = TimeDomain::WorldVisual,
                      PlanLimits limits = PlanLimits{}) noexcept;
    TweenSequencePlan(AllocatorContext allocator, TimeDomain domain, RepeatConfig repeat,
                      PlanLimits limits = PlanLimits{}) noexcept;
    ~TweenSequencePlan() = default;

    TweenSequencePlan(const TweenSequencePlan&) = delete;
    TweenSequencePlan& operator=(const TweenSequencePlan&) = delete;
    TweenSequencePlan(TweenSequencePlan&&) noexcept = default;
    TweenSequencePlan& operator=(TweenSequencePlan&&) noexcept = default;

    [[nodiscard]] Result<void> Reserve(uint32_t segmentCapacity, uint32_t eventCapacity) noexcept;

    // Sequential chain: appends at current maxEndNs (updates lastEnqueueNs = previous maxEndNs).
    [[nodiscard]] Result<void> Append(const TweenSegmentSpec& spec) noexcept;
    [[nodiscard]] Result<void> Append(const TweenGroup& group) noexcept;
    [[nodiscard]] Result<void> Append(const TweenSequencePlan& subseq) noexcept;

    // Parallel fan-out: joins at lastEnqueueNs (concurrent with previous Append/Insert).
    [[nodiscard]] Result<void> Join(const TweenSegmentSpec& spec) noexcept;
    [[nodiscard]] Result<void> Join(const TweenGroup& group) noexcept;
    [[nodiscard]] Result<void> Join(const TweenSequencePlan& subseq) noexcept;

    // Time delay: advances maxEndNs by durationNs (updates lastEnqueueNs = previous maxEndNs).
    [[nodiscard]] Result<void> AppendInterval(TimeNs durationNs) noexcept;

    // Absolute placement at insertAtNs (updates lastEnqueueNs = insertAtNs).
    [[nodiscard]] Result<void> Insert(TimeNs insertAtNs, const TweenSegmentSpec& spec) noexcept;
    [[nodiscard]] Result<void> Insert(TimeNs insertAtNs, const TweenGroup& group) noexcept;
    [[nodiscard]] Result<void> Insert(TimeNs insertAtNs, const TweenSequencePlan& subseq) noexcept;

    // Timed callback markers.
    [[nodiscard]] Result<void> AppendCallback(uint64_t callbackTag) noexcept;
    [[nodiscard]] Result<void> At(TimeNs atNs, uint64_t callbackTag) noexcept;

    // Configures bounded repeat / infinite loop / ping-pong (fail-closed, atomic rollback).
    [[nodiscard]] Result<void> SetRepeat(const RepeatConfig& repeat) noexcept;

    // Seals in-place into an immutable TweenPlan ready for zero-alloc TweenEngine::SubmitSequence().
    // Atomic rollback: on failure, IsSealed() remains false and previous state is untouched.
    [[nodiscard]] Result<void> Seal() noexcept;
    // Seals into an external TweenPlan without mutating this sequence (atomic rollback on outPlan).
    [[nodiscard]] Result<void> Seal(TweenPlan& outPlan) const noexcept;
    // Clears all staged items and unseals for reuse.
    void Clear() noexcept;

    [[nodiscard]] bool IsSealed() const noexcept { return m_sealed; }
    [[nodiscard]] const TweenPlan& Plan() const noexcept { return m_sealedPlan; }
    [[nodiscard]] TimeDomain Domain() const noexcept { return m_domain; }
    [[nodiscard]] const RepeatConfig& Repeat() const noexcept { return m_repeat; }
    [[nodiscard]] const PlanLimits& Limits() const noexcept { return m_limits; }
    [[nodiscard]] TimeNs DurationNs() const noexcept { return m_maxEndNs; }
    [[nodiscard]] TimeNs LastEnqueueNs() const noexcept { return m_lastEnqueueNs; }
    [[nodiscard]] uint32_t SegmentCount() const noexcept { return static_cast<uint32_t>(m_segments.Size()); }
    [[nodiscard]] uint32_t EventCount() const noexcept { return static_cast<uint32_t>(m_events.Size()); }
    [[nodiscard]] uint32_t Depth() const noexcept { return m_depth; }

private:
    friend class TweenGroup;

    [[nodiscard]] Result<void> AddSegmentAt(TimeNs enqueueNs, const TweenSegmentSpec& spec,
                                            bool updateLastEnqueue) noexcept;
    [[nodiscard]] Result<void> AttachChildAt(TimeNs baseNs,
                                             TimeDomain childDomain,
                                             const RepeatConfig& childRepeat,
                                             TimeNs childDurationNs,
                                             uint32_t childDepth,
                                             Span<const detail::StagedTimelineSegment> childSegments,
                                             Span<const detail::StagedTimelineEvent> childEvents,
                                             bool updateLastEnqueue) noexcept;

    AllocatorContext m_allocator{};
    TimeDomain m_domain = TimeDomain::WorldVisual;
    PlanLimits m_limits{};
    RepeatConfig m_repeat = RepeatConfig::Once();
    TimeNs m_maxEndNs = 0;
    TimeNs m_lastEnqueueNs = 0;
    uint32_t m_nextDeclOrder = 0;
    uint32_t m_depth = 0;
    bool m_sealed = false;
    Array<detail::StagedTimelineSegment> m_segments;
    Array<detail::StagedTimelineEvent> m_events;
    TweenPlan m_sealedPlan;
};

} // namespace nova::tween
