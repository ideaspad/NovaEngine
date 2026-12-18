#include "memory_pressure.hpp"

#include <limits>
#include <string.h>
#include <type_traits>

namespace nova::diag {
namespace {

bool AddCheckedU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > std::numeric_limits<uint64_t>::max() - a) {
        return false;
    }
    out = a + b;
    return true;
}

void CopyBoundedName(char (&dst)[32], StringView src) noexcept {
    memset(dst, 0, sizeof(dst));
    const size_t n = src.Size() < (sizeof(dst) - 1) ? src.Size() : (sizeof(dst) - 1);
    if (n > 0 && src.Data() != nullptr) {
        memcpy(dst, src.Data(), n);
    }
    dst[n] = '\0';
}

} // namespace

const char* MemoryTagName(MemoryTag tag) noexcept {
    switch (tag) {
        case MemoryTag::Core:
            return "Core";
        case MemoryTag::Scene:
            return "Scene";
        case MemoryTag::ComponentPool:
            return "ComponentPool";
        case MemoryTag::Script:
            return "Script";
        case MemoryTag::RHI_CPU:
            return "RHI_CPU";
        case MemoryTag::RHI_GPU_Est:
            return "RHI_GPU_Est";
        case MemoryTag::Render2D:
            return "Render2D";
        case MemoryTag::UI:
            return "UI";
        case MemoryTag::GlyphAtlas:
            return "GlyphAtlas";
        case MemoryTag::Asset:
            return "Asset";
        case MemoryTag::Animation:
            return "Animation";
        case MemoryTag::VFX:
            return "VFX";
        case MemoryTag::Save:
            return "Save";
        case MemoryTag::TempFrame:
            return "TempFrame";
        case MemoryTag::Diagnostics:
            return "Diagnostics";
        case MemoryTag::Count:
            return "Invalid";
    }
    return "Unknown";
}

void MemoryTagRegistry::Reset() noexcept {
    for (size_t i = 0; i < kMemoryTagCount; ++i) {
        m_tags[i] = MemoryTagStats{};
    }
    m_cpuLiveBytes = 0;
    m_cpuPendingFenceBytes = 0;
    m_cpuHighWaterBytes = 0;
    m_gpuEstLiveBytes = 0;
    m_gpuEstPendingFenceBytes = 0;
    m_gpuEstHighWaterBytes = 0;
}

ErrorCode MemoryTagRegistry::RecordAlloc(MemoryTag tag, uint64_t bytes) noexcept {
    if (!IsValidTag(tag)) {
        return ErrorCode::InvalidArgument;
    }
    MemoryTagStats& stats = m_tags[static_cast<size_t>(tag)];
    uint64_t nextAllocated = 0;
    uint64_t nextLive = 0;
    if (!AddCheckedU64(stats.allocatedBytesTotal, bytes, nextAllocated) ||
        !AddCheckedU64(stats.liveBytes, bytes, nextLive)) {
        ++stats.failureCount;
        return ErrorCode::Overflow;
    }
    if (IsGpuEstimateTag(tag)) {
        uint64_t probeGlobal = 0;
        if (!AddCheckedU64(m_gpuEstLiveBytes, bytes, probeGlobal)) {
            ++stats.failureCount;
            return ErrorCode::Overflow;
        }
    } else {
        uint64_t probeGlobal = 0;
        if (!AddCheckedU64(m_cpuLiveBytes, bytes, probeGlobal)) {
            ++stats.failureCount;
            return ErrorCode::Overflow;
        }
    }

    stats.allocatedBytesTotal = nextAllocated;
    stats.liveBytes = nextLive;
    if (stats.liveBytes > stats.highWaterBytes) {
        stats.highWaterBytes = stats.liveBytes;
    }
    if (stats.allocCount < std::numeric_limits<uint64_t>::max()) {
        ++stats.allocCount;
    }
    RecomputeGlobals();
    return ErrorCode::Ok;
}

ErrorCode MemoryTagRegistry::RecordFree(MemoryTag tag, uint64_t bytes) noexcept {
    if (!IsValidTag(tag)) {
        return ErrorCode::InvalidArgument;
    }
    MemoryTagStats& stats = m_tags[static_cast<size_t>(tag)];
    // Cannot free bytes that are currently pinned behind an active pending fence,
    // nor more than liveBytes.
    if (bytes > stats.liveBytes || (stats.liveBytes - bytes) < stats.pendingFenceBytes) {
        ++stats.failureCount;
        return ErrorCode::InvalidState;
    }
    uint64_t nextFreed = 0;
    if (!AddCheckedU64(stats.freedBytesTotal, bytes, nextFreed)) {
        ++stats.failureCount;
        return ErrorCode::Overflow;
    }
    stats.freedBytesTotal = nextFreed;
    stats.liveBytes -= bytes;
    if (stats.freeCount < std::numeric_limits<uint64_t>::max()) {
        ++stats.freeCount;
    }
    RecomputeGlobals();
    return ErrorCode::Ok;
}

ErrorCode MemoryTagRegistry::MarkPendingFence(MemoryTag tag, uint64_t bytes) noexcept {
    if (!IsValidTag(tag)) {
        return ErrorCode::InvalidArgument;
    }
    MemoryTagStats& stats = m_tags[static_cast<size_t>(tag)];
    uint64_t nextPending = 0;
    if (!AddCheckedU64(stats.pendingFenceBytes, bytes, nextPending) || nextPending > stats.liveBytes) {
        ++stats.failureCount;
        return ErrorCode::InvalidState;
    }
    stats.pendingFenceBytes = nextPending;
    RecomputeGlobals();
    return ErrorCode::Ok;
}

ErrorCode MemoryTagRegistry::OnFenceCompleted(MemoryTag tag, uint64_t bytes) noexcept {
    if (!IsValidTag(tag)) {
        return ErrorCode::InvalidArgument;
    }
    MemoryTagStats& stats = m_tags[static_cast<size_t>(tag)];
    if (bytes > stats.pendingFenceBytes || bytes > stats.liveBytes) {
        ++stats.failureCount;
        return ErrorCode::InvalidState;
    }
    uint64_t nextFreed = 0;
    if (!AddCheckedU64(stats.freedBytesTotal, bytes, nextFreed)) {
        ++stats.failureCount;
        return ErrorCode::Overflow;
    }
    stats.pendingFenceBytes -= bytes;
    stats.freedBytesTotal = nextFreed;
    stats.liveBytes -= bytes;
    if (stats.freeCount < std::numeric_limits<uint64_t>::max()) {
        ++stats.freeCount;
    }
    RecomputeGlobals();
    return ErrorCode::Ok;
}

void MemoryTagRegistry::RecordFailure(MemoryTag tag) noexcept {
    if (!IsValidTag(tag)) {
        return;
    }
    MemoryTagStats& stats = m_tags[static_cast<size_t>(tag)];
    if (stats.failureCount < std::numeric_limits<uint64_t>::max()) {
        ++stats.failureCount;
    }
}

MemoryTagStats MemoryTagRegistry::TagStats(MemoryTag tag) const noexcept {
    if (!IsValidTag(tag)) {
        return MemoryTagStats{};
    }
    return m_tags[static_cast<size_t>(tag)];
}

MemoryGlobalSummary MemoryTagRegistry::GlobalSummary() const noexcept {
    MemoryGlobalSummary summary{};
    summary.cpuLiveBytes = m_cpuLiveBytes;
    summary.cpuPendingFenceBytes = m_cpuPendingFenceBytes;
    summary.cpuHighWaterBytes = m_cpuHighWaterBytes;
    summary.gpuEstLiveBytes = m_gpuEstLiveBytes;
    summary.gpuEstPendingFenceBytes = m_gpuEstPendingFenceBytes;
    summary.gpuEstHighWaterBytes = m_gpuEstHighWaterBytes;
    const MemoryTagStats& diagStats = m_tags[static_cast<size_t>(MemoryTag::Diagnostics)];
    summary.diagnosticsLiveBytes = diagStats.liveBytes;
    summary.diagnosticsHighWaterBytes = diagStats.highWaterBytes;
    summary.diagnosticsWithinBudget = (diagStats.highWaterBytes <= kDiagnosticsSelfBudgetBytes);
    return summary;
}

MemoryDomainSnapshot MemoryTagRegistry::CaptureSnapshot() const noexcept {
    MemoryDomainSnapshot snap{};
    snap.allBalanced = true;
    for (size_t i = 0; i < kMemoryTagCount; ++i) {
        snap.tags[i] = m_tags[i];
        if (!m_tags[i].IsBalanced()) {
            snap.allBalanced = false;
        }
    }
    snap.global = GlobalSummary();
    return snap;
}

bool MemoryTagRegistry::VerifyBalance(MemoryTag tag) const noexcept {
    if (!IsValidTag(tag)) {
        return false;
    }
    return m_tags[static_cast<size_t>(tag)].IsBalanced();
}

bool MemoryTagRegistry::VerifyAllBalances() const noexcept {
    for (size_t i = 0; i < kMemoryTagCount; ++i) {
        if (!m_tags[i].IsBalanced()) {
            return false;
        }
    }
    return true;
}

bool MemoryTagRegistry::IsDiagnosticsWithinBudget() const noexcept {
    return m_tags[static_cast<size_t>(MemoryTag::Diagnostics)].highWaterBytes <= kDiagnosticsSelfBudgetBytes;
}

void MemoryTagRegistry::RecomputeGlobals() noexcept {
    uint64_t cpuLive = 0;
    uint64_t cpuPending = 0;
    uint64_t gpuLive = 0;
    uint64_t gpuPending = 0;
    for (size_t i = 0; i < kMemoryTagCount; ++i) {
        const MemoryTag tag = static_cast<MemoryTag>(i);
        if (IsGpuEstimateTag(tag)) {
            gpuLive += m_tags[i].liveBytes;
            gpuPending += m_tags[i].pendingFenceBytes;
        } else {
            cpuLive += m_tags[i].liveBytes;
            cpuPending += m_tags[i].pendingFenceBytes;
        }
    }
    m_cpuLiveBytes = cpuLive;
    m_cpuPendingFenceBytes = cpuPending;
    if (m_cpuLiveBytes > m_cpuHighWaterBytes) {
        m_cpuHighWaterBytes = m_cpuLiveBytes;
    }
    m_gpuEstLiveBytes = gpuLive;
    m_gpuEstPendingFenceBytes = gpuPending;
    if (m_gpuEstLiveBytes > m_gpuEstHighWaterBytes) {
        m_gpuEstHighWaterBytes = m_gpuEstLiveBytes;
    }
}

ErrorCode MemoryPressureController::Configure(const MemoryBudgetConfig& config) noexcept {
    if (config.softThresholdBytes == 0 || config.hardThresholdBytes == 0 ||
        config.softThresholdBytes > config.hardThresholdBytes) {
        return ErrorCode::InvalidArgument;
    }
    m_config = config;
    return ErrorCode::Ok;
}

ErrorCode MemoryPressureController::RegisterCallback(MemoryTag tag, int32_t priority, StringView name,
                                                     ReclaimCallbackFn fn, void* userData) noexcept {
    if (fn == nullptr || static_cast<size_t>(tag) >= kMemoryTagCount) {
        return ErrorCode::InvalidArgument;
    }
    if (m_callbackCount >= kMaxCallbacks) {
        return ErrorCode::OutOfCapacity;
    }
    CallbackEntry entry{};
    entry.tag = tag;
    entry.priority = priority;
    entry.registrationOrder = m_nextOrder++;
    CopyBoundedName(entry.name, name);
    entry.fn = fn;
    entry.userData = userData;

    // Insertion sort by (priority ascending, registrationOrder ascending).
    size_t insertPos = m_callbackCount;
    while (insertPos > 0) {
        const CallbackEntry& prev = m_callbacks[insertPos - 1];
        const bool shouldComeAfter = (prev.priority < entry.priority) ||
                                     (prev.priority == entry.priority && prev.registrationOrder < entry.registrationOrder);
        if (shouldComeAfter) {
            break;
        }
        m_callbacks[insertPos] = prev;
        --insertPos;
    }
    m_callbacks[insertPos] = entry;
    ++m_callbackCount;
    return ErrorCode::Ok;
}

void MemoryPressureController::ClearCallbacks() noexcept {
    m_callbackCount = 0;
    m_nextOrder = 0;
}

PressureLevel MemoryPressureController::ClassifyPressure(const MemoryTagRegistry& registry) const noexcept {
    if (m_config.hardThresholdBytes == 0) {
        return PressureLevel::Normal;
    }
    const uint64_t occupied = registry.GlobalSummary().cpuLiveBytes;
    if (occupied >= m_config.hardThresholdBytes) {
        return PressureLevel::Hard;
    }
    if (occupied >= m_config.softThresholdBytes) {
        return PressureLevel::Soft;
    }
    return PressureLevel::Normal;
}

ErrorCode MemoryPressureController::EvaluateAndReclaim(MemoryTagRegistry& registry,
                                                       ReclaimPassSummary& outSummary) noexcept {
    if (m_inReclaim) {
        return ErrorCode::InvalidState;
    }
    if (m_config.softThresholdBytes == 0 || m_config.hardThresholdBytes == 0) {
        return ErrorCode::InvalidState;
    }

    m_inReclaim = true;
    static_assert(std::is_trivially_copyable_v<ReclaimPassSummary>);
    memset(&outSummary, 0, sizeof(outSummary));
    outSummary.beforeSnapshot.allBalanced = true;
    outSummary.beforeSnapshot.global.diagnosticsWithinBudget = true;
    outSummary.afterSnapshot.allBalanced = true;
    outSummary.afterSnapshot.global.diagnosticsWithinBudget = true;
    outSummary.beforeSnapshot = registry.CaptureSnapshot();
    outSummary.cpuLiveBeforeBytes = outSummary.beforeSnapshot.global.cpuLiveBytes;
    outSummary.cpuPendingFenceBeforeBytes = outSummary.beforeSnapshot.global.cpuPendingFenceBytes;
    outSummary.levelBefore = ClassifyPressure(registry);

    if (outSummary.levelBefore == PressureLevel::Normal) {
        outSummary.afterSnapshot = outSummary.beforeSnapshot;
        outSummary.cpuLiveAfterBytes = outSummary.cpuLiveBeforeBytes;
        outSummary.cpuPendingFenceAfterBytes = outSummary.cpuPendingFenceBeforeBytes;
        outSummary.levelAfter = PressureLevel::Normal;
        m_inReclaim = false;
        return ErrorCode::Ok;
    }

    const uint64_t targetThreshold = m_config.softThresholdBytes;
    const uint64_t initialTarget =
            (outSummary.cpuLiveBeforeBytes > targetThreshold) ? (outSummary.cpuLiveBeforeBytes - targetThreshold) : 0;
    outSummary.targetReleaseBytes = initialTarget;

    uint64_t remainingTarget = initialTarget;
    for (size_t i = 0; i < m_callbackCount; ++i) {
        const CallbackEntry& cb = m_callbacks[i];
        const MemoryGlobalSummary currentGlobal = registry.GlobalSummary();
        const uint64_t liveBeforeCb = currentGlobal.cpuLiveBytes;

        ReclaimRequest req{};
        req.level = ClassifyPressure(registry);
        req.targetReleaseBytes = remainingTarget;
        req.currentOccupiedBytes = liveBeforeCb;
        req.budgetLimitBytes =
                (req.level == PressureLevel::Hard) ? m_config.hardThresholdBytes : m_config.softThresholdBytes;

        ReclaimCallbackResult res = cb.fn(cb.userData, req, registry);
        res.tag = cb.tag;
        res.priority = cb.priority;
        memcpy(res.name, cb.name, sizeof(res.name));

        // Verify reclaimedNowBytes against actual live byte reduction so a buggy
        // callback cannot double-count pendingFenceBytes as reclaimed budget.
        const uint64_t liveAfterCb = registry.GlobalSummary().cpuLiveBytes;
        const uint64_t actualReduction = (liveBeforeCb > liveAfterCb) ? (liveBeforeCb - liveAfterCb) : 0;
        if (res.reclaimedNowBytes > actualReduction) {
            res.reclaimedNowBytes = actualReduction;
        }

        outSummary.entries[outSummary.callbacksInvoked] = res;
        ++outSummary.callbacksInvoked;
        outSummary.totalRequestedReleaseBytes += res.requestedReleaseBytes;
        outSummary.totalReclaimedNowBytes += res.reclaimedNowBytes;
        outSummary.totalPendingFenceBytes += res.pendingFenceBytes;
        outSummary.totalRefusedPinnedObjects += res.refusedPinnedObjects;
        if (res.status != ErrorCode::Ok || res.refusedPinnedObjects > 0) {
            ++outSummary.callbacksFailedOrRefused;
        }

        // Only bytes ACTUALLY reclaimed now count toward relieving remaining target!
        if (res.reclaimedNowBytes >= remainingTarget) {
            remainingTarget = 0;
            if (ClassifyPressure(registry) == PressureLevel::Normal) {
                break;
            }
        } else {
            remainingTarget -= res.reclaimedNowBytes;
        }
    }

    outSummary.afterSnapshot = registry.CaptureSnapshot();
    outSummary.cpuLiveAfterBytes = outSummary.afterSnapshot.global.cpuLiveBytes;
    outSummary.cpuPendingFenceAfterBytes = outSummary.afterSnapshot.global.cpuPendingFenceBytes;
    outSummary.levelAfter = ClassifyPressure(registry);
    outSummary.hardAdmissionRejected = (outSummary.levelAfter == PressureLevel::Hard);
    m_inReclaim = false;
    return ErrorCode::Ok;
}

bool MemoryPressureController::CanAdmitNonCriticalAllocation(const MemoryTagRegistry& registry,
                                                             uint64_t requestedBytes) const noexcept {
    if (m_config.hardThresholdBytes == 0) {
        return true;
    }
    const MemoryGlobalSummary summary = registry.GlobalSummary();
    // cpuLiveBytes includes cpuPendingFenceBytes; pending-fence bytes are NEVER
    // treated as available capacity until their fence completes.
    if (summary.cpuLiveBytes >= m_config.hardThresholdBytes) {
        return false;
    }
    uint64_t projected = 0;
    if (!AddCheckedU64(summary.cpuLiveBytes, requestedBytes, projected)) {
        return false;
    }
    return projected <= m_config.hardThresholdBytes;
}

} // namespace nova::diag
