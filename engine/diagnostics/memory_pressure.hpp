#pragma once

#include <stddef.h>
#include <stdint.h>

#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::diag {

// Domain-tagged memory accounting (DIAG-04, docs/diagnostics.md §3.2).
// RHI_GPU_Est is tracked in its own GPU estimate ledger and is NEVER summed
// with CPU allocated bytes.
enum class MemoryTag : uint8_t {
    Core = 0,
    Scene,
    ComponentPool,
    Script,
    RHI_CPU,
    RHI_GPU_Est,
    Render2D,
    UI,
    GlyphAtlas,
    Asset,
    Animation,
    VFX,
    Save,
    TempFrame,
    Diagnostics,
    Count,
};

inline constexpr size_t kMemoryTagCount = static_cast<size_t>(MemoryTag::Count);
inline constexpr uint64_t kDiagnosticsSelfBudgetBytes = UINT64_C(8) * 1024u * 1024u;

[[nodiscard]] const char* MemoryTagName(MemoryTag tag) noexcept;
[[nodiscard]] constexpr bool IsGpuEstimateTag(MemoryTag tag) noexcept { return tag == MemoryTag::RHI_GPU_Est; }

struct MemoryTagStats {
    uint64_t allocatedBytesTotal = 0;
    uint64_t freedBytesTotal = 0;
    uint64_t liveBytes = 0;
    uint64_t pendingFenceBytes = 0;
    uint64_t highWaterBytes = 0;
    uint64_t allocCount = 0;
    uint64_t freeCount = 0;
    uint64_t failureCount = 0;

    [[nodiscard]] constexpr bool IsBalanced() const noexcept {
        return allocatedBytesTotal >= freedBytesTotal && (allocatedBytesTotal - freedBytesTotal) == liveBytes &&
               pendingFenceBytes <= liveBytes;
    }
};

struct MemoryGlobalSummary {
    uint64_t cpuLiveBytes = 0;
    uint64_t cpuPendingFenceBytes = 0;
    uint64_t cpuHighWaterBytes = 0;
    uint64_t gpuEstLiveBytes = 0;
    uint64_t gpuEstPendingFenceBytes = 0;
    uint64_t gpuEstHighWaterBytes = 0;
    uint64_t diagnosticsLiveBytes = 0;
    uint64_t diagnosticsHighWaterBytes = 0;
    bool diagnosticsWithinBudget = true;
};

struct MemoryDomainSnapshot {
    MemoryTagStats tags[kMemoryTagCount]{};
    MemoryGlobalSummary global{};
    bool allBalanced = true;
};

// Zero-allocation fixed-storage tag ledger.
// Invariant for every tag:
//   allocatedBytesTotal - freedBytesTotal == liveBytes
//   pendingFenceBytes <= liveBytes (pending fence bytes remain occupied until fence completes)
// Global high-water marks track the simultaneous total, never the sum of per-tag peaks.
class MemoryTagRegistry {
public:
    MemoryTagRegistry() noexcept = default;

    void Reset() noexcept;

    [[nodiscard]] ErrorCode RecordAlloc(MemoryTag tag, uint64_t bytes) noexcept;
    [[nodiscard]] ErrorCode RecordFree(MemoryTag tag, uint64_t bytes) noexcept;

    // Marks bytes as queued for deferred release awaiting a GPU fence or active
    // snapshot reader release. Bytes remain part of liveBytes until OnFenceCompleted.
    [[nodiscard]] ErrorCode MarkPendingFence(MemoryTag tag, uint64_t bytes) noexcept;

    // Called once the fence/reader completes: transitions pendingFenceBytes to freed.
    [[nodiscard]] ErrorCode OnFenceCompleted(MemoryTag tag, uint64_t bytes) noexcept;

    void RecordFailure(MemoryTag tag) noexcept;

    [[nodiscard]] MemoryTagStats TagStats(MemoryTag tag) const noexcept;
    [[nodiscard]] MemoryGlobalSummary GlobalSummary() const noexcept;
    [[nodiscard]] MemoryDomainSnapshot CaptureSnapshot() const noexcept;
    [[nodiscard]] bool VerifyBalance(MemoryTag tag) const noexcept;
    [[nodiscard]] bool VerifyAllBalances() const noexcept;
    [[nodiscard]] bool IsDiagnosticsWithinBudget() const noexcept;

private:
    static bool IsValidTag(MemoryTag tag) noexcept { return static_cast<size_t>(tag) < kMemoryTagCount; }
    void RecomputeGlobals() noexcept;

    MemoryTagStats m_tags[kMemoryTagCount]{};
    uint64_t m_cpuLiveBytes = 0;
    uint64_t m_cpuPendingFenceBytes = 0;
    uint64_t m_cpuHighWaterBytes = 0;
    uint64_t m_gpuEstLiveBytes = 0;
    uint64_t m_gpuEstPendingFenceBytes = 0;
    uint64_t m_gpuEstHighWaterBytes = 0;
};

enum class PressureLevel : uint8_t {
    Normal = 0,
    Soft = 1,
    Hard = 2,
};

struct MemoryBudgetConfig {
    uint64_t softThresholdBytes = 0;
    uint64_t hardThresholdBytes = 0;
};

struct ReclaimRequest {
    PressureLevel level = PressureLevel::Soft;
    uint64_t targetReleaseBytes = 0;
    uint64_t currentOccupiedBytes = 0;
    uint64_t budgetLimitBytes = 0;
};

// Three distinct byte figures required by DIAG-04 & docs/diagnostics.md §3.2:
// - requestedReleaseBytes: how many bytes the callback attempted to release
// - reclaimedNowBytes: bytes actually freed immediately and returned to available budget
// - pendingFenceBytes: bytes still held by in-flight GPU fences or pinned snapshots
//   (MUST NOT be freed early and MUST NOT be counted as available budget)
struct ReclaimCallbackResult {
    MemoryTag tag = MemoryTag::Core;
    int32_t priority = 0;
    char name[32]{};
    uint64_t requestedReleaseBytes = 0;
    uint64_t reclaimedNowBytes = 0;
    uint64_t pendingFenceBytes = 0;
    uint32_t refusedPinnedObjects = 0;
    ErrorCode status = ErrorCode::Ok;
};

using ReclaimCallbackFn = ReclaimCallbackResult (*)(void* userData, const ReclaimRequest& request,
                                                    MemoryTagRegistry& registry) noexcept;

struct ReclaimPassSummary {
    static constexpr size_t kMaxCallbacks = 32;

    PressureLevel levelBefore = PressureLevel::Normal;
    PressureLevel levelAfter = PressureLevel::Normal;
    uint64_t cpuLiveBeforeBytes = 0;
    uint64_t cpuLiveAfterBytes = 0;
    uint64_t cpuPendingFenceBeforeBytes = 0;
    uint64_t cpuPendingFenceAfterBytes = 0;
    uint64_t targetReleaseBytes = 0;
    uint64_t totalRequestedReleaseBytes = 0;
    uint64_t totalReclaimedNowBytes = 0;
    uint64_t totalPendingFenceBytes = 0;
    uint32_t callbacksInvoked = 0;
    uint32_t callbacksFailedOrRefused = 0;
    uint32_t totalRefusedPinnedObjects = 0;
    bool hardAdmissionRejected = false;
    ReclaimCallbackResult entries[kMaxCallbacks]{};
    MemoryDomainSnapshot beforeSnapshot{};
    MemoryDomainSnapshot afterSnapshot{};
};

// Soft/Hard memory pressure controller with deterministic priority-ordered reclaim
// callbacks and reentrancy guard (prohibiting recursive reclaim from inside allocators).
class MemoryPressureController {
public:
    static constexpr size_t kMaxCallbacks = ReclaimPassSummary::kMaxCallbacks;

    MemoryPressureController() noexcept = default;

    [[nodiscard]] ErrorCode Configure(const MemoryBudgetConfig& config) noexcept;
    [[nodiscard]] MemoryBudgetConfig Config() const noexcept { return m_config; }

    // Lower priority integer executes first; ties break by registration order.
    [[nodiscard]] ErrorCode RegisterCallback(MemoryTag tag, int32_t priority, StringView name, ReclaimCallbackFn fn,
                                             void* userData) noexcept;
    void ClearCallbacks() noexcept;
    [[nodiscard]] size_t CallbackCount() const noexcept { return m_callbackCount; }

    [[nodiscard]] PressureLevel ClassifyPressure(const MemoryTagRegistry& registry) const noexcept;

    // Evaluates pressure and runs registered callbacks in deterministic priority order.
    // Returns InvalidState if invoked recursively from within a reclaim callback.
    [[nodiscard]] ErrorCode EvaluateAndReclaim(MemoryTagRegistry& registry, ReclaimPassSummary& outSummary) noexcept;

    // Under Hard pressure, rejects non-critical allocations that would exceed hardThresholdBytes.
    // Pending-fence bytes remain counted as occupied capacity and are NEVER double-counted as free.
    [[nodiscard]] bool CanAdmitNonCriticalAllocation(const MemoryTagRegistry& registry,
                                                     uint64_t requestedBytes) const noexcept;

private:
    struct CallbackEntry {
        MemoryTag tag = MemoryTag::Core;
        int32_t priority = 0;
        uint32_t registrationOrder = 0;
        char name[32]{};
        ReclaimCallbackFn fn = nullptr;
        void* userData = nullptr;
    };

    MemoryBudgetConfig m_config{};
    CallbackEntry m_callbacks[kMaxCallbacks]{};
    size_t m_callbackCount = 0;
    uint32_t m_nextOrder = 0;
    bool m_inReclaim = false;
};

} // namespace nova::diag
