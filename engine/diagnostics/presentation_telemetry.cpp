#include "presentation_telemetry.hpp"

#include <math.h>
#include <string.h>

namespace nova::diag {
namespace {

void CopyBoundedName(char (&dst)[32], StringView src) noexcept {
    memset(dst, 0, sizeof(dst));
    const size_t n = src.Size() < (sizeof(dst) - 1u) ? src.Size() : (sizeof(dst) - 1u);
    if (n > 0u && src.Data() != nullptr) {
        memcpy(dst, src.Data(), n);
    }
    dst[n] = '\0';
}

[[nodiscard]] bool IsValidMetricDuration(const MetricValue& metric) noexcept {
    if (!metric.IsAvailable()) {
        return false;
    }
    return isfinite(metric.value) != 0 && metric.value >= 0.0;
}

[[nodiscard]] UnavailableReason StatusToUnavailableReason(GpuSampleStatus status) noexcept {
    switch (status) {
        case GpuSampleStatus::UnsupportedBackend:
        case GpuSampleStatus::InvalidPeriod:
            return UnavailableReason::UnsupportedBackend;
        case GpuSampleStatus::GpuDisjoint:
            return UnavailableReason::GpuDisjoint;
        case GpuSampleStatus::DeviceLost:
            return UnavailableReason::DeviceLost;
        case GpuSampleStatus::Timeout:
        case GpuSampleStatus::StaleDeviceGeneration:
            return UnavailableReason::Dropped;
        case GpuSampleStatus::Available:
            return UnavailableReason::None;
    }
    return UnavailableReason::MissingMetric;
}

} // namespace

// -----------------------------------------------------------------------------
// OverdrawAreaEstimator
// -----------------------------------------------------------------------------

void OverdrawAreaEstimator::Reset() noexcept {
    for (size_t i = 0u; i < kMaxTrackedTargets; ++i) {
        m_targets[i] = TargetOverdrawSummary{};
    }
    m_targetCount = 0u;
    m_totalUnestimableCount = 0u;
}

void OverdrawAreaEstimator::BeginFrame() noexcept {
    for (size_t i = 0u; i < m_targetCount; ++i) {
        m_targets[i].clippedAreaPx = 0.0;
        m_targets[i].quadCount = 0u;
        m_targets[i].culledQuadCount = 0u;
        m_targets[i].unestimableCount = 0u;
    }
    m_totalUnestimableCount = 0u;
}

TargetOverdrawSummary* OverdrawAreaEstimator::FindTargetMutable(uint32_t targetId) noexcept {
    for (size_t i = 0u; i < m_targetCount; ++i) {
        if (m_targets[i].active && m_targets[i].targetId == targetId) {
            return &m_targets[i];
        }
    }
    return nullptr;
}

const TargetOverdrawSummary* OverdrawAreaEstimator::FindTarget(uint32_t targetId) const noexcept {
    for (size_t i = 0u; i < m_targetCount; ++i) {
        if (m_targets[i].active && m_targets[i].targetId == targetId) {
            return &m_targets[i];
        }
    }
    return nullptr;
}

ErrorCode OverdrawAreaEstimator::RegisterTarget(uint32_t targetId, uint32_t widthPx, uint32_t heightPx) noexcept {
    if (widthPx == 0u || heightPx == 0u) {
        return ErrorCode::InvalidArgument;
    }
    TargetOverdrawSummary* existing = FindTargetMutable(targetId);
    if (existing != nullptr) {
        existing->widthPx = widthPx;
        existing->heightPx = heightPx;
        return ErrorCode::Ok;
    }
    if (m_targetCount >= kMaxTrackedTargets) {
        return ErrorCode::OutOfCapacity;
    }
    TargetOverdrawSummary& slot = m_targets[m_targetCount++];
    slot = TargetOverdrawSummary{};
    slot.targetId = targetId;
    slot.widthPx = widthPx;
    slot.heightPx = heightPx;
    slot.active = true;
    return ErrorCode::Ok;
}

ErrorCode OverdrawAreaEstimator::AccumulateQuad(uint32_t targetId, const Rect2& quadBoundsPx) noexcept {
    TargetOverdrawSummary* target = FindTargetMutable(targetId);
    if (target == nullptr) {
        ++m_totalUnestimableCount;
        return ErrorCode::NotFound;
    }
    if (!quadBoundsPx.IsFinite() || quadBoundsPx.size.x < 0.0f || quadBoundsPx.size.y < 0.0f) {
        ++target->unestimableCount;
        ++m_totalUnestimableCount;
        return ErrorCode::InvalidArgument;
    }
    if (quadBoundsPx.size.x == 0.0f || quadBoundsPx.size.y == 0.0f) {
        ++target->culledQuadCount;
        return ErrorCode::Ok;
    }

    const double minX = static_cast<double>(quadBoundsPx.position.x);
    const double minY = static_cast<double>(quadBoundsPx.position.y);
    const double maxX = minX + static_cast<double>(quadBoundsPx.size.x);
    const double maxY = minY + static_cast<double>(quadBoundsPx.size.y);
    const double targetW = static_cast<double>(target->widthPx);
    const double targetH = static_cast<double>(target->heightPx);

    const double clippedMinX = minX > 0.0 ? minX : 0.0;
    const double clippedMinY = minY > 0.0 ? minY : 0.0;
    const double clippedMaxX = maxX < targetW ? maxX : targetW;
    const double clippedMaxY = maxY < targetH ? maxY : targetH;

    if (clippedMaxX <= clippedMinX || clippedMaxY <= clippedMinY) {
        ++target->culledQuadCount;
        return ErrorCode::Ok;
    }

    const double area = (clippedMaxX - clippedMinX) * (clippedMaxY - clippedMinY);
    if (!isfinite(area) || area < 0.0) {
        ++target->unestimableCount;
        ++m_totalUnestimableCount;
        return ErrorCode::Overflow;
    }

    target->clippedAreaPx += area;
    ++target->quadCount;
    return ErrorCode::Ok;
}

void OverdrawAreaEstimator::RecordUnestimable(uint32_t targetId) noexcept {
    TargetOverdrawSummary* target = FindTargetMutable(targetId);
    if (target != nullptr) {
        ++target->unestimableCount;
    }
    ++m_totalUnestimableCount;
}

// -----------------------------------------------------------------------------
// PresentationBatchBreakTracker
// -----------------------------------------------------------------------------

void PresentationBatchBreakTracker::Reset() noexcept {
    m_histogram.Fill(0u);
    for (size_t i = 0u; i < kReasonCount; ++i) {
        m_firstBreakByReason[i] = FirstBreakRecord{};
    }
    m_firstBatchRecord = FirstBreakRecord{};
    m_firstBreak = FirstBreakRecord{};
    m_plannedDrawCalls = 0u;
    m_rhiSubmittedDrawCalls = 0u;
    m_instanceCount = 0u;
    m_vertexCount = 0u;
    m_indexCount = 0u;
    m_uploadBytes = 0u;
    m_cpuCopyBytes = 0u;
    m_timings = PresentationStageTimings{};
}

void PresentationBatchBreakTracker::RecordBatchBreak(uint32_t batchIndex, uint32_t sortedItemIndex,
                                                     PresentationBreakReason primaryReason,
                                                     uint32_t stateDiffMask) noexcept {
    const size_t idx = static_cast<size_t>(primaryReason);
    if (idx >= kReasonCount) {
        return;
    }
    ++m_histogram[idx];

    if (primaryReason == PresentationBreakReason::FirstBatch) {
        if (!m_firstBatchRecord.hasBreak) {
            m_firstBatchRecord.hasBreak = true;
            m_firstBatchRecord.batchIndex = batchIndex;
            m_firstBatchRecord.sortedItemIndex = sortedItemIndex;
            m_firstBatchRecord.primaryReason = primaryReason;
            m_firstBatchRecord.stateDiffMask = stateDiffMask;
        }
        if (!m_firstBreakByReason[idx].hasBreak) {
            m_firstBreakByReason[idx] = m_firstBatchRecord;
        }
        return;
    }

    if (primaryReason == PresentationBreakReason::None) {
        return;
    }

    FirstBreakRecord rec{};
    rec.hasBreak = true;
    rec.batchIndex = batchIndex;
    rec.sortedItemIndex = sortedItemIndex;
    rec.primaryReason = primaryReason;
    rec.stateDiffMask = stateDiffMask;

    if (!m_firstBreak.hasBreak) {
        m_firstBreak = rec;
    }
    if (!m_firstBreakByReason[idx].hasBreak) {
        m_firstBreakByReason[idx] = rec;
    }
}

void PresentationBatchBreakTracker::SetDrawCounts(uint32_t plannedDrawCalls, uint32_t rhiSubmittedDrawCalls) noexcept {
    m_plannedDrawCalls = plannedDrawCalls;
    m_rhiSubmittedDrawCalls = rhiSubmittedDrawCalls;
}

void PresentationBatchBreakTracker::SetGeometryTotals(uint32_t instanceCount, uint32_t vertexCount, uint32_t indexCount,
                                                      uint64_t uploadBytes, uint64_t cpuCopyBytes) noexcept {
    m_instanceCount = instanceCount;
    m_vertexCount = vertexCount;
    m_indexCount = indexCount;
    m_uploadBytes = uploadBytes;
    m_cpuCopyBytes = cpuCopyBytes;
}

MetricValue* PresentationBatchBreakTracker::MutableStageTiming(PresentationStageKind stage) noexcept {
    switch (stage) {
        case PresentationStageKind::Extract:
            return &m_timings.extractMs;
        case PresentationStageKind::Sort:
            return &m_timings.sortMs;
        case PresentationStageKind::Plan:
            return &m_timings.planMs;
        case PresentationStageKind::Fill:
            return &m_timings.fillMs;
        case PresentationStageKind::EncodeUpload:
            return &m_timings.encodeUploadMs;
        case PresentationStageKind::Gpu:
            return &m_timings.gpuMs;
        case PresentationStageKind::PresentInterval:
            return &m_timings.presentIntervalMs;
        case PresentationStageKind::Count:
            return nullptr;
    }
    return nullptr;
}

void PresentationBatchBreakTracker::SetStageTiming(PresentationStageKind stage,
                                                   const MetricValue& durationMs) noexcept {
    MetricValue* slot = MutableStageTiming(stage);
    if (slot == nullptr) {
        return;
    }
    if (!durationMs.IsAvailable()) {
        *slot = MetricValue::Unavailable(
                durationMs.reason == UnavailableReason::None ? UnavailableReason::MissingMetric : durationMs.reason,
                durationMs.sampleCount);
        return;
    }
    if (!IsValidMetricDuration(durationMs)) {
        *slot = MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
        return;
    }
    *slot = durationMs;
}

void PresentationBatchBreakTracker::MarkStageUnavailable(PresentationStageKind stage,
                                                         UnavailableReason reason) noexcept {
    MetricValue* slot = MutableStageTiming(stage);
    if (slot == nullptr) {
        return;
    }
    const UnavailableReason effective = (reason == UnavailableReason::None) ? UnavailableReason::UnsupportedBackend : reason;
    *slot = MetricValue::Unavailable(effective, 0u);
}

uint32_t PresentationBatchBreakTracker::BreakCount(PresentationBreakReason reason) const noexcept {
    const size_t idx = static_cast<size_t>(reason);
    return idx < kReasonCount ? m_histogram[idx] : 0u;
}

uint32_t PresentationBatchBreakTracker::TotalBreaksExcludingFirst() const noexcept {
    uint32_t total = 0u;
    for (size_t i = 0u; i < kReasonCount; ++i) {
        const auto reason = static_cast<PresentationBreakReason>(i);
        if (reason == PresentationBreakReason::None || reason == PresentationBreakReason::FirstBatch) {
            continue;
        }
        total += m_histogram[i];
    }
    return total;
}

FirstBreakRecord PresentationBatchBreakTracker::FirstBreakForReason(PresentationBreakReason reason) const noexcept {
    const size_t idx = static_cast<size_t>(reason);
    return idx < kReasonCount ? m_firstBreakByReason[idx] : FirstBreakRecord{};
}

// -----------------------------------------------------------------------------
// VfxPathTracker
// -----------------------------------------------------------------------------

void VfxPathTracker::Reset() noexcept {
    for (size_t i = 0u; i < kMaxGroups; ++i) {
        m_groups[i] = VfxGroupDiagnostics{};
    }
    m_groupCount = 0u;
    m_rejectionHistogram.Fill(0u);
    m_totalRejectedCandidates = 0u;
}

ErrorCode VfxPathTracker::RecordGroup(const VfxGroupDiagnostics& record) noexcept {
    if (record.dependencyGroupId == 0u) {
        return ErrorCode::InvalidArgument;
    }

    size_t slotIdx = kMaxGroups;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].dependencyGroupId == record.dependencyGroupId) {
            slotIdx = i;
            break;
        }
    }
    if (slotIdx == kMaxGroups) {
        if (m_groupCount >= kMaxGroups) {
            return ErrorCode::OutOfCapacity;
        }
        slotIdx = m_groupCount++;
    }

    VfxGroupDiagnostics normalized = record;
    if (normalized.directDrawCapacity >= normalized.visibleParticles) {
        const uint32_t derivedEmpty = normalized.directDrawCapacity - normalized.visibleParticles;
        if (normalized.emptyDrawInstances == 0u) {
            normalized.emptyDrawInstances = derivedEmpty;
        }
    }

    uint32_t effectiveMask = normalized.rejectReasonMask;
    if (normalized.primaryRejectReason != VfxRejectReason::None &&
        static_cast<size_t>(normalized.primaryRejectReason) < kRejectReasonCount) {
        effectiveMask |= VfxRejectBit(normalized.primaryRejectReason);
    }
    normalized.rejectReasonMask = effectiveMask;

    for (size_t r = 1u; r < kRejectReasonCount; ++r) {
        const auto reason = static_cast<VfxRejectReason>(r);
        if ((effectiveMask & VfxRejectBit(reason)) != 0u) {
            ++m_rejectionHistogram[r];
        }
    }
    if (normalized.candidateRejected || effectiveMask != 0u) {
        ++m_totalRejectedCandidates;
    }

    m_groups[slotIdx] = normalized;
    return ErrorCode::Ok;
}

const VfxGroupDiagnostics* VfxPathTracker::FindGroup(uint32_t dependencyGroupId) const noexcept {
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].dependencyGroupId == dependencyGroupId) {
            return &m_groups[i];
        }
    }
    return nullptr;
}

uint64_t VfxPathTracker::RejectionCount(VfxRejectReason reason) const noexcept {
    const size_t idx = static_cast<size_t>(reason);
    return idx < kRejectReasonCount ? m_rejectionHistogram[idx] : 0u;
}

uint32_t VfxPathTracker::RequestedGpuGroupCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].requestedMode == VfxExecRequestMode::ForceGpu || IsGpuVfxExecPath(m_groups[i].requestedPath)) {
            ++count;
        }
    }
    return count;
}

uint32_t VfxPathTracker::ActualGpuGroupCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (!m_groups[i].candidateRejected && IsGpuVfxExecPath(m_groups[i].actualPath)) {
            ++count;
        }
    }
    return count;
}

uint32_t VfxPathTracker::ActualCpuGroupCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (!m_groups[i].candidateRejected && m_groups[i].actualPath == VfxExecPath::Cpu) {
            ++count;
        }
    }
    return count;
}

uint32_t VfxPathTracker::FallbackGroupCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].fallbackApplied) {
            ++count;
        }
    }
    return count;
}

bool VfxPathTracker::AreAllActiveGroupsOnGpu() const noexcept {
    uint32_t activeCount = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].candidateRejected) {
            continue;
        }
        ++activeCount;
        if (!IsGpuVfxExecPath(m_groups[i].actualPath)) {
            return false;
        }
    }
    return activeCount > 0u;
}

uint64_t VfxPathTracker::TotalSlotsScanned() const noexcept {
    uint64_t sum = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        sum += m_groups[i].slotsScanned;
    }
    return sum;
}

uint64_t VfxPathTracker::TotalSpawnDropped() const noexcept {
    uint64_t sum = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        sum += m_groups[i].spawnDropped;
    }
    return sum;
}

uint64_t VfxPathTracker::TotalBirthUploadBytes() const noexcept {
    uint64_t sum = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        sum += m_groups[i].birthUploadBytes;
    }
    return sum;
}

uint64_t VfxPathTracker::TotalParamUploadBytes() const noexcept {
    uint64_t sum = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        sum += m_groups[i].paramUploadBytes;
    }
    return sum;
}

uint64_t VfxPathTracker::TotalResidentStateBytes() const noexcept {
    uint64_t sum = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        sum += m_groups[i].residentStateBytes;
    }
    return sum;
}

uint64_t VfxPathTracker::TotalEmptyDrawInstances() const noexcept {
    uint64_t sum = 0u;
    for (size_t i = 0u; i < m_groupCount; ++i) {
        sum += m_groups[i].emptyDrawInstances;
    }
    return sum;
}

// -----------------------------------------------------------------------------
// GenerationGuardedGpuTimer
// -----------------------------------------------------------------------------

void GenerationGuardedGpuTimer::Reset(uint64_t initialDeviceGeneration) noexcept {
    m_currentDeviceGeneration = (initialDeviceGeneration == 0u) ? 1u : initialDeviceGeneration;
    for (size_t i = 0u; i < kMaxPendingQueries; ++i) {
        m_pending[i] = PendingQuery{};
    }
    m_pendingCount = 0u;
    m_droppedQueueFull = 0u;
    m_staleGenerationRejects = 0u;
    m_timeoutCount = 0u;
    m_unsupportedCount = 0u;
    m_disjointCount = 0u;
    m_deviceLostCount = 0u;
    m_completed.Reset();
}

void GenerationGuardedGpuTimer::OnDeviceGenerationChanged(uint64_t newDeviceGeneration, uint64_t atFrameId) noexcept {
    for (size_t i = 0u; i < kMaxPendingQueries; ++i) {
        if (!m_pending[i].active) {
            continue;
        }
        PresentationGpuSample sample{};
        memcpy(sample.passName, m_pending[i].passName, sizeof(sample.passName));
        sample.deviceGeneration = m_pending[i].deviceGeneration;
        sample.queryId = m_pending[i].queryId;
        sample.queueIndex = m_pending[i].queueIndex;
        sample.submissionFrameId = m_pending[i].submissionFrameId;
        sample.readbackFrameId = atFrameId;
        sample.readbackLatencyFrames = (atFrameId >= m_pending[i].submissionFrameId)
                                               ? (atFrameId - m_pending[i].submissionFrameId)
                                               : 0u;
        sample.status = GpuSampleStatus::DeviceLost;
        sample.durationMs = MetricValue::Unavailable(UnavailableReason::DeviceLost, 0u);
        (void)m_completed.Push(sample);
        ++m_deviceLostCount;
        m_pending[i] = PendingQuery{};
        --m_pendingCount;
    }
    m_currentDeviceGeneration = (newDeviceGeneration == 0u) ? (m_currentDeviceGeneration + 1u) : newDeviceGeneration;
}

ErrorCode GenerationGuardedGpuTimer::SubmitQuery(const GpuTimingSubmission& sub) noexcept {
    if (sub.passName.IsEmpty() || sub.queueIndex >= kMaxQueues || sub.deviceGeneration == 0u) {
        return ErrorCode::InvalidArgument;
    }
    if (sub.deviceGeneration != m_currentDeviceGeneration) {
        ++m_staleGenerationRejects;
        return ErrorCode::StaleLease;
    }
    size_t freeIdx = kMaxPendingQueries;
    for (size_t i = 0u; i < kMaxPendingQueries; ++i) {
        if (m_pending[i].active) {
            if (m_pending[i].queryId == sub.queryId && m_pending[i].deviceGeneration == sub.deviceGeneration) {
                return ErrorCode::AlreadyExists;
            }
        } else if (freeIdx == kMaxPendingQueries) {
            freeIdx = i;
        }
    }
    if (freeIdx == kMaxPendingQueries) {
        ++m_droppedQueueFull;
        return ErrorCode::OutOfCapacity;
    }
    PendingQuery& pq = m_pending[freeIdx];
    CopyBoundedName(pq.passName, sub.passName);
    pq.deviceGeneration = sub.deviceGeneration;
    pq.submissionFrameId = sub.submissionFrameId;
    pq.queryId = sub.queryId;
    pq.queueIndex = sub.queueIndex;
    pq.active = true;
    ++m_pendingCount;
    return ErrorCode::Ok;
}

ErrorCode GenerationGuardedGpuTimer::CompleteReadback(const GpuTimingReadback& rb,
                                                      PresentationGpuSample& outSample) noexcept {
    outSample = PresentationGpuSample{};
    if (rb.deviceGeneration != m_currentDeviceGeneration) {
        ++m_staleGenerationRejects;
        outSample.deviceGeneration = rb.deviceGeneration;
        outSample.queryId = rb.queryId;
        outSample.readbackFrameId = rb.readbackFrameId;
        outSample.status = GpuSampleStatus::StaleDeviceGeneration;
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::Dropped, 0u);
        return ErrorCode::StaleLease;
    }

    size_t foundIdx = kMaxPendingQueries;
    for (size_t i = 0u; i < kMaxPendingQueries; ++i) {
        if (m_pending[i].active && m_pending[i].queryId == rb.queryId &&
            m_pending[i].deviceGeneration == rb.deviceGeneration) {
            foundIdx = i;
            break;
        }
    }
    if (foundIdx == kMaxPendingQueries) {
        return ErrorCode::NotFound;
    }

    const PendingQuery pq = m_pending[foundIdx];
    m_pending[foundIdx] = PendingQuery{};
    --m_pendingCount;

    memcpy(outSample.passName, pq.passName, sizeof(outSample.passName));
    outSample.deviceGeneration = pq.deviceGeneration;
    outSample.queryId = pq.queryId;
    outSample.queueIndex = pq.queueIndex;
    outSample.submissionFrameId = pq.submissionFrameId;
    outSample.readbackFrameId = rb.readbackFrameId;
    outSample.readbackLatencyFrames =
            (rb.readbackFrameId >= pq.submissionFrameId) ? (rb.readbackFrameId - pq.submissionFrameId) : 0u;

    if (!rb.timestampSupported) {
        outSample.status = GpuSampleStatus::UnsupportedBackend;
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0u);
        ++m_unsupportedCount;
    } else if (rb.deviceLost) {
        outSample.status = GpuSampleStatus::DeviceLost;
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::DeviceLost, 0u);
        ++m_deviceLostCount;
    } else if (rb.disjoint) {
        outSample.status = GpuSampleStatus::GpuDisjoint;
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::GpuDisjoint, 0u);
        ++m_disjointCount;
    } else if (!isfinite(rb.timestampPeriodNs) || !(rb.timestampPeriodNs > 0.0) || rb.tickWrapMask == 0u) {
        outSample.status = GpuSampleStatus::InvalidPeriod;
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0u);
        ++m_unsupportedCount;
    } else {
        const uint64_t deltaTicks = (rb.endTicks - rb.startTicks) & rb.tickWrapMask;
        const double durationNs = static_cast<double>(deltaTicks) * rb.timestampPeriodNs;
        const double durationMs = durationNs / 1000000.0;
        if (!isfinite(durationMs) || durationMs < 0.0) {
            outSample.status = GpuSampleStatus::GpuDisjoint;
            outSample.durationMs = MetricValue::Unavailable(UnavailableReason::GpuDisjoint, 0u);
            ++m_disjointCount;
        } else {
            outSample.status = GpuSampleStatus::Available;
            outSample.durationMs = MetricValue::Available(durationMs, 1u);
        }
    }

    (void)m_completed.Push(outSample);
    return ErrorCode::Ok;
}

uint32_t GenerationGuardedGpuTimer::ExpireTimedOut(uint64_t currentSubmissionFrameId,
                                                   uint32_t maxAsyncWaitFrames) noexcept {
    uint32_t expired = 0u;
    for (size_t i = 0u; i < kMaxPendingQueries; ++i) {
        if (!m_pending[i].active) {
            continue;
        }
        if (currentSubmissionFrameId > m_pending[i].submissionFrameId &&
            (currentSubmissionFrameId - m_pending[i].submissionFrameId) > static_cast<uint64_t>(maxAsyncWaitFrames)) {
            PresentationGpuSample sample{};
            memcpy(sample.passName, m_pending[i].passName, sizeof(sample.passName));
            sample.deviceGeneration = m_pending[i].deviceGeneration;
            sample.queryId = m_pending[i].queryId;
            sample.queueIndex = m_pending[i].queueIndex;
            sample.submissionFrameId = m_pending[i].submissionFrameId;
            sample.readbackFrameId = currentSubmissionFrameId;
            sample.readbackLatencyFrames = currentSubmissionFrameId - m_pending[i].submissionFrameId;
            sample.status = GpuSampleStatus::Timeout;
            sample.durationMs = MetricValue::Unavailable(UnavailableReason::Dropped, 0u);
            (void)m_completed.Push(sample);
            ++m_timeoutCount;
            ++expired;
            m_pending[i] = PendingQuery{};
            --m_pendingCount;
        }
    }
    return expired;
}

FrameGpuSummary GenerationGuardedGpuTimer::QueryFrameSummary(uint64_t submissionFrameId) const noexcept {
    FrameGpuSummary summary{};
    summary.deviceGeneration = m_currentDeviceGeneration;
    summary.submissionFrameId = submissionFrameId;

    bool queueHasSample[kMaxQueues]{};
    bool queueInvalid[kMaxQueues]{};
    UnavailableReason queueInvalidReason[kMaxQueues]{};
    double queueSumMs[kMaxQueues]{};
    uint64_t queueCount[kMaxQueues]{};

    const size_t n = m_completed.Size();
    for (size_t i = 0u; i < n; ++i) {
        const PresentationGpuSample* s = m_completed.PeekAt(i);
        if (s == nullptr || s->deviceGeneration != m_currentDeviceGeneration ||
            s->submissionFrameId != submissionFrameId || s->queueIndex >= kMaxQueues) {
            continue;
        }
        ++summary.sampleCount;
        const uint32_t q = s->queueIndex;
        queueHasSample[q] = true;
        if (!s->durationMs.IsAvailable()) {
            queueInvalid[q] = true;
            queueInvalidReason[q] = StatusToUnavailableReason(s->status);
        } else {
            queueSumMs[q] += s->durationMs.value;
            ++queueCount[q];
        }
    }

    uint32_t singleQueueIdx = kMaxQueues;
    for (uint32_t q = 0u; q < kMaxQueues; ++q) {
        if (!queueHasSample[q]) {
            continue;
        }
        ++summary.activeQueueCount;
        singleQueueIdx = q;
        if (queueInvalid[q]) {
            summary.perQueueDurationMs[q] = MetricValue::Unavailable(queueInvalidReason[q], queueCount[q]);
        } else {
            summary.perQueueDurationMs[q] = MetricValue::Available(queueSumMs[q], queueCount[q]);
        }
    }

    if (summary.activeQueueCount == 0u) {
        summary.aggregateDurationMs = MetricValue::Unavailable(UnavailableReason::NoSamples, 0u);
    } else if (summary.activeQueueCount == 1u) {
        summary.aggregateDurationMs = summary.perQueueDurationMs[singleQueueIdx];
    } else {
        // Multi-queue concurrent intervals MUST NOT be summed as GPU frame time.
        summary.overlappingMultiQueue = true;
        summary.aggregateDurationMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, summary.sampleCount);
    }
    return summary;
}

bool GenerationGuardedGpuTimer::FindCompletedSample(uint64_t deviceGeneration, uint64_t submissionFrameId,
                                                    uint32_t queryId, PresentationGpuSample& outSample) const noexcept {
    const size_t n = m_completed.Size();
    for (size_t i = n; i > 0u; --i) {
        const PresentationGpuSample* item = m_completed.PeekAt(i - 1u);
        if (item != nullptr && item->deviceGeneration == deviceGeneration &&
            item->submissionFrameId == submissionFrameId && item->queryId == queryId) {
            outSample = *item;
            return true;
        }
    }
    return false;
}

// -----------------------------------------------------------------------------
// PresentationTelemetryRecorder
// -----------------------------------------------------------------------------

PresentationTelemetryRecorder::PresentationTelemetryRecorder(TelemetryMode mode,
                                                             RingOverflowPolicy overflowPolicy) noexcept
    : m_mode(EffectiveTelemetryMode(mode)), m_ring(overflowPolicy) {}

void PresentationTelemetryRecorder::Reset() noexcept {
    m_ring.Reset();
    m_suppressedByObservationOff = 0u;
    m_rejectedModeViolations = 0u;
}

ErrorCode PresentationTelemetryRecorder::SetMode(TelemetryMode mode) noexcept {
    if (!IsTelemetryModeAllowedInCurrentBuild(mode)) {
        ++m_rejectedModeViolations;
        m_mode = TelemetryMode::Shipping;
        return ErrorCode::UnsupportedPlatform;
    }
    m_mode = mode;
    return ErrorCode::Ok;
}

ErrorCode PresentationTelemetryRecorder::RecordFrame(const PresentationFrameTelemetry& sample) noexcept {
    if (!m_observationEnabled) {
        ++m_suppressedByObservationOff;
        return ErrorCode::Ok;
    }

    PresentationFrameTelemetry sanitized = sample;
    sanitized.mode = m_mode;

    // Enforce strict timing non-zero-filling invariant: invalid available durations become Unavailable.
    if (sanitized.cpuPrepareMs.IsAvailable() && !IsValidMetricDuration(sanitized.cpuPrepareMs)) {
        sanitized.cpuPrepareMs = MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
    }
    if (sanitized.cpuQueueWaitMs.IsAvailable() && !IsValidMetricDuration(sanitized.cpuQueueWaitMs)) {
        sanitized.cpuQueueWaitMs = MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
    }
    if (sanitized.gpuExecuteMs.IsAvailable() && !IsValidMetricDuration(sanitized.gpuExecuteMs)) {
        sanitized.gpuExecuteMs = MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
    }
    if (sanitized.presentIntervalMs.IsAvailable() && !IsValidMetricDuration(sanitized.presentIntervalMs)) {
        sanitized.presentIntervalMs = MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
    }

    const TelemetryModeCapabilities caps = Capabilities();
    if (!caps.allowTestReadback) {
        // Test readback stall is strictly restricted to DevelopmentCorrectness.
        sanitized.readbackStallMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0u);
    } else if (sanitized.readbackStallMs.IsAvailable() && !IsValidMetricDuration(sanitized.readbackStallMs)) {
        sanitized.readbackStallMs = MetricValue::Unavailable(UnavailableReason::MissingMetric, 0u);
    }

    if (m_mode == TelemetryMode::Shipping) {
        // Shipping retains low-cost bounded counters only; heavy capture/readback fields stay unavailable.
        sanitized.readbackStallMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0u);
    }

    if (!m_ring.Push(sanitized)) {
        return ErrorCode::OutOfCapacity;
    }
    return ErrorCode::Ok;
}

} // namespace nova::diag
