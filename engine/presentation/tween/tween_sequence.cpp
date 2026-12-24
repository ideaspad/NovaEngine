#include "tween_sequence.hpp"

#include <utility>

namespace nova::tween {

namespace {

[[nodiscard]] bool ValidateLimits(const PlanLimits& limits) noexcept {
    return limits.maxSingleDurationNs >= 0 && limits.maxSingleDurationNs <= kMaxDurationNs;
}

[[nodiscard]] bool ValidateSpecForSequence(const TweenSegmentSpec& spec) noexcept {
    if (!spec.binding.IsValid()) {
        return false;
    }
    if (spec.delayNs < 0 || spec.durationNs < 0) {
        return false;
    }
    if (spec.delayNs > kMaxDurationNs || spec.durationNs > kMaxDurationNs) {
        return false;
    }
    if (spec.ease == EaseType::CustomCurve && !spec.customCurve.IsValid()) {
        return false;
    }
    if (spec.ease == EaseType::CubicBezier && !spec.cubicBezierEase.IsValid()) {
        return false;
    }
    const uint8_t mask = spec.binding.channelMask;
    switch (spec.kind) {
        case SegmentKind::FromTo:
            return spec.fromValue.IsFiniteMask(mask) && spec.toValue.IsFiniteMask(mask);
        case SegmentKind::To:
            return spec.toValue.IsFiniteMask(mask);
        case SegmentKind::By:
            return spec.deltaValue.IsFiniteMask(mask);
        case SegmentKind::QuadraticBezier:
            return spec.binding.valueType == PropertyValueType::Vec2 && spec.fromValue.IsFiniteMask(0x3u) &&
                   spec.toValue.IsFiniteMask(0x3u) && spec.control1.IsFinite();
        case SegmentKind::CubicBezier:
            return spec.binding.valueType == PropertyValueType::Vec2 && spec.fromValue.IsFiniteMask(0x3u) &&
                   spec.toValue.IsFiniteMask(0x3u) && spec.control1.IsFinite() && spec.control2.IsFinite();
        case SegmentKind::Jump:
            return spec.binding.valueType == PropertyValueType::Vec2 && spec.fromValue.IsFiniteMask(0x3u) &&
                   spec.toValue.IsFiniteMask(0x3u) && IsFiniteFloat(spec.jumpHeight);
        case SegmentKind::Punch:
            return spec.deltaValue.IsFiniteMask(mask) && IsFiniteFloat(spec.punchFrequency) &&
                   spec.punchFrequency >= 0.0f;
        case SegmentKind::Shake:
            return spec.deltaValue.IsFiniteMask(mask);
    }
    return false;
}

[[nodiscard]] bool SameTrackKey(const PropertyBindingKey& a, const PropertyBindingKey& b) noexcept {
    return a.target == b.target && a.fieldId == b.fieldId && a.layoutGeneration == b.layoutGeneration &&
           a.channelMask == b.channelMask && a.valueType == b.valueType && a.flags == b.flags;
}

[[nodiscard]] bool ShareAnyChannel(const PropertyBindingKey& a, const PropertyBindingKey& b) noexcept {
    if (a.target.entityHandleRaw != b.target.entityHandleRaw ||
        a.target.componentStableKey != b.target.componentStableKey || a.fieldId != b.fieldId) {
        return false;
    }
    return (a.channelMask & b.channelMask) != 0u;
}

[[nodiscard]] bool IntervalsOverlap(TimeNs aStart, TimeNs aEnd, TimeNs bStart, TimeNs bEnd) noexcept {
    const bool aZero = (aStart == aEnd);
    const bool bZero = (bStart == bEnd);
    if (aZero && bZero) {
        return aStart == bStart;
    }
    if (aZero) {
        return bStart < aStart && aStart < bEnd;
    }
    if (bZero) {
        return aStart < bStart && bStart < aEnd;
    }
    return aStart < bEnd && bStart < aEnd;
}

[[nodiscard]] int CompareTrackKey(const PropertyBindingKey& a, const PropertyBindingKey& b) noexcept {
    if (a.target.entityHandleRaw != b.target.entityHandleRaw) {
        return a.target.entityHandleRaw < b.target.entityHandleRaw ? -1 : 1;
    }
    if (a.target.componentStableKey != b.target.componentStableKey) {
        return a.target.componentStableKey < b.target.componentStableKey ? -1 : 1;
    }
    if (a.target.leaseGeneration != b.target.leaseGeneration) {
        return a.target.leaseGeneration < b.target.leaseGeneration ? -1 : 1;
    }
    if (a.fieldId != b.fieldId) {
        return a.fieldId < b.fieldId ? -1 : 1;
    }
    if (a.channelMask != b.channelMask) {
        return a.channelMask < b.channelMask ? -1 : 1;
    }
    if (a.valueType != b.valueType) {
        return static_cast<uint8_t>(a.valueType) < static_cast<uint8_t>(b.valueType) ? -1 : 1;
    }
    if (a.layoutGeneration != b.layoutGeneration) {
        return a.layoutGeneration < b.layoutGeneration ? -1 : 1;
    }
    if (a.flags != b.flags) {
        return a.flags < b.flags ? -1 : 1;
    }
    return 0;
}

[[nodiscard]] bool SegmentLess(const CompiledSegment& a, const CompiledSegment& b) noexcept {
    const int tc = CompareTrackKey(a.binding, b.binding);
    if (tc != 0) {
        return tc < 0;
    }
    if (a.startNs != b.startNs) {
        return a.startNs < b.startNs;
    }
    if (a.endNs != b.endNs) {
        return a.endNs < b.endNs;
    }
    return a.declarationOrder < b.declarationOrder;
}

[[nodiscard]] uint8_t EventKindRank(NotificationKind k) noexcept {
    switch (k) {
        case NotificationKind::OnStart:
            return 0;
        case NotificationKind::OnMarker:
            return 1;
        case NotificationKind::OnLapComplete:
            return 2;
        case NotificationKind::OnComplete:
            return 3;
    }
    return 4;
}

[[nodiscard]] bool EventLess(const CompiledEvent& a, const CompiledEvent& b) noexcept {
    if (a.timeNs != b.timeNs) {
        return a.timeNs < b.timeNs;
    }
    const uint8_t ra = EventKindRank(a.kind);
    const uint8_t rb = EventKindRank(b.kind);
    if (ra != rb) {
        return ra < rb;
    }
    return a.declarationOrder < b.declarationOrder;
}

template <typename T, typename LessFn>
void InsertionSortSpan(Span<T> items, LessFn less) noexcept {
    const size_t n = items.Size();
    for (size_t i = 1; i < n; ++i) {
        T key = items[i];
        size_t j = i;
        while (j > 0 && less(key, items[j - 1])) {
            items[j] = items[j - 1];
            --j;
        }
        items[j] = key;
    }
}

[[nodiscard]] bool ReserveBounded(Array<detail::StagedTimelineSegment>& arr, size_t needed,
                                  uint32_t maxCap) noexcept {
    if (needed > maxCap) {
        return false;
    }
    if (needed <= arr.Capacity()) {
        return true;
    }
    size_t target = arr.Capacity() == 0 ? 8 : arr.Capacity() * 2;
    if (target < needed) {
        target = needed;
    }
    if (target > maxCap) {
        target = maxCap;
    }
    return arr.Reserve(target);
}

[[nodiscard]] bool ReserveBoundedEvents(Array<detail::StagedTimelineEvent>& arr, size_t needed,
                                        uint32_t maxCap) noexcept {
    if (needed > maxCap) {
        return false;
    }
    if (needed <= arr.Capacity()) {
        return true;
    }
    size_t target = arr.Capacity() == 0 ? 8 : arr.Capacity() * 2;
    if (target < needed) {
        target = needed;
    }
    if (target > maxCap) {
        target = maxCap;
    }
    return arr.Reserve(target);
}

[[nodiscard]] Result<void> ExpandChildIntoTimeline(
    TimeNs baseNs, TimeDomain parentDomain, const PlanLimits& limits, TimeDomain childDomain,
    const RepeatConfig& childRepeat, TimeNs childDurationNs, uint32_t childDepth,
    Span<const detail::StagedTimelineSegment> childSegments,
    Span<const detail::StagedTimelineEvent> childEvents,
    Array<detail::StagedTimelineSegment>& dstSegments, Array<detail::StagedTimelineEvent>& dstEvents,
    uint32_t& ioNextDeclOrder, uint32_t& ioDepth, TimeNs& ioMaxEndNs) noexcept {
    if (!ValidateLimits(limits)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid PlanLimits"));
    }
    if (childDomain != parentDomain) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("child timeline domain mismatch"));
    }
    if (!childRepeat.IsValid() || childRepeat.infinite) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("infinite or invalid child repeat forbidden"));
    }
    if (childRepeat.mode == LoopMode::Incremental) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("incremental child timeline unsupported"));
    }
    if (childRepeat.mode == LoopMode::Yoyo && childSegments.Size() != 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("Yoyo child requires exactly one segment"));
    }
    if (baseNs < 0 || baseNs > limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid child base time"));
    }
    const uint32_t nextDepth = childDepth + 1u;
    if (nextDepth > limits.maxSubsequenceDepth) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("timeline nesting depth exceeded"));
    }
    const uint32_t reps = childRepeat.repeatCount;
    if (childDurationNs == 0 && reps > 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("zero-duration repeating child rejected"));
    }

    // Count exact expanded segments and events BEFORE touching destination storage.
    const uint64_t expandedSegs = static_cast<uint64_t>(childSegments.Size()) * reps;
    if (expandedSegs > limits.maxSegments || dstSegments.Size() + expandedSegs > limits.maxSegments) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("expanded timeline exceeds maxSegments"));
    }

    uint64_t expandedEvs = 0;
    for (uint32_t lap = 0; lap < reps; ++lap) {
        const bool rewindOdd = (childRepeat.mode == LoopMode::Rewind) && ((lap & 1u) != 0u);
        for (size_t i = 0; i < childEvents.Size(); ++i) {
            const detail::StagedTimelineEvent& ev = childEvents[i];
            if (childRepeat.mode == LoopMode::Rewind && lap > 0) {
                if (rewindOdd && ev.timeNs == childDurationNs) {
                    continue;
                }
                if (!rewindOdd && ev.timeNs == 0) {
                    continue;
                }
            }
            ++expandedEvs;
        }
    }
    if (expandedEvs > limits.maxEvents || dstEvents.Size() + expandedEvs > limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("expanded timeline exceeds maxEvents"));
    }

    TimeNs childTotalSpan = 0;
    if (!CheckedMul(childDurationNs, static_cast<int64_t>(reps), childTotalSpan)) {
        return MakeTweenError(ErrorCode::Overflow, StringView("child timeline duration overflow"));
    }
    TimeNs combinedEnd = 0;
    if (!CheckedAdd(baseNs, childTotalSpan, combinedEnd) || combinedEnd > limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("composed timeline exceeds maxSingleDurationNs"));
    }

    // Reserve ALL required space before pushing anything (atomic rollback on OOM).
    const size_t newSegSize = dstSegments.Size() + static_cast<size_t>(expandedSegs);
    const size_t newEvSize = dstEvents.Size() + static_cast<size_t>(expandedEvs);
    if (!ReserveBounded(dstSegments, newSegSize, limits.maxSegments) ||
        !ReserveBoundedEvents(dstEvents, newEvSize, limits.maxEvents)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve composed timeline storage"));
    }

    // Commit expansion (cannot fail after reservation).
    for (uint32_t lap = 0; lap < reps; ++lap) {
        const TimeNs lapOffset = baseNs + static_cast<int64_t>(lap) * childDurationNs;
        const bool oddLap = (lap & 1u) != 0u;
        const bool rewindOdd = (childRepeat.mode == LoopMode::Rewind) && oddLap;
        const bool yoyoOdd = (childRepeat.mode == LoopMode::Yoyo) && oddLap;

        for (size_t i = 0; i < childSegments.Size(); ++i) {
            detail::StagedTimelineSegment copy = childSegments[i];
            if (rewindOdd) {
                const TimeNs relStart = copy.startNs;
                const TimeNs relEnd = copy.endNs;
                copy.startNs = lapOffset + (childDurationNs - relEnd);
                copy.endNs = lapOffset + (childDurationNs - relStart);
                copy.reverseTime = !copy.reverseTime;
            } else {
                copy.startNs = lapOffset + copy.startNs;
                copy.endNs = lapOffset + copy.endNs;
                if (yoyoOdd) {
                    const PropertyValue tmp = copy.spec.fromValue;
                    copy.spec.fromValue = copy.spec.toValue;
                    copy.spec.toValue = tmp;
                    if (copy.spec.kind == SegmentKind::CubicBezier) {
                        const Vec2 tmpCtrl = copy.spec.control1;
                        copy.spec.control1 = copy.spec.control2;
                        copy.spec.control2 = tmpCtrl;
                    }
                }
            }
            copy.declarationOrder = ioNextDeclOrder++;
            (void)dstSegments.TryPushBack(copy);
        }

        for (size_t i = 0; i < childEvents.Size(); ++i) {
            detail::StagedTimelineEvent copy = childEvents[i];
            if (childRepeat.mode == LoopMode::Rewind && lap > 0) {
                if (rewindOdd && copy.timeNs == childDurationNs) {
                    continue;
                }
                if (!rewindOdd && copy.timeNs == 0) {
                    continue;
                }
            }
            copy.timeNs = rewindOdd ? (lapOffset + (childDurationNs - copy.timeNs)) : (lapOffset + copy.timeNs);
            copy.declarationOrder = ioNextDeclOrder++;
            (void)dstEvents.TryPushBack(copy);
        }
    }

    if (nextDepth > ioDepth) {
        ioDepth = nextDepth;
    }
    if (combinedEnd > ioMaxEndNs) {
        ioMaxEndNs = combinedEnd;
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> SealTimelineToPlan(
    AllocatorContext allocator, TimeDomain domain, const RepeatConfig& repeat, const PlanLimits& limits,
    TimeNs maxEndNs, uint32_t depth, Span<const detail::StagedTimelineSegment> stagedSegments,
    Span<const detail::StagedTimelineEvent> stagedEvents, TweenPlan& outPlan) noexcept {
    if (!ValidateLimits(limits)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid PlanLimits"));
    }
    if (!repeat.IsValid()) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid RepeatConfig"));
    }
    if (stagedSegments.Size() > limits.maxSegments) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("plan exceeds maxSegments"));
    }
    if (stagedEvents.Size() > limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("plan exceeds maxEvents"));
    }
    if (depth > limits.maxSubsequenceDepth) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("plan exceeds maxSubsequenceDepth"));
    }
    if (maxEndNs < 0 || maxEndNs > limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("plan duration out of range"));
    }

    const uint32_t effRepeat = repeat.EffectiveRepeatCount();
    if (maxEndNs == 0 && effRepeat != 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("zero-duration timeline cannot repeat"));
    }
    if ((repeat.mode == LoopMode::Yoyo || repeat.mode == LoopMode::Incremental) && stagedSegments.Size() != 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument,
                              StringView("Yoyo and Incremental modes require exactly one segment"));
    }
    if (repeat.mode == LoopMode::Incremental) {
        if (repeat.infinite) {
            return MakeTweenError(ErrorCode::InvalidArgument, StringView("Incremental mode cannot be infinite"));
        }
        const PropertyBindingKey& b = stagedSegments[0].spec.binding;
        if (b.valueType == PropertyValueType::ColorLinear ||
            (b.flags & ToFlagBits(PropertyFlags::Clamped01)) != 0u) {
            return MakeTweenError(ErrorCode::InvalidArgument,
                                  StringView("Incremental mode forbidden for color or clamped properties"));
        }
    }

    TimeNs totalDurationNs = 0;
    if (effRepeat > 0u) {
        if (!CheckedMul(maxEndNs, static_cast<int64_t>(effRepeat), totalDurationNs)) {
            return MakeTweenError(ErrorCode::Overflow, StringView("total loop duration overflow"));
        }
    }

    TweenPlan candidate(allocator);
    candidate.domain = domain;
    candidate.loopMode = repeat.mode;
    candidate.repeatCount = effRepeat;
    candidate.singleDurationNs = maxEndNs;
    candidate.totalDurationNs = totalDurationNs;

    if (!candidate.segments.Reserve(stagedSegments.Size()) || !candidate.events.Reserve(stagedEvents.Size())) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to allocate sealed plan arrays"));
    }

    for (size_t i = 0; i < stagedSegments.Size(); ++i) {
        const detail::StagedTimelineSegment& src = stagedSegments[i];
        CompiledSegment dst{};
        dst.binding = src.spec.binding;
        dst.kind = src.spec.kind;
        dst.fromValue = src.spec.fromValue;
        dst.toValue = src.spec.toValue;
        dst.deltaValue = src.spec.deltaValue;
        dst.control1 = src.spec.control1;
        dst.control2 = src.spec.control2;
        dst.jumpHeight = src.spec.jumpHeight;
        dst.punchFrequency = src.spec.punchFrequency;
        dst.shakeVibrato = src.spec.shakeVibrato;
        dst.shakeSeed = src.spec.shakeSeed;
        dst.startNs = src.startNs;
        dst.endNs = src.endNs;
        dst.ease = src.spec.ease;
        dst.customCurve = src.spec.customCurve;
        dst.cubicBezierEase = src.spec.cubicBezierEase;
        dst.declarationOrder = src.declarationOrder;
        dst.reverseTime = src.reverseTime;
        (void)candidate.segments.TryPushBack(dst);
    }

    InsertionSortSpan(candidate.segments.AsSpan(), SegmentLess);

    // Reject intra-root overlapping channel writes (atomic rollback: outPlan is untouched).
    const size_t segCount = candidate.segments.Size();
    for (size_t i = 0; i < segCount; ++i) {
        for (size_t j = i + 1; j < segCount; ++j) {
            if (ShareAnyChannel(candidate.segments[i].binding, candidate.segments[j].binding)) {
                if (IntervalsOverlap(candidate.segments[i].startNs, candidate.segments[i].endNs,
                                     candidate.segments[j].startNs, candidate.segments[j].endNs)) {
                    return MakeTweenError(ErrorCode::AlreadyExists,
                                          StringView("intra-root overlapping channel write rejected"),
                                          static_cast<uint32_t>(j));
                }
            }
        }
    }

    if (segCount > 0) {
        if (!candidate.tracks.Reserve(segCount)) {
            return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve plan tracks"));
        }
        size_t idx = 0;
        while (idx < segCount) {
            const uint32_t trackIndex = static_cast<uint32_t>(candidate.tracks.Size());
            const uint32_t startOffset = static_cast<uint32_t>(idx);
            const PropertyBindingKey trackBinding = candidate.segments[idx].binding;
            size_t endIdx = idx;
            while (endIdx < segCount && SameTrackKey(candidate.segments[endIdx].binding, trackBinding)) {
                CompiledSegment& seg = candidate.segments[endIdx];
                seg.trackIndex = trackIndex;
                if (endIdx == idx) {
                    seg.prevOnTrackIndex = kInvalidIndex;
                    seg.startsFromCaptured = (seg.kind == SegmentKind::To || seg.kind == SegmentKind::By ||
                                              seg.kind == SegmentKind::Punch || seg.kind == SegmentKind::Shake);
                } else {
                    seg.prevOnTrackIndex = static_cast<uint32_t>(endIdx - 1);
                    seg.startsFromCaptured = false;
                }
                ++endIdx;
            }
            CompiledTrack track{};
            track.binding = trackBinding;
            track.segmentOffset = startOffset;
            track.segmentCount = static_cast<uint32_t>(endIdx - idx);
            (void)candidate.tracks.TryPushBack(track);
            idx = endIdx;
        }
    }

    for (size_t i = 0; i < stagedEvents.Size(); ++i) {
        const detail::StagedTimelineEvent& src = stagedEvents[i];
        CompiledEvent dst{};
        dst.timeNs = src.timeNs;
        dst.callbackTag = src.callbackTag;
        dst.declarationOrder = src.declarationOrder;
        dst.segmentIndex = src.segmentIndex;
        dst.kind = src.kind;
        (void)candidate.events.TryPushBack(dst);
    }
    InsertionSortSpan(candidate.events.AsSpan(), EventLess);

    candidate.sealed = true;
    outPlan = std::move(candidate);
    return Result<void>::Success();
}

} // namespace

// ============================================================================
// TweenGroup
// ============================================================================

TweenGroup::TweenGroup(AllocatorContext allocator, TimeDomain domain, PlanLimits limits) noexcept
    : m_allocator(allocator),
      m_domain(domain),
      m_limits(limits),
      m_segments(allocator),
      m_events(allocator),
      m_sealedPlan(allocator) {}

Result<void> TweenGroup::Reserve(uint32_t segmentCapacity, uint32_t eventCapacity) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot reserve sealed TweenGroup"));
    }
    if (segmentCapacity > m_limits.maxSegments || eventCapacity > m_limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenGroup reserve exceeds PlanLimits"));
    }
    if (!m_segments.Reserve(segmentCapacity) || !m_events.Reserve(eventCapacity)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve TweenGroup storage"));
    }
    return Result<void>::Success();
}

Result<void> TweenGroup::JoinAt(TimeNs localOffsetNs, const TweenSegmentSpec& spec) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenGroup"));
    }
    if (!ValidateLimits(m_limits)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid PlanLimits"));
    }
    if (localOffsetNs < 0 || !ValidateSpecForSequence(spec)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid segment spec in TweenGroup"));
    }
    TimeNs startNs = 0;
    TimeNs endNs = 0;
    if (!CheckedAdd(localOffsetNs, spec.delayNs, startNs) || startNs > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("group segment start time overflow"));
    }
    if (!CheckedAdd(startNs, spec.durationNs, endNs) || endNs > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("group segment end time overflow"));
    }

    const uint32_t extraEvents = (spec.onStartTag != 0 ? 1u : 0u) + (spec.onCompleteTag != 0 ? 1u : 0u);
    if (m_segments.Size() + 1u > m_limits.maxSegments) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenGroup segment capacity exceeded"));
    }
    if (m_events.Size() + extraEvents > m_limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenGroup event capacity exceeded"));
    }

    // Reserve before mutating anything (atomic rollback on OOM).
    if (!ReserveBounded(m_segments, m_segments.Size() + 1u, m_limits.maxSegments) ||
        (extraEvents > 0 && !ReserveBoundedEvents(m_events, m_events.Size() + extraEvents, m_limits.maxEvents))) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to grow TweenGroup storage"));
    }

    const uint32_t segIndex = static_cast<uint32_t>(m_segments.Size());
    detail::StagedTimelineSegment staged{};
    staged.spec = spec;
    staged.startNs = startNs;
    staged.endNs = endNs;
    staged.declarationOrder = m_nextDeclOrder++;
    staged.reverseTime = false;
    (void)m_segments.TryPushBack(staged);

    if (spec.onStartTag != 0) {
        detail::StagedTimelineEvent ev{};
        ev.timeNs = startNs;
        ev.callbackTag = spec.onStartTag;
        ev.declarationOrder = m_nextDeclOrder++;
        ev.segmentIndex = segIndex;
        ev.kind = NotificationKind::OnStart;
        (void)m_events.TryPushBack(ev);
    }
    if (spec.onCompleteTag != 0) {
        detail::StagedTimelineEvent ev{};
        ev.timeNs = endNs;
        ev.callbackTag = spec.onCompleteTag;
        ev.declarationOrder = m_nextDeclOrder++;
        ev.segmentIndex = segIndex;
        ev.kind = NotificationKind::OnComplete;
        (void)m_events.TryPushBack(ev);
    }
    if (endNs > m_maxEndNs) {
        m_maxEndNs = endNs;
    }
    return Result<void>::Success();
}

Result<void> TweenGroup::Join(const TweenSegmentSpec& spec) noexcept {
    return JoinAt(0, spec);
}

Result<void> TweenGroup::AttachChildAt(TimeNs baseNs, TimeDomain childDomain, const RepeatConfig& childRepeat,
                                       TimeNs childDurationNs, uint32_t childDepth,
                                       Span<const detail::StagedTimelineSegment> childSegments,
                                       Span<const detail::StagedTimelineEvent> childEvents) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenGroup"));
    }
    return ExpandChildIntoTimeline(baseNs, m_domain, m_limits, childDomain, childRepeat, childDurationNs, childDepth,
                                   childSegments, childEvents, m_segments, m_events, m_nextDeclOrder, m_depth,
                                   m_maxEndNs);
}

Result<void> TweenGroup::JoinGroup(const TweenGroup& child) noexcept {
    if (&child == this) {
        return MakeTweenError(ErrorCode::CyclicDependency, StringView("cannot join TweenGroup to itself"));
    }
    return AttachChildAt(0, child.m_domain, child.m_repeat, child.m_maxEndNs, child.m_depth,
                         child.m_segments.AsSpan(), child.m_events.AsSpan());
}

Result<void> TweenGroup::JoinSequence(const TweenSequencePlan& child) noexcept {
    return AttachChildAt(0, child.m_domain, child.m_repeat, child.m_maxEndNs, child.m_depth,
                         child.m_segments.AsSpan(), child.m_events.AsSpan());
}

Result<void> TweenGroup::AppendInterval(TimeNs durationNs) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenGroup"));
    }
    if (!ValidateLimits(m_limits) || durationNs < 0 || durationNs > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid TweenGroup interval duration"));
    }
    TimeNs nextEnd = 0;
    if (!CheckedAdd(m_maxEndNs, durationNs, nextEnd) || nextEnd > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("TweenGroup interval overflows max duration"));
    }
    m_maxEndNs = nextEnd;
    return Result<void>::Success();
}

Result<void> TweenGroup::At(TimeNs atNs, uint64_t callbackTag) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenGroup"));
    }
    if (!ValidateLimits(m_limits) || atNs < 0 || atNs > m_limits.maxSingleDurationNs || callbackTag == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid TweenGroup marker time or tag"));
    }
    if (m_events.Size() + 1u > m_limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenGroup event capacity exceeded"));
    }
    if (!ReserveBoundedEvents(m_events, m_events.Size() + 1u, m_limits.maxEvents)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to grow TweenGroup events"));
    }
    detail::StagedTimelineEvent ev{};
    ev.timeNs = atNs;
    ev.callbackTag = callbackTag;
    ev.declarationOrder = m_nextDeclOrder++;
    ev.segmentIndex = kInvalidIndex;
    ev.kind = NotificationKind::OnMarker;
    (void)m_events.TryPushBack(ev);
    if (atNs > m_maxEndNs) {
        m_maxEndNs = atNs;
    }
    return Result<void>::Success();
}

Result<void> TweenGroup::SetRepeat(const RepeatConfig& repeat) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenGroup"));
    }
    if (!repeat.IsValid()) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid RepeatConfig for TweenGroup"));
    }
    m_repeat = repeat;
    return Result<void>::Success();
}

Result<void> TweenGroup::Seal() noexcept {
    if (m_sealed) {
        return Result<void>::Success();
    }
    TweenPlan candidate(m_allocator);
    const Result<void> rc = Seal(candidate);
    if (!rc.IsOk()) {
        return rc;
    }
    m_sealedPlan = std::move(candidate);
    m_sealed = true;
    return Result<void>::Success();
}

Result<void> TweenGroup::Seal(TweenPlan& outPlan) const noexcept {
    return SealTimelineToPlan(m_allocator, m_domain, m_repeat, m_limits, m_maxEndNs, m_depth,
                              m_segments.AsSpan(), m_events.AsSpan(), outPlan);
}

void TweenGroup::Clear() noexcept {
    m_segments.Clear();
    m_events.Clear();
    m_sealedPlan = TweenPlan(m_allocator);
    m_repeat = RepeatConfig::Once();
    m_maxEndNs = 0;
    m_nextDeclOrder = 0;
    m_depth = 0;
    m_sealed = false;
}

// ============================================================================
// TweenSequencePlan
// ============================================================================

TweenSequencePlan::TweenSequencePlan(AllocatorContext allocator, TimeDomain domain, PlanLimits limits) noexcept
    : m_allocator(allocator),
      m_domain(domain),
      m_limits(limits),
      m_segments(allocator),
      m_events(allocator),
      m_sealedPlan(allocator) {}

TweenSequencePlan::TweenSequencePlan(AllocatorContext allocator, TimeDomain domain, RepeatConfig repeat,
                                     PlanLimits limits) noexcept
    : m_allocator(allocator),
      m_domain(domain),
      m_limits(limits),
      m_repeat(repeat),
      m_segments(allocator),
      m_events(allocator),
      m_sealedPlan(allocator) {}

Result<void> TweenSequencePlan::Reserve(uint32_t segmentCapacity, uint32_t eventCapacity) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot reserve sealed TweenSequencePlan"));
    }
    if (segmentCapacity > m_limits.maxSegments || eventCapacity > m_limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenSequencePlan reserve exceeds PlanLimits"));
    }
    if (!m_segments.Reserve(segmentCapacity) || !m_events.Reserve(eventCapacity)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve TweenSequencePlan storage"));
    }
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::AddSegmentAt(TimeNs enqueueNs, const TweenSegmentSpec& spec,
                                             bool updateLastEnqueue) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenSequencePlan"));
    }
    if (!ValidateLimits(m_limits)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid PlanLimits"));
    }
    if (enqueueNs < 0 || !ValidateSpecForSequence(spec)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid segment spec in TweenSequencePlan"));
    }
    TimeNs startNs = 0;
    TimeNs endNs = 0;
    if (!CheckedAdd(enqueueNs, spec.delayNs, startNs) || startNs > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("sequence segment start time overflow"));
    }
    if (!CheckedAdd(startNs, spec.durationNs, endNs) || endNs > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("sequence segment end time overflow"));
    }

    const uint32_t extraEvents = (spec.onStartTag != 0 ? 1u : 0u) + (spec.onCompleteTag != 0 ? 1u : 0u);
    if (m_segments.Size() + 1u > m_limits.maxSegments) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenSequencePlan segment capacity exceeded"));
    }
    if (m_events.Size() + extraEvents > m_limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenSequencePlan event capacity exceeded"));
    }

    if (!ReserveBounded(m_segments, m_segments.Size() + 1u, m_limits.maxSegments) ||
        (extraEvents > 0 && !ReserveBoundedEvents(m_events, m_events.Size() + extraEvents, m_limits.maxEvents))) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to grow TweenSequencePlan storage"));
    }

    const uint32_t segIndex = static_cast<uint32_t>(m_segments.Size());
    detail::StagedTimelineSegment staged{};
    staged.spec = spec;
    staged.startNs = startNs;
    staged.endNs = endNs;
    staged.declarationOrder = m_nextDeclOrder++;
    staged.reverseTime = false;
    (void)m_segments.TryPushBack(staged);

    if (spec.onStartTag != 0) {
        detail::StagedTimelineEvent ev{};
        ev.timeNs = startNs;
        ev.callbackTag = spec.onStartTag;
        ev.declarationOrder = m_nextDeclOrder++;
        ev.segmentIndex = segIndex;
        ev.kind = NotificationKind::OnStart;
        (void)m_events.TryPushBack(ev);
    }
    if (spec.onCompleteTag != 0) {
        detail::StagedTimelineEvent ev{};
        ev.timeNs = endNs;
        ev.callbackTag = spec.onCompleteTag;
        ev.declarationOrder = m_nextDeclOrder++;
        ev.segmentIndex = segIndex;
        ev.kind = NotificationKind::OnComplete;
        (void)m_events.TryPushBack(ev);
    }

    if (updateLastEnqueue) {
        m_lastEnqueueNs = enqueueNs;
    }
    if (endNs > m_maxEndNs) {
        m_maxEndNs = endNs;
    }
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::AttachChildAt(TimeNs baseNs, TimeDomain childDomain, const RepeatConfig& childRepeat,
                                              TimeNs childDurationNs, uint32_t childDepth,
                                              Span<const detail::StagedTimelineSegment> childSegments,
                                              Span<const detail::StagedTimelineEvent> childEvents,
                                              bool updateLastEnqueue) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenSequencePlan"));
    }
    const Result<void> rc = ExpandChildIntoTimeline(baseNs, m_domain, m_limits, childDomain, childRepeat,
                                                    childDurationNs, childDepth, childSegments, childEvents,
                                                    m_segments, m_events, m_nextDeclOrder, m_depth, m_maxEndNs);
    if (!rc.IsOk()) {
        return rc;
    }
    if (updateLastEnqueue) {
        m_lastEnqueueNs = baseNs;
    }
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::Append(const TweenSegmentSpec& spec) noexcept {
    return AddSegmentAt(m_maxEndNs, spec, true);
}

Result<void> TweenSequencePlan::Append(const TweenGroup& group) noexcept {
    return AttachChildAt(m_maxEndNs, group.m_domain, group.m_repeat, group.m_maxEndNs, group.m_depth,
                         group.m_segments.AsSpan(), group.m_events.AsSpan(), true);
}

Result<void> TweenSequencePlan::Append(const TweenSequencePlan& subseq) noexcept {
    if (&subseq == this) {
        return MakeTweenError(ErrorCode::CyclicDependency, StringView("cannot append TweenSequencePlan to itself"));
    }
    return AttachChildAt(m_maxEndNs, subseq.m_domain, subseq.m_repeat, subseq.m_maxEndNs, subseq.m_depth,
                         subseq.m_segments.AsSpan(), subseq.m_events.AsSpan(), true);
}

Result<void> TweenSequencePlan::Join(const TweenSegmentSpec& spec) noexcept {
    return AddSegmentAt(m_lastEnqueueNs, spec, false);
}

Result<void> TweenSequencePlan::Join(const TweenGroup& group) noexcept {
    return AttachChildAt(m_lastEnqueueNs, group.m_domain, group.m_repeat, group.m_maxEndNs, group.m_depth,
                         group.m_segments.AsSpan(), group.m_events.AsSpan(), false);
}

Result<void> TweenSequencePlan::Join(const TweenSequencePlan& subseq) noexcept {
    if (&subseq == this) {
        return MakeTweenError(ErrorCode::CyclicDependency, StringView("cannot join TweenSequencePlan to itself"));
    }
    return AttachChildAt(m_lastEnqueueNs, subseq.m_domain, subseq.m_repeat, subseq.m_maxEndNs, subseq.m_depth,
                         subseq.m_segments.AsSpan(), subseq.m_events.AsSpan(), false);
}

Result<void> TweenSequencePlan::AppendInterval(TimeNs durationNs) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenSequencePlan"));
    }
    if (!ValidateLimits(m_limits) || durationNs < 0 || durationNs > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("negative or out-of-range interval"));
    }
    TimeNs nextEnd = 0;
    if (!CheckedAdd(m_maxEndNs, durationNs, nextEnd) || nextEnd > m_limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("interval overflows sequence duration"));
    }
    m_lastEnqueueNs = m_maxEndNs;
    m_maxEndNs = nextEnd;
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::Insert(TimeNs insertAtNs, const TweenSegmentSpec& spec) noexcept {
    return AddSegmentAt(insertAtNs, spec, true);
}

Result<void> TweenSequencePlan::Insert(TimeNs insertAtNs, const TweenGroup& group) noexcept {
    return AttachChildAt(insertAtNs, group.m_domain, group.m_repeat, group.m_maxEndNs, group.m_depth,
                         group.m_segments.AsSpan(), group.m_events.AsSpan(), true);
}

Result<void> TweenSequencePlan::Insert(TimeNs insertAtNs, const TweenSequencePlan& subseq) noexcept {
    if (&subseq == this) {
        return MakeTweenError(ErrorCode::CyclicDependency, StringView("cannot insert TweenSequencePlan into itself"));
    }
    return AttachChildAt(insertAtNs, subseq.m_domain, subseq.m_repeat, subseq.m_maxEndNs, subseq.m_depth,
                         subseq.m_segments.AsSpan(), subseq.m_events.AsSpan(), true);
}

Result<void> TweenSequencePlan::AppendCallback(uint64_t callbackTag) noexcept {
    return At(m_maxEndNs, callbackTag);
}

Result<void> TweenSequencePlan::At(TimeNs atNs, uint64_t callbackTag) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenSequencePlan"));
    }
    if (!ValidateLimits(m_limits) || atNs < 0 || atNs > m_limits.maxSingleDurationNs || callbackTag == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid sequence marker time or callback tag"));
    }
    if (m_events.Size() + 1u > m_limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("TweenSequencePlan event capacity exceeded"));
    }
    if (!ReserveBoundedEvents(m_events, m_events.Size() + 1u, m_limits.maxEvents)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to grow TweenSequencePlan events"));
    }
    detail::StagedTimelineEvent ev{};
    ev.timeNs = atNs;
    ev.callbackTag = callbackTag;
    ev.declarationOrder = m_nextDeclOrder++;
    ev.segmentIndex = kInvalidIndex;
    ev.kind = NotificationKind::OnMarker;
    (void)m_events.TryPushBack(ev);
    if (atNs > m_maxEndNs) {
        m_maxEndNs = atNs;
    }
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::SetRepeat(const RepeatConfig& repeat) noexcept {
    if (m_sealed) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot mutate sealed TweenSequencePlan"));
    }
    if (!repeat.IsValid()) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid RepeatConfig for TweenSequencePlan"));
    }
    m_repeat = repeat;
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::Seal() noexcept {
    if (m_sealed) {
        return Result<void>::Success();
    }
    TweenPlan candidate(m_allocator);
    const Result<void> rc = Seal(candidate);
    if (!rc.IsOk()) {
        return rc;
    }
    m_sealedPlan = std::move(candidate);
    m_sealed = true;
    return Result<void>::Success();
}

Result<void> TweenSequencePlan::Seal(TweenPlan& outPlan) const noexcept {
    return SealTimelineToPlan(m_allocator, m_domain, m_repeat, m_limits, m_maxEndNs, m_depth,
                              m_segments.AsSpan(), m_events.AsSpan(), outPlan);
}

void TweenSequencePlan::Clear() noexcept {
    m_segments.Clear();
    m_events.Clear();
    m_sealedPlan = TweenPlan(m_allocator);
    m_repeat = RepeatConfig::Once();
    m_maxEndNs = 0;
    m_lastEnqueueNs = 0;
    m_nextDeclOrder = 0;
    m_depth = 0;
    m_sealed = false;
}

} // namespace nova::tween
