#include "tween_plan.hpp"

namespace nova::tween {

namespace {

[[nodiscard]] bool ValidateSegmentSpec(const TweenSegmentSpec& spec) noexcept {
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
            if (!spec.fromValue.IsFiniteMask(mask) || !spec.toValue.IsFiniteMask(mask)) {
                return false;
            }
            break;
        case SegmentKind::To:
            if (!spec.toValue.IsFiniteMask(mask)) {
                return false;
            }
            break;
        case SegmentKind::By:
            if (!spec.deltaValue.IsFiniteMask(mask)) {
                return false;
            }
            break;
        case SegmentKind::QuadraticBezier:
            if (spec.binding.valueType != PropertyValueType::Vec2 || !spec.fromValue.IsFiniteMask(0x3u) ||
                !spec.toValue.IsFiniteMask(0x3u) || !spec.control1.IsFinite()) {
                return false;
            }
            break;
        case SegmentKind::CubicBezier:
            if (spec.binding.valueType != PropertyValueType::Vec2 || !spec.fromValue.IsFiniteMask(0x3u) ||
                !spec.toValue.IsFiniteMask(0x3u) || !spec.control1.IsFinite() || !spec.control2.IsFinite()) {
                return false;
            }
            break;
        case SegmentKind::Jump:
            if (spec.binding.valueType != PropertyValueType::Vec2 || !spec.fromValue.IsFiniteMask(0x3u) ||
                !spec.toValue.IsFiniteMask(0x3u) || !IsFiniteFloat(spec.jumpHeight)) {
                return false;
            }
            break;
        case SegmentKind::Punch:
            if (!spec.deltaValue.IsFiniteMask(mask) || !IsFiniteFloat(spec.punchFrequency) ||
                spec.punchFrequency < 0.0f) {
                return false;
            }
            break;
        case SegmentKind::Shake:
            if (!spec.deltaValue.IsFiniteMask(mask)) {
                return false;
            }
            break;
    }
    return true;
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

// Half-open [start, end) overlap check; zero-duration [t, t] occupies a single point.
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

} // namespace

TweenPlanBuilder::TweenPlanBuilder(AllocatorContext allocator, TimeDomain domain, LoopMode loopMode,
                                   uint32_t repeatCount) noexcept
    : m_allocator(allocator),
      m_domain(domain),
      m_loopMode(loopMode),
      m_repeatCount(repeatCount),
      m_segments(allocator),
      m_events(allocator) {}

Result<void> TweenPlanBuilder::Reserve(uint32_t segmentCapacity, uint32_t eventCapacity) noexcept {
    if (!m_segments.Reserve(segmentCapacity) || !m_events.Reserve(eventCapacity)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve TweenPlanBuilder storage"));
    }
    return Result<void>::Success();
}

Result<void> TweenPlanBuilder::AddSegmentAt(TimeNs enqueueNs, const TweenSegmentSpec& spec,
                                            bool updateLastEnqueue) noexcept {
    if (m_attachedToParent) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("builder already attached to parent"));
    }
    if (enqueueNs < 0 || !ValidateSegmentSpec(spec)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid tween segment specification"));
    }
    TimeNs startNs = 0;
    TimeNs endNs = 0;
    if (!CheckedAdd(enqueueNs, spec.delayNs, startNs) || startNs > kMaxDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("segment start time overflow"));
    }
    if (!CheckedAdd(startNs, spec.durationNs, endNs) || endNs > kMaxDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("segment end time overflow"));
    }

    const uint32_t extraEvents = (spec.onStartTag != 0 ? 1u : 0u) + (spec.onCompleteTag != 0 ? 1u : 0u);
    if (m_segments.Size() >= m_segments.Capacity()) {
        const size_t nextCap = m_segments.Capacity() == 0 ? 8 : m_segments.Capacity() * 2;
        if (!m_segments.Reserve(nextCap)) {
            return MakeTweenError(ErrorCode::OutOfMemory, StringView("cannot grow builder segments"));
        }
    }
    if (extraEvents > 0 && m_events.Size() + extraEvents > m_events.Capacity()) {
        const size_t minCap = m_events.Size() + extraEvents;
        const size_t nextCap = m_events.Capacity() * 2 > minCap ? m_events.Capacity() * 2 : minCap + 4;
        if (!m_events.Reserve(nextCap)) {
            return MakeTweenError(ErrorCode::OutOfMemory, StringView("cannot grow builder events"));
        }
    }

    const uint32_t segDeclOrder = m_nextDeclOrder++;
    const uint32_t segIndex = static_cast<uint32_t>(m_segments.Size());
    StagedSegment staged{};
    staged.spec = spec;
    staged.enqueueNs = enqueueNs;
    staged.declarationOrder = segDeclOrder;
    if (!m_segments.TryPushBack(staged)) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("segment push failed"));
    }

    if (spec.onStartTag != 0) {
        StagedEvent ev{};
        ev.timeNs = startNs;
        ev.callbackTag = spec.onStartTag;
        ev.declarationOrder = m_nextDeclOrder++;
        ev.segmentIndex = segIndex;
        ev.kind = NotificationKind::OnStart;
        (void)m_events.TryPushBack(ev);
    }
    if (spec.onCompleteTag != 0) {
        StagedEvent ev{};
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

Result<void> TweenPlanBuilder::Append(const TweenSegmentSpec& spec) noexcept {
    return AddSegmentAt(m_maxEndNs, spec, true);
}

Result<void> TweenPlanBuilder::Join(const TweenSegmentSpec& spec) noexcept {
    return AddSegmentAt(m_lastEnqueueNs, spec, false);
}

Result<void> TweenPlanBuilder::Insert(TimeNs insertAtNs, const TweenSegmentSpec& spec) noexcept {
    return AddSegmentAt(insertAtNs, spec, true);
}

Result<void> TweenPlanBuilder::Delay(TimeNs delayNs) noexcept {
    if (m_attachedToParent) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("builder already attached to parent"));
    }
    if (delayNs < 0 || delayNs > kMaxDurationNs) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("negative or out-of-range delay"));
    }
    TimeNs nextEnd = 0;
    if (!CheckedAdd(m_maxEndNs, delayNs, nextEnd) || nextEnd > kMaxDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("delay overflows timeline duration"));
    }
    m_lastEnqueueNs = m_maxEndNs;
    m_maxEndNs = nextEnd;
    return Result<void>::Success();
}

Result<void> TweenPlanBuilder::At(TimeNs atNs, uint64_t callbackTag) noexcept {
    if (m_attachedToParent) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("builder already attached to parent"));
    }
    if (atNs < 0 || atNs > kMaxDurationNs || callbackTag == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid At marker time or callback tag"));
    }
    if (m_events.Size() >= m_events.Capacity()) {
        const size_t nextCap = m_events.Capacity() == 0 ? 8 : m_events.Capacity() * 2;
        if (!m_events.Reserve(nextCap)) {
            return MakeTweenError(ErrorCode::OutOfMemory, StringView("cannot grow builder events"));
        }
    }
    StagedEvent ev{};
    ev.timeNs = atNs;
    ev.callbackTag = callbackTag;
    ev.declarationOrder = m_nextDeclOrder++;
    ev.segmentIndex = kInvalidIndex;
    ev.kind = NotificationKind::OnMarker;
    if (!m_events.TryPushBack(ev)) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("event push failed"));
    }
    // At does NOT alter m_lastEnqueueNs, but counts toward total duration.
    if (atNs > m_maxEndNs) {
        m_maxEndNs = atNs;
    }
    return Result<void>::Success();
}

Result<void> TweenPlanBuilder::AttachSubsequenceAt(TimeNs baseNs, TweenPlanBuilder& child, const PlanLimits& limits,
                                                   bool updateLastEnqueue) noexcept {
    if (m_attachedToParent) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("parent builder already attached"));
    }
    if (&child == this) {
        return MakeTweenError(ErrorCode::CyclicDependency, StringView("cannot attach builder to itself"));
    }
    if (child.m_attachedToParent) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("subsequence already attached elsewhere"));
    }
    if (child.m_domain != m_domain) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("subsequence domain mismatch"));
    }
    if (child.m_repeatCount == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("infinite child subsequence is forbidden"));
    }
    if (baseNs < 0 || baseNs > limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid subsequence base time"));
    }
    const uint32_t nextDepth = child.m_depth + 1u;
    if (nextDepth > limits.maxSubsequenceDepth) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("subsequence nesting depth exceeded"));
    }
    if (child.m_maxEndNs == 0 && child.m_repeatCount > 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("zero-duration repeating subsequence rejected"));
    }

    // Preflight total expanded counts & duration BEFORE expanding anything.
    const uint64_t expandedSegs = static_cast<uint64_t>(child.m_segments.Size()) * child.m_repeatCount;
    const uint64_t expandedEvs = static_cast<uint64_t>(child.m_events.Size()) * child.m_repeatCount;
    if (expandedSegs > limits.maxSegments || m_segments.Size() + expandedSegs > limits.maxSegments) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("expanded subsequence exceeds maxSegments"));
    }
    if (expandedEvs > limits.maxEvents || m_events.Size() + expandedEvs > limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("expanded subsequence exceeds maxEvents"));
    }

    TimeNs childTotalSpan = 0;
    if (!CheckedMul(child.m_maxEndNs, static_cast<int64_t>(child.m_repeatCount), childTotalSpan)) {
        return MakeTweenError(ErrorCode::Overflow, StringView("child subsequence duration overflow"));
    }
    TimeNs combinedEnd = 0;
    if (!CheckedAdd(baseNs, childTotalSpan, combinedEnd) || combinedEnd > limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("subsequence end exceeds max duration"));
    }

    if (!m_segments.Reserve(m_segments.Size() + static_cast<size_t>(expandedSegs)) ||
        !m_events.Reserve(m_events.Size() + static_cast<size_t>(expandedEvs))) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve for subsequence expansion"));
    }

    for (uint32_t lap = 0; lap < child.m_repeatCount; ++lap) {
        const TimeNs lapOffset = baseNs + static_cast<int64_t>(lap) * child.m_maxEndNs;
        for (size_t i = 0; i < child.m_segments.Size(); ++i) {
            StagedSegment copy = child.m_segments[i];
            copy.enqueueNs += lapOffset;
            copy.declarationOrder = m_nextDeclOrder++;
            (void)m_segments.TryPushBack(copy);
        }
        for (size_t i = 0; i < child.m_events.Size(); ++i) {
            StagedEvent copy = child.m_events[i];
            copy.timeNs += lapOffset;
            copy.declarationOrder = m_nextDeclOrder++;
            (void)m_events.TryPushBack(copy);
        }
    }

    child.m_attachedToParent = true;
    if (nextDepth > m_depth) {
        m_depth = nextDepth;
    }
    if (updateLastEnqueue) {
        m_lastEnqueueNs = baseNs;
    }
    if (combinedEnd > m_maxEndNs) {
        m_maxEndNs = combinedEnd;
    }
    return Result<void>::Success();
}

Result<void> TweenPlanBuilder::AppendSubsequence(TweenPlanBuilder& child, const PlanLimits& limits) noexcept {
    return AttachSubsequenceAt(m_maxEndNs, child, limits, true);
}

Result<void> TweenPlanBuilder::JoinSubsequence(TweenPlanBuilder& child, const PlanLimits& limits) noexcept {
    return AttachSubsequenceAt(m_lastEnqueueNs, child, limits, false);
}

Result<void> TweenPlanBuilder::InsertSubsequence(TimeNs insertAtNs, TweenPlanBuilder& child,
                                                 const PlanLimits& limits) noexcept {
    return AttachSubsequenceAt(insertAtNs, child, limits, true);
}

Result<void> TweenPlanBuilder::Seal(const PlanLimits& limits, TweenPlan& outPlan) const noexcept {
    if (m_segments.Size() > limits.maxSegments) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("plan exceeds maxSegments"));
    }
    if (m_events.Size() > limits.maxEvents) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("plan exceeds maxEvents"));
    }
    if (m_depth > limits.maxSubsequenceDepth) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("plan exceeds maxSubsequenceDepth"));
    }
    if (m_maxEndNs < 0 || m_maxEndNs > limits.maxSingleDurationNs) {
        return MakeTweenError(ErrorCode::Overflow, StringView("plan duration out of range"));
    }

    // Zero-duration repeat (including infinite) is forbidden.
    if (m_maxEndNs == 0 && m_repeatCount != 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("zero-duration tween cannot repeat"));
    }
    // LoopMode::Once must have repeatCount == 1.
    if (m_loopMode == LoopMode::Once && m_repeatCount != 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("LoopMode::Once requires repeatCount == 1"));
    }
    // Yoyo and Incremental are single-segment only.
    if ((m_loopMode == LoopMode::Yoyo || m_loopMode == LoopMode::Incremental) && m_segments.Size() != 1u) {
        return MakeTweenError(ErrorCode::InvalidArgument,
                              StringView("Yoyo and Incremental modes require exactly one segment"));
    }
    // Incremental forbids infinite repeat, ColorLinear, and Clamped01 properties.
    if (m_loopMode == LoopMode::Incremental) {
        if (m_repeatCount == 0u) {
            return MakeTweenError(ErrorCode::InvalidArgument, StringView("Incremental mode cannot be infinite"));
        }
        const PropertyBindingKey& b = m_segments[0].spec.binding;
        if (b.valueType == PropertyValueType::ColorLinear ||
            (b.flags & ToFlagBits(PropertyFlags::Clamped01)) != 0u) {
            return MakeTweenError(ErrorCode::InvalidArgument,
                                  StringView("Incremental mode forbidden for color or clamped properties"));
        }
    }

    TimeNs totalDurationNs = 0;
    if (m_repeatCount > 0u) {
        if (!CheckedMul(m_maxEndNs, static_cast<int64_t>(m_repeatCount), totalDurationNs)) {
            return MakeTweenError(ErrorCode::Overflow, StringView("total loop duration overflow"));
        }
    }

    TweenPlan candidate(m_allocator);
    candidate.domain = m_domain;
    candidate.loopMode = m_loopMode;
    candidate.repeatCount = m_repeatCount;
    candidate.singleDurationNs = m_maxEndNs;
    candidate.totalDurationNs = totalDurationNs;

    if (!candidate.segments.Reserve(m_segments.Size()) || !candidate.events.Reserve(m_events.Size())) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to allocate sealed plan arrays"));
    }

    for (size_t i = 0; i < m_segments.Size(); ++i) {
        const StagedSegment& src = m_segments[i];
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
        dst.startNs = src.enqueueNs + src.spec.delayNs;
        dst.endNs = dst.startNs + src.spec.durationNs;
        dst.ease = src.spec.ease;
        dst.customCurve = src.spec.customCurve;
        dst.cubicBezierEase = src.spec.cubicBezierEase;
        dst.declarationOrder = src.declarationOrder;
        dst.reverseTime = false;
        (void)candidate.segments.TryPushBack(dst);
    }

    // Sort segments by (trackKey, startNs, endNs, declarationOrder).
    InsertionSortSpan(candidate.segments.AsSpan(), SegmentLess);

    // Check intra-root channel overlaps across ALL segments sharing any channel bit.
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

    // Build contiguous per-track ranges and link continuation segments.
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

    // Copy and sort events deterministically.
    for (size_t i = 0; i < m_events.Size(); ++i) {
        const StagedEvent& src = m_events[i];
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

} // namespace nova::tween
