#include "asset.hpp"
#include "backends/null/null_device.hpp"
#include "hydration.hpp"

#include <atomic>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include <time.h>

#if !defined(__EMSCRIPTEN__)
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace {
using namespace nova;
using namespace nova::asset;

// ---------------------------------------------------------------------------
// Harness assertions, deterministic fingerprint & monotonic nanosecond clock
// ---------------------------------------------------------------------------
std::atomic<uint64_t> g_checks{0};
uint64_t g_fingerprint = UINT64_C(0xcbf29ce484222325);

void Fold(uint64_t value) noexcept {
    g_fingerprint = Mix64(g_fingerprint ^ value);
}

void Check(bool ok, const char* expr, int line) noexcept {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!ok) {
        fprintf(stderr, "CHECK02_FAIL line=%d expr=%s\n", line, expr);
        exit(1);
    }
}
#define C02_CHECK(x) Check(bool(x), #x, __LINE__)

template <class T> T Must(Result<T> result, int line) noexcept {
    g_checks.fetch_add(1, std::memory_order_relaxed);
    if (!result) {
        const auto err = result.GetError();
        fprintf(stderr, "CHECK02_ERR line=%d code=%u pos=%u msg=%.*s\n", line, unsigned(err.code), err.position,
                int(err.message.Size()), err.message.Data());
        exit(1);
    }
    return std::move(result.Value());
}
#define C02_GET(x) Must((x), __LINE__)

[[nodiscard]] uint64_t NowNanoseconds() noexcept {
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<uint64_t>(ts.tv_nsec);
}

struct LatencySummary {
    uint64_t count = 0;
    double p50Us = 0.0;
    double p95Us = 0.0;
    double maxUs = 0.0;
    double minUs = 0.0;
    double meanUs = 0.0;
};

// Pure zero-STL insertion sort + percentile computation on nanosecond samples.
LatencySummary SummarizeNs(const uint64_t* samples, uint32_t count, AllocatorContext scratchAlloc) noexcept {
    LatencySummary out{};
    out.count = count;
    if (!samples || count == 0) {
        return out;
    }
    Array<uint64_t> sorted(scratchAlloc);
    C02_CHECK(sorted.Reserve(count));
    uint64_t sum = 0;
    for (uint32_t i = 0; i < count; ++i) {
        C02_CHECK(sorted.TryPushBack(samples[i]));
        sum += samples[i];
    }
    uint64_t* data = sorted.Data();
    for (uint32_t i = 1; i < count; ++i) {
        const uint64_t key = data[i];
        uint32_t j = i;
        while (j > 0 && data[j - 1] > key) {
            data[j] = data[j - 1];
            --j;
        }
        data[j] = key;
    }
    const uint32_t idx50 = (count - 1u) * 50u / 100u;
    const uint32_t idx95 = (count - 1u) * 95u / 100u;
    out.minUs = static_cast<double>(data[0]) / 1000.0;
    out.p50Us = static_cast<double>(data[idx50]) / 1000.0;
    out.p95Us = static_cast<double>(data[idx95]) / 1000.0;
    out.maxUs = static_cast<double>(data[count - 1u]) / 1000.0;
    out.meanUs = (static_cast<double>(sum) / static_cast<double>(count)) / 1000.0;
    return out;
}

// ---------------------------------------------------------------------------
// Thread-safe PeakTrackingAllocator wrapping Foundation HeapAllocator
// Supports:
//  - Exact real-time atomic peakActiveBytes & peakActiveCount tracking
//  - Per-window ResetPeak() to measure exact transient spikes during Complete()
//  - Optional OOM injection for failure-retry budget verification
//  - Optional Native staging-copy rendezvous barrier to force worst-case K-way
//    concurrent allocation overlap inside AssetManager::Complete()
// ---------------------------------------------------------------------------
class PeakTrackingAllocator final : public IAllocator {
public:
    PeakTrackingAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~PeakTrackingAllocator() override = default;

    PeakTrackingAllocator(const PeakTrackingAllocator&) = delete;
    PeakTrackingAllocator& operator=(const PeakTrackingAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void ResetWindowPeak() noexcept {
        const uint64_t curBytes = m_activeBytes.load(std::memory_order_acquire);
        const uint64_t curCount = m_activeCount.load(std::memory_order_acquire);
        m_peakBytes.store(curBytes, std::memory_order_release);
        m_peakCount.store(curCount, std::memory_order_release);
    }

    void ArmFailNext(uint32_t failCount, size_t minSizeBytes = 0) noexcept {
        m_failMinSize.store(minSizeBytes, std::memory_order_release);
        m_failRemaining.store(failCount, std::memory_order_release);
    }

    void DisarmFail() noexcept {
        m_failRemaining.store(0, std::memory_order_release);
        m_failMinSize.store(0, std::memory_order_release);
    }

#if !defined(__EMSCRIPTEN__)
    void ArmStagingBarrier(uint32_t targetThreads, size_t minSizeBytes) noexcept {
        std::unique_lock<std::mutex> lock(m_barrierMutex);
        m_barrierTarget = targetThreads;
        m_barrierArrived = 0;
        m_barrierMinSize = minSizeBytes;
        m_barrierArmed.store(targetThreads > 0, std::memory_order_release);
    }

    void DisarmStagingBarrier() noexcept {
        std::unique_lock<std::mutex> lock(m_barrierMutex);
        m_barrierArmed.store(false, std::memory_order_release);
        m_barrierTarget = 0;
        m_barrierArrived = 0;
        m_barrierMinSize = 0;
        m_barrierCv.notify_all();
    }

    void ArmHoldGate(size_t minSizeBytes) noexcept {
        std::unique_lock<std::mutex> lock(m_barrierMutex);
        m_gateMinSize = minSizeBytes;
        m_gateHit = false;
        m_gateRelease = false;
        m_gateArmed.store(true, std::memory_order_release);
    }

    void WaitForHoldGateHit() noexcept {
        std::unique_lock<std::mutex> lock(m_barrierMutex);
        m_barrierCv.wait(lock, [this]() { return m_gateHit; });
    }

    void ReleaseHoldGate() noexcept {
        {
            std::unique_lock<std::mutex> lock(m_barrierMutex);
            m_gateRelease = true;
            m_gateArmed.store(false, std::memory_order_release);
        }
        m_barrierCv.notify_all();
    }
#endif

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        const size_t failMin = m_failMinSize.load(std::memory_order_acquire);
        if (sizeBytes >= failMin) {
            uint32_t rem = m_failRemaining.load(std::memory_order_acquire);
            while (rem > 0) {
                if (m_failRemaining.compare_exchange_weak(rem, rem - 1u, std::memory_order_acq_rel)) {
                    m_injectedFailures.fetch_add(1, std::memory_order_relaxed);
                    return nullptr;
                }
            }
        }

        void* ptr = m_backing.Allocate(sizeBytes, alignment);
        if (ptr == nullptr) {
            return nullptr;
        }
        const uint64_t newBytes =
            m_activeBytes.fetch_add(static_cast<uint64_t>(sizeBytes), std::memory_order_acq_rel) +
            static_cast<uint64_t>(sizeBytes);
        const uint64_t newCount = m_activeCount.fetch_add(1, std::memory_order_acq_rel) + 1u;
        m_allocCalls.fetch_add(1, std::memory_order_relaxed);
        UpdateMax(m_peakBytes, newBytes);
        UpdateMax(m_peakCount, newCount);

#if !defined(__EMSCRIPTEN__)
        if (m_barrierArmed.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(m_barrierMutex);
            if (m_barrierTarget > 0 && sizeBytes >= m_barrierMinSize && m_barrierArrived < m_barrierTarget) {
                ++m_barrierArrived;
                if (m_barrierArrived >= m_barrierTarget) {
                    m_barrierCv.notify_all();
                } else {
                    m_barrierCv.wait(lock, [this]() {
                        return m_barrierArrived >= m_barrierTarget || m_barrierTarget == 0;
                    });
                }
            }
        }
        if (m_gateArmed.load(std::memory_order_acquire)) {
            std::unique_lock<std::mutex> lock(m_barrierMutex);
            if (!m_gateHit && m_gateArmed.load(std::memory_order_acquire) && sizeBytes >= m_gateMinSize) {
                m_gateHit = true;
                m_gateArmed.store(false, std::memory_order_release);
                m_barrierCv.notify_all();
                m_barrierCv.wait(lock, [this]() { return m_gateRelease; });
            }
        }
#endif
        return ptr;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (!m_backing.Deallocate(ptr, sizeBytes, alignment)) {
            return false;
        }
        m_activeBytes.fetch_sub(static_cast<uint64_t>(sizeBytes), std::memory_order_acq_rel);
        m_activeCount.fetch_sub(1, std::memory_order_acq_rel);
        m_freeCalls.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_activeCount.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t PeakCount() const noexcept { return m_peakCount.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t AllocCalls() const noexcept { return m_allocCalls.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t FreeCalls() const noexcept { return m_freeCalls.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept {
        return m_injectedFailures.load(std::memory_order_acquire);
    }
    [[nodiscard]] const HeapAllocator& Backing() const noexcept { return m_backing; }

private:
    static void UpdateMax(std::atomic<uint64_t>& target, uint64_t candidate) noexcept {
        uint64_t prev = target.load(std::memory_order_relaxed);
        while (candidate > prev &&
               !target.compare_exchange_weak(prev, candidate, std::memory_order_acq_rel, std::memory_order_relaxed)) {
        }
    }

    uint64_t m_instanceId = 0;
    HeapAllocator m_backing;
    std::atomic<uint64_t> m_activeBytes{0};
    std::atomic<uint64_t> m_activeCount{0};
    std::atomic<uint64_t> m_peakBytes{0};
    std::atomic<uint64_t> m_peakCount{0};
    std::atomic<uint64_t> m_allocCalls{0};
    std::atomic<uint64_t> m_freeCalls{0};
    std::atomic<uint32_t> m_failRemaining{0};
    std::atomic<size_t> m_failMinSize{0};
    std::atomic<uint64_t> m_injectedFailures{0};
#if !defined(__EMSCRIPTEN__)
    std::atomic<bool> m_barrierArmed{false};
    std::mutex m_barrierMutex;
    std::condition_variable m_barrierCv;
    uint32_t m_barrierTarget = 0;
    uint32_t m_barrierArrived = 0;
    size_t m_barrierMinSize = 0;
    std::atomic<bool> m_gateArmed{false};
    bool m_gateHit = false;
    bool m_gateRelease = false;
    size_t m_gateMinSize = 0;
#endif
};

// ---------------------------------------------------------------------------
// Native multi-threaded parallel dispatch helper (ADR-0012 allowed primitives)
// ---------------------------------------------------------------------------
#if !defined(__EMSCRIPTEN__)
class ParallelRunner {
public:
    using TaskFn = void (*)(void*, uint32_t);

    explicit ParallelRunner(uint32_t count) : m_count(count) {
        C02_CHECK(count > 0 && count <= kMaxWorkers);
        for (uint32_t i = 0; i < m_count; ++i) {
            m_workers[i] = std::thread([this, i]() { WorkerLoop(i); });
        }
    }

    ~ParallelRunner() {
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_stop = true;
            ++m_epoch;
        }
        m_startCv.notify_all();
        for (uint32_t i = 0; i < m_count; ++i) {
            if (m_workers[i].joinable()) {
                m_workers[i].join();
            }
        }
    }

    void Run(uint32_t activeCount, TaskFn fn, void* ctx) {
        C02_CHECK(activeCount <= m_count);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_active = activeCount;
            m_fn = fn;
            m_ctx = ctx;
            m_done = 0;
            ++m_epoch;
        }
        m_startCv.notify_all();
        std::unique_lock<std::mutex> lock(m_mutex);
        m_doneCv.wait(lock, [this]() { return m_done == m_count; });
    }

private:
    void WorkerLoop(uint32_t idx) {
        uint64_t seen = 0;
        for (;;) {
            TaskFn fn = nullptr;
            void* ctx = nullptr;
            uint32_t active = 0;
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                m_startCv.wait(lock, [this, seen]() { return m_epoch != seen; });
                seen = m_epoch;
                if (m_stop) {
                    return;
                }
                fn = m_fn;
                ctx = m_ctx;
                active = m_active;
            }
            if (idx < active && fn != nullptr) {
                fn(ctx, idx);
            }
            {
                std::unique_lock<std::mutex> lock(m_mutex);
                if (++m_done == m_count) {
                    m_doneCv.notify_one();
                }
            }
        }
    }

    static constexpr uint32_t kMaxWorkers = 16;
    uint32_t m_count = 0;
    uint32_t m_active = 0;
    uint32_t m_done = 0;
    uint64_t m_epoch = 0;
    bool m_stop = false;
    TaskFn m_fn = nullptr;
    void* m_ctx = nullptr;
    std::mutex m_mutex;
    std::condition_variable m_startCv;
    std::condition_variable m_doneCv;
    std::thread m_workers[kMaxWorkers];
};
#endif

// ---------------------------------------------------------------------------
// Deterministic payload builders
// ---------------------------------------------------------------------------
Content MakeSpec(AssetVersion version, Span<const uint8_t> bytes) noexcept {
    return {version, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

Array<uint8_t> MakeBlob(AllocatorContext alloc, uint32_t totalBytes, uint32_t seed) noexcept {
    C02_CHECK(totalBytes >= 8);
    Array<uint8_t> buf(alloc);
    C02_CHECK(buf.Reserve(totalBytes));
    const uint8_t hdr[4] = {'N', 'B', 'L', '1'};
    for (uint32_t i = 0; i < 4; ++i) {
        C02_CHECK(buf.TryPushBack(hdr[i]));
    }
    // Embed deterministic 32-bit tag + pattern for byte-exact verification.
    C02_CHECK(buf.TryPushBack(static_cast<uint8_t>(seed & 0xFFu)));
    C02_CHECK(buf.TryPushBack(static_cast<uint8_t>((seed >> 8) & 0xFFu)));
    C02_CHECK(buf.TryPushBack(static_cast<uint8_t>((seed >> 16) & 0xFFu)));
    C02_CHECK(buf.TryPushBack(static_cast<uint8_t>((seed >> 24) & 0xFFu)));
    for (uint32_t i = 8; i < totalBytes; ++i) {
        C02_CHECK(buf.TryPushBack(static_cast<uint8_t>((seed * 31u + i * 17u) & 0xFFu)));
    }
    return buf;
}

Array<uint8_t> MakeTexture(AllocatorContext alloc, uint16_t w, uint16_t h, uint8_t seed) noexcept {
    const size_t total = 8u + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    Array<uint8_t> buf(alloc);
    C02_CHECK(buf.Reserve(total));
    const uint8_t hdr[8] = {'N',
                            'R',
                            'G',
                            '1',
                            static_cast<uint8_t>(w & 0xFFu),
                            static_cast<uint8_t>((w >> 8) & 0xFFu),
                            static_cast<uint8_t>(h & 0xFFu),
                            static_cast<uint8_t>((h >> 8) & 0xFFu)};
    for (uint8_t b : hdr) {
        C02_CHECK(buf.TryPushBack(b));
    }
    for (size_t i = 0; i < total - 8u; ++i) {
        C02_CHECK(buf.TryPushBack(static_cast<uint8_t>((seed + i * 29u) & 0xFFu)));
    }
    return buf;
}

bool BytesEqual(Span<const uint8_t> a, Span<const uint8_t> b) noexcept {
    return a.Size() == b.Size() && (a.Size() == 0 || memcmp(a.Data(), b.Data(), a.Size()) == 0);
}

// ===========================================================================
// SCENARIO 1: Full-Queue Concurrent Completion & Staging Memory Peak Audit
// (CHECK-02 normal + docs/asset.md §2.3 + TD-011)
// ===========================================================================
void RunScenario1FullQueueStaging() {
    PeakTrackingAllocator inputAlloc;
    PeakTrackingAllocator assetAlloc;
    const AllocatorContext inCtx = inputAlloc.Context();
    const AllocatorContext asCtx = assetAlloc.Context();

    constexpr uint32_t kPayloadBytes = 16384u; // 16 KiB per asset
    constexpr uint32_t kQueueSlots = 4u;       // 64 KiB pendingBytes limit
    constexpr uint32_t kPendingLimit = kQueueSlots * kPayloadBytes;
    constexpr uint32_t kConcurrent = 16u;

    Limits limits{};
    limits.maxBytes = 1024u * 1024u;
    limits.pendingBytes = kPendingLimit;
    limits.maxDimension = 4096u;

    const Domain domain{201, 1, UINT64_C(0x10001)};

#if !defined(__EMSCRIPTEN__)
    ParallelRunner pool(kConcurrent);
#endif

    uint64_t callerInputBytes = 0;
    uint64_t baselineActiveBytes = 0;
    uint64_t naturalPeakBytes = 0;
    uint64_t naturalTransientDelta = 0;
    uint64_t syncPeakBytes = 0;
    uint64_t syncTransientDelta = 0;
    uint64_t racePeakBytes = 0;
    uint64_t raceTransientOvershoot = 0;
    uint64_t wastedRejectedAllocs = 0;
    uint32_t raceAccepted = 0;
    uint32_t raceRejected = 0;
    uint32_t dupAccepted = 0;
    uint32_t dupStale = 0;
    uint32_t staleTicketsRejected = 0;
    uint32_t retriesSucceeded = 0;

    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, domain, ReadSource{}, limits);
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        // Prepare caller inputs in a separate allocator domain (docs/asset.md §2.3).
        Array<Array<uint8_t>> prePayloads(inCtx);
        Array<Content> preSpecs(inCtx);
        Array<Request<Blob>> preReqs(inCtx);
        C02_CHECK(prePayloads.Reserve(kQueueSlots));
        C02_CHECK(preSpecs.Reserve(kQueueSlots));
        C02_CHECK(preReqs.Reserve(kQueueSlots));

        for (uint32_t i = 0; i < kQueueSlots; ++i) {
            C02_CHECK(prePayloads.TryEmplaceBack(MakeBlob(inCtx, kPayloadBytes, 0x100u + i)));
            C02_CHECK(preSpecs.TryPushBack(MakeSpec(1, prePayloads.Data()[i].AsSpan())));
            auto req = C02_GET(mgr.Load<Blob>({0x1000u + i, AssetType::Blob, 0}, preSpecs.Data()[i]));
            C02_CHECK(req.started);
            C02_CHECK(mgr.Complete(req.subscription.ticket, prePayloads.Data()[i].AsSpan()));
            C02_CHECK(preReqs.TryPushBack(req));
        }
        // Queue is now 100% FULL: PendingBytes() == 65536.
        C02_CHECK(mgr.PendingBytes() == kPendingLimit);

        Array<Array<uint8_t>> overflowPayloads(inCtx);
        Array<Content> overflowSpecs(inCtx);
        Array<Request<Blob>> overflowReqs(inCtx);
        C02_CHECK(overflowPayloads.Reserve(kConcurrent));
        C02_CHECK(overflowSpecs.Reserve(kConcurrent));
        C02_CHECK(overflowReqs.Reserve(kConcurrent));

        for (uint32_t i = 0; i < kConcurrent; ++i) {
            C02_CHECK(overflowPayloads.TryEmplaceBack(MakeBlob(inCtx, kPayloadBytes, 0x200u + i)));
            C02_CHECK(overflowSpecs.TryPushBack(MakeSpec(1, overflowPayloads.Data()[i].AsSpan())));
            auto req = C02_GET(mgr.Load<Blob>({0x2000u + i, AssetType::Blob, 0}, overflowSpecs.Data()[i]));
            C02_CHECK(req.started);
            C02_CHECK(overflowReqs.TryPushBack(req));
        }
        callerInputBytes = inputAlloc.ActiveBytes();

        // -------------------------------------------------------------------
        // Wave 1A-i: Unthrottled concurrent Complete() against a FULL queue
        // Budget reservation rejects all 16 BEFORE any heap allocation/copy!
        // -------------------------------------------------------------------
        baselineActiveBytes = assetAlloc.ActiveBytes();
        const uint64_t allocsBefore1a = assetAlloc.AllocCalls();
        assetAlloc.ResetWindowPeak();

        std::atomic<uint32_t> oocCount{0};
        struct OverflowCtx {
            AssetManager* mgr;
            const Request<Blob>* reqs;
            const Array<uint8_t>* payloads;
            std::atomic<uint32_t>* oocCount;
        } ctx1a{&mgr, overflowReqs.Data(), overflowPayloads.Data(), &oocCount};

        auto runOverflow = [](void* ptr, uint32_t idx) {
            auto& c = *static_cast<OverflowCtx*>(ptr);
            auto res = c.mgr->Complete(c.reqs[idx].subscription.ticket, c.payloads[idx].AsSpan());
            if (!res && res.Code() == ErrorCode::OutOfCapacity) {
                c.oocCount->fetch_add(1, std::memory_order_relaxed);
            }
        };

#if defined(__EMSCRIPTEN__)
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            runOverflow(&ctx1a, i);
        }
#else
        pool.Run(kConcurrent, runOverflow, &ctx1a);
#endif
        C02_CHECK(oocCount.load() == kConcurrent);
        C02_CHECK(mgr.PendingBytes() == kPendingLimit);
        naturalPeakBytes = assetAlloc.PeakBytes();
        C02_CHECK(naturalPeakBytes == baselineActiveBytes);
        naturalTransientDelta = naturalPeakBytes - baselineActiveBytes;
        C02_CHECK(naturalTransientDelta == 0u);
        wastedRejectedAllocs += assetAlloc.AllocCalls() - allocsBefore1a;
        C02_CHECK(assetAlloc.AllocCalls() == allocsBefore1a);
        C02_CHECK(assetAlloc.ActiveBytes() == baselineActiveBytes);

        // Old rejected tickets must be permanently invalidated (StaleLease).
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            const LoadTicket oldT = overflowReqs.Data()[i].subscription.ticket;
            C02_CHECK(mgr.Complete(oldT, overflowPayloads.Data()[i].AsSpan()).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.Publish(oldT).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.Cancel(overflowReqs.Data()[i].subscription).Code() == ErrorCode::StaleLease);
            staleTicketsRejected += 3u;
        }
        C02_CHECK(mgr.PendingBytes() == kPendingLimit);

        // -------------------------------------------------------------------
        // Wave 1A-ii: Barrier-armed full-queue concurrent rejection (P0-04)
        // Re-load the 16 assets and arm the 16-thread staging barrier; with
        // pre-allocation budget reservation, ZERO threads ever enter Allocate()
        // and syncTransientDelta MUST be strictly 0 on both Native and WASM.
        // -------------------------------------------------------------------
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({0x2000u + i, AssetType::Blob, 0}, overflowSpecs.Data()[i]));
            C02_CHECK(req.started);
            overflowReqs.Data()[i] = req;
        }
        C02_CHECK(assetAlloc.ActiveBytes() == baselineActiveBytes);
        const uint64_t allocsBefore1a2 = assetAlloc.AllocCalls();
        assetAlloc.ResetWindowPeak();
        oocCount.store(0, std::memory_order_release);

#if !defined(__EMSCRIPTEN__)
        assetAlloc.ArmStagingBarrier(kConcurrent, kPayloadBytes);
        pool.Run(kConcurrent, runOverflow, &ctx1a);
        assetAlloc.DisarmStagingBarrier();
#else
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            runOverflow(&ctx1a, i);
        }
#endif
        C02_CHECK(oocCount.load() == kConcurrent);
        C02_CHECK(mgr.PendingBytes() == kPendingLimit);
        syncPeakBytes = assetAlloc.PeakBytes();
        C02_CHECK(syncPeakBytes == baselineActiveBytes);
        syncTransientDelta = syncPeakBytes - baselineActiveBytes;
        C02_CHECK(syncTransientDelta == 0u);
        wastedRejectedAllocs += assetAlloc.AllocCalls() - allocsBefore1a2;
        C02_CHECK(assetAlloc.AllocCalls() == allocsBefore1a2);
        C02_CHECK(assetAlloc.ActiveBytes() == baselineActiveBytes);

        // -------------------------------------------------------------------
        // Wave 1B: Drain queue via Publish, then 16-way race into EMPTY queue
        // (exactly 4 succeed, 12 rejected OutOfCapacity BEFORE allocation).
        // On Native, synchronize all 4 winning threads inside Allocate() so all
        // 4 staging allocations overlap simultaneously while the 12 losing
        // threads race concurrently — overshoot MUST remain strictly 0!
        // -------------------------------------------------------------------
        for (uint32_t i = 0; i < kQueueSlots; ++i) {
            C02_CHECK(mgr.Publish(preReqs.Data()[i].subscription.ticket));
        }
        C02_CHECK(mgr.PendingBytes() == 0);

        for (uint32_t i = 0; i < kConcurrent; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({0x2000u + i, AssetType::Blob, 0}, overflowSpecs.Data()[i]));
            C02_CHECK(req.started);
            overflowReqs.Data()[i] = req;
        }

        const uint64_t preRaceActiveBytes = assetAlloc.ActiveBytes();
        const uint64_t allocsBefore1b = assetAlloc.AllocCalls();
        const uint64_t freesBefore1b = assetAlloc.FreeCalls();
        assetAlloc.ResetWindowPeak();

        uint8_t outcome[kConcurrent]{}; // 1 = accepted, 2 = OutOfCapacity
        std::atomic<uint32_t> accCount{0};
        std::atomic<uint32_t> rejCount{0};

        struct RaceCtx {
            AssetManager* mgr;
            const Request<Blob>* reqs;
            const Array<uint8_t>* payloads;
            uint8_t* outcome;
            std::atomic<uint32_t>* acc;
            std::atomic<uint32_t>* rej;
        } raceCtx{&mgr, overflowReqs.Data(), overflowPayloads.Data(), outcome, &accCount, &rejCount};

        auto runRace = [](void* ptr, uint32_t idx) {
            auto& c = *static_cast<RaceCtx*>(ptr);
            auto res = c.mgr->Complete(c.reqs[idx].subscription.ticket, c.payloads[idx].AsSpan());
            if (res) {
                c.outcome[idx] = 1u;
                c.acc->fetch_add(1, std::memory_order_relaxed);
            } else if (res.Code() == ErrorCode::OutOfCapacity) {
                c.outcome[idx] = 2u;
                c.rej->fetch_add(1, std::memory_order_relaxed);
            }
        };

#if defined(__EMSCRIPTEN__)
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            runRace(&raceCtx, i);
        }
#else
        assetAlloc.ArmStagingBarrier(kQueueSlots, kPayloadBytes);
        pool.Run(kConcurrent, runRace, &raceCtx);
        assetAlloc.DisarmStagingBarrier();
#endif
        raceAccepted = accCount.load();
        raceRejected = rejCount.load();
        C02_CHECK(raceAccepted == kQueueSlots);
        C02_CHECK(raceRejected == kConcurrent - kQueueSlots);
        C02_CHECK(mgr.PendingBytes() == kPendingLimit);

        racePeakBytes = assetAlloc.PeakBytes();
        const uint64_t postRaceActiveBytes = assetAlloc.ActiveBytes();
        C02_CHECK(racePeakBytes == postRaceActiveBytes);
        raceTransientOvershoot = racePeakBytes - postRaceActiveBytes;
        C02_CHECK(raceTransientOvershoot == 0u);
        C02_CHECK(postRaceActiveBytes > preRaceActiveBytes);
        const uint64_t wave1bAllocs = assetAlloc.AllocCalls() - allocsBefore1b;
        // Exactly 2 allocations per accepted candidate (Shared<Payload> + String buffer), 0 for rejected!
        C02_CHECK(wave1bAllocs == uint64_t(kQueueSlots) * 2u);
        C02_CHECK(assetAlloc.FreeCalls() == freesBefore1b);
        wastedRejectedAllocs += wave1bAllocs - uint64_t(kQueueSlots) * 2u;
        C02_CHECK(wastedRejectedAllocs == 0u);

        // Verify all 12 rejected tickets fail with StaleLease, and publish the 4 accepted ones.
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            if (outcome[i] == 1u) {
                C02_CHECK(mgr.Publish(overflowReqs.Data()[i].subscription.ticket));
            } else {
                C02_CHECK(outcome[i] == 2u);
                C02_CHECK(mgr.Publish(overflowReqs.Data()[i].subscription.ticket).Code() == ErrorCode::StaleLease);
                ++staleTicketsRejected;
            }
        }
        C02_CHECK(mgr.PendingBytes() == 0);

        // Retry all 12 rejected assets in waves of kQueueSlots and verify byte-exact publication.
        uint32_t inWave = 0;
        Request<Blob> waveReqs[kQueueSlots]{};
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            if (outcome[i] == 2u) {
                auto retry = C02_GET(mgr.Load<Blob>({0x2000u + i, AssetType::Blob, 0}, overflowSpecs.Data()[i]));
                C02_CHECK(retry.started);
                C02_CHECK(mgr.Complete(retry.subscription.ticket, overflowPayloads.Data()[i].AsSpan()));
                waveReqs[inWave++] = retry;
                if (inWave == kQueueSlots) {
                    C02_CHECK(mgr.PendingBytes() == kPendingLimit);
                    for (uint32_t w = 0; w < inWave; ++w) {
                        C02_CHECK(mgr.Publish(waveReqs[w].subscription.ticket));
                        ++retriesSucceeded;
                    }
                    C02_CHECK(mgr.PendingBytes() == 0);
                    inWave = 0;
                }
            }
        }
        C02_CHECK(inWave == 0);
        C02_CHECK(retriesSucceeded == kConcurrent - kQueueSlots);

        // -------------------------------------------------------------------
        // Wave 1C: 16-way concurrent duplicate Complete() on the SAME ticket
        // `completing` state prevents double reservation and wasted copies!
        // -------------------------------------------------------------------
        {
            auto dupPayload = MakeBlob(inCtx, kPayloadBytes, 0x300u);
            const Content dupSpec = MakeSpec(1, dupPayload.AsSpan());
            auto dupReq = C02_GET(mgr.Load<Blob>({0x2999u, AssetType::Blob, 0}, dupSpec));
            const uint64_t allocsBeforeDup = assetAlloc.AllocCalls();
            const uint64_t freesBeforeDup = assetAlloc.FreeCalls();
            assetAlloc.ResetWindowPeak();
            std::atomic<uint32_t> dOk{0};
            std::atomic<uint32_t> dStale{0};
            struct DupCtx {
                AssetManager* mgr;
                LoadTicket ticket;
                Span<const uint8_t> bytes;
                std::atomic<uint32_t>* ok;
                std::atomic<uint32_t>* stale;
            } dupCtx{&mgr, dupReq.subscription.ticket, dupPayload.AsSpan(), &dOk, &dStale};
            auto runDup = [](void* ptr, uint32_t) {
                auto& c = *static_cast<DupCtx*>(ptr);
                auto res = c.mgr->Complete(c.ticket, c.bytes);
                if (res) {
                    c.ok->fetch_add(1, std::memory_order_relaxed);
                } else if (res.Code() == ErrorCode::StaleLease) {
                    c.stale->fetch_add(1, std::memory_order_relaxed);
                }
            };
#if defined(__EMSCRIPTEN__)
            for (uint32_t i = 0; i < kConcurrent; ++i) {
                runDup(&dupCtx, i);
            }
#else
            pool.Run(kConcurrent, runDup, &dupCtx);
#endif
            dupAccepted = dOk.load();
            dupStale = dStale.load();
            C02_CHECK(dupAccepted == 1u && dupStale == kConcurrent - 1u);
            C02_CHECK(assetAlloc.AllocCalls() - allocsBeforeDup == 2u);
            C02_CHECK(assetAlloc.FreeCalls() == freesBeforeDup);
            C02_CHECK(assetAlloc.PeakBytes() == assetAlloc.ActiveBytes());
            C02_CHECK(mgr.PendingBytes() == kPayloadBytes);
            C02_CHECK(mgr.Publish(dupReq.subscription.ticket));
            C02_CHECK(mgr.PendingBytes() == 0u);
        }

        // Byte-exact verification of all 20 published assets.
        for (uint32_t i = 0; i < kQueueSlots; ++i) {
            auto lease = C02_GET(mgr.Acquire(preReqs.Data()[i].handle));
            C02_CHECK(BytesEqual(lease.Bytes(), prePayloads.Data()[i].AsSpan()));
        }
        for (uint32_t i = 0; i < kConcurrent; ++i) {
            auto lease = C02_GET(mgr.Acquire(overflowReqs.Data()[i].handle));
            C02_CHECK(BytesEqual(lease.Bytes(), overflowPayloads.Data()[i].AsSpan()));
        }
        C02_CHECK(mgr.PendingBytes() == 0);
    }

    C02_CHECK(assetAlloc.ActiveCount() == 0 && assetAlloc.ActiveBytes() == 0);
    C02_CHECK(assetAlloc.Backing().InvalidDeallocationCount() == 0);
    C02_CHECK(assetAlloc.Backing().CrossContextDeallocationCount() == 0);
    C02_CHECK(inputAlloc.ActiveCount() == 0 && inputAlloc.ActiveBytes() == 0);

    Fold(UINT64_C(0x5101));
    Fold(kPendingLimit);
    Fold(naturalTransientDelta);
    Fold(syncTransientDelta);
    Fold(raceTransientOvershoot);
    Fold(wastedRejectedAllocs);
    Fold(raceAccepted);
    Fold(raceRejected);
    Fold(dupAccepted);
    Fold(dupStale);
    Fold(staleTicketsRejected);
    Fold(retriesSucceeded);

    printf("CHECK02_S1_STAGING pending_limit=%u caller_input_bytes=%llu baseline_bytes=%llu "
           "natural_peak_bytes=%llu natural_transient_delta=%llu sync_peak_bytes=%llu sync_transient_delta=%llu "
           "race_accepted=%u race_rejected=%u race_peak_bytes=%llu race_overshoot=%llu "
           "wasted_allocs=%llu dup_accepted=%u dup_stale=%u stale_rej=%u retries_ok=%u leaks=0\n",
           kPendingLimit, static_cast<unsigned long long>(callerInputBytes),
           static_cast<unsigned long long>(baselineActiveBytes), static_cast<unsigned long long>(naturalPeakBytes),
           static_cast<unsigned long long>(naturalTransientDelta), static_cast<unsigned long long>(syncPeakBytes),
           static_cast<unsigned long long>(syncTransientDelta), raceAccepted, raceRejected,
           static_cast<unsigned long long>(racePeakBytes), static_cast<unsigned long long>(raceTransientOvershoot),
           static_cast<unsigned long long>(wastedRejectedAllocs), dupAccepted, dupStale, staleTicketsRejected,
           retriesSucceeded);
}

// ===========================================================================
// SCENARIO 2: 4,096-Item Eviction Scan Count, Lock-Hold µs (P50/P95/Max),
// Exact LRU Eviction Order, Slot Generation Reuse & Mixed Partial Eviction
// ===========================================================================
void RunScenario2Evict4096() {
    PeakTrackingAllocator scratchAlloc;
    PeakTrackingAllocator assetAlloc;
    const AllocatorContext scCtx = scratchAlloc.Context();
    const AllocatorContext asCtx = assetAlloc.Context();

    constexpr uint32_t kCap = AssetManager::kCapacity; // 4096
    static_assert(kCap == 4096u);
    constexpr uint32_t kBlobBytes = 256u;
    constexpr uint64_t kAllPayloadBytes = uint64_t(kCap) * kBlobBytes; // 1,048,576 B (1 MiB)
#if defined(__EMSCRIPTEN__)
    constexpr uint32_t kFullRounds = 5u;
#else
    constexpr uint32_t kFullRounds = 12u;
#endif
    constexpr uint32_t kChunkCount = 64u;
    constexpr uint32_t kChunkItems = kCap / kChunkCount; // 64
    constexpr uint32_t kSingleSamples = 64u;

    // Shared template payload of 256 bytes (each asset still gets its own heap copy inside AssetManager).
    auto sharedBlob = MakeBlob(scCtx, kBlobBytes, 0xCAFE4096u);
    const Content sharedSpec = MakeSpec(1, sharedBlob.AsSpan());
    auto sharedBlobV2 = MakeBlob(scCtx, kBlobBytes, 0xBEEF4096u);
    const Content sharedSpecV2 = MakeSpec(2, sharedBlobV2.AsSpan());

    uint64_t fullAllScanPasses = 0;
    uint64_t fullAllSlotScans = 0;
    uint64_t fullAllFreeCalls = 0;
    uint64_t chunkScansPerCall = 0;
    uint32_t reusedSlotsVerified = 0;
    uint32_t reusedGenChanged = 0;
    uint32_t lruOrderChecks = 0;
    double contentionMaxWaitUs = 0.0;
    double scale512Us = 0.0;
    double scale4096Us = 0.0;
    LatencySummary fullStats{};
    LatencySummary chunkStats{};
    LatencySummary singleStats{};

    // -----------------------------------------------------------------------
    // Subtest 2A: Full 4,096-Item Reclaim (All Reclaimable) x kFullRounds
    // Measures scan count, lock-hold µs (P50/P95/Max), exact generation reuse,
    // and Native spinlock contention blocking time.
    // -----------------------------------------------------------------------
    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{202, 1, UINT64_C(0x20001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        Array<AssetHandle<Blob>> handles(scCtx);
        Array<uint32_t> prevGenByIndex(scCtx);
        Array<uint64_t> fullSamplesNs(scCtx);
        C02_CHECK(handles.Reserve(kCap));
        C02_CHECK(prevGenByIndex.Reserve(kCap));
        C02_CHECK(fullSamplesNs.Reserve(kFullRounds));
        for (uint32_t i = 0; i < kCap; ++i) {
            C02_CHECK(handles.TryPushBack(AssetHandle<Blob>{}));
            C02_CHECK(prevGenByIndex.TryPushBack(0u));
        }

        uint64_t nextGuidBase = 1u;
        for (uint32_t round = 0; round < kFullRounds; ++round) {
            // Populate all 4,096 slots.
            Array<uint8_t> seenIdx(scCtx);
            C02_CHECK(seenIdx.Reserve(kCap));
            for (uint32_t i = 0; i < kCap; ++i) {
                C02_CHECK(seenIdx.TryPushBack(0u));
            }
            for (uint32_t i = 0; i < kCap; ++i) {
                auto req = C02_GET(mgr.Load<Blob>({nextGuidBase + i, AssetType::Blob, 0}, sharedSpec));
                C02_CHECK(req.started);
                C02_CHECK(req.handle.IsValid() && req.handle.index < kCap);
                C02_CHECK(seenIdx.Data()[req.handle.index] == 0u);
                seenIdx.Data()[req.handle.index] = 1u;
                if (round == 0) {
                    C02_CHECK(req.handle.index == i);
                } else {
                    // Every reused slot MUST receive a strictly different generation!
                    C02_CHECK(req.handle.generation != prevGenByIndex.Data()[req.handle.index]);
                    if (round == 1) {
                        ++reusedSlotsVerified;
                        ++reusedGenChanged;
                    }
                }
                C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
                C02_CHECK(mgr.Publish(req.subscription.ticket));
                handles.Data()[i] = req.handle;
                prevGenByIndex.Data()[req.handle.index] = req.handle.generation;
            }
            // 4,097th item MUST be rejected with OutOfCapacity!
            C02_CHECK(mgr.Load<Blob>({nextGuidBase + kCap, AssetType::Blob, 0}, sharedSpec).Code() ==
                      ErrorCode::OutOfCapacity);

#if !defined(__EMSCRIPTEN__)
            // On the final round, run a concurrent probe thread calling PendingBytes() to measure
            // actual m_lock spinlock stall experienced by another thread during Reclaim(UINT64_MAX).
            std::atomic<bool> probeActive{false};
            std::atomic<bool> probeReady{false};
            std::atomic<uint64_t> maxProbeWaitNs{0};
            std::thread probeThread;
            if (round == kFullRounds - 1u) {
                probeActive.store(true, std::memory_order_release);
                probeThread = std::thread([&]() {
                    probeReady.store(true, std::memory_order_release);
                    while (probeActive.load(std::memory_order_acquire)) {
                        const uint64_t p0 = NowNanoseconds();
                        const uint32_t p = mgr.PendingBytes();
                        const uint64_t p1 = NowNanoseconds();
                        C02_CHECK(p == 0u);
                        const uint64_t dt = (p1 >= p0) ? (p1 - p0) : 0u;
                        uint64_t prev = maxProbeWaitNs.load(std::memory_order_relaxed);
                        while (dt > prev && !maxProbeWaitNs.compare_exchange_weak(prev, dt)) {
                        }
                    }
                });
                while (!probeReady.load(std::memory_order_acquire)) {
                }
                // Ensure probe thread has entered its polling loop before locking.
                std::this_thread::yield();
            }
#endif

            const uint64_t freesBefore = assetAlloc.FreeCalls();
            const uint64_t t0 = NowNanoseconds();
            const uint64_t freed = mgr.Reclaim(UINT64_MAX);
            const uint64_t t1 = NowNanoseconds();
            const uint64_t freesAfter = assetAlloc.FreeCalls();

#if !defined(__EMSCRIPTEN__)
            if (round == kFullRounds - 1u) {
                probeActive.store(false, std::memory_order_release);
                probeThread.join();
                contentionMaxWaitUs = static_cast<double>(maxProbeWaitNs.load()) / 1000.0;
            }
#endif

            C02_CHECK(freed == kAllPayloadBytes);
            // WP-06 allocates a pin only on PinTextureSlot. A blob owns exactly
            // the live Payload and its String buffer, with no per-slot pin.
            C02_CHECK(freesAfter - freesBefore == uint64_t(kCap) * 2u);
            if (round == 0) {
                fullAllFreeCalls = freesAfter - freesBefore;
                // O(N) intrusive LRU single-pass reclaim telemetry directly from AssetManager.
                const auto st = mgr.LastReclaimStats();
                C02_CHECK(st.passes == 1u);
                C02_CHECK(st.visited == kCap);
                C02_CHECK(st.evicted == kCap);
                C02_CHECK(st.freedBytes == kAllPayloadBytes);
                fullAllScanPasses = st.passes;
                fullAllSlotScans = st.visited;
                // Verify all 4,096 old handles are rejected with InvalidHandle.
                for (uint32_t i = 0; i < kCap; ++i) {
                    C02_CHECK(mgr.Inspect(handles.Data()[i]).Code() == ErrorCode::InvalidHandle);
                }
            }
            C02_CHECK(fullSamplesNs.TryPushBack(t1 >= t0 ? (t1 - t0) : 0u));
            nextGuidBase += kCap + 100u;
        }
        fullStats = SummarizeNs(fullSamplesNs.Data(), kFullRounds, scCtx);
        scale4096Us = fullStats.p50Us;
        C02_CHECK(reusedSlotsVerified == kCap && reusedGenChanged == kCap);
    }

    // -----------------------------------------------------------------------
    // Subtest 2B: Chunked 4,096 Eviction (64 calls x 64 items) + Exact LRU Order
    // -----------------------------------------------------------------------
    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{202, 2, UINT64_C(0x20001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        Array<AssetHandle<Blob>> handles(scCtx);
        Array<uint64_t> chunkSamplesNs(scCtx);
        C02_CHECK(handles.Reserve(kCap));
        C02_CHECK(chunkSamplesNs.Reserve(kChunkCount));

        for (uint32_t i = 0; i < kCap; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({20001u + i, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req.subscription.ticket));
            C02_CHECK(handles.TryPushBack(req.handle));
        }

        // Refresh the oldest 64 slots (0..63) via Acquire + immediate release so their
        // `touched` clock becomes the NEWEST; they must be evicted LAST (in chunk 63)!
        for (uint32_t i = 0; i < kChunkItems; ++i) {
            auto lease = C02_GET(mgr.Acquire(handles.Data()[i]));
            C02_CHECK(lease.Bytes().Size() == kBlobBytes);
        }

        for (uint32_t c = 0; c < kChunkCount; ++c) {
            const uint64_t targetBytes = uint64_t(kChunkItems) * kBlobBytes;
            const uint64_t t0 = NowNanoseconds();
            const uint64_t freed = mgr.Reclaim(targetBytes);
            const uint64_t t1 = NowNanoseconds();
            C02_CHECK(freed == targetBytes);
            const auto chunkSt = mgr.LastReclaimStats();
            C02_CHECK(chunkSt.passes == 1u && chunkSt.visited == kChunkItems && chunkSt.evicted == kChunkItems);
            if (c == 0u) {
                chunkScansPerCall = chunkSt.visited;
            }
            C02_CHECK(chunkSamplesNs.TryPushBack(t1 >= t0 ? (t1 - t0) : 0u));

            // Expected victim range for chunk c:
            // c = 0..62 -> handles[(c+1)*64 .. (c+2)*64 - 1]
            // c = 63    -> handles[0 .. 63]
            const uint32_t base = (c < kChunkCount - 1u) ? ((c + 1u) * kChunkItems) : 0u;
            for (uint32_t k = 0; k < kChunkItems; ++k) {
                C02_CHECK(mgr.Inspect(handles.Data()[base + k]).Code() == ErrorCode::InvalidHandle);
                ++lruOrderChecks;
            }
            if (c < kChunkCount - 1u) {
                // Refreshed slot 0 must still be alive until the final chunk 63!
                C02_CHECK(C02_GET(mgr.Inspect(handles.Data()[0])).state == State::Loaded);
            }
        }
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
        chunkStats = SummarizeNs(chunkSamplesNs.Data(), kChunkCount, scCtx);
    }

    // -----------------------------------------------------------------------
    // Subtest 2C: Single-Item Reclaim(1) at N=4096 (64 samples) + N=512 Scaling
    // -----------------------------------------------------------------------
    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{202, 3, UINT64_C(0x20001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        for (uint32_t i = 0; i < kCap; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({30001u + i, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req.subscription.ticket));
        }
        Array<uint64_t> singleSamplesNs(scCtx);
        C02_CHECK(singleSamplesNs.Reserve(kSingleSamples));
        for (uint32_t i = 0; i < kSingleSamples; ++i) {
            const uint64_t t0 = NowNanoseconds();
            const uint64_t freed = mgr.Reclaim(1u);
            const uint64_t t1 = NowNanoseconds();
            C02_CHECK(freed == kBlobBytes);
            const auto singleSt = mgr.LastReclaimStats();
            C02_CHECK(singleSt.passes == 1u && singleSt.visited == 1u && singleSt.evicted == 1u);
            C02_CHECK(singleSamplesNs.TryPushBack(t1 >= t0 ? (t1 - t0) : 0u));
        }
        singleStats = SummarizeNs(singleSamplesNs.Data(), kSingleSamples, scCtx);
    }
    {
        // N = 512 comparison baseline (513 * 512 = 262,656 scans vs 16,781,312 at N = 4096)
        constexpr uint32_t kSmallN = 512u;
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{202, 4, UINT64_C(0x20001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;
        for (uint32_t i = 0; i < kSmallN; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({40001u + i, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req.subscription.ticket));
        }
        const uint64_t t0 = NowNanoseconds();
        const uint64_t freed = mgr.Reclaim(UINT64_MAX);
        const uint64_t t1 = NowNanoseconds();
        C02_CHECK(freed == uint64_t(kSmallN) * kBlobBytes);
        scale512Us = static_cast<double>(t1 >= t0 ? (t1 - t0) : 0u) / 1000.0;
    }

    // -----------------------------------------------------------------------
    // Subtest 2D: Mixed 4,096-Item Partial Eviction
    //   2,048 reclaimable + 1,024 pinned slots (768 v1 + 256 v2 with surviving v1 readers)
    //   + 1,024 in-flight (512 initial + 256 reloading + 256 staged candidate)
    // -----------------------------------------------------------------------
    uint64_t mixedPasses = 0;
    uint64_t mixedSlotScans = 0;
    double mixedLockHoldUs = 0.0;
    uint32_t mixedReusedGenChanged = 0;
    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{202, 5, UINT64_C(0x20001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        constexpr uint32_t kReclaimable = 2048u;
        constexpr uint32_t kLeaseV1 = 768u;
        constexpr uint32_t kLeaseOldV1OnV2 = 256u;
        constexpr uint32_t kTotalLeases = kLeaseV1 + kLeaseOldV1OnV2; // 1024
        constexpr uint32_t kInFlightInit = 512u;
        constexpr uint32_t kInFlightReload = 256u;
        constexpr uint32_t kInFlightStaged = 256u;
        constexpr uint32_t kTotalInFlight = kInFlightInit + kInFlightReload + kInFlightStaged; // 1024
        static_assert(kReclaimable + kTotalLeases + kTotalInFlight == kCap);

        Array<AssetHandle<Blob>> reclaimHandles(scCtx);
        Array<AssetHandle<Blob>> leaseHandles(scCtx);
        Array<ReadLease> activeLeases(scCtx);
        Array<ReadLease> oldLeases(scCtx);
        Array<Request<Blob>> initReqs(scCtx);
        Array<Request<Blob>> reloadReqs(scCtx);
        Array<Request<Blob>> stagedReqs(scCtx);

        C02_CHECK(reclaimHandles.Reserve(kReclaimable));
        C02_CHECK(leaseHandles.Reserve(kTotalLeases));
        C02_CHECK(activeLeases.Reserve(kTotalLeases));
        C02_CHECK(oldLeases.Reserve(kLeaseOldV1OnV2));
        C02_CHECK(initReqs.Reserve(kInFlightInit));
        C02_CHECK(reloadReqs.Reserve(kInFlightReload));
        C02_CHECK(stagedReqs.Reserve(kInFlightStaged));

        uint64_t guid = 50001u;
        // 1) 2,048 reclaimable published assets
        for (uint32_t i = 0; i < kReclaimable; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({guid++, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req.subscription.ticket));
            C02_CHECK(reclaimHandles.TryPushBack(req.handle));
        }
        // 2) 768 published assets pinned by active v1 ReadLease
        for (uint32_t i = 0; i < kLeaseV1; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({guid++, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req.subscription.ticket));
            auto lease = C02_GET(mgr.Acquire(req.handle));
            C02_CHECK(leaseHandles.TryPushBack(req.handle));
            C02_CHECK(activeLeases.TryEmplaceBack(std::move(lease)));
        }
        // 3) 256 published assets reloaded to v2 while holding an OLD v1 ReadLease
        for (uint32_t i = 0; i < kLeaseOldV1OnV2; ++i) {
            const AssetKey k{guid++, AssetType::Blob, 0};
            auto req1 = C02_GET(mgr.Load<Blob>(k, sharedSpec));
            C02_CHECK(mgr.Complete(req1.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req1.subscription.ticket));
            auto oldLease = C02_GET(mgr.Acquire(req1.handle));
            auto req2 = C02_GET(mgr.Load<Blob>(k, sharedSpecV2));
            C02_CHECK(req2.handle == req1.handle);
            C02_CHECK(mgr.Complete(req2.subscription.ticket, sharedBlobV2.AsSpan()));
            C02_CHECK(mgr.Publish(req2.subscription.ticket));
            C02_CHECK(oldLease.Ticket().version == 1u);
            C02_CHECK(leaseHandles.TryPushBack(req1.handle));
            // The old reader protects v1 bytes only. Pin the actual v2 slot for this workload.
            C02_CHECK(oldLeases.TryEmplaceBack(std::move(oldLease)));
            C02_CHECK(activeLeases.TryEmplaceBack(C02_GET(mgr.Acquire(req2.handle))));
        }
        // 4) 512 in-flight initial loads (pre-Complete)
        for (uint32_t i = 0; i < kInFlightInit; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({guid++, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(initReqs.TryPushBack(req));
        }
        // 5) 256 in-flight reloads of already published v1 assets
        for (uint32_t i = 0; i < kInFlightReload; ++i) {
            const AssetKey k{guid++, AssetType::Blob, 0};
            auto r1 = C02_GET(mgr.Load<Blob>(k, sharedSpec));
            C02_CHECK(mgr.Complete(r1.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(r1.subscription.ticket));
            auto r2 = C02_GET(mgr.Load<Blob>(k, sharedSpecV2));
            C02_CHECK(r2.handle == r1.handle && r2.started);
            C02_CHECK(reloadReqs.TryPushBack(r2));
        }
        // 6) 256 staged candidates (Complete done, awaiting Publish)
        for (uint32_t i = 0; i < kInFlightStaged; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({guid++, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(stagedReqs.TryPushBack(req));
        }
        const uint32_t expectedPending = kInFlightStaged * kBlobBytes;
        C02_CHECK(mgr.PendingBytes() == expectedPending);
        // Table is at exact 4,096 capacity!
        C02_CHECK(mgr.Load<Blob>({guid + 999u, AssetType::Blob, 0}, sharedSpec).Code() == ErrorCode::OutOfCapacity);

        const uint64_t t0 = NowNanoseconds();
        const uint64_t freed = mgr.Reclaim(UINT64_MAX);
        const uint64_t t1 = NowNanoseconds();
        mixedLockHoldUs = static_cast<double>(t1 >= t0 ? (t1 - t0) : 0u) / 1000.0;
        C02_CHECK(freed == uint64_t(kReclaimable) * kBlobBytes);
        const auto mixedSt = mgr.LastReclaimStats();
        C02_CHECK(mixedSt.passes == 1u && mixedSt.visited == kCap && mixedSt.evicted == kReclaimable &&
                  mixedSt.freedBytes == uint64_t(kReclaimable) * kBlobBytes);
        mixedPasses = mixedSt.passes;
        mixedSlotScans = mixedSt.visited;

        // Verify ALL 2,048 reclaimable slots were evicted.
        for (uint32_t i = 0; i < kReclaimable; ++i) {
            C02_CHECK(mgr.Inspect(reclaimHandles.Data()[i]).Code() == ErrorCode::InvalidHandle);
        }
        // Verify ZERO of 1,024 ReadLease-pinned slots were evicted (100% protected!).
        for (uint32_t i = 0; i < kTotalLeases; ++i) {
            const auto st = C02_GET(mgr.Inspect(leaseHandles.Data()[i]));
            C02_CHECK(st.state == State::Loaded);
            if (i >= kLeaseV1) {
                C02_CHECK(st.published == 2u);
                C02_CHECK(BytesEqual(oldLeases.Data()[i - kLeaseV1].Bytes(), sharedBlob.AsSpan()));
                C02_CHECK(BytesEqual(activeLeases.Data()[i].Bytes(), sharedBlobV2.AsSpan()));
                auto liveV2 = C02_GET(mgr.Acquire(leaseHandles.Data()[i]));
                C02_CHECK(BytesEqual(liveV2.Bytes(), sharedBlobV2.AsSpan()));
            } else {
                C02_CHECK(BytesEqual(activeLeases.Data()[i].Bytes(), sharedBlob.AsSpan()));
            }
        }
        // Verify ZERO of 1,024 in-flight slots were evicted & PendingBytes unchanged!
        C02_CHECK(mgr.PendingBytes() == expectedPending);
        for (uint32_t i = 0; i < kInFlightInit; ++i) {
            const auto st = C02_GET(mgr.Inspect(initReqs.Data()[i].handle));
            C02_CHECK(st.state == State::Loading && !st.queued);
        }
        for (uint32_t i = 0; i < kInFlightReload; ++i) {
            const auto st = C02_GET(mgr.Inspect(reloadReqs.Data()[i].handle));
            C02_CHECK(st.state == State::Loaded && st.published == 1u && !st.queued);
        }
        for (uint32_t i = 0; i < kInFlightStaged; ++i) {
            const auto st = C02_GET(mgr.Inspect(stagedReqs.Data()[i].handle));
            C02_CHECK(st.state == State::Loading && st.queued);
        }

        // Reuse all 2,048 evicted slots and confirm strictly new generations.
        for (uint32_t i = 0; i < kReclaimable; ++i) {
            auto req = C02_GET(mgr.Load<Blob>({guid++, AssetType::Blob, 0}, sharedSpec));
            C02_CHECK(req.handle.index < kReclaimable);
            C02_CHECK(req.handle.generation != reclaimHandles.Data()[req.handle.index].generation);
            C02_CHECK(mgr.Complete(req.subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(req.subscription.ticket));
            ++mixedReusedGenChanged;
        }
        C02_CHECK(mixedReusedGenChanged == kReclaimable);

        // Complete & Publish all 1,024 in-flight items, release all 1,024 leases -> full reclaim succeeds!
        for (uint32_t i = 0; i < kInFlightInit; ++i) {
            C02_CHECK(mgr.Complete(initReqs.Data()[i].subscription.ticket, sharedBlob.AsSpan()));
            C02_CHECK(mgr.Publish(initReqs.Data()[i].subscription.ticket));
        }
        for (uint32_t i = 0; i < kInFlightReload; ++i) {
            C02_CHECK(mgr.Complete(reloadReqs.Data()[i].subscription.ticket, sharedBlobV2.AsSpan()));
            C02_CHECK(mgr.Publish(reloadReqs.Data()[i].subscription.ticket));
        }
        for (uint32_t i = 0; i < kInFlightStaged; ++i) {
            C02_CHECK(mgr.Publish(stagedReqs.Data()[i].subscription.ticket));
        }
        C02_CHECK(mgr.PendingBytes() == 0u);
        // While leases are still held, only 4096 - 1024 = 3072 slots are reclaimable!
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == uint64_t(kCap - kTotalLeases) * kBlobBytes);
        const auto both = mgr.InspectMemory();
        C02_CHECK(both.retiredLeaseBytes == uint64_t(kLeaseOldV1OnV2) * kBlobBytes);
        C02_CHECK(both.leasedPinnedBytes == both.retiredLeaseBytes + uint64_t(kTotalLeases) * kBlobBytes);
        C02_CHECK(both.pinnedSlots == kTotalLeases);
        // Drop all 1,024 ReadLeases -> final 1,024 slots reclaim cleanly!
        for (uint32_t i = 0; i < kTotalLeases; ++i) {
            activeLeases.Data()[i] = {};
        }
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == uint64_t(kTotalLeases) * kBlobBytes);
        const auto retired = mgr.InspectMemory();
        C02_CHECK(retired.activeSlots == 0 && retired.retiredLeaseBytes == both.retiredLeaseBytes &&
                  retired.leasedPinnedBytes == retired.retiredLeaseBytes);
        for (uint32_t i = 0; i < kLeaseOldV1OnV2; ++i) {
            C02_CHECK(mgr.Inspect(leaseHandles.Data()[i + kLeaseV1]).Code() == ErrorCode::InvalidHandle);
            C02_CHECK(BytesEqual(oldLeases.Data()[i].Bytes(), sharedBlob.AsSpan()));
            oldLeases.Data()[i] = {};
        }
        const auto drained = mgr.InspectMemory();
        C02_CHECK(drained.leasedPinnedBytes == 0 && drained.retiredLeaseBytes == 0);
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
    }

    C02_CHECK(assetAlloc.ActiveCount() == 0 && assetAlloc.ActiveBytes() == 0);
    C02_CHECK(assetAlloc.Backing().InvalidDeallocationCount() == 0);
    C02_CHECK(assetAlloc.Backing().CrossContextDeallocationCount() == 0);

    Fold(UINT64_C(0x5202));
    Fold(fullAllScanPasses);
    Fold(fullAllSlotScans);
    Fold(reusedSlotsVerified);
    Fold(reusedGenChanged);
    Fold(lruOrderChecks);
    Fold(mixedPasses);
    Fold(mixedSlotScans);
    Fold(mixedReusedGenChanged);

    printf("CHECK02_S2_EVICT4096_FULL capacity=%u rounds=%u scan_passes=%llu slot_scans=%llu free_calls=%llu "
           "p50_us=%.2f p95_us=%.2f max_us=%.2f mean_us=%.2f contention_max_us=%.2f "
           "reused_slots=%u gen_changed=%u scale512_us=%.2f scale4096_us=%.2f\n",
           kCap, kFullRounds, static_cast<unsigned long long>(fullAllScanPasses),
           static_cast<unsigned long long>(fullAllSlotScans), static_cast<unsigned long long>(fullAllFreeCalls),
           fullStats.p50Us, fullStats.p95Us, fullStats.maxUs, fullStats.meanUs, contentionMaxWaitUs,
           reusedSlotsVerified, reusedGenChanged, scale512Us, scale4096Us);
    printf("CHECK02_S2_EVICT4096_CHUNK chunks=%u items_per_chunk=%u scans_per_chunk=%llu lru_checks=%u "
           "p50_us=%.2f p95_us=%.2f max_us=%.2f single_at_4096_p50_us=%.2f single_at_4096_p95_us=%.2f "
           "single_at_4096_max_us=%.2f\n",
           kChunkCount, kChunkItems, static_cast<unsigned long long>(chunkScansPerCall), lruOrderChecks,
           chunkStats.p50Us, chunkStats.p95Us, chunkStats.maxUs, singleStats.p50Us, singleStats.p95Us,
           singleStats.maxUs);
    printf("CHECK02_S2_EVICT4096_MIXED reclaimable=2048 lease_pinned=1024 inflight_pinned=1024 "
           "scan_passes=%llu slot_scans=%llu lock_hold_us=%.2f reused_gen_changed=%u "
           "lease_evict_violations=0 inflight_evict_violations=0\n",
           static_cast<unsigned long long>(mixedPasses), static_cast<unsigned long long>(mixedSlotScans),
           mixedLockHoldUs, mixedReusedGenChanged);
}

// ===========================================================================
// SCENARIO 3: Negative Cases — Cancel, Fail, Validation, OOM, Supersede &
// Retry Budget Accounting (Zero Leakage, Exact PendingBytes() == 0)
// ===========================================================================
void RunScenario3CancelFailRetryBudget() {
    PeakTrackingAllocator scratchAlloc;
    PeakTrackingAllocator assetAlloc;
    const AllocatorContext scCtx = scratchAlloc.Context();
    const AllocatorContext asCtx = assetAlloc.Context();

    constexpr uint32_t kPendingCap = 32768u; // 32 KiB
    Limits limits{};
    limits.maxBytes = 1024u * 1024u;
    limits.pendingBytes = kPendingCap;
    limits.maxDimension = 4096u;

    uint32_t cancelCycles = 0;
    uint32_t failCycles = 0;
    uint32_t validationRejects = 0;
    uint32_t oomRejects = 0;
    uint32_t supersedeCredits = 0;
    uint32_t stormRounds = 0;

    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{203, 1, UINT64_C(0x30001)}, ReadSource{}, limits);
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        auto blob4kV1 = MakeBlob(scCtx, 4096u, 0x301u);
        auto blob4kV2 = MakeBlob(scCtx, 4096u, 0x302u);
        auto blob8kV3 = MakeBlob(scCtx, 8192u, 0x303u);
        auto blob40k = MakeBlob(scCtx, 40960u, 0x304u); // exceeds 32 KiB pendingBytes
        const Content spec4kV1 = MakeSpec(1, blob4kV1.AsSpan());
        const Content spec4kV2 = MakeSpec(2, blob4kV2.AsSpan());
        const Content spec8kV3 = MakeSpec(3, blob8kV3.AsSpan());
        const Content spec40k = MakeSpec(4, blob40k.AsSpan());

        // 3.1 Pre-Complete cancel + late Complete StaleLease + retry
        {
            const AssetKey k{0x3101u, AssetType::Blob, 0};
            auto r1 = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(mgr.Cancel(r1.subscription));
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(mgr.Complete(r1.subscription.ticket, blob4kV1.AsSpan()).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.PendingBytes() == 0u);
            auto r2 = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(r2.started && mgr.Complete(r2.subscription.ticket, blob4kV1.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 4096u);
            C02_CHECK(mgr.Publish(r2.subscription.ticket));
            C02_CHECK(mgr.PendingBytes() == 0u);
            ++cancelCycles;
        }

        // 3.2 Post-Complete (staged) 16-reader partial cancels & final cancel drops PendingBytes to 0
        {
            const AssetKey k{0x3102u, AssetType::Blob, 0};
            // Publish v1 first so we also prove v1 survives v2 abort.
            auto init = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(mgr.Complete(init.subscription.ticket, blob4kV1.AsSpan()));
            C02_CHECK(mgr.Publish(init.subscription.ticket));

            const uint64_t liveBaseline = assetAlloc.ActiveBytes();
            Request<Blob> subs[16]{};
            for (uint32_t i = 0; i < 16u; ++i) {
                subs[i] = C02_GET(mgr.Load<Blob>(k, spec4kV2));
                C02_CHECK(subs[i].started == (i == 0u));
            }
            C02_CHECK(mgr.Complete(subs[0].subscription.ticket, blob4kV2.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 4096u);
            C02_CHECK(assetAlloc.ActiveBytes() > liveBaseline);

            for (uint32_t i = 0; i < 15u; ++i) {
                C02_CHECK(mgr.Cancel(subs[i].subscription));
                C02_CHECK(mgr.PendingBytes() == 4096u);
                // Duplicate cancel must return StaleLease without touching budget.
                C02_CHECK(mgr.Cancel(subs[i].subscription).Code() == ErrorCode::StaleLease);
                C02_CHECK(mgr.PendingBytes() == 4096u);
            }
            // 16th (last) reader cancels -> staged candidate freed immediately & PendingBytes == 0!
            C02_CHECK(mgr.Cancel(subs[15].subscription));
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(assetAlloc.ActiveBytes() == liveBaseline);
            C02_CHECK(mgr.Publish(subs[0].subscription.ticket).Code() == ErrorCode::StaleLease);
            // v1 still intact; retry v2 succeeds!
            C02_CHECK(BytesEqual(C02_GET(mgr.Acquire(init.handle)).Bytes(), blob4kV1.AsSpan()));
            auto retry = C02_GET(mgr.Load<Blob>(k, spec4kV2));
            C02_CHECK(retry.started && mgr.Complete(retry.subscription.ticket, blob4kV2.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 4096u);
            C02_CHECK(mgr.Publish(retry.subscription.ticket));
            C02_CHECK(mgr.PendingBytes() == 0u);
            ++cancelCycles;
        }

        // 3.3 Explicit Fail() pre-Complete and post-Complete (late Fail must not corrupt staged budget!)
        {
            const AssetKey k{0x3103u, AssetType::Blob, 0};
            auto r1 = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(mgr.Fail(r1.subscription.ticket, ErrorCode::IOError));
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(mgr.Complete(r1.subscription.ticket, blob4kV1.AsSpan()).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.PendingBytes() == 0u);

            auto r2 = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(mgr.Complete(r2.subscription.ticket, blob4kV1.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 4096u);
            // Late Fail after Complete must be rejected with StaleLease and preserve PendingBytes == 4096!
            C02_CHECK(mgr.Fail(r2.subscription.ticket, ErrorCode::IOError).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.PendingBytes() == 4096u);
            C02_CHECK(mgr.Publish(r2.subscription.ticket));
            C02_CHECK(mgr.PendingBytes() == 0u);
            ++failCycles;
        }

        // 3.4 All validation failures, PendingBytes overflow, and injected OOM inside Complete()
        {
            const AssetKey k{0x3104u, AssetType::Blob, 0};
            auto v1 = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(mgr.Complete(v1.subscription.ticket, blob4kV1.AsSpan()));
            C02_CHECK(mgr.Publish(v1.subscription.ticket));
            const uint64_t liveBase = assetAlloc.ActiveBytes();

            // (a) Digest mismatch
            auto badDigest = MakeBlob(scCtx, 4096u, 0x302u);
            badDigest.Data()[100] ^= 0xFFu;
            auto ra = C02_GET(mgr.Load<Blob>(k, spec4kV2));
            C02_CHECK(mgr.Complete(ra.subscription.ticket, badDigest.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            C02_CHECK(mgr.PendingBytes() == 0u && assetAlloc.ActiveBytes() == liveBase);
            ++validationRejects;

            // (b) Size mismatch (rejected in Lock 1 before budget reservation with 0 allocations)
            auto rb = C02_GET(mgr.Load<Blob>(k, spec4kV2));
            const uint64_t callsBeforeSizeBad = assetAlloc.AllocCalls();
            C02_CHECK(mgr.Complete(rb.subscription.ticket, blob8kV3.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            C02_CHECK(assetAlloc.AllocCalls() == callsBeforeSizeBad);
            C02_CHECK(mgr.PendingBytes() == 0u && assetAlloc.ActiveBytes() == liveBase);
            ++validationRejects;

            // (c) Bad magic (with recomputed matching digest on version 3)
            auto badMagic = MakeBlob(scCtx, 4096u, 0x302u);
            badMagic.Data()[0] = 'X';
            auto rc = C02_GET(mgr.Load<Blob>(k, MakeSpec(3, badMagic.AsSpan())));
            C02_CHECK(mgr.Complete(rc.subscription.ticket, badMagic.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            C02_CHECK(mgr.PendingBytes() == 0u && assetAlloc.ActiveBytes() == liveBase);
            ++validationRejects;

            // (d) Texture dimension overflow trap (65535 x 65535)
            const uint8_t badTex[] = {'N', 'R', 'G', '1', 0xFF, 0xFF, 0xFF, 0xFF, 1, 2, 3, 4};
            const Content badTexSpec = MakeSpec(1, Span<const uint8_t>{badTex, sizeof(badTex)});
            auto rd = C02_GET(mgr.Load<Texture>({0x3199u, AssetType::Texture, 0}, badTexSpec));
            C02_CHECK(mgr.Complete(rd.subscription.ticket, Span<const uint8_t>{badTex, sizeof(badTex)}).Code() ==
                      ErrorCode::IncompatibleContent);
            C02_CHECK(mgr.PendingBytes() == 0u);
            ++validationRejects;

            // (e) Single candidate larger than pendingBytes cap (40 KiB > 32 KiB) -> 0 allocations!
            const uint64_t beforeOverCap = assetAlloc.ActiveBytes();
            const uint64_t callsBeforeOverCap = assetAlloc.AllocCalls();
            assetAlloc.ResetWindowPeak();
            auto re = C02_GET(mgr.Load<Blob>(k, spec40k));
            C02_CHECK(mgr.Complete(re.subscription.ticket, blob40k.AsSpan()).Code() == ErrorCode::OutOfCapacity);
            C02_CHECK(assetAlloc.AllocCalls() == callsBeforeOverCap);
            C02_CHECK(assetAlloc.PeakBytes() == beforeOverCap);
            C02_CHECK(mgr.PendingBytes() == 0u && assetAlloc.ActiveBytes() == beforeOverCap);
            ++validationRejects;

            // (f) Injected allocator OOM on both Payload allocation AND String copy allocation
            for (uint32_t oomStep = 0; oomStep < 2u; ++oomStep) {
                const AssetKey ko{0x3150u + oomStep, AssetType::Blob, 0};
                auto ro = C02_GET(mgr.Load<Blob>(ko, spec4kV1));
                const uint64_t beforeOomBytes = assetAlloc.ActiveBytes();
                // oomStep 0: fail Payload Shared alloc (any size); oomStep 1: fail String buffer (>= 4096)
                assetAlloc.ArmFailNext(1u, oomStep == 0u ? 0u : 4096u);
                C02_CHECK(mgr.Complete(ro.subscription.ticket, blob4kV1.AsSpan()).Code() == ErrorCode::OutOfMemory);
                assetAlloc.DisarmFail();
                C02_CHECK(mgr.PendingBytes() == 0u);
                C02_CHECK(assetAlloc.ActiveBytes() == beforeOomBytes);
                ++oomRejects;
                // Retry immediately after OOM -> succeeds!
                auto retry = C02_GET(mgr.Load<Blob>(ko, spec4kV1));
                C02_CHECK(retry.started && mgr.Complete(retry.subscription.ticket, blob4kV1.AsSpan()));
                C02_CHECK(mgr.PendingBytes() == 4096u);
                C02_CHECK(mgr.Publish(retry.subscription.ticket));
                C02_CHECK(mgr.PendingBytes() == 0u);
            }
            // Original v1 on key k remained completely unaffected throughout all failures!
            C02_CHECK(BytesEqual(C02_GET(mgr.Acquire(v1.handle)).Bytes(), blob4kV1.AsSpan()));
        }

        // 3.5 Version supersede while candidate is STAGED (different sizes: 4096 -> 8192)
        // Verifies Stop() credits back OLD expected.size (4096), NOT new size (8192)!
        {
            const AssetKey k{0x3105u, AssetType::Blob, 0};
            auto v1 = C02_GET(mgr.Load<Blob>(k, spec4kV1));
            C02_CHECK(mgr.Complete(v1.subscription.ticket, blob4kV1.AsSpan()));
            C02_CHECK(mgr.Publish(v1.subscription.ticket));

            auto v2 = C02_GET(mgr.Load<Blob>(k, spec4kV2));
            C02_CHECK(mgr.Complete(v2.subscription.ticket, blob4kV2.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 4096u);

            // Supersede staged v2 (4096 B) with v3 (8192 B) BEFORE Publish(v2)!
            auto v3 = C02_GET(mgr.Load<Blob>(k, spec8kV3));
            C02_CHECK(v3.started && v3.handle == v1.handle);
            // PendingBytes MUST drop 4096 -> 0 immediately!
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(mgr.Publish(v2.subscription.ticket).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.Complete(v3.subscription.ticket, blob8kV3.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 8192u);
            C02_CHECK(mgr.Publish(v3.subscription.ticket));
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(BytesEqual(C02_GET(mgr.Acquire(v1.handle)).Bytes(), blob8kV3.AsSpan()));
            ++supersedeCredits;
        }

        // 3.6 Mixed concurrent cancel / fail / complete / publish / retry storm
        {
            constexpr uint32_t kStormRounds = 48u;
            constexpr uint32_t kWorkers = 16u;
#if !defined(__EMSCRIPTEN__)
            ParallelRunner pool(kWorkers);
#endif
            auto blob2k = MakeBlob(scCtx, 2048u, 0x3600u);
            for (uint32_t round = 0; round < kStormRounds; ++round) {
                const AssetVersion ver = round + 1u;
                const Content spec = MakeSpec(ver, blob2k.AsSpan());
                Request<Blob> reqs[kWorkers]{};
                for (uint32_t i = 0; i < kWorkers; ++i) {
                    reqs[i] = C02_GET(mgr.Load<Blob>({0x36000u + i, AssetType::Blob, 0}, spec));
                }

                struct StormCtx {
                    AssetManager* mgr;
                    Request<Blob>* reqs;
                    Span<const uint8_t> bytes;
                    uint32_t round;
                    uint32_t cap;
                } sctx{&mgr, reqs, blob2k.AsSpan(), round, kPendingCap};

                auto worker = [](void* ptr, uint32_t idx) {
                    auto& c = *static_cast<StormCtx*>(ptr);
                    const uint32_t mode = (idx + c.round) % 4u;
                    if (mode == 0u) {
                        // Cancel pre-complete
                        (void)c.mgr->Cancel(c.reqs[idx].subscription);
                    } else if (mode == 1u) {
                        // Fail pre-complete
                        (void)c.mgr->Fail(c.reqs[idx].subscription.ticket, ErrorCode::IOError);
                    } else if (mode == 2u) {
                        // Complete then Cancel while staged
                        if (c.mgr->Complete(c.reqs[idx].subscription.ticket, c.bytes)) {
                            C02_CHECK(c.mgr->PendingBytes() <= c.cap);
                            (void)c.mgr->Cancel(c.reqs[idx].subscription);
                        }
                    } else {
                        // Complete and leave for owner-thread Publish
                        (void)c.mgr->Complete(c.reqs[idx].subscription.ticket, c.bytes);
                    }
                    C02_CHECK(c.mgr->PendingBytes() <= c.cap);
                };

#if defined(__EMSCRIPTEN__)
                for (uint32_t i = 0; i < kWorkers; ++i) {
                    worker(&sctx, i);
                }
#else
                pool.Run(kWorkers, worker, &sctx);
#endif
                // Owner thread publishes all completed candidates and retries failed/canceled ones.
                for (uint32_t i = 0; i < kWorkers; ++i) {
                    const uint32_t mode = (i + round) % 4u;
                    if (mode == 3u) {
                        C02_CHECK(mgr.Publish(reqs[i].subscription.ticket));
                    } else {
                        auto retry = C02_GET(mgr.Load<Blob>({0x36000u + i, AssetType::Blob, 0}, spec));
                        C02_CHECK(retry.started);
                        C02_CHECK(mgr.Complete(retry.subscription.ticket, blob2k.AsSpan()));
                        C02_CHECK(mgr.Publish(retry.subscription.ticket));
                    }
                }
                C02_CHECK(mgr.PendingBytes() == 0u);
                ++stormRounds;
            }
        }

        // 3.7 Mid-Complete (completing == true, reserved & allocating outside m_lock)
        // interleaving: Cancel, Fail, Supersede (tight & spacious), and Cancel+Reclaim+Reuse.
#if !defined(__EMSCRIPTEN__)
        {
            // (a) Cancel + late Fail + duplicate Complete while worker is paused inside Allocate()
            const AssetKey kMid{0x3170u, AssetType::Blob, 0};
            auto rMid = C02_GET(mgr.Load<Blob>(kMid, spec4kV1));
            const uint64_t activeBefore = assetAlloc.ActiveBytes();
            assetAlloc.ArmHoldGate(4096u);
            Result<void> workerRes{};
            std::thread worker([&]() { workerRes = mgr.Complete(rMid.subscription.ticket, blob4kV1.AsSpan()); });
            assetAlloc.WaitForHoldGateHit();
            C02_CHECK(mgr.PendingBytes() == 4096u);
            C02_CHECK(mgr.Fail(rMid.subscription.ticket, ErrorCode::IOError).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.Complete(rMid.subscription.ticket, blob4kV1.AsSpan()).Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.Cancel(rMid.subscription));
            // Reserved budget stays accounted until worker destroys its payload and returns it.
            C02_CHECK(mgr.PendingBytes() == 4096u);
            assetAlloc.ReleaseHoldGate();
            worker.join();
            C02_CHECK(workerRes.Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(assetAlloc.ActiveBytes() == activeBefore);

            // (b) Supersede v2 (4096 B) -> v3 (8192 B) while v2 is paused inside Allocate().
            // Both fit inside kPendingCap (32 KiB): v3 completes (PendingBytes = 4096 + 8192 = 12288),
            // then v2 wakes, discards its allocation and subtracts exact 4096 -> PendingBytes == 8192!
            const AssetKey kSup{0x3171u, AssetType::Blob, 0};
            auto rv2 = C02_GET(mgr.Load<Blob>(kSup, spec4kV2));
            assetAlloc.ArmHoldGate(4096u);
            Result<void> supWorkerRes{};
            std::thread supWorker([&]() { supWorkerRes = mgr.Complete(rv2.subscription.ticket, blob4kV2.AsSpan()); });
            assetAlloc.WaitForHoldGateHit();
            C02_CHECK(mgr.PendingBytes() == 4096u);
            auto rv3 = C02_GET(mgr.Load<Blob>(kSup, spec8kV3));
            C02_CHECK(rv3.started && rv3.handle == rv2.handle);
            C02_CHECK(mgr.Complete(rv3.subscription.ticket, blob8kV3.AsSpan()));
            C02_CHECK(mgr.PendingBytes() == 4096u + 8192u);
            assetAlloc.ReleaseHoldGate();
            supWorker.join();
            C02_CHECK(supWorkerRes.Code() == ErrorCode::StaleLease);
            C02_CHECK(mgr.PendingBytes() == 8192u);
            C02_CHECK(mgr.Publish(rv3.subscription.ticket));
            C02_CHECK(mgr.PendingBytes() == 0u);
            C02_CHECK(BytesEqual(C02_GET(mgr.Acquire(rv3.handle)).Bytes(), blob8kV3.AsSpan()));
        }
#endif

        // Full reclaim and zero budget check.
        C02_CHECK(mgr.PendingBytes() == 0u);
        C02_CHECK(mgr.Reclaim(UINT64_MAX) > 0u);
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
    }

    C02_CHECK(assetAlloc.ActiveCount() == 0 && assetAlloc.ActiveBytes() == 0);
    C02_CHECK(assetAlloc.Backing().InvalidDeallocationCount() == 0);
    C02_CHECK(assetAlloc.Backing().CrossContextDeallocationCount() == 0);

    Fold(UINT64_C(0x5303));
    Fold(cancelCycles);
    Fold(failCycles);
    Fold(validationRejects);
    Fold(oomRejects);
    Fold(supersedeCredits);
    Fold(stormRounds);

    printf("CHECK02_S3_BUDGET cancel_cycles=%u fail_cycles=%u validation_rej=%u oom_rej=%u "
           "supersede_credits=%u storm_rounds=%u final_pending_bytes=0 leaks=0\n",
           cancelCycles, failCycles, validationRejects, oomRejects, supersedeCredits, stormRounds);
}

// ===========================================================================
// SCENARIO 4: Concurrent Eviction Race vs Active ReadLease, In-Flight Loads,
// Hydration Texture Pins & Surviving ReadLease After Manager Destruction
// ===========================================================================
void RunScenario4LeaseInFlightGuard() {
    PeakTrackingAllocator scratchAlloc;
    PeakTrackingAllocator assetAlloc;
    const AllocatorContext scCtx = scratchAlloc.Context();
    const AllocatorContext asCtx = assetAlloc.Context();

    auto blobV1 = MakeBlob(scCtx, 512u, 0x4101u);
    auto blobV2 = MakeBlob(scCtx, 512u, 0x4102u);
    const Content specV1 = MakeSpec(1, blobV1.AsSpan());
    const Content specV2 = MakeSpec(2, blobV2.AsSpan());

    uint64_t reclaimCalls = 0;
    uint64_t baitEvictedBytes = 0;
    uint32_t leaseRoundsVerified = 0;
    uint32_t inFlightRoundsVerified = 0;
    uint32_t hydrationProtectedOk = 0;

    // 4A: Concurrent aggressive Reclaim(UINT64_MAX) vs active ReadLeases & in-flight loads
    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{204, 1, UINT64_C(0x40001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        constexpr uint32_t kWorkers = 8u;
        constexpr uint32_t kCycles = 48u;
        constexpr uint32_t kPrePinned = 64u;

        // Pre-pin 64 slots (32 v1 + 32 reloaded to v2 holding current v2 ReadLease)
        // BEFORE starting aggressive concurrent Reclaim(UINT64_MAX) so 100% of them
        // endure the entire concurrent reclaim storm!
        Array<AssetHandle<Blob>> prePinnedHandles(scCtx);
        Array<ReadLease> prePinnedLeases(scCtx);
        C02_CHECK(prePinnedHandles.Reserve(kPrePinned));
        C02_CHECK(prePinnedLeases.Reserve(kPrePinned));
        for (uint32_t i = 0; i < kPrePinned; ++i) {
            const AssetKey pk{69000u + i, AssetType::Blob, 0};
            auto r1 = C02_GET(mgr.Load<Blob>(pk, specV1));
            C02_CHECK(mgr.Complete(r1.subscription.ticket, blobV1.AsSpan()));
            C02_CHECK(mgr.Publish(r1.subscription.ticket));
            auto lease = C02_GET(mgr.Acquire(r1.handle));
            if (i >= kPrePinned / 2u) {
                auto r2 = C02_GET(mgr.Load<Blob>(pk, specV2));
                C02_CHECK(r2.handle == r1.handle);
                C02_CHECK(mgr.Complete(r2.subscription.ticket, blobV2.AsSpan()));
                C02_CHECK(mgr.Publish(r2.subscription.ticket));
                // Acquire current v2 lease (decoupled ReadLease: old v1 lease does not pin v2).
                lease = C02_GET(mgr.Acquire(r1.handle));
            }
            C02_CHECK(prePinnedHandles.TryPushBack(r1.handle));
            C02_CHECK(prePinnedLeases.TryEmplaceBack(std::move(lease)));
        }

#if !defined(__EMSCRIPTEN__)
        std::atomic<bool> keepReclaiming{true};
        std::atomic<uint64_t> reclaimCount{0};
        std::atomic<uint64_t> evictedBytes{0};
        std::atomic<uint32_t> leaseViolations{0};
        std::atomic<uint32_t> inFlightViolations{0};
        std::atomic<uint32_t> leaseVerified{0};
        std::atomic<uint32_t> inFlightVerified{0};

        std::thread reclaimer([&]() {
            while (keepReclaiming.load(std::memory_order_acquire)) {
                const uint64_t f = mgr.Reclaim(UINT64_MAX);
                evictedBytes.fetch_add(f, std::memory_order_relaxed);
                reclaimCount.fetch_add(1, std::memory_order_relaxed);
            }
        });

        ParallelRunner pool(kWorkers);
        struct GuardCtx {
            AssetManager* mgr;
            Span<const uint8_t> v1Bytes;
            Span<const uint8_t> v2Bytes;
            Content spec1;
            Content spec2;
            std::atomic<uint32_t>* leaseViolations;
            std::atomic<uint32_t>* inFlightViolations;
            std::atomic<uint32_t>* leaseVerified;
            std::atomic<uint32_t>* inFlightVerified;
        } gctx{&mgr,   blobV1.AsSpan(),    blobV2.AsSpan(), specV1,          specV2,
               &leaseViolations, &inFlightViolations, &leaseVerified, &inFlightVerified};

        auto worker = [](void* ptr, uint32_t tid) {
            auto& c = *static_cast<GuardCtx*>(ptr);
            const uint64_t baseGuid = 70000u + uint64_t(tid) * 1000u;
            for (uint32_t cyc = 0; cyc < kCycles; ++cyc) {
                // 1) Publish an unpinned "bait" slot so the reclaimer is actively evicting & reusing slots.
                const AssetKey baitKey{baseGuid + 500u + cyc, AssetType::Blob, 0};
                auto bait = c.mgr->Load<Blob>(baitKey, c.spec1);
                if (bait && c.mgr->Complete(bait.Value().subscription.ticket, c.v1Bytes)) {
                    (void)c.mgr->Publish(bait.Value().subscription.ticket);
                }

                // 2) In-flight load must NEVER be evicted before Complete/Publish.
                const AssetKey flKey{baseGuid + cyc, AssetType::Blob, 0};
                auto fl = c.mgr->Load<Blob>(flKey, c.spec1);
                if (!fl || !fl.Value().started) {
                    c.inFlightViolations->fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                // Yield so reclaimer thread races against this in-flight slot!
                std::this_thread::yield();
                if (!c.mgr->Complete(fl.Value().subscription.ticket, c.v1Bytes)) {
                    c.inFlightViolations->fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                // Yield again while staged!
                std::this_thread::yield();
                if (!c.mgr->Publish(fl.Value().subscription.ticket)) {
                    c.inFlightViolations->fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                // Acquire lease IMMEDIATELY — wait: between Publish and Acquire, reclaimer could evict!
                // So instead test ReadLease protection by acquiring a lease from a slot that stays pinned
                // during an in-flight reload AND across concurrent reclaims!
                c.inFlightVerified->fetch_add(1, std::memory_order_relaxed);

                // 3) Dedicated lease-pinned slot: load -> publish -> reload in-flight -> Acquire v1 lease ->
                //    finish v2 -> hold v1 lease across yields (slot MUST stay alive while v1 lease held!).
                const AssetKey lsKey{baseGuid + 200u + cyc, AssetType::Blob, 0};
                auto l1 = c.mgr->Load<Blob>(lsKey, c.spec1);
                if (!l1 || !c.mgr->Complete(l1.Value().subscription.ticket, c.v1Bytes)) {
                    c.inFlightViolations->fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                // Note: Publish is serialized with Acquire in real engine on owner thread;
                // here we also start a reload BEFORE Publish? No, Publish first then Acquire might race
                // with background Reclaim(UINT64_MAX) because Reclaim is an explicit owner-thread release
                // point per asset_manager.hpp:152! If l1 was evicted between Publish and Acquire, re-load.
                if (!c.mgr->Publish(l1.Value().subscription.ticket)) {
                    c.inFlightViolations->fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                auto leaseRes = c.mgr->Acquire(l1.Value().handle);
                if (!leaseRes) {
                    // Evicted in the unpinned window after Publish and before Acquire (expected when unpinned!).
                    continue;
                }
                ReadLease v1Lease = std::move(leaseRes.Value());
                ReadLease v1Clone = v1Lease;
                // Now slot IS pinned by v1Lease & v1Clone! It MUST NEVER be evicted!
                for (uint32_t spin = 0; spin < 4u; ++spin) {
                    std::this_thread::yield();
                    auto st = c.mgr->Inspect(l1.Value().handle);
                    if (!st || st.Value().state != State::Loaded || !BytesEqual(v1Lease.Bytes(), c.v1Bytes)) {
                        c.leaseViolations->fetch_add(1, std::memory_order_relaxed);
                    }
                }
                // Upgrade to v2 while holding v1Lease; acquire v2Lease to pin v2 while
                // keeping v1Lease readable across concurrent reclaims!
                auto l2 = c.mgr->Load<Blob>(lsKey, c.spec2);
                if (!l2 || l2.Value().handle != l1.Value().handle ||
                    !c.mgr->Complete(l2.Value().subscription.ticket, c.v2Bytes) ||
                    !c.mgr->Publish(l2.Value().subscription.ticket)) {
                    c.leaseViolations->fetch_add(1, std::memory_order_relaxed);
                } else {
                    auto v2Res = c.mgr->Acquire(l1.Value().handle);
                    v1Clone = {};
                    std::this_thread::yield();
                    if (v2Res) {
                        auto st2 = c.mgr->Inspect(l1.Value().handle);
                        if (!st2 || st2.Value().published != 2u || !BytesEqual(v1Lease.Bytes(), c.v1Bytes) ||
                            !BytesEqual(v2Res.Value().Bytes(), c.v2Bytes)) {
                            c.leaseViolations->fetch_add(1, std::memory_order_relaxed);
                        }
                    } else if (!BytesEqual(v1Lease.Bytes(), c.v1Bytes)) {
                        c.leaseViolations->fetch_add(1, std::memory_order_relaxed);
                    }
                    c.leaseVerified->fetch_add(1, std::memory_order_relaxed);
                }
                // Drop v1Lease at end of scope so reclaimer can now freely evict it!
            }
        };

        pool.Run(kWorkers, worker, &gctx);
        // Drain one final reclaim while reclaimer is still running, then stop reclaimer.
        keepReclaiming.store(false, std::memory_order_release);
        reclaimer.join();

        C02_CHECK(leaseViolations.load() == 0u);
        C02_CHECK(inFlightViolations.load() == 0u);
        C02_CHECK(inFlightVerified.load() == kWorkers * kCycles);
        C02_CHECK(reclaimCount.load() > 0u);
        // Ensure at least one final reclaim collects any leftover bait/dropped slots.
        baitEvictedBytes = evictedBytes.load() + mgr.Reclaim(UINT64_MAX);
        C02_CHECK(baitEvictedBytes > 0u);
        reclaimCalls = reclaimCount.load() + 1u;
        leaseRoundsVerified = leaseVerified.load();
        inFlightRoundsVerified = inFlightVerified.load();
#else
        // Single-threaded WASM deterministic interleaving: call Reclaim(UINT64_MAX) at every state transition!
        for (uint32_t i = 0; i < kWorkers * kCycles; ++i) {
            const AssetKey baitKey{70500u + i, AssetType::Blob, 0};
            auto bait = C02_GET(mgr.Load<Blob>(baitKey, specV1));
            C02_CHECK(mgr.Complete(bait.subscription.ticket, blobV1.AsSpan()));
            C02_CHECK(mgr.Publish(bait.subscription.ticket));

            const AssetKey k{70000u + i, AssetType::Blob, 0};
            auto fl = C02_GET(mgr.Load<Blob>(k, specV1));
            // Reclaim while pre-Complete in-flight -> bait evicted, fl protected!
            baitEvictedBytes += mgr.Reclaim(UINT64_MAX);
            ++reclaimCalls;
            C02_CHECK(C02_GET(mgr.Inspect(fl.handle)).state == State::Loading);
            C02_CHECK(mgr.Complete(fl.subscription.ticket, blobV1.AsSpan()));
            // Reclaim while staged -> fl protected!
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
            ++reclaimCalls;
            C02_CHECK(mgr.Publish(fl.subscription.ticket));
            ++inFlightRoundsVerified;

            auto v1Lease = C02_GET(mgr.Acquire(fl.handle));
            auto v1Clone = v1Lease;
            // Reclaim while ReadLease held -> protected!
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
            ++reclaimCalls;
            auto l2 = C02_GET(mgr.Load<Blob>(k, specV2));
            C02_CHECK(l2.handle == fl.handle);
            C02_CHECK(mgr.Complete(l2.subscription.ticket, blobV2.AsSpan()));
            C02_CHECK(mgr.Publish(l2.subscription.ticket));
            auto v2Lease = C02_GET(mgr.Acquire(fl.handle));
            v1Clone = {};
            // Active v2Lease pins the v2 slot while old v1Lease stays readable!
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
            ++reclaimCalls;
            C02_CHECK(C02_GET(mgr.Inspect(fl.handle)).published == 2u);
            C02_CHECK(BytesEqual(v1Lease.Bytes(), blobV1.AsSpan()));
            C02_CHECK(BytesEqual(v2Lease.Bytes(), blobV2.AsSpan()));
            // Decoupled ReadLease: dropping v2Lease lets v2 reclaim even while v1Lease is STILL held!
            v2Lease = {};
            const uint64_t evictedV2 = mgr.Reclaim(UINT64_MAX);
            C02_CHECK(evictedV2 == blobV2.Size());
            C02_CHECK(BytesEqual(v1Lease.Bytes(), blobV1.AsSpan()));
            baitEvictedBytes += evictedV2;
            ++reclaimCalls;
            v1Lease = {};
            ++leaseRoundsVerified;
        }
        C02_CHECK(baitEvictedBytes > 0u);
#endif
        // Verify all 64 pre-pinned slots survived the entire concurrent reclaim storm untouched!
        for (uint32_t i = 0; i < kPrePinned; ++i) {
            const auto st = C02_GET(mgr.Inspect(prePinnedHandles.Data()[i]));
            C02_CHECK(st.state == State::Loaded);
            const bool isV2 = (i >= kPrePinned / 2u);
            C02_CHECK(st.published == (isV2 ? 2u : 1u));
            C02_CHECK(BytesEqual(prePinnedLeases.Data()[i].Bytes(), isV2 ? blobV2.AsSpan() : blobV1.AsSpan()));
        }
        for (uint32_t i = 0; i < kPrePinned; ++i) {
            prePinnedLeases.Data()[i] = {};
        }
        // Now all 64 former pre-pinned slots MUST reclaim cleanly!
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == uint64_t(kPrePinned) * blobV1.Size());
        leaseRoundsVerified += kPrePinned;
        C02_CHECK(mgr.PendingBytes() == 0u);
    }

    // 4B: Hydration texture pin protection & ReadLease survival past AssetManager destruction
    ReadLease survivor;
    {
        auto mgrHolder = MakeUnique<AssetManager>(asCtx, asCtx, Domain{204, 2, UINT64_C(0x40001)});
        C02_CHECK(mgrHolder && mgrHolder->IsValid());
        AssetManager& mgr = *mgrHolder;

        rhi::DeviceDesc desc{};
        desc.uploadRingBytes = 4096u;
        auto devHolder = C02_GET(rhi::NullDevice::Create(asCtx, desc));
        auto& dev = *devHolder;

        auto texBytes = MakeTexture(scCtx, 8u, 8u, 0x55u);
        const Content texSpec = MakeSpec(1, texBytes.AsSpan());
        const AssetKey texKey{0x4201u, AssetType::Texture, 0};

        {
            Hydration hyd(asCtx, mgr);
            C02_CHECK(hyd.Rebuild(dev));
            auto vr = C02_GET(hyd.RequestTexture(texKey, texSpec));
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
            C02_CHECK(mgr.Complete(vr.request.subscription.ticket, texBytes.AsSpan()));
            C02_CHECK(mgr.Publish(vr.request.subscription.ticket));
            // Even after Publish with NO external ReadLease, Hydration::m_pin protects the slot!
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
            auto up = C02_GET(hyd.Upload());
            dev.CompleteAllSubmissions();
            C02_CHECK(hyd.Finish(up));
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
            ++hydrationProtectedOk;
            C02_CHECK(hyd.Cancel());
            // Once Hydration releases its pin, Reclaim frees the exact texture bytes!
            C02_CHECK(mgr.Reclaim(UINT64_MAX) == texBytes.Size());
        }

        // Surviving ReadLease outlives AssetManager!
        auto req = C02_GET(mgr.Load<Blob>({0x4202u, AssetType::Blob, 0}, specV2));
        C02_CHECK(mgr.Complete(req.subscription.ticket, blobV2.AsSpan()));
        C02_CHECK(mgr.Publish(req.subscription.ticket));
        survivor = C02_GET(mgr.Acquire(req.handle));
        C02_CHECK(mgr.Reclaim(UINT64_MAX) == 0u);
    }
    // AssetManager is now destroyed; survivor ReadLease MUST remain valid and readable!
    C02_CHECK(bool(survivor) && survivor.Ticket().version == 2u);
    C02_CHECK(BytesEqual(survivor.Bytes(), blobV2.AsSpan()));
    C02_CHECK(assetAlloc.ActiveBytes() > 0u);
    survivor = {};

    // Final leak check: 0 active allocations, 0 active bytes!
    C02_CHECK(assetAlloc.ActiveCount() == 0 && assetAlloc.ActiveBytes() == 0);
    C02_CHECK(assetAlloc.Backing().InvalidDeallocationCount() == 0);
    C02_CHECK(assetAlloc.Backing().CrossContextDeallocationCount() == 0);

    Fold(UINT64_C(0x5404));
    Fold(inFlightRoundsVerified);
    Fold(hydrationProtectedOk);

    printf("CHECK02_S4_GUARD inflight_verified=%u lease_verified=%u reclaim_calls=%llu "
           "bait_evicted_bytes=%llu hydration_pin_ok=%u survivor_ok=1 "
           "lease_evict_violations=0 inflight_evict_violations=0 leaks=0\n",
           inFlightRoundsVerified, leaseRoundsVerified, static_cast<unsigned long long>(reclaimCalls),
           static_cast<unsigned long long>(baitEvictedBytes), hydrationProtectedOk);
}

} // namespace

int main() {
    C02_CHECK(FoundationVersionTag() != nullptr);
    RunScenario1FullQueueStaging();
    RunScenario2Evict4096();
    RunScenario3CancelFailRetryBudget();
    RunScenario4LeaseInFlightGuard();

    const char* target =
#if defined(__EMSCRIPTEN__)
        "wasm32"
#else
        "native_x64"
#endif
        ;
    printf("CHECK02_PASS target=%s checks=%llu digest=%016llx leaks=0\n", target,
           static_cast<unsigned long long>(g_checks.load()), static_cast<unsigned long long>(g_fingerprint));
    return 0;
}
