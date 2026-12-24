#include "telemetry.hpp"

#include <limits>
#include <math.h>
#include <string.h>

namespace nova::diag {
namespace {

void CopyBoundedLabel(char (&dst)[32], StringView src) noexcept {
    memset(dst, 0, sizeof(dst));
    const size_t n = src.Size() < (sizeof(dst) - 1) ? src.Size() : (sizeof(dst) - 1);
    if (n > 0 && src.Data() != nullptr) {
        memcpy(dst, src.Data(), n);
    }
    dst[n] = '\0';
}

bool LabelEquals(const char (&stored)[32], StringView view) noexcept {
    const size_t len = strlen(stored);
    if (len != view.Size()) {
        return false;
    }
    if (len == 0) {
        return true;
    }
    return view.Data() != nullptr && memcmp(stored, view.Data(), len) == 0;
}

uint32_t FloorLog2U64(uint64_t value) noexcept {
    uint32_t bit = 0;
    while (value > 1u) {
        value >>= 1u;
        ++bit;
    }
    return bit;
}

} // namespace

void Histogram::Reset() noexcept {
    memset(m_buckets, 0, sizeof(m_buckets));
    m_count = 0;
    m_invalidCount = 0;
    m_minMicros = 0;
    m_maxMicros = 0;
    m_sumMicros = 0.0;
}

size_t Histogram::BucketForMicros(uint64_t micros) noexcept {
    if (micros < kLinearBuckets) {
        return static_cast<size_t>(micros);
    }
    // micros >= 32 (2^5). Octave 0 is [32, 64), octave k is [32 * 2^k, 32 * 2^(k+1)).
    const uint32_t msb = FloorLog2U64(micros);
    const uint32_t octave = msb - 5u;
    if (octave >= kOctaves) {
        return kBucketCount - 1;
    }
    const uint32_t shift = msb - 4u; // 16 sub-buckets per octave (2^4)
    const uint64_t base = UINT64_C(1) << msb;
    const size_t subBucket = static_cast<size_t>((micros - base) >> shift);
    return kLinearBuckets + static_cast<size_t>(octave) * kSubBucketsPerOctave + subBucket;
}

uint64_t Histogram::BucketUpperBoundMicros(size_t bucketIndex) noexcept {
    if (bucketIndex < kLinearBuckets) {
        return static_cast<uint64_t>(bucketIndex);
    }
    if (bucketIndex >= kBucketCount - 1) {
        return UINT64_C(32) << kOctaves;
    }
    const size_t offset = bucketIndex - kLinearBuckets;
    const size_t octave = offset / kSubBucketsPerOctave;
    const size_t sub = offset % kSubBucketsPerOctave;
    const uint32_t msb = static_cast<uint32_t>(octave + 5u);
    const uint64_t base = UINT64_C(1) << msb;
    const uint64_t step = UINT64_C(1) << (msb - 4u);
    return base + static_cast<uint64_t>(sub + 1u) * step - 1u;
}

bool Histogram::RecordMicros(uint64_t micros) noexcept {
    const size_t idx = BucketForMicros(micros);
    if (m_buckets[idx] < std::numeric_limits<uint32_t>::max()) {
        ++m_buckets[idx];
    }
    if (m_count == 0) {
        m_minMicros = micros;
        m_maxMicros = micros;
    } else {
        if (micros < m_minMicros) {
            m_minMicros = micros;
        }
        if (micros > m_maxMicros) {
            m_maxMicros = micros;
        }
    }
    ++m_count;
    m_sumMicros += static_cast<double>(micros);
    return true;
}

bool Histogram::RecordMs(double milliseconds) noexcept {
    if (!isfinite(milliseconds) || milliseconds < 0.0) {
        ++m_invalidCount;
        return false;
    }
    const double scaled = milliseconds * 1000.0;
    const double maxSafe = static_cast<double>(UINT64_C(1) << 52);
    const uint64_t micros = (scaled >= maxSafe) ? (UINT64_C(1) << 52) : static_cast<uint64_t>(scaled + 0.5);
    return RecordMicros(micros);
}

void Histogram::Merge(const Histogram& other) noexcept {
    if (other.m_count == 0) {
        m_invalidCount += other.m_invalidCount;
        return;
    }
    for (size_t i = 0; i < kBucketCount; ++i) {
        const uint64_t sum = static_cast<uint64_t>(m_buckets[i]) + static_cast<uint64_t>(other.m_buckets[i]);
        m_buckets[i] = sum > std::numeric_limits<uint32_t>::max() ? std::numeric_limits<uint32_t>::max()
                                                                  : static_cast<uint32_t>(sum);
    }
    if (m_count == 0) {
        m_minMicros = other.m_minMicros;
        m_maxMicros = other.m_maxMicros;
    } else {
        if (other.m_minMicros < m_minMicros) {
            m_minMicros = other.m_minMicros;
        }
        if (other.m_maxMicros > m_maxMicros) {
            m_maxMicros = other.m_maxMicros;
        }
    }
    m_count += other.m_count;
    m_invalidCount += other.m_invalidCount;
    m_sumMicros += other.m_sumMicros;
}

MetricValue Histogram::Percentile(double percentile) const noexcept {
    if (m_count == 0) {
        return MetricValue::Unavailable(UnavailableReason::NoSamples, 0);
    }
    if (!isfinite(percentile) || percentile < 0.0 || percentile > 100.0) {
        return MetricValue::Unavailable(UnavailableReason::MissingMetric, m_count);
    }
    if (percentile == 0.0) {
        return Min();
    }
    if (percentile >= 100.0) {
        return Max();
    }
    const double rankFloat = ceil((percentile / 100.0) * static_cast<double>(m_count));
    const uint64_t targetRank = rankFloat < 1.0 ? 1u : static_cast<uint64_t>(rankFloat);
    uint64_t cumulative = 0;
    for (size_t i = 0; i < kBucketCount; ++i) {
        cumulative += m_buckets[i];
        if (cumulative >= targetRank) {
            uint64_t boundUs = BucketUpperBoundMicros(i);
            if (boundUs > m_maxMicros) {
                boundUs = m_maxMicros;
            }
            if (boundUs < m_minMicros) {
                boundUs = m_minMicros;
            }
            return MetricValue::Available(static_cast<double>(boundUs) / 1000.0, m_count);
        }
    }
    return Max();
}

MetricValue Histogram::Min() const noexcept {
    if (m_count == 0) {
        return MetricValue::Unavailable(UnavailableReason::NoSamples, 0);
    }
    return MetricValue::Available(static_cast<double>(m_minMicros) / 1000.0, m_count);
}

MetricValue Histogram::Max() const noexcept {
    if (m_count == 0) {
        return MetricValue::Unavailable(UnavailableReason::NoSamples, 0);
    }
    return MetricValue::Available(static_cast<double>(m_maxMicros) / 1000.0, m_count);
}

MetricValue Histogram::Mean() const noexcept {
    if (m_count == 0) {
        return MetricValue::Unavailable(UnavailableReason::NoSamples, 0);
    }
    return MetricValue::Available((m_sumMicros / static_cast<double>(m_count)) / 1000.0, m_count);
}

void CpuProfiler::Reset() noexcept {
    // Keep each generation across resets, even if names and timestamps repeat.
    for (CpuScopeToken& open : m_openScopes) {
        open.active = false;
    }
    for (size_t i = 0; i < kMaxNamedScopes; ++i) {
        m_scopes[i] = ScopeSlot{};
    }
    m_scopeCount = 0;
    m_frameHistogram.Reset();
    m_events.Reset();
    m_crossThreadRejects = 0;
    m_lastFrameId = 0;
}

uint32_t CpuProfiler::FindOrCreateScopeSlot(StringView name) noexcept {
    for (size_t i = 0; i < m_scopeCount; ++i) {
        if (m_scopes[i].used && LabelEquals(m_scopes[i].name, name)) {
            return static_cast<uint32_t>(i);
        }
    }
    if (m_scopeCount >= kMaxNamedScopes) {
        return 0xFFFFFFFFu;
    }
    const size_t idx = m_scopeCount++;
    m_scopes[idx].used = true;
    CopyBoundedLabel(m_scopes[idx].name, name);
    m_scopes[idx].histogram.Reset();
    return static_cast<uint32_t>(idx);
}

CpuScopeToken CpuProfiler::BeginScope(StringView name, uint64_t frameId, uint32_t threadId, uint64_t startNs,
                                      uint64_t correlationId) noexcept {
    CpuScopeToken token{};
    if (!m_enabled || name.Data() == nullptr || name.IsEmpty() || name.Size() >= sizeof(ScopeSlot::name) ||
        memchr(name.Data(), 0, name.Size()) != nullptr) {
        return token;
    }
    uint32_t index = 0;
    // Retire an exhausted slot instead of allowing its generation to wrap.
    while (index < kMaxOpenScopes && (m_openScopes[index].active || m_openScopes[index].generation == UINT64_MAX)) {
        ++index;
    }
    if (index == kMaxOpenScopes) {
        return token;
    }
    const uint32_t slot = FindOrCreateScopeSlot(name);
    if (slot == 0xFFFFFFFFu) {
        return token;
    }
    token.scopeSlot = slot;
    token.threadId = threadId;
    token.frameId = frameId;
    token.correlationId = correlationId;
    token.startNs = startNs;
    token.active = true;
    token.pendingIndex = index;
    token.generation = m_openScopes[index].generation + 1;
    token.owner = this;
    m_openScopes[index] = token;
    return token;
}

ErrorCode CpuProfiler::EndScope(const CpuScopeToken& token, uint32_t threadId, uint64_t endNs) noexcept {
    if (!token.active || token.scopeSlot >= m_scopeCount || token.pendingIndex >= kMaxOpenScopes ||
        m_openScopes[token.pendingIndex] != token) {
        return ErrorCode::InvalidHandle;
    }
    // Strictly forbid closing a CPU scope from a different thread (docs/diagnostics.md §3.1).
    if (token.threadId != threadId) {
        ++m_crossThreadRejects;
        return ErrorCode::CrossContext;
    }
    if (endNs < token.startNs) {
        return ErrorCode::InvalidArgument;
    }
    m_openScopes[token.pendingIndex].active = false;
    const uint64_t deltaNs = endNs - token.startNs;
    const double durationMs = static_cast<double>(deltaNs) / 1000000.0;
    ScopeSlot& slot = m_scopes[token.scopeSlot];
    (void)slot.histogram.RecordMicros(deltaNs / 1000u);

    CpuScopeSample sample{};
    memcpy(sample.scopeName, slot.name, sizeof(sample.scopeName));
    sample.frameId = token.frameId;
    sample.correlationId = token.correlationId;
    sample.threadId = token.threadId;
    sample.startNs = token.startNs;
    sample.endNs = endNs;
    sample.durationMs = durationMs;
    (void)m_events.Push(sample);
    return ErrorCode::Ok;
}

void CpuProfiler::RecordFrameIntervalMs(uint64_t frameId, double frameIntervalMs) noexcept {
    m_lastFrameId = frameId;
    if (!m_enabled) {
        return;
    }
    (void)m_frameHistogram.RecordMs(frameIntervalMs);
}

const Histogram* CpuProfiler::FindScopeHistogram(StringView name) const noexcept {
    for (size_t i = 0; i < m_scopeCount; ++i) {
        if (m_scopes[i].used && LabelEquals(m_scopes[i].name, name)) {
            return &m_scopes[i].histogram;
        }
    }
    return nullptr;
}

void GpuTimestampCorrelator::Reset() noexcept {
    for (size_t i = 0; i < kMaxPendingQueries; ++i) {
        m_pending[i] = PendingQuery{};
    }
    m_pendingCount = 0;
    m_droppedSubmissions = 0;
    m_unavailableSamples = 0;
    for (size_t q = 0; q < kMaxQueues; ++q) {
        m_queueHistograms[q].Reset();
    }
    m_completed.Reset();
}

ErrorCode GpuTimestampCorrelator::SubmitPass(uint64_t submissionFrameId, uint32_t queryId, StringView passName,
                                             uint32_t queueIndex) noexcept {
    if (passName.Data() == nullptr || passName.IsEmpty() || queueIndex >= kMaxQueues) {
        return ErrorCode::InvalidArgument;
    }
    size_t freeSlot = kMaxPendingQueries;
    for (size_t i = 0; i < kMaxPendingQueries; ++i) {
        if (m_pending[i].active) {
            if (m_pending[i].queryId == queryId) {
                return ErrorCode::AlreadyExists;
            }
        } else if (freeSlot == kMaxPendingQueries) {
            freeSlot = i;
        }
    }
    if (freeSlot == kMaxPendingQueries) {
        ++m_droppedSubmissions;
        return ErrorCode::OutOfCapacity;
    }
    PendingQuery& pq = m_pending[freeSlot];
    CopyBoundedLabel(pq.passName, passName);
    pq.submissionFrameId = submissionFrameId;
    pq.queryId = queryId;
    pq.queueIndex = queueIndex;
    pq.active = true;
    ++m_pendingCount;
    return ErrorCode::Ok;
}

ErrorCode GpuTimestampCorrelator::CompleteReadback(const GpuReadbackResult& result, GpuPassSample& outSample) noexcept {
    outSample = GpuPassSample{};
    size_t foundIdx = kMaxPendingQueries;
    for (size_t i = 0; i < kMaxPendingQueries; ++i) {
        if (m_pending[i].active && m_pending[i].queryId == result.queryId) {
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
    outSample.queryId = pq.queryId;
    outSample.queueIndex = pq.queueIndex;
    outSample.submissionFrameId = pq.submissionFrameId;
    outSample.readbackFrameId = result.readbackFrameId;
    outSample.readbackLatencyFrames =
            (result.readbackFrameId >= pq.submissionFrameId) ? (result.readbackFrameId - pq.submissionFrameId) : 0;

    // Missing GPU timestamp support, device loss, or disjoint clock MUST report
    // MetricState::Unavailable and NEVER silently fill 0 as Available.
    if (!result.timestampSupported) {
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0);
        ++m_unavailableSamples;
    } else if (result.deviceLost) {
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::DeviceLost, 0);
        ++m_unavailableSamples;
    } else if (result.dropped) {
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::Dropped, 0);
        ++m_unavailableSamples;
    } else if (result.disjoint) {
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::GpuDisjoint, 0);
        ++m_unavailableSamples;
    } else if (!isfinite(result.timestampPeriodNs) || !(result.timestampPeriodNs > 0.0) || result.tickWrapMask == 0) {
        outSample.durationMs = MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0);
        ++m_unavailableSamples;
    } else {
        const uint64_t deltaTicks = (result.endTicks - result.startTicks) & result.tickWrapMask;
        const double durationNs = static_cast<double>(deltaTicks) * result.timestampPeriodNs;
        const double durationMs = durationNs / 1000000.0;
        if (!isfinite(durationMs) || durationMs < 0.0) {
            outSample.durationMs = MetricValue::Unavailable(UnavailableReason::GpuDisjoint, 0);
            ++m_unavailableSamples;
        } else {
            outSample.durationMs = MetricValue::Available(durationMs, 1);
            (void)m_queueHistograms[pq.queueIndex].RecordMs(durationMs);
        }
    }

    (void)m_completed.Push(outSample);
    return ErrorCode::Ok;
}

void GpuTimestampCorrelator::OnDeviceLost(uint64_t lostAtFrameId) noexcept {
    for (size_t i = 0; i < kMaxPendingQueries; ++i) {
        if (!m_pending[i].active) {
            continue;
        }
        GpuPassSample sample{};
        memcpy(sample.passName, m_pending[i].passName, sizeof(sample.passName));
        sample.queryId = m_pending[i].queryId;
        sample.queueIndex = m_pending[i].queueIndex;
        sample.submissionFrameId = m_pending[i].submissionFrameId;
        sample.readbackFrameId = lostAtFrameId;
        sample.readbackLatencyFrames =
                (lostAtFrameId >= m_pending[i].submissionFrameId) ? (lostAtFrameId - m_pending[i].submissionFrameId) : 0;
        sample.durationMs = MetricValue::Unavailable(UnavailableReason::DeviceLost, 0);
        (void)m_completed.Push(sample);
        ++m_unavailableSamples;
        m_pending[i] = PendingQuery{};
        --m_pendingCount;
    }
}

const Histogram* GpuTimestampCorrelator::QueueHistogram(uint32_t queueIndex) const noexcept {
    if (queueIndex >= kMaxQueues) {
        return nullptr;
    }
    return &m_queueHistograms[queueIndex];
}

bool GpuTimestampCorrelator::FindSampleByFrameAndQuery(uint64_t submissionFrameId, uint32_t queryId,
                                                       GpuPassSample& outSample) const noexcept {
    const size_t n = m_completed.Size();
    for (size_t i = n; i > 0; --i) {
        const GpuPassSample* item = m_completed.PeekAt(i - 1);
        if (item != nullptr && item->submissionFrameId == submissionFrameId && item->queryId == queryId) {
            outSample = *item;
            return true;
        }
    }
    return false;
}

void DiagnosticsServer::Reset() noexcept {
    for (size_t i = 0; i < kMaxMetrics; ++i) {
        m_slots[i] = MetricSlot{};
    }
    for (size_t i = 0; i < kMaxHistogramMetrics; ++i) {
        m_histograms[i].Reset();
    }
    m_metricCount = 0;
    m_histogramCount = 0;
}

DiagnosticsServer::MetricSlot* DiagnosticsServer::FindSlot(uint32_t metricId) noexcept {
    for (size_t i = 0; i < m_metricCount; ++i) {
        if (m_slots[i].used && m_slots[i].id == metricId) {
            return &m_slots[i];
        }
    }
    return nullptr;
}

const DiagnosticsServer::MetricSlot* DiagnosticsServer::FindSlot(uint32_t metricId) const noexcept {
    for (size_t i = 0; i < m_metricCount; ++i) {
        if (m_slots[i].used && m_slots[i].id == metricId) {
            return &m_slots[i];
        }
    }
    return nullptr;
}

ErrorCode DiagnosticsServer::RegisterMetric(const MetricDesc& desc) noexcept {
    if (desc.id == 0 || desc.name.Data() == nullptr || desc.name.IsEmpty() || desc.maxLabelCardinality == 0 ||
        desc.maxLabelCardinality > kMaxAllowedLabelCardinality) {
        return ErrorCode::InvalidArgument;
    }
    if (FindSlot(desc.id) != nullptr) {
        return ErrorCode::AlreadyExists;
    }
    if (m_metricCount >= kMaxMetrics) {
        return ErrorCode::OutOfCapacity;
    }
    uint32_t histIdx = 0xFFFFFFFFu;
    if (desc.kind == MetricKind::Histogram) {
        if (m_histogramCount >= kMaxHistogramMetrics) {
            return ErrorCode::OutOfCapacity;
        }
        histIdx = static_cast<uint32_t>(m_histogramCount++);
        m_histograms[histIdx].Reset();
    }
    MetricSlot& slot = m_slots[m_metricCount++];
    slot = MetricSlot{};
    slot.id = desc.id;
    slot.kind = desc.kind;
    slot.unit = desc.unit;
    CopyBoundedLabel(slot.name, desc.name);
    slot.maxLabelCardinality = desc.maxLabelCardinality;
    slot.histogramIndex = histIdx;
    slot.used = true;
    return ErrorCode::Ok;
}

ErrorCode DiagnosticsServer::Counter(uint32_t metricId, int64_t delta) noexcept {
    MetricSlot* slot = FindSlot(metricId);
    if (slot == nullptr) {
        return ErrorCode::NotFound;
    }
    if (slot->kind != MetricKind::Counter) {
        return ErrorCode::InvalidState;
    }
    // Check before addition. Never negate delta, which may itself be INT64_MIN.
    if ((delta > 0 && slot->counterValue > INT64_MAX - delta) ||
        (delta < 0 && slot->counterValue < INT64_MIN - delta) || slot->sampleCount == UINT64_MAX) {
        return ErrorCode::Overflow;
    }
    slot->counterValue += delta;
    slot->hasSample = true;
    slot->forceUnavailable = false;
    slot->unavailableReason = UnavailableReason::None;
    ++slot->sampleCount;
    return ErrorCode::Ok;
}

ErrorCode DiagnosticsServer::Gauge(uint32_t metricId, double value) noexcept {
    MetricSlot* slot = FindSlot(metricId);
    if (slot == nullptr) {
        return ErrorCode::NotFound;
    }
    if (slot->kind != MetricKind::Gauge) {
        return ErrorCode::InvalidState;
    }
    if (!isfinite(value)) {
        return ErrorCode::InvalidArgument;
    }
    slot->gaugeValue = value;
    slot->hasSample = true;
    slot->forceUnavailable = false;
    slot->unavailableReason = UnavailableReason::None;
    ++slot->sampleCount;
    return ErrorCode::Ok;
}

ErrorCode DiagnosticsServer::Sample(uint32_t metricId, double valueMs) noexcept {
    MetricSlot* slot = FindSlot(metricId);
    if (slot == nullptr) {
        return ErrorCode::NotFound;
    }
    if (slot->kind != MetricKind::Histogram || slot->histogramIndex >= m_histogramCount) {
        return ErrorCode::InvalidState;
    }
    if (!m_histograms[slot->histogramIndex].RecordMs(valueMs)) {
        return ErrorCode::InvalidArgument;
    }
    slot->hasSample = true;
    slot->forceUnavailable = false;
    slot->unavailableReason = UnavailableReason::None;
    ++slot->sampleCount;
    return ErrorCode::Ok;
}

ErrorCode DiagnosticsServer::MarkUnavailable(uint32_t metricId, UnavailableReason reason) noexcept {
    MetricSlot* slot = FindSlot(metricId);
    if (slot == nullptr) {
        return ErrorCode::NotFound;
    }
    slot->forceUnavailable = true;
    slot->unavailableReason = (reason == UnavailableReason::None) ? UnavailableReason::UnsupportedBackend : reason;
    return ErrorCode::Ok;
}

MetricValue DiagnosticsServer::QueryMetric(uint32_t metricId) const noexcept {
    const MetricSlot* slot = FindSlot(metricId);
    if (slot == nullptr) {
        return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0);
    }
    if (slot->forceUnavailable) {
        return MetricValue::Unavailable(slot->unavailableReason, slot->sampleCount);
    }
    if (!slot->hasSample) {
        return MetricValue::Unavailable(UnavailableReason::NoSamples, 0);
    }
    switch (slot->kind) {
        case MetricKind::Counter:
            return MetricValue::Available(static_cast<double>(slot->counterValue), slot->sampleCount);
        case MetricKind::Gauge:
            return MetricValue::Available(slot->gaugeValue, slot->sampleCount);
        case MetricKind::Histogram:
            return (slot->histogramIndex < m_histogramCount)
                           ? m_histograms[slot->histogramIndex].P50()
                           : MetricValue::Unavailable(UnavailableReason::MissingMetric, 0);
    }
    return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0);
}

MetricValue DiagnosticsServer::QueryHistogramPercentile(uint32_t metricId, double percentile) const noexcept {
    const MetricSlot* slot = FindSlot(metricId);
    if (slot == nullptr) {
        return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0);
    }
    if (slot->kind != MetricKind::Histogram) {
        return MetricValue::Unavailable(UnavailableReason::UnsupportedBackend, 0);
    }
    if (slot->forceUnavailable) {
        return MetricValue::Unavailable(slot->unavailableReason, slot->sampleCount);
    }
    if (slot->histogramIndex >= m_histogramCount) {
        return MetricValue::Unavailable(UnavailableReason::MissingMetric, 0);
    }
    return m_histograms[slot->histogramIndex].Percentile(percentile);
}

size_t DiagnosticsServer::CaptureSnapshot(MetricSnapshotEntry* outEntries, size_t maxEntries,
                                          uint64_t* outDroppedCount) const noexcept {
    size_t written = 0;
    uint64_t dropped = 0;
    for (size_t i = 0; i < m_metricCount; ++i) {
        if (!m_slots[i].used) {
            continue;
        }
        if (outEntries == nullptr || written >= maxEntries) {
            ++dropped;
            continue;
        }
        MetricSnapshotEntry& entry = outEntries[written++];
        entry.id = m_slots[i].id;
        entry.kind = m_slots[i].kind;
        entry.unit = m_slots[i].unit;
        memcpy(entry.name, m_slots[i].name, sizeof(entry.name));
        entry.value = QueryMetric(m_slots[i].id);
    }
    if (outDroppedCount != nullptr) {
        *outDroppedCount = dropped;
    }
    return written;
}

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
namespace {

// One opaque ID per attempt in this linked engine, including standalone profilers.
// Shared timestamps, explicit session IDs and recycled object addresses are not unique.
[[nodiscard]] uint64_t NextFrameAttempt() noexcept {
    static std::atomic<uint64_t> last{0u};
    uint64_t value = last.load(std::memory_order_relaxed);
    while (value != UINT64_MAX) {
        if (last.compare_exchange_weak(value, value + 1u, std::memory_order_relaxed)) {
            return value + 1u;
        }
    }
    return 0u;
}

} // namespace

FrameProfiler::FrameProfiler() noexcept {
    static constexpr const char* labels[] = {
        "frame.interval_ms", "cpu.tick_ms", "cpu.simulate_ms", "cpu.extract_ms", "cpu.render_ms",
        "frame.committed_steps", "frame.presented", "gpu.pass_ms"
    };
    static_assert(sizeof(labels) / sizeof(labels[0]) == GpuPassMs);
    for (uint32_t id = IntervalMs; id <= GpuPassMs; ++id) {
        const MetricUnit unit = id == Presented || id == CommittedSteps ? MetricUnit::Count : MetricUnit::Milliseconds;
        if (m_metrics.RegisterMetric({id, MetricKind::Gauge, unit, StringView(labels[id - 1]), 1}) != ErrorCode::Ok) {
            ++m_writeFailures;
        }
    }
    ClearGpu(UnavailableReason::UnsupportedBackend);
}

void FrameProfiler::Publish(uint32_t id, MetricValue value) noexcept {
    const ErrorCode status = value.IsAvailable() ? m_metrics.Gauge(id, value.value)
                                                  : m_metrics.MarkUnavailable(id, value.reason);
    if (status != ErrorCode::Ok) {
        ++m_writeFailures;
    }
}

void FrameProfiler::Begin(double intervalSeconds, uint64_t startNs) noexcept {
    m_attempt = NextFrameAttempt();
    m_recording = m_attempt != 0u;
    if (!m_recording) {
        // Preserve the last successful identity and any outstanding readbacks.
        if (m_writeFailures != UINT64_MAX) {
            ++m_writeFailures;
        }
        return;
    }
    m_startNs = startNs;
    const double intervalMs = intervalSeconds * 1000.0;
    m_interval = isfinite(intervalMs) && intervalMs >= 0.0 ? MetricValue::Available(intervalMs)
                                                          : MetricValue::Unavailable(UnavailableReason::NoSamples);
    if (m_interval.IsAvailable()) {
        m_cpu.RecordFrameIntervalMs(m_attempt, intervalMs);
    }
    for (auto& stage : m_stages) {
        stage = {};
    }
}

void FrameProfiler::RecordStage(Stage stage, uint64_t startNs, uint64_t endNs) noexcept {
    const size_t index = static_cast<size_t>(stage);
    if (!m_recording || index >= kStages) {
        return;
    }
    StageTotal& total = m_stages[index];
    if (startNs == 0 || endNs < startNs || endNs - startNs > UINT64_MAX - total.durationNs) {
        total.invalid = true;
        return;
    }
    static constexpr const char* scopes[kStages] = {"FixedSimulate", "Extract", "Render"};
    // The runtime is single-writer. Never charge a synthetic fallback clock to a stage.
    const auto token = m_cpu.BeginScope(StringView(scopes[index]), m_attempt, 1u, startNs);
    if (!token.active || m_cpu.EndScope(token, 1u, endNs) != ErrorCode::Ok) {
        ++m_writeFailures;
        total.invalid = true;
        return;
    }
    total.sampled = true;
    total.durationNs += endNs - startNs;
}

void FrameProfiler::End(uint64_t endNs, FrameIdentity identity, uint32_t steps) noexcept {
    if (!m_recording) {
        return;
    }
    m_recording = false;
    if (identity.deviceGeneration != m_latest.deviceGeneration) {
        OnDeviceLost();
        m_deviceLost = false;
        ClearGpu(UnavailableReason::UnsupportedBackend);
    }
    if (identity.presentedFrame != 0) {
        m_lastPresent = identity.presentedFrame;
    }
    identity.attempt = m_attempt;
    m_latest = identity;
    m_issuedCount = 0;
    const auto missing = MetricValue::Unavailable(UnavailableReason::NoSamples);
    Publish(IntervalMs, m_interval);
    Publish(CpuTickMs, m_startNs != 0 && endNs >= m_startNs
                               ? MetricValue::Available(static_cast<double>(endNs - m_startNs) / 1000000.0) : missing);
    for (uint32_t i = 0; i < kStages; ++i) {
        const StageTotal& stage = m_stages[i];
        Publish(SimulateMs + i, stage.sampled && !stage.invalid
                                    ? MetricValue::Available(static_cast<double>(stage.durationNs) / 1000000.0) : missing);
    }
    Publish(CommittedSteps, MetricValue::Available(steps));
    Publish(Presented, MetricValue::Available(identity.presentedFrame != 0 ? 1.0 : 0.0));
}

void FrameProfiler::ClearGpu(UnavailableReason reason) noexcept {
    m_gpuSubmission = {};
    m_lastPass = {};
    m_lastPass.durationMs = MetricValue::Unavailable(reason);
    Publish(GpuPassMs, m_lastPass.durationMs);
}

void FrameProfiler::OnDeviceLost() noexcept {
    m_gpu.OnDeviceLost(m_lastPresent);
    for (auto& slot : m_pending) {
        slot = {};
    }
    m_issuedCount = 0;
    m_deviceLost = true;
    ClearGpu(UnavailableReason::DeviceLost);
}

ErrorCode FrameProfiler::SubmitGpuPass(uint32_t queryId, StringView pass, uint32_t queue) noexcept {
    if (m_attempt == 0u && m_writeFailures != 0u) {
        return ErrorCode::Overflow;
    }
    if (m_deviceLost || m_recording || m_latest.presentedFrame == 0) {
        return ErrorCode::InvalidState;
    }
    if (!pass.Data() || pass.IsEmpty() || pass.Size() >= sizeof(m_lastPass.passName) ||
        queue >= GpuTimestampCorrelator::kMaxQueues || memchr(pass.Data(), 0, pass.Size())) {
        return ErrorCode::InvalidArgument;
    }
    PendingPass* available = nullptr;
    for (uint32_t i = 0; i < GpuTimestampCorrelator::kMaxPendingQueries; ++i) {
        auto& slot = m_pending[i];
        if ((i < m_issuedCount && slot.issuedQueryId == queryId) ||
            (slot.frame.attempt != 0 && slot.queryId == queryId)) {
            return ErrorCode::AlreadyExists;
        }
        if (!available && slot.frame.attempt == 0) {
            available = &slot;
        }
    }
    if (!available || m_issuedCount == GpuTimestampCorrelator::kMaxPendingQueries) {
        ++m_gpu.m_droppedSubmissions;
        ClearGpu(UnavailableReason::Dropped);
        return ErrorCode::OutOfCapacity;
    }
    const ErrorCode status = m_gpu.SubmitPass(m_latest.presentedFrame, queryId, pass, queue);
    if (status != ErrorCode::Ok) {
        if (status == ErrorCode::OutOfCapacity) {
            ClearGpu(UnavailableReason::Dropped);
        }
        return status;
    }
    available->frame = m_latest;
    available->queryId = queryId;
    m_pending[m_issuedCount++].issuedQueryId = queryId;
    if (m_gpuSubmission.attempt == 0) {
        ClearGpu(UnavailableReason::NoSamples);
    }
    return ErrorCode::Ok;
}

ErrorCode FrameProfiler::CompleteGpuPass(const FrameIdentity& submission, GpuReadbackResult readback) noexcept {
    if (m_deviceLost || submission.deviceGeneration != m_latest.deviceGeneration) {
        return ErrorCode::StaleLease;
    }
    for (auto& slot : m_pending) {
        if (slot.frame.attempt == 0 || slot.queryId != readback.queryId) {
            continue;
        }
        const FrameIdentity& frame = slot.frame;
        if (frame.attempt != submission.attempt || frame.worldKey != submission.worldKey ||
            frame.presentedFrame != submission.presentedFrame || frame.simTick != submission.simTick) {
            return ErrorCode::StaleLease;
        }
        readback.readbackFrameId = m_lastPresent;
        GpuPassSample completed{};
        const ErrorCode result = m_gpu.CompleteReadback(readback, completed);
        if (result != ErrorCode::Ok) {
            return result;
        }
        m_gpuSubmission = frame;
        m_lastPass = completed;
        slot.frame = {};
        slot.queryId = 0;
        Publish(GpuPassMs, completed.durationMs);
        return ErrorCode::Ok;
    }
    return ErrorCode::NotFound;
}

namespace {

void SanitizeThemeId(char (&dst)[UiSubsystemTelemetry::kMaxThemeIdBytes], StringView src) noexcept {
    memset(dst, 0, sizeof(dst));
    if (src.Data() == nullptr || src.Size() == 0u) {
        return;
    }
    const size_t limit = sizeof(dst) - 1u;
    size_t n = 0u;
    while (n < src.Size() && n < limit && src.Data()[n] != '\0') {
        dst[n] = src.Data()[n];
        ++n;
    }
    dst[n] = '\0';
}

struct JsonBufferWriter {
    char* buffer = nullptr;
    size_t capacity = 0u;
    size_t written = 0u;
    bool truncated = false;

    void PutChar(char c) noexcept {
        if (buffer == nullptr || capacity == 0u || written + 1u >= capacity) {
            truncated = true;
            return;
        }
        buffer[written++] = c;
    }

    void AppendLiteral(const char* text) noexcept {
        if (text == nullptr) {
            return;
        }
        for (size_t i = 0u; text[i] != '\0'; ++i) {
            PutChar(text[i]);
        }
    }

    void AppendUInt64Raw(uint64_t value) noexcept {
        char digits[24]{};
        size_t count = 0u;
        do {
            digits[count++] = static_cast<char>('0' + (value % 10u));
            value /= 10u;
        } while (value != 0u);
        while (count > 0u) {
            PutChar(digits[--count]);
        }
    }

    void AppendUInt32(uint32_t value) noexcept { AppendUInt64Raw(static_cast<uint64_t>(value)); }

    void AppendInt32(int32_t value) noexcept {
        if (value < 0) {
            PutChar('-');
            const uint64_t mag = UINT64_C(0) - static_cast<uint64_t>(static_cast<int64_t>(value));
            AppendUInt64Raw(mag);
            return;
        }
        AppendUInt64Raw(static_cast<uint64_t>(value));
    }

    void AppendUInt64Quoted(uint64_t value) noexcept {
        PutChar('"');
        AppendUInt64Raw(value);
        PutChar('"');
    }

    void AppendJsonString(StringView s) noexcept {
        static constexpr char kHex[] = "0123456789abcdef";
        PutChar('"');
        if (s.Data() != nullptr) {
            for (size_t i = 0u; i < s.Size(); ++i) {
                const uint8_t c = static_cast<uint8_t>(s.Data()[i]);
                if (c == '"' || c == '\\' || c < 32u) {
                    AppendLiteral("\\u00");
                    PutChar(kHex[(c >> 4u) & 0x0Fu]);
                    PutChar(kHex[c & 0x0Fu]);
                } else {
                    PutChar(static_cast<char>(c));
                }
            }
        }
        PutChar('"');
    }

    void Finish() noexcept {
        if (buffer != nullptr && capacity > 0u) {
            buffer[written < capacity ? written : (capacity - 1u)] = '\0';
        }
    }
};

} // namespace

uint64_t TelemetryCollector::NextSequence() noexcept {
    uint64_t current = m_sequence.load(std::memory_order_relaxed);
    while (current != UINT64_MAX) {
        if (m_sequence.compare_exchange_weak(current, current + 1u, std::memory_order_relaxed)) {
            return current + 1u;
        }
    }
    return UINT64_MAX;
}

void TelemetryCollector::Reset() noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = m_sequence.load(std::memory_order_relaxed);
    m_snapshot = SubsystemTelemetrySnapshot{};
    m_snapshot.sequence = seq;
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
}

void TelemetryCollector::ClearSubsystem(SubsystemTelemetryMask mask) noexcept {
    const uint32_t bits = static_cast<uint32_t>(mask) & static_cast<uint32_t>(SubsystemTelemetryMask::All);
    if (bits == 0u) {
        return;
    }
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint32_t cleared = m_snapshot.presentMask & bits;
    if (cleared != 0u) {
        const uint64_t seq = NextSequence();
        m_snapshot.sequence = seq;
        m_snapshot.presentMask &= ~bits;
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::Jobs)) != 0u) {
            m_snapshot.jobs = JobPoolTelemetry{};
            m_snapshot.jobsSequence = 0u;
        }
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::Ui)) != 0u) {
            m_snapshot.ui = UiSubsystemTelemetry{};
            m_snapshot.uiSequence = 0u;
        }
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::Vfx)) != 0u) {
            m_snapshot.vfx = VfxSubsystemTelemetry{};
            m_snapshot.vfxSequence = 0u;
        }
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::Scripting)) != 0u) {
            m_snapshot.scripting = ScriptHotReloadTelemetry{};
            m_snapshot.scriptingSequence = 0u;
        }
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::MemoryResidency)) != 0u) {
            m_snapshot.memoryResidency = MemoryResidencyTelemetry{};
            m_snapshot.memoryResidencySequence = 0u;
        }
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::FrameTiming)) != 0u) {
            m_snapshot.frameTiming = FrameTimingTelemetry{};
            m_snapshot.frameTimingSequence = 0u;
        }
        if ((bits & static_cast<uint32_t>(SubsystemTelemetryMask::RenderBatchShader)) != 0u) {
            m_snapshot.renderBatchShader = RenderBatchShaderTelemetry{};
            m_snapshot.renderBatchShaderSequence = 0u;
        }
    }
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
}

uint64_t TelemetryCollector::UpdateJobs(const JobPoolTelemetry& snapshot) noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.jobs = snapshot;
    m_snapshot.jobsSequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::Jobs);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

uint64_t TelemetryCollector::UpdateUi(const UiSubsystemTelemetry& snapshot) noexcept {
    UiSubsystemTelemetry sanitized{};
    size_t rawLen = 0u;
    while (rawLen < UiSubsystemTelemetry::kMaxThemeIdBytes && snapshot.activeThemeId[rawLen] != '\0') {
        ++rawLen;
    }
    SanitizeThemeId(sanitized.activeThemeId, StringView(snapshot.activeThemeId, rawLen));
    sanitized.textLayoutEpoch = snapshot.textLayoutEpoch;
    sanitized.colorEmojiGlyphCount = snapshot.colorEmojiGlyphCount;
    sanitized.virtualListActiveCount = snapshot.virtualListActiveCount;
    sanitized.activeToastCount = snapshot.activeToastCount;

    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.ui = sanitized;
    m_snapshot.uiSequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::Ui);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

uint64_t TelemetryCollector::UpdateUi(StringView activeThemeId, uint64_t textLayoutEpoch, uint32_t colorEmojiGlyphCount,
                                      uint32_t virtualListActiveCount, uint32_t activeToastCount) noexcept {
    UiSubsystemTelemetry snapshot{};
    SanitizeThemeId(snapshot.activeThemeId, activeThemeId);
    snapshot.textLayoutEpoch = textLayoutEpoch;
    snapshot.colorEmojiGlyphCount = colorEmojiGlyphCount;
    snapshot.virtualListActiveCount = virtualListActiveCount;
    snapshot.activeToastCount = activeToastCount;
    return UpdateUi(snapshot);
}

uint64_t TelemetryCollector::UpdateVfx(const VfxSubsystemTelemetry& snapshot) noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.vfx = snapshot;
    m_snapshot.vfxSequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::Vfx);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

uint64_t TelemetryCollector::UpdateScripting(const ScriptHotReloadTelemetry& snapshot) noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.scripting = snapshot;
    m_snapshot.scriptingSequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::Scripting);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

uint64_t TelemetryCollector::UpdateMemoryResidency(const MemoryResidencyTelemetry& snapshot) noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.memoryResidency = snapshot;
    m_snapshot.memoryResidencySequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::MemoryResidency);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

uint64_t TelemetryCollector::UpdateFrameTiming(const FrameTimingTelemetry& snapshot) noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.frameTiming = snapshot;
    m_snapshot.frameTimingSequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::FrameTiming);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

uint64_t TelemetryCollector::UpdateRenderBatchShader(const RenderBatchShaderTelemetry& snapshot) noexcept {
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    const uint64_t seq = NextSequence();
    m_snapshot.renderBatchShader = snapshot;
    m_snapshot.renderBatchShaderSequence = seq;
    m_snapshot.sequence = seq;
    m_snapshot.presentMask |= static_cast<uint32_t>(SubsystemTelemetryMask::RenderBatchShader);
    m_writeEpoch.fetch_add(1u, std::memory_order_acq_rel);
    return seq;
}

SubsystemTelemetrySnapshot TelemetryCollector::CaptureSnapshot() const noexcept {
    SubsystemTelemetrySnapshot copy{};
    for (uint32_t attempt = 0u; attempt < 64u; ++attempt) {
        const uint64_t v0 = m_writeEpoch.load(std::memory_order_acquire);
        if ((v0 & 1u) != 0u) {
            continue;
        }
        copy = m_snapshot;
        const uint64_t v1 = m_writeEpoch.load(std::memory_order_seq_cst);
        if (v0 == v1) {
            return copy;
        }
    }
    return m_snapshot;
}

uint64_t TelemetryCollector::Sequence() const noexcept { return m_sequence.load(std::memory_order_acquire); }

uint32_t TelemetryCollector::PresentMask() const noexcept { return CaptureSnapshot().presentMask; }

size_t TelemetryCollector::ExportJson(char* outBuffer, size_t capacity, bool* outTruncated) const noexcept {
    if (outBuffer == nullptr || capacity == 0u) {
        if (outTruncated != nullptr) {
            *outTruncated = true;
        }
        return 0u;
    }

    const SubsystemTelemetrySnapshot snap = CaptureSnapshot();
    JsonBufferWriter w{outBuffer, capacity, 0u, false};
    w.AppendLiteral("{\"sequence\":");
    w.AppendUInt64Quoted(snap.sequence);

    w.AppendLiteral(",\"jobs\":");
    if (snap.HasJobs()) {
        w.AppendLiteral("{\"sequence\":");
        w.AppendUInt64Quoted(snap.jobsSequence);
        w.AppendLiteral(",\"requestedPolicy\":");
        w.AppendInt32(snap.jobs.requestedPolicy);
        w.AppendLiteral(",\"activeWorkers\":");
        w.AppendUInt32(snap.jobs.activeWorkers);
        w.AppendLiteral(",\"waves\":");
        w.AppendUInt64Quoted(snap.jobs.waves);
        w.AppendLiteral(",\"claimed\":");
        w.AppendUInt64Quoted(snap.jobs.claimed);
        w.AppendLiteral(",\"returned\":");
        w.AppendUInt64Quoted(snap.jobs.returned);
        w.AppendLiteral(",\"stolen\":");
        w.AppendUInt64Quoted(snap.jobs.stolen);
        w.AppendLiteral(",\"queuePeak\":");
        w.AppendUInt32(snap.jobs.queuePeak);
        w.PutChar('}');
    } else {
        w.AppendLiteral("null");
    }

    w.AppendLiteral(",\"uiTheme\":");
    if (snap.HasUi()) {
        w.AppendLiteral("{\"sequence\":");
        w.AppendUInt64Quoted(snap.uiSequence);
        w.AppendLiteral(",\"activeThemeId\":");
        w.AppendJsonString(StringView(snap.ui.activeThemeId));
        w.AppendLiteral(",\"textLayoutEpoch\":");
        w.AppendUInt64Quoted(snap.ui.textLayoutEpoch);
        w.AppendLiteral(",\"colorEmojiGlyphCount\":");
        w.AppendUInt32(snap.ui.colorEmojiGlyphCount);
        w.AppendLiteral(",\"virtualListActiveCount\":");
        w.AppendUInt32(snap.ui.virtualListActiveCount);
        w.AppendLiteral(",\"activeToastCount\":");
        w.AppendUInt32(snap.ui.activeToastCount);
        w.PutChar('}');
    } else {
        w.AppendLiteral("null");
    }

    w.AppendLiteral(",\"vfx\":");
    if (snap.HasVfx()) {
        w.AppendLiteral("{\"sequence\":");
        w.AppendUInt64Quoted(snap.vfxSequence);
        w.AppendLiteral(",\"activeInstances\":");
        w.AppendUInt32(snap.vfx.activeInstances);
        w.AppendLiteral(",\"activeGpuGroups\":");
        w.AppendUInt32(snap.vfx.activeGpuGroups);
        w.AppendLiteral(",\"activeCpuGroups\":");
        w.AppendUInt32(snap.vfx.activeCpuGroups);
        w.AppendLiteral(",\"droppedSpawns\":");
        w.AppendUInt64Quoted(snap.vfx.droppedSpawns);
        w.AppendLiteral(",\"fallbackCount\":");
        w.AppendUInt64Quoted(snap.vfx.fallbackCount);
        w.PutChar('}');
    } else {
        w.AppendLiteral("null");
    }

    w.AppendLiteral(",\"scripting\":");
    if (snap.HasScripting()) {
        w.AppendLiteral("{\"sequence\":");
        w.AppendUInt64Quoted(snap.scriptingSequence);
        w.AppendLiteral(",\"reloadGeneration\":");
        w.AppendUInt64Quoted(snap.scripting.reloadGeneration);
        w.AppendLiteral(",\"lastReloadDurationUs\":");
        w.AppendUInt64Quoted(snap.scripting.lastReloadDurationUs);
        w.AppendLiteral(",\"structuredErrorCount\":");
        w.AppendUInt32(snap.scripting.structuredErrorCount);
        w.AppendLiteral(",\"activeAliasCount\":");
        w.AppendUInt32(snap.scripting.activeAliasCount);
        w.PutChar('}');
    } else {
        w.AppendLiteral("null");
    }

    if (snap.HasMemoryResidency()) {
        w.AppendLiteral(",\"memoryResidency\":{\"sequence\":");
        w.AppendUInt64Quoted(snap.memoryResidencySequence);
        w.AppendLiteral(",\"totalActiveBytes\":");
        w.AppendUInt64Quoted(snap.memoryResidency.totalActiveBytes);
        w.AppendLiteral(",\"globalPeakBytes\":");
        w.AppendUInt64Quoted(snap.memoryResidency.globalPeakBytes);
        w.AppendLiteral(",\"liveAllocCount\":");
        w.AppendUInt64Quoted(snap.memoryResidency.liveAllocCount);
        w.AppendLiteral(",\"refusedFreeRetries\":");
        w.AppendUInt64Quoted(snap.memoryResidency.refusedFreeRetries);
        w.AppendLiteral(",\"lastTrimReclaimedBytes\":");
        w.AppendUInt64Quoted(snap.memoryResidency.lastTrimReclaimedBytes);
        w.AppendLiteral(",\"lastTrimSkippedPinnedPools\":");
        w.AppendUInt32(snap.memoryResidency.lastTrimSkippedPinnedPools);
        w.AppendLiteral(",\"sizeHistogram\":[");
        for (size_t i = 0u; i < MemoryResidencyTelemetry::kSizeHistogramBuckets; ++i) {
            if (i > 0u) {
                w.PutChar(',');
            }
            w.AppendUInt64Quoted(snap.memoryResidency.sizeHistogram[i]);
        }
        w.AppendLiteral("]}");
    }

    if (snap.HasFrameTiming()) {
        w.AppendLiteral(",\"frameTiming\":{\"sequence\":");
        w.AppendUInt64Quoted(snap.frameTimingSequence);
        w.AppendLiteral(",\"p50Us\":");
        w.AppendUInt64Quoted(snap.frameTiming.p50Us);
        w.AppendLiteral(",\"p95Us\":");
        w.AppendUInt64Quoted(snap.frameTiming.p95Us);
        w.AppendLiteral(",\"p99Us\":");
        w.AppendUInt64Quoted(snap.frameTiming.p99Us);
        w.AppendLiteral(",\"maxUs\":");
        w.AppendUInt64Quoted(snap.frameTiming.maxUs);
        w.AppendLiteral(",\"meanUs\":");
        w.AppendUInt64Quoted(snap.frameTiming.meanUs);
        w.AppendLiteral(",\"sampleCount\":");
        w.AppendUInt32(snap.frameTiming.sampleCount);
        w.AppendLiteral(",\"hitstopActive\":");
        w.AppendLiteral(snap.frameTiming.hitstopActive ? "true" : "false");
        w.AppendLiteral(",\"timeScaleMilli\":");
        w.AppendUInt32(snap.frameTiming.timeScaleMilli);
        w.PutChar('}');
    }

    if (snap.HasRenderBatchShader()) {
        w.AppendLiteral(",\"renderBatchShader\":{\"sequence\":");
        w.AppendUInt64Quoted(snap.renderBatchShaderSequence);
        w.AppendLiteral(",\"totalBatches\":");
        w.AppendUInt32(snap.renderBatchShader.totalBatches);
        w.AppendLiteral(",\"mergedDrawCalls\":");
        w.AppendUInt32(snap.renderBatchShader.mergedDrawCalls);
        w.AppendLiteral(",\"breaksByTexture\":");
        w.AppendUInt32(snap.renderBatchShader.breaksByTexture);
        w.AppendLiteral(",\"breaksByPipeline\":");
        w.AppendUInt32(snap.renderBatchShader.breaksByPipeline);
        w.AppendLiteral(",\"breaksByBlend\":");
        w.AppendUInt32(snap.renderBatchShader.breaksByBlend);
        w.AppendLiteral(",\"breaksByScissorClip\":");
        w.AppendUInt32(snap.renderBatchShader.breaksByScissorClip);
        w.AppendLiteral(",\"psoCacheHits\":");
        w.AppendUInt64Quoted(snap.renderBatchShader.psoCacheHits);
        w.AppendLiteral(",\"psoPrewarmHits\":");
        w.AppendUInt64Quoted(snap.renderBatchShader.psoPrewarmHits);
        w.AppendLiteral(",\"psoColdCompiles\":");
        w.AppendUInt64Quoted(snap.renderBatchShader.psoColdCompiles);
        w.AppendLiteral(",\"psoMaxColdCompileUs\":");
        w.AppendUInt64Quoted(snap.renderBatchShader.psoMaxColdCompileUs);
        w.PutChar('}');
    }

    w.PutChar('}');
    w.Finish();
    if (outTruncated != nullptr) {
        *outTruncated = w.truncated;
    }
    return w.written;
}
#endif

} // namespace nova::diag
