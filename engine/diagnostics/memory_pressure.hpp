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
               pendingFenceBytes <= liveBytes && highWaterBytes >= liveBytes;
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

[[nodiscard]] constexpr bool IsValidPressureLevel(PressureLevel level) noexcept {
    return level == PressureLevel::Normal || level == PressureLevel::Soft || level == PressureLevel::Hard;
}

[[nodiscard]] constexpr const char* PressureLevelName(PressureLevel level) noexcept {
    switch (level) {
        case PressureLevel::Normal:
            return "Normal";
        case PressureLevel::Soft:
            return "Soft";
        case PressureLevel::Hard:
            return "Hard";
    }
    return "Unknown";
}

struct MemoryBudgetConfig {
    uint64_t softThresholdBytes = 0;
    uint64_t hardThresholdBytes = 0;
};

// Dual-threshold hysteresis configuration preventing Soft/Hard chatter when occupancy
// oscillates near budget boundaries. Valid invariant:
//   0 < softExitBytes <= softEnterBytes <= hardEnterBytes
//   0 < softExitBytes <= hardExitBytes <= hardEnterBytes
struct MemoryPressureHysteresisConfig {
    uint64_t softEnterBytes = 0;
    uint64_t softExitBytes = 0;
    uint64_t hardEnterBytes = 0;
    uint64_t hardExitBytes = 0;
};

[[nodiscard]] constexpr bool IsValidPressureHysteresisConfig(const MemoryPressureHysteresisConfig& config) noexcept {
    return config.softExitBytes > 0u && config.softEnterBytes > 0u && config.hardExitBytes > 0u &&
           config.hardEnterBytes > 0u && config.softExitBytes <= config.softEnterBytes &&
           config.hardExitBytes <= config.hardEnterBytes && config.softEnterBytes <= config.hardEnterBytes &&
           config.softExitBytes <= config.hardExitBytes;
}

// Pure hysteresis transition function for memory pressure levels.
// Invalid config fails closed to PressureLevel::Normal; invalid currentLevel falls back
// to enter-threshold classification without UB.
[[nodiscard]] constexpr PressureLevel ClassifyPressureWithHysteresis(
        PressureLevel currentLevel, uint64_t occupiedBytes, const MemoryPressureHysteresisConfig& config) noexcept {
    if (!IsValidPressureHysteresisConfig(config)) {
        return PressureLevel::Normal;
    }
    if (occupiedBytes >= config.hardEnterBytes) {
        return PressureLevel::Hard;
    }
    switch (currentLevel) {
        case PressureLevel::Hard:
            if (occupiedBytes >= config.hardExitBytes) {
                return PressureLevel::Hard;
            }
            return (occupiedBytes >= config.softExitBytes) ? PressureLevel::Soft : PressureLevel::Normal;
        case PressureLevel::Soft:
            return (occupiedBytes >= config.softExitBytes) ? PressureLevel::Soft : PressureLevel::Normal;
        case PressureLevel::Normal:
            return (occupiedBytes >= config.softEnterBytes) ? PressureLevel::Soft : PressureLevel::Normal;
    }
    return (occupiedBytes >= config.softEnterBytes) ? PressureLevel::Soft : PressureLevel::Normal;
}

// Header-only stateful hysteresis tracker (zero allocation, ABI-neutral opt-in companion
// to MemoryPressureController). Tracks CPU live occupancy only; GPU estimate bytes are never mixed.
class MemoryPressureHysteresis {
public:
    constexpr MemoryPressureHysteresis() noexcept = default;

    [[nodiscard]] constexpr ErrorCode Configure(const MemoryPressureHysteresisConfig& config) noexcept {
        if (!IsValidPressureHysteresisConfig(config)) {
            return ErrorCode::InvalidArgument;
        }
        m_config = config;
        m_configured = true;
        return ErrorCode::Ok;
    }

    constexpr void Reset() noexcept {
        m_currentLevel = PressureLevel::Normal;
        m_transitionCount = 0;
    }

    [[nodiscard]] constexpr PressureLevel Update(uint64_t occupiedBytes) noexcept {
        if (!m_configured) {
            return PressureLevel::Normal;
        }
        const PressureLevel next = ClassifyPressureWithHysteresis(m_currentLevel, occupiedBytes, m_config);
        if (next != m_currentLevel) {
            m_currentLevel = next;
            if (m_transitionCount < UINT64_MAX) {
                ++m_transitionCount;
            }
        }
        return m_currentLevel;
    }

    [[nodiscard]] PressureLevel Update(const MemoryTagRegistry& registry) noexcept {
        return Update(registry.GlobalSummary().cpuLiveBytes);
    }

    [[nodiscard]] constexpr PressureLevel CurrentLevel() const noexcept { return m_currentLevel; }
    [[nodiscard]] constexpr uint64_t TransitionCount() const noexcept { return m_transitionCount; }
    [[nodiscard]] constexpr bool IsConfigured() const noexcept { return m_configured; }
    [[nodiscard]] constexpr MemoryPressureHysteresisConfig Config() const noexcept { return m_config; }

private:
    MemoryPressureHysteresisConfig m_config{};
    PressureLevel m_currentLevel = PressureLevel::Normal;
    bool m_configured = false;
    uint64_t m_transitionCount = 0;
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
