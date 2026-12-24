#pragma once

#include <stddef.h>
#include <stdint.h>
#include <atomic>

#include "diag_profile.hpp"
#include "memory/allocator.hpp"
#include "memory_pressure.hpp"
#include "sequence/error.hpp"
#include "text/string_view.hpp"

namespace nova::diag {

struct MetricValue {
    MetricState state = MetricState::Unavailable;
    UnavailableReason reason = UnavailableReason::NoSamples;
    double value = 0.0;
    uint64_t sampleCount = 0;

    [[nodiscard]] constexpr bool IsAvailable() const noexcept { return state == MetricState::Available; }

    [[nodiscard]] static constexpr MetricValue Available(double v, uint64_t count = 1) noexcept {
        MetricValue m{};
        m.state = MetricState::Available;
        m.reason = UnavailableReason::None;
        m.value = v;
        m.sampleCount = count;
        return m;
    }

    [[nodiscard]] static constexpr MetricValue Unavailable(UnavailableReason r, uint64_t count = 0) noexcept {
        MetricValue m{};
        m.state = MetricState::Unavailable;
        m.reason = r;
        m.value = 0.0;
        m.sampleCount = count;
        return m;
    }
};

enum class MetricKind : uint8_t {
    Counter = 0,
    Gauge = 1,
    Histogram = 2,
};

enum class MetricUnit : uint8_t {
    Count = 0,
    Bytes = 1,
    Milliseconds = 2,
    Percent = 3,
    Ratio = 4,
};

enum class RingOverflowPolicy : uint8_t {
    OverwriteOldest = 0,
    DropNewest = 1,
};

// Fixed-size, zero-allocation, mergeable HDR-style latency histogram (DIAG-03).
// Buckets are indexed in integer microseconds so Native x64 and WASM produce
// bit-exact bucket assignments and percentiles:
// - Buckets [0..31]: 0..31 us (1 us step)
// - 22 octaves x 16 sub-buckets: [32 us .. ~134 s] (<= 6.25% width)
// - 1 overflow bucket: > max representable us
class Histogram {
public:
    static constexpr size_t kLinearBuckets = 32;
    static constexpr size_t kOctaves = 22;
    static constexpr size_t kSubBucketsPerOctave = 16;
    static constexpr size_t kBucketCount = kLinearBuckets + (kOctaves * kSubBucketsPerOctave) + 1;

    Histogram() noexcept = default;

    void Reset() noexcept;
    bool RecordMicros(uint64_t micros) noexcept;
    bool RecordMs(double milliseconds) noexcept;
    void Merge(const Histogram& other) noexcept;

    [[nodiscard]] uint64_t Count() const noexcept { return m_count; }
    [[nodiscard]] uint64_t InvalidCount() const noexcept { return m_invalidCount; }
    [[nodiscard]] uint64_t BucketCountAt(size_t index) const noexcept {
        return index < kBucketCount ? static_cast<uint64_t>(m_buckets[index]) : 0u;
    }

    [[nodiscard]] MetricValue Percentile(double percentile) const noexcept;
    [[nodiscard]] MetricValue P50() const noexcept { return Percentile(50.0); }
    [[nodiscard]] MetricValue P95() const noexcept { return Percentile(95.0); }
    [[nodiscard]] MetricValue P99() const noexcept { return Percentile(99.0); }
    [[nodiscard]] MetricValue Min() const noexcept;
    [[nodiscard]] MetricValue Max() const noexcept;
    [[nodiscard]] MetricValue Mean() const noexcept;

    [[nodiscard]] static size_t BucketForMicros(uint64_t micros) noexcept;
    [[nodiscard]] static uint64_t BucketUpperBoundMicros(size_t bucketIndex) noexcept;

private:
    uint32_t m_buckets[kBucketCount]{};
    uint64_t m_count = 0;
    uint64_t m_invalidCount = 0;
    uint64_t m_minMicros = 0;
    uint64_t m_maxMicros = 0;
    double m_sumMicros = 0.0;
};

// Fixed-capacity bounded ring buffer with atomic write/drop counters (zero heap alloc on push).
template <typename T, size_t Capacity>
class TelemetryRingBuffer {
public:
    static_assert(Capacity > 0, "TelemetryRingBuffer capacity must be positive");

    explicit TelemetryRingBuffer(RingOverflowPolicy policy = RingOverflowPolicy::DropNewest) noexcept
        : m_policy(policy) {}

    void Reset() noexcept {
        m_head = 0;
        m_count = 0;
        m_totalPushed.store(0, std::memory_order_relaxed);
        m_droppedCount.store(0, std::memory_order_relaxed);
        m_overwrittenCount.store(0, std::memory_order_relaxed);
    }

    void SetPolicy(RingOverflowPolicy policy) noexcept { m_policy = policy; }
    [[nodiscard]] RingOverflowPolicy Policy() const noexcept { return m_policy; }

    [[nodiscard]] bool Push(const T& item) noexcept {
        if (m_count == Capacity) {
            if (m_policy == RingOverflowPolicy::DropNewest) {
                m_droppedCount.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            // OverwriteOldest: advance head and record overwrite explicitly.
            const size_t writeIdx = (m_head + m_count) % Capacity;
            m_storage[writeIdx] = item;
            m_head = (m_head + 1) % Capacity;
            m_overwrittenCount.fetch_add(1, std::memory_order_relaxed);
            m_totalPushed.fetch_add(1, std::memory_order_relaxed);
            return true;
        }
        const size_t writeIdx = (m_head + m_count) % Capacity;
        m_storage[writeIdx] = item;
        ++m_count;
        m_totalPushed.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    [[nodiscard]] bool Pop(T& outItem) noexcept {
        if (m_count == 0) {
            return false;
        }
        outItem = m_storage[m_head];
        m_head = (m_head + 1) % Capacity;
        --m_count;
        return true;
    }

    [[nodiscard]] const T* PeekAt(size_t logicalIndex) const noexcept {
        if (logicalIndex >= m_count) {
            return nullptr;
        }
        return &m_storage[(m_head + logicalIndex) % Capacity];
    }

    [[nodiscard]] size_t Size() const noexcept { return m_count; }
    [[nodiscard]] constexpr size_t MaxCapacity() const noexcept { return Capacity; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_count == 0; }
    [[nodiscard]] bool IsFull() const noexcept { return m_count == Capacity; }
    [[nodiscard]] uint64_t TotalPushed() const noexcept { return m_totalPushed.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t DroppedCount() const noexcept { return m_droppedCount.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t OverwrittenCount() const noexcept {
        return m_overwrittenCount.load(std::memory_order_relaxed);
    }

private:
    T m_storage[Capacity]{};
    size_t m_head = 0;
    size_t m_count = 0;
    RingOverflowPolicy m_policy = RingOverflowPolicy::DropNewest;
    std::atomic<uint64_t> m_totalPushed{0};
    std::atomic<uint64_t> m_droppedCount{0};
    std::atomic<uint64_t> m_overwrittenCount{0};
};

class CpuProfiler;

// A copy denotes the same open scope. Only the issuing profiler can consume
// it, once, during its own lifetime. Reset invalidates all outstanding copies.
struct CpuScopeToken {
    uint32_t scopeSlot = 0xFFFFFFFFu;
    uint32_t threadId = 0;
    uint64_t frameId = 0;
    uint64_t correlationId = 0;
    uint64_t startNs = 0;
    bool active = false;
    uint32_t pendingIndex = 0xFFFFFFFFu;
    uint64_t generation = 0;
    const CpuProfiler* owner = nullptr;

    bool operator==(const CpuScopeToken&) const noexcept = default;
};

struct CpuScopeSample {
    char scopeName[32]{};
    uint64_t frameId = 0;
    uint64_t correlationId = 0;
    uint32_t threadId = 0;
    uint64_t startNs = 0;
    uint64_t endNs = 0;
    double durationMs = 0.0;
};

// CPU scope and frame-interval profiler with fixed-capacity ring buffer and mergeable histograms.
class CpuProfiler {
public:
    static constexpr size_t kMaxNamedScopes = 16;
    static constexpr size_t kMaxOpenScopes = 64;
    static constexpr size_t kEventRingCapacity = 64;

    CpuProfiler() noexcept = default;

    void Reset() noexcept;
    void SetEnabled(bool enabled) noexcept { m_enabled = enabled; }
    [[nodiscard]] bool IsEnabled() const noexcept { return m_enabled; }
    void SetOverflowPolicy(RingOverflowPolicy policy) noexcept { m_events.SetPolicy(policy); }

    // Names contain 1..31 bytes and no NUL. Invalid names or full tables
    // return inactive tokens. Failed closes leave the original scope open.
    [[nodiscard]] CpuScopeToken BeginScope(StringView name, uint64_t frameId, uint32_t threadId, uint64_t startNs,
                                           uint64_t correlationId = 0) noexcept;
    [[nodiscard]] ErrorCode EndScope(const CpuScopeToken& token, uint32_t threadId, uint64_t endNs) noexcept;

    void RecordFrameIntervalMs(uint64_t frameId, double frameIntervalMs) noexcept;

    [[nodiscard]] const Histogram* FindScopeHistogram(StringView name) const noexcept;
    [[nodiscard]] const Histogram& FrameIntervalHistogram() const noexcept { return m_frameHistogram; }
    [[nodiscard]] size_t ScopeCount() const noexcept { return m_scopeCount; }
    [[nodiscard]] const TelemetryRingBuffer<CpuScopeSample, kEventRingCapacity>& EventRing() const noexcept {
        return m_events;
    }
    [[nodiscard]] uint64_t CrossThreadRejectCount() const noexcept { return m_crossThreadRejects; }
    [[nodiscard]] uint64_t LastFrameId() const noexcept { return m_lastFrameId; }

private:
    struct ScopeSlot {
        char name[32]{};
        Histogram histogram{};
        bool used = false;
    };

    uint32_t FindOrCreateScopeSlot(StringView name) noexcept;

    bool m_enabled = true;
    ScopeSlot m_scopes[kMaxNamedScopes]{};
    CpuScopeToken m_openScopes[kMaxOpenScopes]{};
    size_t m_scopeCount = 0;
    Histogram m_frameHistogram{};
    TelemetryRingBuffer<CpuScopeSample, kEventRingCapacity> m_events{RingOverflowPolicy::DropNewest};
    uint64_t m_crossThreadRejects = 0;
    uint64_t m_lastFrameId = 0;
};

struct GpuReadbackResult {
    uint32_t queryId = 0;
    uint64_t readbackFrameId = 0;
    uint64_t startTicks = 0;
    uint64_t endTicks = 0;
    double timestampPeriodNs = 1.0;
    uint64_t tickWrapMask = UINT64_MAX;
    bool timestampSupported = true;
    bool disjoint = false;
    bool deviceLost = false;
    bool dropped = false;
};

struct GpuPassSample {
    char passName[32]{};
    uint32_t queryId = 0;
    uint32_t queueIndex = 0;
    uint64_t submissionFrameId = 0;
    uint64_t readbackFrameId = 0;
    uint64_t readbackLatencyFrames = 0;
    MetricValue durationMs{};
};

// Delayed GPU timestamp readback correlator (DIAG-03, docs/diagnostics.md §3.1).
// Associates readback results arriving N frames later with the exact submissionFrameId.
// Missing timestamp support, disjoint=true, or deviceLost=true MUST mark samples
// MetricState::Unavailable and NEVER fill 0 as Available.
class GpuTimestampCorrelator {
public:
    static constexpr size_t kMaxPendingQueries = 64;
    static constexpr size_t kMaxCompletedSamples = 64;
    static constexpr size_t kMaxQueues = 4;

    GpuTimestampCorrelator() noexcept = default;

    void Reset() noexcept;

    [[nodiscard]] ErrorCode SubmitPass(uint64_t submissionFrameId, uint32_t queryId, StringView passName,
                                       uint32_t queueIndex = 0) noexcept;
    [[nodiscard]] ErrorCode CompleteReadback(const GpuReadbackResult& result, GpuPassSample& outSample) noexcept;
    void OnDeviceLost(uint64_t lostAtFrameId) noexcept;

    [[nodiscard]] size_t PendingCount() const noexcept { return m_pendingCount; }
    [[nodiscard]] uint64_t DroppedSubmissionCount() const noexcept { return m_droppedSubmissions; }
    [[nodiscard]] uint64_t UnavailableSampleCount() const noexcept { return m_unavailableSamples; }
    [[nodiscard]] const TelemetryRingBuffer<GpuPassSample, kMaxCompletedSamples>& CompletedSamples() const noexcept {
        return m_completed;
    }
    [[nodiscard]] const Histogram* QueueHistogram(uint32_t queueIndex) const noexcept;
    [[nodiscard]] bool FindSampleByFrameAndQuery(uint64_t submissionFrameId, uint32_t queryId,
                                                 GpuPassSample& outSample) const noexcept;

private:
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    // Keep preflight capacity drops visible in the same counter as backend drops.
    friend class FrameProfiler;
#endif
    struct PendingQuery {
        char passName[32]{};
        uint64_t submissionFrameId = 0;
        uint32_t queryId = 0;
        uint32_t queueIndex = 0;
        bool active = false;
    };

    PendingQuery m_pending[kMaxPendingQueries]{};
    size_t m_pendingCount = 0;
    uint64_t m_droppedSubmissions = 0;
    uint64_t m_unavailableSamples = 0;
    Histogram m_queueHistograms[kMaxQueues]{};
    TelemetryRingBuffer<GpuPassSample, kMaxCompletedSamples> m_completed{RingOverflowPolicy::OverwriteOldest};
};

struct MetricDesc {
    uint32_t id = 0;
    MetricKind kind = MetricKind::Counter;
    MetricUnit unit = MetricUnit::Count;
    StringView name{};
    uint32_t maxLabelCardinality = 16;
};

struct MetricSnapshotEntry {
    uint32_t id = 0;
    MetricKind kind = MetricKind::Counter;
    MetricUnit unit = MetricUnit::Count;
    char name[32]{};
    MetricValue value{};
};

// Unified metrics server with fixed label cardinality guard and explicit Unavailable reporting.
class DiagnosticsServer {
public:
    static constexpr size_t kMaxMetrics = 32;
    static constexpr size_t kMaxHistogramMetrics = 8;
    static constexpr uint32_t kMaxAllowedLabelCardinality = 64;

    DiagnosticsServer() noexcept = default;

    void Reset() noexcept;

    [[nodiscard]] ErrorCode RegisterMetric(const MetricDesc& desc) noexcept;
    [[nodiscard]] ErrorCode Counter(uint32_t metricId, int64_t delta) noexcept;
    [[nodiscard]] ErrorCode Gauge(uint32_t metricId, double value) noexcept;
    [[nodiscard]] ErrorCode Sample(uint32_t metricId, double valueMs) noexcept;
    [[nodiscard]] ErrorCode MarkUnavailable(uint32_t metricId, UnavailableReason reason) noexcept;

    // Missing or unsampled metrics ALWAYS return MetricState::Unavailable (never silently 0).
    [[nodiscard]] MetricValue QueryMetric(uint32_t metricId) const noexcept;
    [[nodiscard]] MetricValue QueryHistogramPercentile(uint32_t metricId, double percentile) const noexcept;
    [[nodiscard]] size_t CaptureSnapshot(MetricSnapshotEntry* outEntries, size_t maxEntries,
                                         uint64_t* outDroppedCount = nullptr) const noexcept;

    [[nodiscard]] size_t RegisteredMetricCount() const noexcept { return m_metricCount; }

private:
    struct MetricSlot {
        uint32_t id = 0;
        MetricKind kind = MetricKind::Counter;
        MetricUnit unit = MetricUnit::Count;
        char name[32]{};
        uint32_t maxLabelCardinality = 16;
        uint32_t histogramIndex = 0xFFFFFFFFu;
        bool used = false;
        bool hasSample = false;
        bool forceUnavailable = false;
        UnavailableReason unavailableReason = UnavailableReason::NoSamples;
        int64_t counterValue = 0;
        double gaugeValue = 0.0;
        uint64_t sampleCount = 0;
    };

    MetricSlot* FindSlot(uint32_t metricId) noexcept;
    const MetricSlot* FindSlot(uint32_t metricId) const noexcept;

    MetricSlot m_slots[kMaxMetrics]{};
    Histogram m_histograms[kMaxHistogramMetrics]{};
    size_t m_metricCount = 0;
    size_t m_histogramCount = 0;
};

// Structured, Shipping-safe subsystem telemetry snapshots (Wave 3 — C23).
// Plain fixed-size POD structs with zero heap allocations and zero emitted symbols.
struct JobPoolTelemetry {
    int32_t requestedPolicy = 0;
    uint32_t activeWorkers = 0u;
    uint64_t waves = 0u;
    uint64_t claimed = 0u;
    uint64_t returned = 0u;
    uint64_t stolen = 0u;
    uint32_t queuePeak = 0u;
};

struct UiSubsystemTelemetry {
    static constexpr size_t kMaxThemeIdBytes = 64u;
    char activeThemeId[kMaxThemeIdBytes]{};
    uint64_t textLayoutEpoch = 0u;
    uint32_t colorEmojiGlyphCount = 0u;
    uint32_t virtualListActiveCount = 0u;
    uint32_t activeToastCount = 0u;
};

struct VfxSubsystemTelemetry {
    uint32_t activeInstances = 0u;
    uint32_t activeGpuGroups = 0u;
    uint32_t activeCpuGroups = 0u;
    uint64_t droppedSpawns = 0u;
    uint64_t fallbackCount = 0u;
};

struct ScriptHotReloadTelemetry {
    uint64_t reloadGeneration = 0u;
    uint64_t lastReloadDurationUs = 0u;
    uint32_t structuredErrorCount = 0u;
    uint32_t activeAliasCount = 0u;
};

struct MemoryResidencyTelemetry {
    static constexpr size_t kSizeHistogramBuckets = 8u;
    uint64_t totalActiveBytes = 0u;
    uint64_t globalPeakBytes = 0u;
    uint64_t liveAllocCount = 0u;
    uint64_t refusedFreeRetries = 0u;
    uint64_t lastTrimReclaimedBytes = 0u;
    uint32_t lastTrimSkippedPinnedPools = 0u;
    uint64_t sizeHistogram[kSizeHistogramBuckets]{};
};

// Structured, Shipping-safe frame timing percentile & hitstop telemetry (Wave 12 — C23).
struct FrameTimingTelemetry {
    uint64_t p50Us = 0u;
    uint64_t p95Us = 0u;
    uint64_t p99Us = 0u;
    uint64_t maxUs = 0u;
    uint64_t meanUs = 0u;
    uint32_t sampleCount = 0u;
    bool hitstopActive = false;
    uint32_t timeScaleMilli = 1000u;
};

// Structured, Shipping-safe 2D batch-break & PSO cold-compile hitch telemetry (Wave 12 — C23).
struct RenderBatchShaderTelemetry {
    uint32_t totalBatches = 0u;
    uint32_t mergedDrawCalls = 0u;
    uint32_t breaksByTexture = 0u;
    uint32_t breaksByPipeline = 0u;
    uint32_t breaksByBlend = 0u;
    uint32_t breaksByScissorClip = 0u;
    uint64_t psoCacheHits = 0u;
    uint64_t psoPrewarmHits = 0u;
    uint64_t psoColdCompiles = 0u;
    uint64_t psoMaxColdCompileUs = 0u;
};

} // namespace nova::diag

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
namespace nova {
struct MemoryTrimResult;
class MemoryDomainResidencyReport;
class HostMemoryTrimCoordinator;
} // namespace nova

namespace nova::diag {

enum class SubsystemTelemetryMask : uint32_t {
    None = 0u,
    Jobs = 1u << 0u,
    Ui = 1u << 1u,
    Vfx = 1u << 2u,
    Scripting = 1u << 3u,
    MemoryResidency = 1u << 4u,
    FrameTiming = 1u << 5u,
    RenderBatchShader = 1u << 6u,
    All = Jobs | Ui | Vfx | Scripting | MemoryResidency | FrameTiming | RenderBatchShader,
};

struct SubsystemTelemetrySnapshot {
    uint64_t sequence = 0u;
    uint64_t jobsSequence = 0u;
    uint64_t uiSequence = 0u;
    uint64_t vfxSequence = 0u;
    uint64_t scriptingSequence = 0u;
    uint64_t memoryResidencySequence = 0u;
    uint64_t frameTimingSequence = 0u;
    uint64_t renderBatchShaderSequence = 0u;
    uint32_t presentMask = 0u;
    JobPoolTelemetry jobs{};
    UiSubsystemTelemetry ui{};
    VfxSubsystemTelemetry vfx{};
    ScriptHotReloadTelemetry scripting{};
    MemoryResidencyTelemetry memoryResidency{};
    FrameTimingTelemetry frameTiming{};
    RenderBatchShaderTelemetry renderBatchShader{};

    [[nodiscard]] constexpr bool HasJobs() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::Jobs)) != 0u;
    }
    [[nodiscard]] constexpr bool HasUi() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::Ui)) != 0u;
    }
    [[nodiscard]] constexpr bool HasVfx() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::Vfx)) != 0u;
    }
    [[nodiscard]] constexpr bool HasScripting() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::Scripting)) != 0u;
    }
    [[nodiscard]] constexpr bool HasMemoryResidency() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::MemoryResidency)) != 0u;
    }
    [[nodiscard]] constexpr bool HasFrameTiming() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::FrameTiming)) != 0u;
    }
    [[nodiscard]] constexpr bool HasRenderBatchShader() const noexcept {
        return (presentMask & static_cast<uint32_t>(SubsystemTelemetryMask::RenderBatchShader)) != 0u;
    }
    [[nodiscard]] constexpr bool HasAny() const noexcept { return presentMask != 0u; }
};

// Fixed-size, zero-allocation subsystem telemetry collector with monotonic sequence stamping
// and deterministic JSON export. Strictly compiled out under NOVA_DIAG_SHIPPING / NOVA_SHIPPING.
class TelemetryCollector {
public:
    TelemetryCollector() noexcept = default;
    TelemetryCollector(const TelemetryCollector&) = delete;
    TelemetryCollector& operator=(const TelemetryCollector&) = delete;

    // Clears all subsystem telemetry while keeping sequence strictly monotonic.
    void Reset() noexcept;
    void ClearSubsystem(SubsystemTelemetryMask mask) noexcept;

    uint64_t UpdateJobs(const JobPoolTelemetry& snapshot) noexcept;
    uint64_t UpdateUi(const UiSubsystemTelemetry& snapshot) noexcept;
    uint64_t UpdateUi(StringView activeThemeId, uint64_t textLayoutEpoch, uint32_t colorEmojiGlyphCount,
                      uint32_t virtualListActiveCount, uint32_t activeToastCount) noexcept;
    uint64_t UpdateVfx(const VfxSubsystemTelemetry& snapshot) noexcept;
    uint64_t UpdateScripting(const ScriptHotReloadTelemetry& snapshot) noexcept;
    uint64_t UpdateMemoryResidency(const MemoryResidencyTelemetry& snapshot) noexcept;
    uint64_t UpdateFrameTiming(const FrameTimingTelemetry& snapshot) noexcept;
    uint64_t UpdateRenderBatchShader(const RenderBatchShaderTelemetry& snapshot) noexcept;

    [[nodiscard]] SubsystemTelemetrySnapshot CaptureSnapshot() const noexcept;
    [[nodiscard]] uint64_t Sequence() const noexcept;
    [[nodiscard]] uint32_t PresentMask() const noexcept;
    [[nodiscard]] bool HasAnySubsystem() const noexcept { return PresentMask() != 0u; }
    [[nodiscard]] bool HasJobs() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::Jobs)) != 0u;
    }
    [[nodiscard]] bool HasUi() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::Ui)) != 0u;
    }
    [[nodiscard]] bool HasVfx() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::Vfx)) != 0u;
    }
    [[nodiscard]] bool HasScripting() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::Scripting)) != 0u;
    }
    [[nodiscard]] bool HasMemoryResidency() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::MemoryResidency)) != 0u;
    }
    [[nodiscard]] bool HasFrameTiming() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::FrameTiming)) != 0u;
    }
    [[nodiscard]] bool HasRenderBatchShader() const noexcept {
        return (PresentMask() & static_cast<uint32_t>(SubsystemTelemetryMask::RenderBatchShader)) != 0u;
    }

    // Writes canonical, deterministic JSON into caller buffer with zero heap allocations.
    // Always NUL-terminates when capacity > 0. Returns byte count written (excluding NUL).
    [[nodiscard]] size_t ExportJson(char* outBuffer, size_t capacity, bool* outTruncated = nullptr) const noexcept;

private:
    [[nodiscard]] uint64_t NextSequence() noexcept;

    std::atomic<uint64_t> m_writeEpoch{0u};
    std::atomic<uint64_t> m_sequence{0u};
    SubsystemTelemetrySnapshot m_snapshot{};
};

// Non-owning bridge connecting MemoryPressureController transitions to Wave 9
// HostMemoryTrimCoordinator, MemoryDomainResidencyReport, and TelemetryCollector.
// Strictly compiled out under NOVA_DIAG_SHIPPING / NOVA_SHIPPING.
struct MemoryPressureTrimBridge {
    HostMemoryTrimCoordinator* trimCoordinator = nullptr;
    const MemoryDomainResidencyReport* residencyReport = nullptr;
    TelemetryCollector* telemetry = nullptr;
    MemoryTag trimTag = MemoryTag::Asset;
    bool trimOnSoftPressure = true;
    uint64_t lastTrimReclaimedBytes = 0u;
    uint32_t lastTrimSkippedPinnedPools = 0u;
    uint64_t lastTrimRefusedRetries = 0u;
    uint64_t pressureTransitionCount = 0u;
    PressureLevel lastObservedLevel = PressureLevel::Normal;
};

[[nodiscard]] MemoryResidencyTelemetry BuildMemoryResidencyTelemetry(
        const MemoryDomainResidencyReport* report, const MemoryTrimResult* lastTrimResult = nullptr) noexcept;

uint64_t PublishMemoryResidencyTelemetry(TelemetryCollector& collector, const MemoryDomainResidencyReport* report,
                                         const MemoryTrimResult* lastTrimResult = nullptr) noexcept;

[[nodiscard]] ReclaimCallbackResult HostTrimReclaimCallback(void* userData, const ReclaimRequest& request,
                                                            MemoryTagRegistry& registry) noexcept;

[[nodiscard]] ErrorCode RegisterHostTrimCallback(MemoryPressureController& controller, MemoryPressureTrimBridge& bridge,
                                                 int32_t priority = 10,
                                                 StringView name = StringView("HostMemoryTrim")) noexcept;

[[nodiscard]] ErrorCode EvaluatePressureAndPublishResidency(MemoryPressureController& controller,
                                                            MemoryTagRegistry& registry,
                                                            MemoryPressureTrimBridge& bridge,
                                                            ReclaimPassSummary& outSummary) noexcept;

// Owned and called exclusively by the runtime thread. An advance may fail or skip
// presentation, so attempts, presentation IDs and delayed GPU submissions are distinct.
struct FrameIdentity {
    // Opaque and unique per linked engine, zero when absent. Concurrent profilers
    // can interleave attempts. Use presentedFrame for presentation sequence numbers.
    uint64_t attempt = 0;
    uint64_t presentedFrame = 0;
    uint64_t worldKey = 0;
    uint64_t simTick = 0;
    uint32_t deviceGeneration = 0;
};

class FrameProfiler {
public:
    enum class Stage : uint8_t { Simulate, Extract, Render, Count };
    enum Metric : uint32_t {
        IntervalMs = 1, CpuTickMs, SimulateMs, ExtractMs, RenderMs, CommittedSteps, Presented, GpuPassMs
    };

    FrameProfiler() noexcept;
    void Begin(double intervalSeconds, uint64_t startNs) noexcept;
    void RecordStage(Stage stage, uint64_t startNs, uint64_t endNs) noexcept;
    void End(uint64_t endNs, FrameIdentity identity, uint32_t steps) noexcept;
    void OnDeviceLost() noexcept;
    // Each attempt accepts up to kMaxPendingQueries distinct query IDs. Never
    // reuse an ID in that attempt, even after it completes or on a different queue.
    // Enqueue on the runtime thread after submission. Pass back the original identity
    // with every readback, even when the backend has recycled a query index.
    [[nodiscard]] ErrorCode SubmitGpuPass(uint32_t queryId, StringView pass, uint32_t queue = 0) noexcept;
    [[nodiscard]] ErrorCode CompleteGpuPass(const FrameIdentity& submission, GpuReadbackResult readback) noexcept;
    [[nodiscard]] const DiagnosticsServer& Metrics() const noexcept { return m_metrics; }
    [[nodiscard]] const FrameIdentity& Latest() const noexcept { return m_latest; }
    [[nodiscard]] const FrameIdentity& GpuSubmission() const noexcept { return m_gpuSubmission; }
    [[nodiscard]] const GpuPassSample& LatestGpuPass() const noexcept { return m_lastPass; }
    [[nodiscard]] const CpuProfiler& Cpu() const noexcept { return m_cpu; }
    [[nodiscard]] const GpuTimestampCorrelator& Gpu() const noexcept { return m_gpu; }
    [[nodiscard]] uint64_t WriteFailures() const noexcept { return m_writeFailures; }

private:
    void Publish(uint32_t id, MetricValue value) noexcept;
    void ClearGpu(UnavailableReason reason) noexcept;
    static constexpr size_t kStages = static_cast<size_t>(Stage::Count);
    struct StageTotal {
        uint64_t durationNs = 0;
        bool sampled = false;
        bool invalid = false;
    };
    struct PendingPass {
        FrameIdentity frame{};
        uint32_t queryId = 0;
        // Independent column: the first m_issuedCount entries remember all IDs
        // issued this attempt, even after the corresponding pending slots drain.
        uint32_t issuedQueryId = 0;
    };
    DiagnosticsServer m_metrics{};
    CpuProfiler m_cpu{};
    GpuTimestampCorrelator m_gpu{};
    PendingPass m_pending[GpuTimestampCorrelator::kMaxPendingQueries]{};
    StageTotal m_stages[kStages]{};
    FrameIdentity m_latest{};
    FrameIdentity m_gpuSubmission{};
    GpuPassSample m_lastPass{};
    uint64_t m_attempt = 0;
    uint64_t m_lastPresent = 0;
    uint64_t m_startNs = 0;
    uint64_t m_writeFailures = 0;
    MetricValue m_interval{};
    bool m_recording = false;
    bool m_deviceLost = false;
    uint32_t m_issuedCount = 0;
};

class ScopedCpuZone {
public:
    using ClockNsFn = uint64_t (*)(void* userData) noexcept;

    ScopedCpuZone(CpuProfiler* profiler, StringView name, uint64_t frameId, uint32_t threadId, ClockNsFn clockFn,
                  void* clockUserData, uint64_t correlationId = 0) noexcept
        : m_profiler(profiler), m_threadId(threadId), m_clockFn(clockFn), m_clockUserData(clockUserData) {
        if (m_profiler != nullptr && m_profiler->IsEnabled() && m_clockFn != nullptr) {
            m_token = m_profiler->BeginScope(name, frameId, threadId, m_clockFn(m_clockUserData), correlationId);
        }
    }

    ~ScopedCpuZone() noexcept {
        if (m_profiler != nullptr && m_token.active && m_clockFn != nullptr) {
            (void)m_profiler->EndScope(m_token, m_threadId, m_clockFn(m_clockUserData));
        }
    }

    ScopedCpuZone(const ScopedCpuZone&) = delete;
    ScopedCpuZone& operator=(const ScopedCpuZone&) = delete;

private:
    CpuProfiler* m_profiler = nullptr;
    uint32_t m_threadId = 0;
    ClockNsFn m_clockFn = nullptr;
    void* m_clockUserData = nullptr;
    CpuScopeToken m_token{};
};

} // namespace nova::diag

#    define NOVA_DIAG_CONCAT_IMPL(a, b) a##b
#    define NOVA_DIAG_CONCAT(a, b) NOVA_DIAG_CONCAT_IMPL(a, b)
#    define NOVA_PROFILE_FRAME(profiler, frameId, intervalMs) ((profiler).RecordFrameIntervalMs((frameId), (intervalMs)))
#    define NOVA_PROFILE_SCOPE(profiler, name, frameId, threadId, clockFn, clockUserData)                              \
        ::nova::diag::ScopedCpuZone NOVA_DIAG_CONCAT(novaDiagScope_, __LINE__)(                                        \
                &(profiler), (name), (frameId), (threadId), (clockFn), (clockUserData))
#    define NOVA_TELEMETRY_UPDATE_JOBS(collector, snapshot) ((void)(collector).UpdateJobs((snapshot)))
#    define NOVA_TELEMETRY_UPDATE_UI(collector, snapshot) ((void)(collector).UpdateUi((snapshot)))
#    define NOVA_TELEMETRY_UPDATE_VFX(collector, snapshot) ((void)(collector).UpdateVfx((snapshot)))
#    define NOVA_TELEMETRY_UPDATE_SCRIPTING(collector, snapshot) ((void)(collector).UpdateScripting((snapshot)))
#    define NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(collector, snapshot)                                                \
        ((void)(collector).UpdateMemoryResidency((snapshot)))
#    define NOVA_TELEMETRY_UPDATE_FRAME_TIMING(collector, snapshot)                                                    \
        ((void)(collector).UpdateFrameTiming((snapshot)))
#    define NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(collector, snapshot)                                             \
        ((void)(collector).UpdateRenderBatchShader((snapshot)))
#else
#    define NOVA_PROFILE_FRAME(profiler, frameId, intervalMs) ((void)0)
#    define NOVA_PROFILE_SCOPE(profiler, name, frameId, threadId, clockFn, clockUserData) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_JOBS(collector, snapshot) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_UI(collector, snapshot) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_VFX(collector, snapshot) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_SCRIPTING(collector, snapshot) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(collector, snapshot) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_FRAME_TIMING(collector, snapshot) ((void)0)
#    define NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(collector, snapshot) ((void)0)
#endif
