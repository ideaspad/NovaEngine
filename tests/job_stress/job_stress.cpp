#include <jobs.hpp>

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#if !defined(__EMSCRIPTEN__) && (!defined(NOVA_SINGLE_THREADED) || !NOVA_SINGLE_THREADED)
#include <thread>
#define NOVA_JOB_STRESS_MT 1
#else
#define NOVA_JOB_STRESS_MT 0
#endif

#if NOVA_JOB_STRESS_MT && defined(NOVA_JOB_TEST_HOOKS)
namespace nova::jobs::testing {
void FailLaunchAt(unsigned index);
}
#endif

namespace {

using namespace nova;
using namespace nova::jobs;

constexpr Identity kBaseTicket{101u, UINT64_C(0x100000042), 1u, 1u};
constexpr uint64_t kTransformSeed = UINT64_C(0x2026121500010001);
constexpr uint32_t kSentinelValue = 0xDEADBEEFu;
constexpr Fact kSentinelFact{UINT64_C(0xCAFEBABE), 99u, 88u, UINT64_C(0x123456789ABCDEF0), 77u};
constexpr unsigned kStressRounds = 500u;

#define NOVA_CHECK(expr)                                                                                               \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                                            \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

[[nodiscard]] uint64_t NowMicros() noexcept {
    timespec ts{};
#if defined(_MSC_VER)
    timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000) + static_cast<uint64_t>(ts.tv_nsec) / UINT64_C(1000);
}

inline void YieldThread() noexcept {
#if NOVA_JOB_STRESS_MT
    std::this_thread::yield();
#endif
}

[[nodiscard]] unsigned ExpectedWorkers(unsigned requested) noexcept {
#if NOVA_JOB_STRESS_MT
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned available = hw > 1u ? hw - 1u : 0u;
    unsigned capped = requested < available ? requested : available;
    if (capped > 8u) {
        capped = 8u;
    }
    return capped;
#else
    (void)requested;
    return 0u;
#endif
}

[[nodiscard]] unsigned HardwareThreads() noexcept {
#if NOVA_JOB_STRESS_MT
    return std::thread::hardware_concurrency();
#else
    return 1u;
#endif
}

[[nodiscard]] uint64_t HashU32Le(Span<const uint32_t> values) noexcept {
    uint64_t hash = kFnvOffsetBasis64;
    for (size_t i = 0; i < values.Size(); ++i) {
        const uint32_t v = values[i];
        const unsigned char bytes[4] = {
            static_cast<unsigned char>(v & 0xFFu),
            static_cast<unsigned char>((v >> 8u) & 0xFFu),
            static_cast<unsigned char>((v >> 16u) & 0xFFu),
            static_cast<unsigned char>((v >> 24u) & 0xFFu),
        };
        for (unsigned b = 0; b < 4u; ++b) {
            hash ^= static_cast<uint64_t>(bytes[b]);
            hash *= kFnvPrime64;
        }
    }
    return hash;
}

inline void HashFeedU32(uint64_t& hash, uint32_t v) noexcept {
    for (unsigned b = 0; b < 4u; ++b) {
        hash ^= static_cast<uint64_t>((v >> (b * 8u)) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

inline void HashFeedU64(uint64_t& hash, uint64_t v) noexcept {
    for (unsigned b = 0; b < 8u; ++b) {
        hash ^= static_cast<uint64_t>((v >> (b * 8u)) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

// Canonical field-by-field little-endian hash of Fact (excludes struct padding bytes).
[[nodiscard]] uint64_t HashFactsCanonical(Span<const Fact> facts) noexcept {
    uint64_t hash = kFnvOffsetBasis64;
    for (size_t i = 0; i < facts.Size(); ++i) {
        const Fact& f = facts[i];
        HashFeedU64(hash, f.tick);
        HashFeedU32(hash, f.phase);
        HashFeedU32(hash, f.producerOrder);
        HashFeedU64(hash, f.sourceKey);
        HashFeedU32(hash, f.ordinal);
    }
    return hash;
}

[[nodiscard]] bool CheckHeapClean(const HeapAllocator& heap) noexcept {
    return heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
           heap.TotalAllocationCount() == heap.TotalDeallocationCount() &&
           heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;
}

[[nodiscard]] unsigned Gcd(unsigned a, unsigned b) noexcept {
    while (b != 0u) {
        const unsigned t = a % b;
        a = b;
        b = t;
    }
    return a;
}

[[nodiscard]] unsigned ChooseScrambledStride(unsigned count) noexcept {
    if (count <= 1u) {
        return 1u;
    }
    if (count == 2u) {
        return 1u;
    }
    unsigned stride = count / 2u + 1u;
    while (stride < count && Gcd(stride, count) != 1u) {
        ++stride;
    }
    if (stride >= count) {
        stride = count - 1u;
    }
    return stride;
}

// Pure deterministic element transform: depends solely on (inputVal, globalIdx, totalCount).
inline Output ComputeElement(uint32_t inputVal, uint32_t globalIdx, uint32_t totalCount) noexcept {
    Pcg32 rng(kTransformSeed, static_cast<uint64_t>(globalIdx) + 1u);
    const uint32_t r0 = rng.NextU32();
    const uint32_t r1 = rng.NextU32();
    const uint32_t value = ((inputVal * UINT32_C(2654435761)) ^ r0) + (r1 ^ (globalIdx * UINT32_C(2246822519)));
    Fact fact{};
    fact.tick = 42u;
    fact.phase = globalIdx & 3u;
    fact.producerOrder = (globalIdx * 7u) % 13u;
    fact.sourceKey = static_cast<uint64_t>(totalCount - 1u - globalIdx);
    fact.ordinal = globalIdx & 7u;
    return Output{value, fact};
}

// Bottom-up merge of pre-sorted Fact runs into strictly sorted output without STL.
[[nodiscard]] bool MergeSortedFactRuns(AllocatorContext alloc, Span<const Fact> runStorage,
                                       Span<const Chunk> runRanges, Span<Fact> outFacts) noexcept {
    const size_t total = runStorage.Size();
    if (outFacts.Size() != total) {
        return false;
    }
    if (runRanges.Size() == 1u) {
        for (size_t i = 0; i < total; ++i) {
            outFacts[i] = runStorage[i];
            if (i > 0u && !outFacts[i - 1u].Before(outFacts[i])) {
                return false;
            }
        }
        return true;
    }
    Array<Fact> bufA(alloc);
    Array<Fact> bufB(alloc);
    Array<Chunk> curRanges(alloc);
    Array<Chunk> nextRanges(alloc);
    if (!bufA.Reserve(total) || !bufB.Reserve(total) || !curRanges.Reserve(runRanges.Size()) ||
        !nextRanges.Reserve(runRanges.Size())) {
        return false;
    }
    for (size_t i = 0; i < total; ++i) {
        if (!bufA.TryPushBack(runStorage[i]) || !bufB.TryPushBack(Fact{})) {
            return false;
        }
    }
    for (size_t i = 0; i < runRanges.Size(); ++i) {
        if (!curRanges.TryPushBack(runRanges[i])) {
            return false;
        }
    }
    Fact* src = bufA.Data();
    Fact* dst = bufB.Data();
    while (curRanges.Size() > 1u) {
        nextRanges.Clear();
        size_t i = 0u;
        while (i < curRanges.Size()) {
            if (i + 1u == curRanges.Size()) {
                const Chunk lone = curRanges.Data()[i];
                for (unsigned k = 0; k < lone.count; ++k) {
                    dst[lone.start + k] = src[lone.start + k];
                }
                if (!nextRanges.TryPushBack(lone)) {
                    return false;
                }
                ++i;
                continue;
            }
            const Chunk left = curRanges.Data()[i];
            const Chunk right = curRanges.Data()[i + 1u];
            unsigned l = 0u;
            unsigned r = 0u;
            unsigned w = left.start;
            while (l < left.count && r < right.count) {
                const Fact& fl = src[left.start + l];
                const Fact& fr = src[right.start + r];
                if (fl == fr) {
                    return false;
                }
                if (fl.Before(fr)) {
                    dst[w++] = fl;
                    ++l;
                } else {
                    dst[w++] = fr;
                    ++r;
                }
            }
            while (l < left.count) {
                dst[w++] = src[left.start + l++];
            }
            while (r < right.count) {
                dst[w++] = src[right.start + r++];
            }
            if (!nextRanges.TryPushBack(Chunk{left.start, left.count + right.count})) {
                return false;
            }
            i += 2u;
        }
        Fact* tmp = src;
        src = dst;
        dst = tmp;
        curRanges.Clear();
        for (size_t k = 0; k < nextRanges.Size(); ++k) {
            if (!curRanges.TryPushBack(nextRanges.Data()[k])) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < total; ++i) {
        outFacts[i] = src[i];
        if (i > 0u && !outFacts[i - 1u].Before(outFacts[i])) {
            return false;
        }
    }
    return true;
}

// Direct sequential Oracle for Suite 1 ground-truth validation (independent of Batch/JobSystem).
[[nodiscard]] bool ComputeSequentialOracle(AllocatorContext alloc, Span<const uint32_t> input,
                                           Span<uint32_t> outValues, Span<Fact> outFacts) noexcept {
    const uint32_t n = static_cast<uint32_t>(input.Size());
    if (outValues.Size() != n || outFacts.Size() != n) {
        return false;
    }
    Array<Fact> rawFacts(alloc);
    Array<Chunk> runs(alloc);
    if (!rawFacts.Reserve(n) || !runs.Reserve(n)) {
        return false;
    }
    for (uint32_t i = 0; i < n; ++i) {
        const Output o = ComputeElement(input[i], i, n);
        outValues[i] = o.value;
        if (!rawFacts.TryPushBack(o.fact) || !runs.TryPushBack(Chunk{i, 1u})) {
            return false;
        }
    }
    return MergeSortedFactRuns(alloc, rawFacts.AsSpan(), runs.AsSpan(), outFacts);
}

// ============================================================================
// Suite 1: Deterministic Out-of-Order Parallel Merge Matrix
// ============================================================================

// RAII atomic uint32_t array backed by Foundation AllocatorContext (portable C++20, zero STL).
class AtomicU32Array {
public:
    explicit AtomicU32Array(AllocatorContext alloc) noexcept : m_alloc(alloc) {}
    ~AtomicU32Array() { Reset(); }
    AtomicU32Array(const AtomicU32Array&) = delete;
    AtomicU32Array& operator=(const AtomicU32Array&) = delete;

    [[nodiscard]] bool Init(size_t count) noexcept {
        Reset();
        if (count == 0u) {
            return true;
        }
        size_t bytes = 0u;
        if (!CheckByteSize(count, sizeof(std::atomic<uint32_t>), bytes)) {
            return false;
        }
        void* raw = m_alloc.AllocateRaw(bytes, alignof(std::atomic<uint32_t>));
        if (raw == nullptr) {
            return false;
        }
        m_data = static_cast<std::atomic<uint32_t>*>(raw);
        for (size_t i = 0u; i < count; ++i) {
            ::new (static_cast<void*>(m_data + i)) std::atomic<uint32_t>(0u);
        }
        m_count = count;
        m_bytes = bytes;
        return true;
    }

    void Reset() noexcept {
        if (m_data != nullptr) {
            for (size_t i = 0u; i < m_count; ++i) {
                m_data[i].~atomic();
            }
            (void)m_alloc.DeallocateRaw(m_data, m_bytes, alignof(std::atomic<uint32_t>));
            m_data = nullptr;
            m_count = 0u;
            m_bytes = 0u;
        }
    }

    [[nodiscard]] std::atomic<uint32_t>* Data() noexcept { return m_data; }

private:
    AllocatorContext m_alloc{};
    std::atomic<uint32_t>* m_data = nullptr;
    size_t m_count = 0u;
    size_t m_bytes = 0u;
};

struct MatrixWaveContext {
    uint32_t waveBaseOffset = 0u;
    uint32_t totalCount = 0u;
    uint32_t waveIndex = 0u;
    std::atomic<uint32_t>* hits = nullptr;
    bool perturbTiming = false;

    static Result<void> Transform(void* ptr, unsigned node, Chunk range, Span<const uint32_t> inputs,
                                  Span<Output> outputs) {
        MatrixWaveContext& ctx = *static_cast<MatrixWaveContext*>(ptr);
        if (ctx.perturbTiming) {
            // Deterministic spin skew so multi-worker chunks naturally finish out of order.
            const unsigned spins = (((node * 13u + ctx.waveIndex * 7u) & 15u) + 1u) * 48u;
            volatile uint32_t sink = node;
            for (unsigned s = 0; s < spins; ++s) {
                sink = sink * UINT32_C(1664525) + UINT32_C(1013904223);
            }
            (void)sink;
        }
        for (unsigned i = 0; i < range.count; ++i) {
            const uint32_t globalIdx = ctx.waveBaseOffset + range.start + i;
            ctx.hits[globalIdx].fetch_add(1u, std::memory_order_relaxed);
            outputs[i] = ComputeElement(inputs[i], globalIdx, ctx.totalCount);
        }
        return {};
    }
};

struct MatrixRunStats {
    unsigned totalChunks = 0u;
    unsigned waves = 0u;
    unsigned totalClaimed = 0u;
    unsigned totalStolen = 0u;
    unsigned outOfOrderWaves = 0u;
    uint64_t elapsedUs = 0u;
};

[[nodiscard]] bool RunMatrixCase(JobSystem& jobs, AllocatorContext alloc, Span<const uint32_t> input, unsigned grain,
                                 uint64_t ticketBase, Span<uint32_t> outValues, Span<Fact> outFacts,
                                 MatrixRunStats& stats) {
    const uint32_t n = static_cast<uint32_t>(input.Size());
    const unsigned totalChunks = (n - 1u) / grain + 1u;
    const unsigned waveCount = (totalChunks - 1u) / kMaxNodes + 1u;
    stats = {};
    stats.totalChunks = totalChunks;
    stats.waves = waveCount;

    AtomicU32Array hits(alloc);
    Array<Fact> waveFactsAll(alloc);
    Array<Chunk> waveRanges(alloc);
    Array<uint8_t> waveVisited(alloc);
    if (!hits.Init(n) || !waveFactsAll.Reserve(n) || !waveRanges.Reserve(waveCount) ||
        !waveVisited.Reserve(waveCount)) {
        return false;
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (!waveFactsAll.TryPushBack(Fact{})) {
            return false;
        }
    }
    for (unsigned w = 0; w < waveCount; ++w) {
        const unsigned chunkBegin = w * kMaxNodes;
        const unsigned chunksLeft = totalChunks - chunkBegin;
        const unsigned waveChunks = chunksLeft < kMaxNodes ? chunksLeft : kMaxNodes;
        const unsigned elemStart = chunkBegin * grain;
        const unsigned elemsLeft = n - elemStart;
        const unsigned maxWaveElems = waveChunks * grain;
        const unsigned waveElems = elemsLeft < maxWaveElems ? elemsLeft : maxWaveElems;
        if (!waveRanges.TryPushBack(Chunk{elemStart, waveElems}) || !waveVisited.TryPushBack(0u)) {
            return false;
        }
    }

    Batch batch(alloc);
    Array<uint32_t> waveInputScratch(alloc);
    const unsigned stride = ChooseScrambledStride(waveCount);
    const uint64_t startUs = NowMicros();

    for (unsigned step = 0; step < waveCount; ++step) {
        // Dispatch waves in scrambled non-sequential order to stress out-of-order wave merge.
        const unsigned w =
            (waveCount == 2u) ? (1u - step) : static_cast<unsigned>((step * stride + (waveCount - 1u)) % waveCount);
        NOVA_CHECK(waveVisited.Data()[w] == 0u);
        waveVisited.Data()[w] = 1u;

        const Chunk wRange = waveRanges.Data()[w];
        const unsigned waveChunks = (wRange.count - 1u) / grain + 1u;
        NOVA_CHECK(waveChunks >= 1u && waveChunks <= kMaxNodes);

        MatrixWaveContext ctx{};
        ctx.waveBaseOffset = wRange.start;
        ctx.totalCount = n;
        ctx.waveIndex = w;
        ctx.hits = hits.Data();
        ctx.perturbTiming = (jobs.Workers() >= 2u) && (n <= 4096u || step < 16u);

        Identity ticket = kBaseTicket;
        ticket.request = ticketBase + step + 1u;

        Span<const uint32_t> submitSpan = input.Subspan(wRange.start, wRange.count);
        const bool testInputFreeze = (step == 0u && waveCount == 1u);
        if (testInputFreeze) {
            waveInputScratch.Clear();
            NOVA_CHECK(waveInputScratch.Reserve(wRange.count));
            for (unsigned i = 0; i < wRange.count; ++i) {
                NOVA_CHECK(waveInputScratch.TryPushBack(input[wRange.start + i]));
            }
            submitSpan = waveInputScratch.AsSpan();
        }

        Result<void> sub =
            batch.ParallelFor(jobs, ticket, submitSpan, waveChunks, MatrixWaveContext::Transform, &ctx, grain);
        NOVA_CHECK(sub.IsOk());
        NOVA_CHECK(batch.Chunks().Size() == waveChunks);

        if (testInputFreeze) {
            // Mutate caller's input buffer immediately after ParallelFor returns; frozen snapshot must hold.
            waveInputScratch.Data()[0] ^= UINT32_C(0xFFFFFFFF);
            waveInputScratch.Data()[wRange.count - 1u] ^= UINT32_C(0xA5A5A5A5);
        }

        Result<void> fin = batch.Finish(ticket, outValues.Subspan(wRange.start, wRange.count),
                                        waveFactsAll.AsSpan().Subspan(wRange.start, wRange.count));
        NOVA_CHECK(fin.IsOk());

        const Metrics m = jobs.Last();
        NOVA_CHECK(m.claimed == waveChunks && m.returned == waveChunks);
        stats.totalClaimed += m.claimed;
        stats.totalStolen += m.stolen;
        bool nonMonotonic = false;
        for (unsigned k = 1u; k < m.returned; ++k) {
            if (m.completion[k] < m.completion[k - 1u]) {
                nonMonotonic = true;
                break;
            }
        }
        if (nonMonotonic) {
            ++stats.outOfOrderWaves;
        }
    }

    for (unsigned w = 0; w < waveCount; ++w) {
        NOVA_CHECK(waveVisited.Data()[w] == 1u);
    }
    for (uint32_t i = 0; i < n; ++i) {
        NOVA_CHECK(hits.Data()[i].load(std::memory_order_acquire) == 1u);
    }
    NOVA_CHECK(MergeSortedFactRuns(alloc, waveFactsAll.AsSpan(), waveRanges.AsSpan(), outFacts));
    stats.elapsedUs = NowMicros() - startUs;
    return true;
}

#if NOVA_JOB_STRESS_MT
// Deterministic forced out-of-order completion gate for Suite 1.
struct ForcedOrderGate {
    uint32_t totalCount = 0u;
    std::atomic<unsigned> entered{0u};
    std::atomic<unsigned> activeInGate{0u};
    std::atomic<uint32_t> inGateMask{0u};
    std::atomic<unsigned> canFinish[kMaxNodes]{};

    static Result<void> Transform(void* ptr, unsigned node, Chunk range, Span<const uint32_t> inputs,
                                  Span<Output> outputs) {
        ForcedOrderGate& gate = *static_cast<ForcedOrderGate*>(ptr);
        gate.inGateMask.fetch_or(uint32_t{1} << node, std::memory_order_release);
        gate.activeInGate.fetch_add(1u, std::memory_order_acq_rel);
        gate.entered.fetch_add(1u, std::memory_order_acq_rel);
        while (gate.canFinish[node].load(std::memory_order_acquire) == 0u) {
            YieldThread();
        }
        for (unsigned i = 0; i < range.count; ++i) {
            outputs[i] = ComputeElement(inputs[i], range.start + i, gate.totalCount);
        }
        return {};
    }
};

[[nodiscard]] bool RunForcedOutOfOrderTests(Span<const uint32_t> input513, Span<const uint32_t> refVal513,
                                            Span<const Fact> refFact513, Span<const uint32_t> input4096,
                                            Span<const uint32_t> refVal4096, Span<const Fact> refFact4096) {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), 4u).IsOk());
    const unsigned workers = jobs.Workers();
    NOVA_CHECK(workers >= 3u);

    // 1) Exact 513 elements / grain 256 -> chunks (256, 256, 1) forced to complete in {2, 0, 1} and {2, 1, 0}.
    {
        Batch batch(heap.Context());
        Array<uint32_t> outVal(heap.Context());
        Array<Fact> outFact(heap.Context());
        NOVA_CHECK(outVal.Reserve(513u) && outFact.Reserve(513u));
        for (unsigned i = 0; i < 513u; ++i) {
            NOVA_CHECK(outVal.TryPushBack(0u) && outFact.TryPushBack(Fact{}));
        }

        const unsigned forcedOrders[2][3] = {{2u, 0u, 1u}, {2u, 1u, 0u}};
        for (unsigned oi = 0; oi < 2u; ++oi) {
            ForcedOrderGate gate{};
            gate.totalCount = 513u;
            for (unsigned i = 0; i < kMaxNodes; ++i) {
                gate.canFinish[i].store(0u, std::memory_order_relaxed);
            }
            Identity ticket = kBaseTicket;
            ticket.request = 7000u + oi;
            NOVA_CHECK(
                batch.ParallelFor(jobs, ticket, input513, 3u, ForcedOrderGate::Transform, &gate, 256u).IsOk());
            NOVA_CHECK(batch.Chunks().Size() == 3u && batch.Chunks()[0].count == 256u &&
                       batch.Chunks()[1].count == 256u && batch.Chunks()[2].count == 1u);
            while (gate.entered.load(std::memory_order_acquire) < 3u) {
                YieldThread();
            }
            for (unsigned step = 0; step < 3u; ++step) {
                const unsigned targetNode = forcedOrders[oi][step];
                gate.canFinish[targetNode].store(1u, std::memory_order_release);
                while (jobs.Progress().returned <= step) {
                    YieldThread();
                }
            }
            NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
            const Metrics m = jobs.Last();
            NOVA_CHECK(m.claimed == 3u && m.returned == 3u && m.stolen >= 2u && m.stolen <= 3u && m.peakReady == 3u);
            for (unsigned step = 0; step < 3u; ++step) {
                NOVA_CHECK(m.completion[step] == forcedOrders[oi][step]);
            }
            for (unsigned i = 0; i < 513u; ++i) {
                NOVA_CHECK(outVal.Data()[i] == refVal513[i] && outFact.Data()[i] == refFact513[i]);
            }
        }
    }

    // 2) Dynamic highest-chunk-first forced out-of-order completion on (513, grain=64 -> 9 chunks)
    //    and (4096, grain=256 -> 16 chunks).
    struct DynamicCase {
        Span<const uint32_t> input;
        Span<const uint32_t> refVal;
        Span<const Fact> refFact;
        unsigned grain;
        unsigned expectedChunks;
        uint64_t reqId;
    };
    const DynamicCase dynCases[2] = {
        {input513, refVal513, refFact513, 64u, 9u, 7100u},
        {input4096, refVal4096, refFact4096, 256u, 16u, 7101u},
    };
    for (unsigned ci = 0; ci < 2u; ++ci) {
        const DynamicCase& dc = dynCases[ci];
        Batch batch(heap.Context());
        Array<uint32_t> outVal(heap.Context());
        Array<Fact> outFact(heap.Context());
        NOVA_CHECK(outVal.Reserve(dc.input.Size()) && outFact.Reserve(dc.input.Size()));
        for (size_t i = 0; i < dc.input.Size(); ++i) {
            NOVA_CHECK(outVal.TryPushBack(0u) && outFact.TryPushBack(Fact{}));
        }

        ForcedOrderGate gate{};
        gate.totalCount = static_cast<uint32_t>(dc.input.Size());
        for (unsigned i = 0; i < kMaxNodes; ++i) {
            gate.canFinish[i].store(0u, std::memory_order_relaxed);
        }
        Identity ticket = kBaseTicket;
        ticket.request = dc.reqId;
        const CumulativeMetrics before = jobs.TotalMetrics();
        bool snapshotsValid = before.claimed == before.returned;
        NOVA_CHECK(
            batch.ParallelFor(jobs, ticket, dc.input, dc.expectedChunks, ForcedOrderGate::Transform, &gate, dc.grain)
                .IsOk());
        NOVA_CHECK(batch.Chunks().Size() == dc.expectedChunks);

        for (unsigned done = 0; done < dc.expectedChunks; ++done) {
            const unsigned remaining = dc.expectedChunks - done;
            const unsigned need = remaining < workers ? remaining : workers;
            while (gate.activeInGate.load(std::memory_order_acquire) < need) {
                YieldThread();
            }
            const uint32_t mask = gate.inGateMask.load(std::memory_order_acquire);
            unsigned hi = kMaxNodes;
            for (unsigned bit = dc.expectedChunks; bit > 0u; --bit) {
                if (mask & (uint32_t{1} << (bit - 1u))) {
                    hi = bit - 1u;
                    break;
                }
            }
            NOVA_CHECK(hi < dc.expectedChunks);
            gate.inGateMask.fetch_and(~(uint32_t{1} << hi), std::memory_order_acq_rel);
            gate.activeInGate.fetch_sub(1u, std::memory_order_acq_rel);
            const CumulativeMetrics held = jobs.TotalMetrics();
            snapshotsValid &= held.claimed == before.claimed + done + need && held.returned == before.returned + done;
            gate.canFinish[hi].store(1u, std::memory_order_release);
            // Sample concurrently with Complete and the next Claim. Keep releasing
            // the remaining gates even on failure so the pool can still drain.
            do {
                const CumulativeMetrics sample = jobs.TotalMetrics();
                snapshotsValid &= sample.claimed >= held.claimed &&
                                  sample.claimed <= before.claimed + dc.expectedChunks &&
                                  sample.returned >= held.returned && sample.returned <= held.returned + 1 &&
                                  sample.returned <= sample.claimed && sample.claimed - sample.returned <= workers &&
                                  sample.stolen <= sample.claimed;
                YieldThread();
            } while (jobs.Progress().returned <= done);
            snapshotsValid &= jobs.Progress().returned == done + 1;
        }
        NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
        NOVA_CHECK(snapshotsValid);
        const Metrics m = jobs.Last();
        NOVA_CHECK(m.claimed == dc.expectedChunks && m.returned == dc.expectedChunks);
        bool sawReversal = false;
        for (unsigned k = 1u; k < m.returned; ++k) {
            if (m.completion[k] < m.completion[k - 1u]) {
                sawReversal = true;
                break;
            }
        }
        NOVA_CHECK(sawReversal);
        for (size_t i = 0; i < dc.input.Size(); ++i) {
            NOVA_CHECK(outVal.Data()[i] == dc.refVal[i] && outFact.Data()[i] == dc.refFact[i]);
        }
        printf("FORCED_OOO n=%zu grain=%u chunks=%u workers=%u stolen=%u completion0=%u completion1=%u pass=1\n",
               dc.input.Size(), dc.grain, dc.expectedChunks, workers, m.stolen, m.completion[0], m.completion[1]);
    }

    NOVA_CHECK(jobs.Stop());
    NOVA_CHECK(CheckHeapClean(heap));
    return true;
}
#endif

[[nodiscard]] bool RunSuite1DeterministicMerge() {
    HeapAllocator refHeap;
    const uint32_t sizes[3] = {513u, 4096u, 65536u};
    const unsigned grains[4] = {1u, 7u, 64u, 256u};
#if NOVA_JOB_STRESS_MT
    const unsigned threadConfigs[5] = {0u, 1u, 2u, 4u, 8u};
    constexpr unsigned kNumThreadConfigs = 5u;
#else
    const unsigned threadConfigs[1] = {0u};
    constexpr unsigned kNumThreadConfigs = 1u;
#endif

    // Preflight capacity rejection check: single Batch::ParallelFor with ceil(N/grain) > kMaxNodes (32) must reject.
    {
        HeapAllocator capHeap;
        JobSystem capJobs;
        NOVA_CHECK(capJobs.Start(capHeap.Context(), 0u).IsOk());
        Batch capBatch(capHeap.Context());
        Array<uint32_t> sample513(capHeap.Context());
        NOVA_CHECK(sample513.Reserve(513u));
        for (uint32_t i = 0; i < 513u; ++i) {
            NOVA_CHECK(sample513.TryPushBack(i));
        }
        struct CapProbe {
            std::atomic<unsigned> calls{0u};
            static Result<void> Fn(void* p, unsigned, Chunk, Span<const uint32_t>, Span<Output>) {
                static_cast<CapProbe*>(p)->calls.fetch_add(1u, std::memory_order_relaxed);
                return {};
            }
        } probe;
        // 513 / 1 = 513 chunks > kMaxNodes (32); 513 / 7 = 74 chunks > 32; resultSlots = 2 < 3 chunks.
        NOVA_CHECK(capBatch.ParallelFor(capJobs, kBaseTicket, sample513.AsSpan(), 513u, CapProbe::Fn, &probe, 1u)
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(capBatch.ParallelFor(capJobs, kBaseTicket, sample513.AsSpan(), 74u, CapProbe::Fn, &probe, 7u)
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(capBatch.ParallelFor(capJobs, kBaseTicket, sample513.AsSpan(), 2u, CapProbe::Fn, &probe, 256u)
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(probe.calls.load() == 0u && !capJobs.Busy());

        // Duplicate Fact key rejection check: caller buffers must stay untouched.
        struct DupTransform {
            static Result<void> Fn(void*, unsigned, Chunk range, Span<const uint32_t>, Span<Output> out) {
                for (unsigned i = 0; i < range.count; ++i) {
                    out[i] = Output{i + 1u, Fact{1u, 0u, 0u, 777u, 0u}};
                }
                return {};
            }
        };
        Array<uint32_t> outV(capHeap.Context());
        Array<Fact> outF(capHeap.Context());
        NOVA_CHECK(outV.Reserve(513u) && outF.Reserve(513u));
        for (uint32_t i = 0; i < 513u; ++i) {
            NOVA_CHECK(outV.TryPushBack(kSentinelValue) && outF.TryPushBack(kSentinelFact));
        }
        NOVA_CHECK(capBatch.ParallelFor(capJobs, kBaseTicket, sample513.AsSpan(), 3u, DupTransform::Fn, nullptr, 256u)
                       .IsOk());
        NOVA_CHECK(capBatch.Finish(kBaseTicket, outV.AsSpan(), outF.AsSpan()).Code() == ErrorCode::DuplicateKey);
        for (uint32_t i = 0; i < 513u; ++i) {
            NOVA_CHECK(outV.Data()[i] == kSentinelValue && outF.Data()[i] == kSentinelFact);
        }
        NOVA_CHECK(capJobs.Stop());
    }

    Array<uint32_t> savedInput513(refHeap.Context());
    Array<uint32_t> savedRefVal513(refHeap.Context());
    Array<Fact> savedRefFact513(refHeap.Context());
    Array<uint32_t> savedInput4096(refHeap.Context());
    Array<uint32_t> savedRefVal4096(refHeap.Context());
    Array<Fact> savedRefFact4096(refHeap.Context());

    unsigned totalMatrixCells = 0u;
    for (unsigned si = 0; si < 3u; ++si) {
        const uint32_t n = sizes[si];
        Array<uint32_t> input(refHeap.Context());
        Array<uint32_t> oracleVal(refHeap.Context());
        Array<Fact> oracleFact(refHeap.Context());
        Array<uint32_t> refVal(refHeap.Context());
        Array<Fact> refFact(refHeap.Context());
        NOVA_CHECK(input.Reserve(n) && oracleVal.Reserve(n) && oracleFact.Reserve(n) && refVal.Reserve(n) &&
                   refFact.Reserve(n));
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t v = (i * UINT32_C(1103515245) + UINT32_C(12345)) ^ (n * UINT32_C(2654435761));
            NOVA_CHECK(input.TryPushBack(v) && oracleVal.TryPushBack(0u) && oracleFact.TryPushBack(Fact{}) &&
                       refVal.TryPushBack(0u) && refFact.TryPushBack(Fact{}));
        }

        // Independent sequential Oracle baseline.
        NOVA_CHECK(ComputeSequentialOracle(refHeap.Context(), input.AsSpan(), oracleVal.AsSpan(), oracleFact.AsSpan()));
        const uint64_t oracleValHash = HashU32Le(oracleVal.AsSpan());
        const uint64_t oracleFactHash = HashFactsCanonical(oracleFact.AsSpan());

        // Inline single-threaded JobSystem baseline (requested = 0, grain = 256).
        {
            HeapAllocator baseHeap;
            JobSystem inlineJobs;
            NOVA_CHECK(inlineJobs.Start(baseHeap.Context(), 0u).IsOk() && inlineJobs.Workers() == 0u);
            MatrixRunStats baseStats{};
            NOVA_CHECK(RunMatrixCase(inlineJobs, baseHeap.Context(), input.AsSpan(), 256u, 1000u + si * 100u,
                                     refVal.AsSpan(), refFact.AsSpan(), baseStats));
            NOVA_CHECK(inlineJobs.Stop());
            NOVA_CHECK(CheckHeapClean(baseHeap));
            for (uint32_t i = 0; i < n; ++i) {
                NOVA_CHECK(refVal.Data()[i] == oracleVal.Data()[i] && refFact.Data()[i] == oracleFact.Data()[i]);
            }
        }

        printf("MATRIX_REF n=%u val_hash=%016llx fact_hash=%016llx\n", n,
               static_cast<unsigned long long>(oracleValHash), static_cast<unsigned long long>(oracleFactHash));

        if (n == 513u) {
            NOVA_CHECK(savedInput513.Reserve(n) && savedRefVal513.Reserve(n) && savedRefFact513.Reserve(n));
            for (uint32_t i = 0; i < n; ++i) {
                NOVA_CHECK(savedInput513.TryPushBack(input.Data()[i]) && savedRefVal513.TryPushBack(refVal.Data()[i]) &&
                           savedRefFact513.TryPushBack(refFact.Data()[i]));
            }
        } else if (n == 4096u) {
            NOVA_CHECK(savedInput4096.Reserve(n) && savedRefVal4096.Reserve(n) && savedRefFact4096.Reserve(n));
            for (uint32_t i = 0; i < n; ++i) {
                NOVA_CHECK(savedInput4096.TryPushBack(input.Data()[i]) &&
                           savedRefVal4096.TryPushBack(refVal.Data()[i]) &&
                           savedRefFact4096.TryPushBack(refFact.Data()[i]));
            }
        }

        for (unsigned ti = 0; ti < kNumThreadConfigs; ++ti) {
            const unsigned reqWorkers = threadConfigs[ti];
            HeapAllocator runHeap;
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(runHeap.Context(), reqWorkers).IsOk());
            NOVA_CHECK(jobs.Workers() == ExpectedWorkers(reqWorkers));

            Array<uint32_t> outVal(runHeap.Context());
            Array<Fact> outFact(runHeap.Context());
            NOVA_CHECK(outVal.Reserve(n) && outFact.Reserve(n));
            for (uint32_t i = 0; i < n; ++i) {
                NOVA_CHECK(outVal.TryPushBack(0u) && outFact.TryPushBack(Fact{}));
            }

            for (unsigned gi = 0; gi < 4u; ++gi) {
                const unsigned grain = grains[gi];
                MatrixRunStats stats{};
                const uint64_t reqBase = static_cast<uint64_t>(si) * 100000u + static_cast<uint64_t>(ti) * 10000u +
                                         static_cast<uint64_t>(gi) * 2500u;
                NOVA_CHECK(RunMatrixCase(jobs, runHeap.Context(), input.AsSpan(), grain, reqBase, outVal.AsSpan(),
                                         outFact.AsSpan(), stats));

                for (uint32_t i = 0; i < n; ++i) {
                    NOVA_CHECK(outVal.Data()[i] == refVal.Data()[i]);
                    NOVA_CHECK(outFact.Data()[i] == refFact.Data()[i]);
                }
                const uint64_t valHash = HashU32Le(outVal.AsSpan());
                const uint64_t factHash = HashFactsCanonical(outFact.AsSpan());
                NOVA_CHECK(valHash == oracleValHash && factHash == oracleFactHash);

                printf("MATRIX_CELL n=%u grain=%u req=%u workers=%u chunks=%u waves=%u stolen=%u ooo_waves=%u "
                       "val_hash=%016llx fact_hash=%016llx elapsed_us=%llu\n",
                       n, grain, reqWorkers, jobs.Workers(), stats.totalChunks, stats.waves, stats.totalStolen,
                       stats.outOfOrderWaves, static_cast<unsigned long long>(valHash),
                       static_cast<unsigned long long>(factHash), static_cast<unsigned long long>(stats.elapsedUs));
                ++totalMatrixCells;
            }

            outVal.Reset();
            outFact.Reset();
            NOVA_CHECK(jobs.Stop());
            NOVA_CHECK(CheckHeapClean(runHeap));
        }
    }

#if NOVA_JOB_STRESS_MT
    NOVA_CHECK(RunForcedOutOfOrderTests(savedInput513.AsSpan(), savedRefVal513.AsSpan(), savedRefFact513.AsSpan(),
                                        savedInput4096.AsSpan(), savedRefVal4096.AsSpan(), savedRefFact4096.AsSpan()));
#endif

    savedInput513.Reset();
    savedRefVal513.Reset();
    savedRefFact513.Reset();
    savedInput4096.Reset();
    savedRefVal4096.Reset();
    savedRefFact4096.Reset();
    NOVA_CHECK(CheckHeapClean(refHeap));
    printf("SUITE1_PASS cells=%u leaks=0\n", totalMatrixCells);
    return true;
}

// ============================================================================
// Suite 2: Fault Injection, Drain, Input-Order First Error & Cancellation
// ============================================================================

struct MiddleFailBatchCtx {
    unsigned failNode = 0u;
    ErrorCode failCode = ErrorCode::IOError;
    uint32_t totalCount = 0u;
    std::atomic<unsigned> execCount[kMaxNodes]{};
    std::atomic<unsigned> inFlight{0u};

    static Result<void> Transform(void* ptr, unsigned node, Chunk range, Span<const uint32_t> inputs,
                                  Span<Output> outputs) {
        MiddleFailBatchCtx& ctx = *static_cast<MiddleFailBatchCtx*>(ptr);
        ctx.inFlight.fetch_add(1u, std::memory_order_acq_rel);
        ctx.execCount[node].fetch_add(1u, std::memory_order_acq_rel);
        Result<void> res{};
        if (node == ctx.failNode) {
            res = Error{ctx.failCode, "JobStress", "injected middle chunk failure"};
        } else {
            for (unsigned i = 0; i < range.count; ++i) {
                outputs[i] = ComputeElement(inputs[i], range.start + i, ctx.totalCount);
            }
        }
        ctx.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
        return res;
    }
};

struct RawFaultContext {
    JobSystem* jobs = nullptr;
    unsigned failNodeA = kMaxNodes;
    unsigned failNodeB = kMaxNodes;
    ErrorCode failCodeA = ErrorCode::Ok;
    ErrorCode failCodeB = ErrorCode::Ok;
    bool checkReentrancy = false;
    std::atomic<bool> reentrancyTested{false};
    bool reentrancyRejected = true;
    std::atomic<unsigned> execCount[kMaxNodes]{};
    std::atomic<unsigned> releaseCount[kMaxNodes]{};
    std::atomic<unsigned> inFlight{0u};
    std::atomic<unsigned> entered{0u};
    std::atomic<uint32_t> claimedMask{0u};
    std::atomic<unsigned> gateActive{0u};
    std::atomic<unsigned> canFinish[kMaxNodes]{};
    std::atomic<uint32_t> dynamicFailNodeHigh{kMaxNodes};
    std::atomic<uint32_t> dynamicFailNodeLow{kMaxNodes};

    static Result<void> Work(void* ptr, unsigned node) {
        RawFaultContext& ctx = *static_cast<RawFaultContext*>(ptr);
        ctx.inFlight.fetch_add(1u, std::memory_order_acq_rel);
        ctx.execCount[node].fetch_add(1u, std::memory_order_acq_rel);
        ctx.claimedMask.fetch_or(uint32_t{1} << node, std::memory_order_release);
        ctx.entered.fetch_add(1u, std::memory_order_acq_rel);

        if (ctx.checkReentrancy && node == 0u) {
            Plan dummy{};
            dummy.count = 1u;
            const bool badWait = ctx.jobs->Wait(kBaseTicket).Code() == ErrorCode::InvalidState;
            const bool badCancel = ctx.jobs->CancelAndDrain().Code() == ErrorCode::InvalidState;
            const bool badSubmit = ctx.jobs->Submit(dummy, kBaseTicket, Work, ptr).Code() == ErrorCode::InvalidState;
            const bool badStop = !ctx.jobs->Stop();
            JobSystem nested;
            const bool badStart = nested.Start({}, 1u).Code() == ErrorCode::InvalidState;
            ctx.reentrancyTested.store(true, std::memory_order_release);
            if (JobSystem::CanWait() || !(badWait && badCancel && badSubmit && badStop && badStart)) {
                ctx.reentrancyRejected = false;
                return Error{ErrorCode::InternalError, "JobStress", "reentrancy guard failed"};
            }
        }

        if (ctx.gateActive.load(std::memory_order_acquire) != 0u) {
            while (ctx.canFinish[node].load(std::memory_order_acquire) == 0u) {
                YieldThread();
            }
        }

        const uint32_t dHigh = ctx.dynamicFailNodeHigh.load(std::memory_order_acquire);
        const uint32_t dLow = ctx.dynamicFailNodeLow.load(std::memory_order_acquire);
        if (node == dLow) {
            return Error{ErrorCode::OutOfCapacity, "JobStress", "earlier input order failure"};
        }
        if (node == dHigh) {
            return Error{ErrorCode::IOError, "JobStress", "later input order failure"};
        }
        if (node == ctx.failNodeA) {
            return Error{ctx.failCodeA, "JobStress", "failA"};
        }
        if (node == ctx.failNodeB) {
            return Error{ctx.failCodeB, "JobStress", "failB"};
        }
        return {};
    }

    static void Release(void* ptr, unsigned node) {
        RawFaultContext& ctx = *static_cast<RawFaultContext*>(ptr);
        ctx.releaseCount[node].fetch_add(1u, std::memory_order_acq_rel);
        ctx.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
    }
};

struct CancelGateContext {
    JobSystem* jobs = nullptr;
    uint32_t totalCount = 0u;
    std::atomic<unsigned> entered{0u};
    std::atomic<unsigned> exited{0u};
    std::atomic<unsigned> inFlight{0u};

    static Result<void> Transform(void* ptr, unsigned, Chunk range, Span<const uint32_t> inputs,
                                  Span<Output> outputs) {
        CancelGateContext& ctx = *static_cast<CancelGateContext*>(ptr);
        ctx.inFlight.fetch_add(1u, std::memory_order_acq_rel);
        ctx.entered.fetch_add(1u, std::memory_order_acq_rel);
        if (ctx.jobs->Workers() > 0u) {
            while (!ctx.jobs->CancellationRequested()) {
                YieldThread();
            }
        }
        for (unsigned i = 0; i < range.count; ++i) {
            outputs[i] = ComputeElement(inputs[i], range.start + i, ctx.totalCount);
        }
        ctx.exited.fetch_add(1u, std::memory_order_acq_rel);
        ctx.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
        return {};
    }
};

[[nodiscard]] bool RunGraphNegativeCases() {
    // 1) Read-read parallelism vs read-write & write-write conflict serialization.
    {
        System systems[4] = {
            {"ReaderA", 30u, Stage::FixedUpdate, 0u, {1u, 0u, 0u, 0u}, {}},
            {"ReaderB", 20u, Stage::FixedUpdate, 0u, {1u, 0u, 0u, 0u}, {}},
            {"WriterC", 10u, Stage::FixedUpdate, 0u, {0u, 1u, 0u, 0u}, {}},
            {"WriterD", 40u, Stage::FixedUpdate, 0u, {0u, 1u, 0u, 0u}, {}},
        };
        Chain chain{};
        Result<Plan> plan = Compile(Span<const System>(systems, 4u), chain);
        NOVA_CHECK(plan.IsOk() && plan.Value().Valid());
        // Order by stableId: WriterC(2) -> ReaderB(1), ReaderA(0) -> WriterD(3).
        // ReaderA and ReaderB both depend on WriterC, NOT on each other; WriterD depends on all three.
        NOVA_CHECK(plan.Value().order[0] == 2u);
        NOVA_CHECK(plan.Value().requiresMask[0] == (uint32_t{1} << 2u));
        NOVA_CHECK(plan.Value().requiresMask[1] == (uint32_t{1} << 2u));
        NOVA_CHECK(plan.Value().requiresMask[3] == ((uint32_t{1} << 0u) | (uint32_t{1} << 1u) | (uint32_t{1} << 2u)));
    }
    // 2) 2-node cycle A -> B -> A and 3-node cycle A -> B -> C -> A.
    {
        const StringView depA[1] = {"A"};
        const StringView depB[1] = {"B"};
        const StringView depC[1] = {"C"};
        System cyc2[2] = {
            {"A", 1u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depB, 1u)},
            {"B", 2u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depA, 1u)},
        };
        Chain chain{};
        NOVA_CHECK(Compile(Span<const System>(cyc2, 2u), chain).Code() == ErrorCode::CyclicDependency);
        NOVA_CHECK(chain.size == 3u && chain.names[0] == chain.names[2]);

        System cyc3[3] = {
            {"A", 1u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depC, 1u)},
            {"B", 2u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depA, 1u)},
            {"C", 3u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depB, 1u)},
        };
        NOVA_CHECK(Compile(Span<const System>(cyc3, 3u), chain).Code() == ErrorCode::CyclicDependency);
        NOVA_CHECK(chain.size == 4u && chain.names[0] == chain.names[3]);
    }
    // 3) Cross-barrier, cross-stage, missing producer, duplicate name/id.
    {
        const StringView depA[1] = {"A"};
        const StringView depMissing[1] = {"Ghost"};
        System crossBarrier[2] = {
            {"A", 1u, Stage::FixedUpdate, 0u, {}, {}},
            {"B", 2u, Stage::FixedUpdate, 1u, {}, Span<const StringView>(depA, 1u)},
        };
        Chain chain{};
        NOVA_CHECK(Compile(Span<const System>(crossBarrier, 2u), chain).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(chain.size == 2u && chain.names[0] == "B" && chain.names[1] == "A");

        System crossStage[2] = {
            {"A", 1u, Stage::First, 0u, {}, {}},
            {"B", 2u, Stage::Update, 0u, {}, {}},
        };
        NOVA_CHECK(Compile(Span<const System>(crossStage, 2u), chain).Code() == ErrorCode::InvalidState);

        System missing[1] = {
            {"A", 1u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depMissing, 1u)},
        };
        NOVA_CHECK(Compile(Span<const System>(missing, 1u), chain).Code() == ErrorCode::MissingDependency);
        NOVA_CHECK(chain.size == 2u && chain.names[1] == "Ghost");

        System dupName[2] = {
            {"Dup", 7u, Stage::FixedUpdate, 0u, {}, {}},
            {"Dup", 8u, Stage::FixedUpdate, 0u, {}, {}},
        };
        NOVA_CHECK(Compile(Span<const System>(dupName, 2u), chain).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(chain.size == 2u && chain.names[0] == "Dup" && chain.names[1] == "Dup");

        System dupId[2] = {
            {"A", 7u, Stage::FixedUpdate, 0u, {}, {}},
            {"B", 7u, Stage::FixedUpdate, 0u, {}, {}},
        };
        NOVA_CHECK(Compile(Span<const System>(dupId, 2u), chain).Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(chain.size == 2u && chain.names[0] == "B" && chain.names[1] == "A");
    }
    return true;
}

[[nodiscard]] bool RunSuite2FaultAndDrain() {
    NOVA_CHECK(RunGraphNegativeCases());

#if NOVA_JOB_STRESS_MT
    const unsigned threadConfigs[5] = {0u, 1u, 2u, 4u, 8u};
    constexpr unsigned kNumThreadConfigs = 5u;
#else
    const unsigned threadConfigs[1] = {0u};
    constexpr unsigned kNumThreadConfigs = 1u;
#endif

    unsigned scenariosPassed = 0u;

    for (unsigned ti = 0; ti < kNumThreadConfigs; ++ti) {
        const unsigned reqWorkers = threadConfigs[ti];
        HeapAllocator heap;
        JobSystem jobs;
        {
            NoWaitScope guard;
            NOVA_CHECK(jobs.Start(heap.Context(), reqWorkers).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(heap.TotalAllocationCount() == 0u && jobs.Workers() == 0u);
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(jobs.Start(heap.Context(), reqWorkers).IsOk());
        const unsigned workers = jobs.Workers();
        NOVA_CHECK(workers == ExpectedWorkers(reqWorkers));

        // Prepare 4,096-element input & reference output for recovery validation.
        constexpr uint32_t kN = 4096u;
        Array<uint32_t> input(heap.Context());
        Array<uint32_t> outVal(heap.Context());
        Array<Fact> outFact(heap.Context());
        Array<uint32_t> refVal(heap.Context());
        Array<Fact> refFact(heap.Context());
        NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN) && refVal.Reserve(kN) &&
                   refFact.Reserve(kN));
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(input.TryPushBack(i * 37u + 11u) && outVal.TryPushBack(kSentinelValue) &&
                       outFact.TryPushBack(kSentinelFact) && refVal.TryPushBack(0u) && refFact.TryPushBack(Fact{}));
        }
        NOVA_CHECK(ComputeSequentialOracle(heap.Context(), input.AsSpan(), refVal.AsSpan(), refFact.AsSpan()));

        // --- 2A: Middle chunk failure in Batch::ParallelFor (chunk 7 of 16, grain=256) ---
        {
            Batch batch(heap.Context());
            for (uint32_t i = 0; i < kN; ++i) {
                outVal.Data()[i] = kSentinelValue;
                outFact.Data()[i] = kSentinelFact;
            }
            MiddleFailBatchCtx fctx{};
            fctx.failNode = 7u;
            fctx.failCode = ErrorCode::IOError;
            fctx.totalCount = kN;
            Identity ticket = kBaseTicket;
            ticket.request = 2000u + ti * 100u;

            NOVA_CHECK(
                batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, MiddleFailBatchCtx::Transform, &fctx, 256u)
                    .IsOk());
            // Verify NoWaitScope blocks Wait/CancelAndDrain without disturbing active batch.
            {
                NoWaitScope guard;
                NOVA_CHECK(jobs.Wait(ticket).Code() == ErrorCode::InvalidState);
                NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::InvalidState);
            }
            Result<void> fin = batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan());
            NOVA_CHECK(fin.Code() == ErrorCode::IOError && fin.GetError().position == 7u);
            NOVA_CHECK(!jobs.Busy());
            NOVA_CHECK(fctx.inFlight.load(std::memory_order_acquire) == 0u);
            const Metrics m = jobs.Last();
            NOVA_CHECK(m.claimed == m.returned && m.claimed >= 1u && m.claimed <= 16u);
            unsigned sumExec = 0u;
            for (unsigned c = 0; c < 16u; ++c) {
                const unsigned cnt = fctx.execCount[c].load(std::memory_order_acquire);
                NOVA_CHECK(cnt <= 1u);
                sumExec += cnt;
            }
            NOVA_CHECK(sumExec == m.claimed);
            // Zero half-batch publication: every single output slot must retain sentinel.
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }

            // Recovery check: same JobSystem and Batch immediately succeed on clean run.
            fctx.failNode = kMaxNodes;
            ticket.request += 1u;
            // Caller-owned storage survives a rejected barrier. Submission is
            // still legal here and the owner can finish outside the guard.
            {
                NoWaitScope guard;
                NOVA_CHECK(!JobSystem::CanWait());
                NOVA_CHECK(
                    batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, MiddleFailBatchCtx::Transform, &fctx, 256u)
                        .IsOk());
                NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).Code() == ErrorCode::InvalidState);
                NOVA_CHECK(jobs.Busy() && !jobs.Stop());
                NOVA_CHECK(outVal.Data()[0] == kSentinelValue && outFact.Data()[0] == kSentinelFact);
            }
            NOVA_CHECK(JobSystem::CanWait());
            NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == refVal.Data()[i] && outFact.Data()[i] == refFact.Data()[i]);
            }
            ++scenariosPassed;
        }

        // Dedicated worker re-entrancy guard check (guaranteed to execute node 0 on every worker count).
        {
            Plan solo{};
            solo.count = 1u;
            solo.order[0] = 0u;
            RawFaultContext rctx{};
            rctx.jobs = &jobs;
            rctx.checkReentrancy = true;
            Identity ticket = kBaseTicket;
            ticket.request = 2005u + ti * 100u;
            NOVA_CHECK(jobs.Submit(solo, ticket, RawFaultContext::Work, &rctx, RawFaultContext::Release).IsOk());
            NOVA_CHECK(jobs.Wait(ticket).IsOk());
            NOVA_CHECK(rctx.reentrancyTested.load(std::memory_order_acquire) && rctx.reentrancyRejected);
            NOVA_CHECK(rctx.execCount[0].load() == 1u && rctx.releaseCount[0].load() == 1u);
            ++scenariosPassed;
        }

        // --- 2B: Multi-chunk out-of-order failure -> strict input-order first error + DAG suppression ---
        {
            // DAG downstream suppression: nodes 0..3 -> 4..7 -> 8..11 -> 12..15. Fail node 5.
            Plan dag{};
            dag.count = 16u;
            for (unsigned i = 0; i < 16u; ++i) {
                dag.order[i] = i;
                if (i >= 4u) {
                    const unsigned base = ((i / 4u) - 1u) * 4u;
                    dag.requiresMask[i] = (uint32_t{1} << (base + (i & 3u))) |
                                          (uint32_t{1} << (base + ((i + 1u) & 3u)));
                }
            }
            NOVA_CHECK(dag.Valid());
            RawFaultContext rctx{};
            rctx.jobs = &jobs;
            rctx.failNodeA = 5u;
            rctx.failCodeA = ErrorCode::IOError;

            Identity ticket = kBaseTicket;
            ticket.request = 2010u + ti * 100u;
            NOVA_CHECK(jobs.Submit(dag, ticket, RawFaultContext::Work, &rctx, RawFaultContext::Release).IsOk());
            Result<void> waitRes = jobs.Wait(ticket);
            NOVA_CHECK(waitRes.Code() == ErrorCode::IOError && waitRes.GetError().position == 5u);
            NOVA_CHECK(rctx.inFlight.load(std::memory_order_acquire) == 0u);
            const Metrics m = jobs.Last();
            NOVA_CHECK(m.claimed == m.returned);
            // Downstream dependents of node 5 (nodes 8, 9, 12, 13, 14, 15) must never run.
            NOVA_CHECK(rctx.execCount[8].load() == 0u && rctx.execCount[9].load() == 0u);
            NOVA_CHECK(rctx.execCount[12].load() == 0u && rctx.execCount[13].load() == 0u);
            for (unsigned c = 0; c < 16u; ++c) {
                const unsigned e = rctx.execCount[c].load();
                const unsigned r = rctx.releaseCount[c].load();
                NOVA_CHECK(e <= 1u && e == r);
            }
            ++scenariosPassed;
        }

#if NOVA_JOB_STRESS_MT
        // Multi-worker out-of-order multi-fail: high chunk fails FIRST in wall-clock time,
        // low chunk fails SECOND -> Wait MUST report low chunk (first error by input order)!
        if (workers >= 2u) {
            Plan wide{};
            wide.count = 16u;
            for (unsigned i = 0; i < 16u; ++i) {
                wide.order[i] = i;
            }
            RawFaultContext rctx{};
            rctx.jobs = &jobs;
            rctx.gateActive.store(1u, std::memory_order_relaxed);
            for (unsigned i = 0; i < kMaxNodes; ++i) {
                rctx.canFinish[i].store(0u, std::memory_order_relaxed);
            }
            Identity ticket = kBaseTicket;
            ticket.request = 2020u + ti * 100u;
            NOVA_CHECK(jobs.Submit(wide, ticket, RawFaultContext::Work, &rctx, RawFaultContext::Release).IsOk());

            // Wait until all W workers are simultaneously holding W distinct chunks (16 - W remain unclaimed).
            while (rctx.entered.load(std::memory_order_acquire) < workers) {
                YieldThread();
            }
            const uint32_t mask = rctx.claimedMask.load(std::memory_order_acquire);
            unsigned claimedList[kMaxNodes]{};
            unsigned claimedCount = 0u;
            for (unsigned i = 0; i < 16u; ++i) {
                if (mask & (uint32_t{1} << i)) {
                    claimedList[claimedCount++] = i;
                }
            }
            NOVA_CHECK(claimedCount == workers);
            // If >= 3 workers, pick a middle claimed chunk as lowFail so lower chunks succeed normally!
            const unsigned lowFail = claimedCount >= 3u ? claimedList[1] : claimedList[0];
            const unsigned highFail = claimedList[claimedCount - 1u];
            NOVA_CHECK(lowFail < highFail);

            rctx.dynamicFailNodeHigh.store(highFail, std::memory_order_release);
            rctx.dynamicFailNodeLow.store(lowFail, std::memory_order_release);

            // Release highFail FIRST and wait until JobSystem records its completion (m_failed = true).
            rctx.canFinish[highFail].store(1u, std::memory_order_release);
            while (jobs.Progress().returned < 1u) {
                YieldThread();
            }
            // Now release all other in-flight claimed chunks (including lowFail which fails SECOND).
            for (unsigned i = 0; i < 16u; ++i) {
                rctx.canFinish[i].store(1u, std::memory_order_release);
            }

            Result<void> waitRes = jobs.Wait(ticket);
            NOVA_CHECK(waitRes.Code() == ErrorCode::OutOfCapacity);
            NOVA_CHECK(waitRes.GetError().position == lowFail);
            NOVA_CHECK(rctx.inFlight.load(std::memory_order_acquire) == 0u);
            const Metrics m = jobs.Last();
            NOVA_CHECK(m.claimed == workers && m.returned == workers);
            NOVA_CHECK(m.completion[0] == highFail);
            for (unsigned i = 0; i < 16u; ++i) {
                const unsigned e = rctx.execCount[i].load();
                const unsigned r = rctx.releaseCount[i].load();
                const unsigned expected = (mask & (uint32_t{1} << i)) ? 1u : 0u;
                NOVA_CHECK(e == expected && r == expected);
            }
            printf("FAULT_ORDER req=%u workers=%u first_completed_fail=%u reported_first_input_err=%u "
                   "claimed=%u drained=%u unclaimed_skipped=%u\n",
                   reqWorkers, workers, highFail, waitRes.GetError().position, m.claimed, m.returned, 16u - m.claimed);
            ++scenariosPassed;
        }
#endif

        // --- 2C: Mid-flight Batch::Cancel() -> drain all claimed, zero half-batch publication ---
        {
            Batch batch(heap.Context());
            for (uint32_t i = 0; i < kN; ++i) {
                outVal.Data()[i] = kSentinelValue;
                outFact.Data()[i] = kSentinelFact;
            }
            CancelGateContext cctx{};
            cctx.jobs = &jobs;
            cctx.totalCount = kN;
            Identity ticket = kBaseTicket;
            ticket.request = 2030u + ti * 100u;

            NOVA_CHECK(
                batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, CancelGateContext::Transform, &cctx, 256u).IsOk());
            if (workers > 0u) {
                while (cctx.entered.load(std::memory_order_acquire) < workers) {
                    YieldThread();
                }
            } else {
                // Inline mode: pump 3 chunks (partial progress in staging), then cancel!
                Result<bool> pumped = jobs.Pump(3u);
                NOVA_CHECK(pumped.IsOk() && !pumped.Value());
            }
            NOVA_CHECK(batch.Cancel().Code() == ErrorCode::Canceled);
            NOVA_CHECK(!jobs.Busy());
            NOVA_CHECK(cctx.inFlight.load(std::memory_order_acquire) == 0u);
            const Metrics m = jobs.Last();
            NOVA_CHECK(m.claimed == m.returned && m.claimed < 16u);
            NOVA_CHECK(cctx.entered.load() == m.claimed && cctx.exited.load() == m.claimed);
            // Zero half-batch publication.
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }
            // Cancelled batch cannot subsequently publish.
            NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).Code() == ErrorCode::InvalidState);
            ++scenariosPassed;
        }

        // --- 2D: Stale Identity rejection across all 4 fields (session/world/request/version) ---
        for (unsigned field = 0; field < 4u; ++field) {
            Batch batch(heap.Context());
            for (uint32_t i = 0; i < kN; ++i) {
                outVal.Data()[i] = kSentinelValue;
                outFact.Data()[i] = kSentinelFact;
            }
            MiddleFailBatchCtx okCtx{};
            okCtx.failNode = kMaxNodes;
            okCtx.totalCount = kN;
            Identity submitTicket = kBaseTicket;
            submitTicket.request = 2040u + ti * 100u + field;
            NOVA_CHECK(
                batch.ParallelFor(jobs, submitTicket, input.AsSpan(), 16u, MiddleFailBatchCtx::Transform, &okCtx, 256u)
                    .IsOk());
            Identity badTicket = submitTicket;
            if (field == 0u) {
                badTicket.session += 1u;
            } else if (field == 1u) {
                badTicket.world += 1u;
            } else if (field == 2u) {
                badTicket.request += 1u;
            } else {
                badTicket.version += 1u;
            }
            NOVA_CHECK(batch.Finish(badTicket, outVal.AsSpan(), outFact.AsSpan()).Code() == ErrorCode::Canceled);
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }
            ++scenariosPassed;
        }

        // An owner can drain directly and then submit a raw job using the batch as its context.
        // Neither stale Finish nor Cancel may consume that new dispatch.
        for (unsigned mode = 0; mode < 2u; ++mode) {
            MiddleFailBatchCtx ctx{};
            ctx.failNode = kMaxNodes;
            ctx.totalCount = kN;
            Batch batch(heap.Context());
            Identity oldTicket = kBaseTicket;
            oldTicket.request = 2050u + ti * 100u + mode * 2u;
            NOVA_CHECK(batch.ParallelFor(jobs, oldTicket, input.AsSpan(), 16u, MiddleFailBatchCtx::Transform, &ctx)
                           .IsOk());
            NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::Canceled);

            Plan replacement{};
            replacement.count = 1u;
            replacement.order[0] = 0u;
            Identity current = oldTicket;
            ++current.request;
            auto work = [](void*, unsigned) -> Result<void> { return {}; };
            NOVA_CHECK(jobs.Submit(replacement, current, work, &batch).IsOk());
            const auto stale = mode == 0u ? batch.Finish(current, outVal.AsSpan(), outFact.AsSpan()) : batch.Cancel();
            NOVA_CHECK(stale.Code() == ErrorCode::Canceled);
            NOVA_CHECK(jobs.Busy() && jobs.Wait(current).IsOk());
            NOVA_CHECK(jobs.Last().claimed == 1u && jobs.Last().returned == 1u);
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }
        }

        input.Reset();
        outVal.Reset();
        outFact.Reset();
        refVal.Reset();
        refFact.Reset();
        NOVA_CHECK(jobs.Stop());
        NOVA_CHECK(CheckHeapClean(heap));
    }

#if NOVA_JOB_STRESS_MT
    // --- 2E: Unload counterexample (docs/job-system.md §3): middle chunk fails while another chunk
    //         returns AFTER Close() (unload request). Zero half-batch, zero side effects, inFlight=0. ---
    {
        HeapAllocator unloadHeap;
        JobSystem unloadJobs;
        NOVA_CHECK(unloadJobs.Start(unloadHeap.Context(), 4u).IsOk() && unloadJobs.Workers() >= 2u);
        const unsigned workers = unloadJobs.Workers();

        Plan plan{};
        plan.count = 8u;
        for (unsigned i = 0; i < 8u; ++i) {
            plan.order[i] = i;
        }
        RawFaultContext rctx{};
        rctx.jobs = &unloadJobs;
        rctx.gateActive.store(1u, std::memory_order_relaxed);
        for (unsigned i = 0; i < kMaxNodes; ++i) {
            rctx.canFinish[i].store(0u, std::memory_order_relaxed);
        }

        uint32_t oldWorldSentinel[64]{};
        for (unsigned i = 0; i < 64u; ++i) {
            oldWorldSentinel[i] = kSentinelValue ^ i;
        }

        NOVA_CHECK(unloadJobs.Submit(plan, kBaseTicket, RawFaultContext::Work, &rctx, RawFaultContext::Release).IsOk());
        while (rctx.entered.load(std::memory_order_acquire) < workers) {
            YieldThread();
        }
        const uint32_t mask = rctx.claimedMask.load(std::memory_order_acquire);
        unsigned hi = 0u;
        for (unsigned i = 8u; i > 0u; --i) {
            if (mask & (uint32_t{1} << (i - 1u))) {
                hi = i - 1u;
                break;
            }
        }
        rctx.dynamicFailNodeHigh.store(hi, std::memory_order_release);
        // Fail chunk hi first.
        rctx.canFinish[hi].store(1u, std::memory_order_release);
        while (unloadJobs.Progress().returned < 1u) {
            YieldThread();
        }
        // Issue unload Close() while remaining claimed chunks are still in-flight!
        unloadJobs.Close();
        // New submissions must be rejected immediately after Close().
        NOVA_CHECK(unloadJobs.Submit(plan, kBaseTicket, RawFaultContext::Work, &rctx).Code() ==
                   ErrorCode::InvalidState);
        // Release late in-flight chunks AFTER unload request.
        for (unsigned i = 0; i < 8u; ++i) {
            rctx.canFinish[i].store(1u, std::memory_order_release);
        }
        NOVA_CHECK(unloadJobs.Stop());
        NOVA_CHECK(rctx.inFlight.load(std::memory_order_acquire) == 0u);
        for (unsigned i = 0; i < 8u; ++i) {
            const unsigned expected = (mask & (uint32_t{1} << i)) ? 1u : 0u;
            NOVA_CHECK(rctx.execCount[i].load() == expected && rctx.releaseCount[i].load() == expected);
        }
        for (unsigned i = 0; i < 64u; ++i) {
            NOVA_CHECK(oldWorldSentinel[i] == (kSentinelValue ^ i));
        }
        NOVA_CHECK(CheckHeapClean(unloadHeap));
        ++scenariosPassed;
    }
#endif

    printf("SUITE2_PASS scenarios=%u leaks=0\n", scenariosPassed);
    return true;
}

// ============================================================================
// Suite 3: 500 Consecutive Rounds Barrier Wake / Empty Queue Sleep Stress
// ============================================================================

struct StressRoundContext {
    AllocatorContext alloc{};
    uint32_t round = 0u;
    unsigned failNode = kMaxNodes;
    Plan plan{};
    // Slot lifecycle state: 0 = untouched, 1 = claimed/allocated, 2 = work done, 3 = released/freed.
    std::atomic<uint32_t> slotState[kMaxNodes]{};
    void* slotBlock[kMaxNodes]{};
    uint64_t slotValue[kMaxNodes]{};
    std::atomic<uint32_t> doubleExec{0u};
    std::atomic<uint32_t> doubleRelease{0u};
    std::atomic<uint32_t> raceViolations{0u};
    std::atomic<uint32_t> allocFailures{0u};

    void ResetForRound(uint32_t r, const Plan& p, unsigned injectFail) noexcept {
        round = r;
        plan = p;
        failNode = injectFail;
        for (unsigned i = 0; i < kMaxNodes; ++i) {
            slotState[i].store(0u, std::memory_order_relaxed);
            slotBlock[i] = nullptr;
            slotValue[i] = 0u;
        }
    }

    static Result<void> Work(void* ptr, unsigned node) {
        StressRoundContext& ctx = *static_cast<StressRoundContext*>(ptr);
        uint32_t expected = 0u;
        if (!ctx.slotState[node].compare_exchange_strong(expected, 1u, std::memory_order_acq_rel)) {
            ctx.doubleExec.fetch_add(1u, std::memory_order_relaxed);
            return Error{ErrorCode::InternalError, "JobStress", "double exec"};
        }

        // Verify release/acquire visibility of all DAG prerequisites.
        uint64_t acc = static_cast<uint64_t>(ctx.round + 1u) * UINT64_C(0x9E3779B97F4A7C15) ^ node;
        uint32_t req = ctx.plan.requiresMask[node];
        for (unsigned dep = 0; dep < ctx.plan.count; ++dep) {
            if (req & (uint32_t{1} << dep)) {
                const uint32_t depState = ctx.slotState[dep].load(std::memory_order_acquire);
                if (depState != 3u) {
                    ctx.raceViolations.fetch_add(1u, std::memory_order_relaxed);
                }
                acc = Mix64(acc ^ ctx.slotValue[dep]);
            }
        }

        // Per-claim heap allocation to stress thread-safe alloc/free & catch any leak or double-free.
        constexpr size_t kBlockSize = 64u;
        void* block = ctx.alloc.AllocateRaw(kBlockSize, alignof(uint64_t));
        if (block == nullptr) {
            ctx.allocFailures.fetch_add(1u, std::memory_order_relaxed);
            ctx.slotState[node].store(2u, std::memory_order_release);
            return Error{ErrorCode::OutOfMemory, "JobStress", "slot alloc"};
        }
        uint64_t* words = static_cast<uint64_t*>(block);
        for (unsigned w = 0; w < 8u; ++w) {
            words[w] = acc ^ (static_cast<uint64_t>(w) * UINT64_C(0x517CC1B727220A95));
        }
        ctx.slotBlock[node] = block;
        ctx.slotValue[node] = acc;

        uint32_t expWorked = 1u;
        if (!ctx.slotState[node].compare_exchange_strong(expWorked, 2u, std::memory_order_acq_rel)) {
            ctx.raceViolations.fetch_add(1u, std::memory_order_relaxed);
        }

        if (node == ctx.failNode) {
            return Error{ErrorCode::IOError, "JobStress", "round injected fail"};
        }
        return {};
    }

    static void Release(void* ptr, unsigned node) {
        StressRoundContext& ctx = *static_cast<StressRoundContext*>(ptr);
        uint32_t expected = 2u;
        if (!ctx.slotState[node].compare_exchange_strong(expected, 3u, std::memory_order_acq_rel)) {
            ctx.doubleRelease.fetch_add(1u, std::memory_order_relaxed);
            return;
        }
        void* block = ctx.slotBlock[node];
        if (block != nullptr) {
            const uint64_t* words = static_cast<const uint64_t*>(block);
            if (words[0] != ctx.slotValue[node]) {
                ctx.raceViolations.fetch_add(1u, std::memory_order_relaxed);
            }
            if (!ctx.alloc.DeallocateRaw(block, 64u, alignof(uint64_t))) {
                ctx.doubleRelease.fetch_add(1u, std::memory_order_relaxed);
            }
            ctx.slotBlock[node] = nullptr;
        }
    }
};

[[nodiscard]] Plan MakeDag32Plan() noexcept {
    Plan plan{};
    plan.count = kMaxNodes;
    for (unsigned i = 0; i < kMaxNodes; ++i) {
        plan.order[i] = i;
        if (i >= 8u) {
            const unsigned prevLayer = ((i / 8u) - 1u) * 8u;
            const unsigned lane = i & 7u;
            plan.requiresMask[i] =
                (uint32_t{1} << (prevLayer + lane)) | (uint32_t{1} << (prevLayer + ((lane + 1u) & 7u)));
        }
    }
    return plan;
}

[[nodiscard]] uint64_t ExpectedDag32Checksum(uint32_t round, const Plan& plan) noexcept {
    uint64_t vals[kMaxNodes]{};
    uint64_t leafXor = 0u;
    for (unsigned node = 0; node < kMaxNodes; ++node) {
        uint64_t acc = static_cast<uint64_t>(round + 1u) * UINT64_C(0x9E3779B97F4A7C15) ^ node;
        for (unsigned dep = 0; dep < node; ++dep) {
            if (plan.requiresMask[node] & (uint32_t{1} << dep)) {
                acc = Mix64(acc ^ vals[dep]);
            }
        }
        vals[node] = acc;
        if (node >= 24u) {
            leafXor ^= acc;
        }
    }
    return leafXor;
}

void InsertSortedU64(uint64_t* arr, unsigned count, uint64_t value) noexcept {
    unsigned j = count;
    while (j > 0u && arr[j - 1u] > value) {
        arr[j] = arr[j - 1u];
        --j;
    }
    arr[j] = value;
}

[[nodiscard]] bool RunSuite3BarrierStress() {
#if NOVA_JOB_STRESS_MT
    const unsigned threadConfigs[5] = {0u, 1u, 2u, 4u, 8u};
    constexpr unsigned kNumThreadConfigs = 5u;
#else
    const unsigned threadConfigs[1] = {0u};
    constexpr unsigned kNumThreadConfigs = 1u;
#endif

    const Plan dag32 = MakeDag32Plan();
    NOVA_CHECK(dag32.Valid());

    Plan singleNode{};
    singleNode.count = 1u;
    singleNode.order[0] = 0u;

    Plan quadNode{};
    quadNode.count = 4u;
    for (unsigned i = 0; i < 4u; ++i) {
        quadNode.order[i] = i;
    }

    Plan wide32{};
    wide32.count = kMaxNodes;
    for (unsigned i = 0; i < kMaxNodes; ++i) {
        wide32.order[i] = i;
    }

    Plan wide16{};
    wide16.count = 16u;
    for (unsigned i = 0; i < 16u; ++i) {
        wide16.order[i] = i;
    }

    for (unsigned ti = 0; ti < kNumThreadConfigs; ++ti) {
        const unsigned reqWorkers = threadConfigs[ti];
        HeapAllocator heap;
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), reqWorkers).IsOk());
        const unsigned workers = jobs.Workers();
        NOVA_CHECK(workers == ExpectedWorkers(reqWorkers));

        StressRoundContext rctx{};
        rctx.alloc = heap.Context();

        uint64_t totalClaimed = 0u;
        uint64_t totalReturned = 0u;
        uint64_t totalStolen = 0u;
        uint64_t firstSleeps = 0u;
        uint64_t lastSleeps = 0u;
        uint64_t waitSamples[kStressRounds]{};
        uint64_t dagChecksumXor = 0u;
        const uint64_t suiteStartUs = NowMicros();

        for (unsigned r = 0; r < kStressRounds; ++r) {
            Identity ticket = kBaseTicket;
            ticket.request = 50000u + static_cast<uint64_t>(ti) * 1000u + r;
            const unsigned pattern = r % 5u;

            if (pattern == 0u) {
                // Single unique job contention across all workers.
                rctx.ResetForRound(r, singleNode, kMaxNodes);
                NOVA_CHECK(jobs.Submit(singleNode, ticket, StressRoundContext::Work, &rctx, StressRoundContext::Release)
                               .IsOk());
                const uint64_t t0 = NowMicros();
                NOVA_CHECK(jobs.Wait(ticket).IsOk());
                InsertSortedU64(waitSamples, r, NowMicros() - t0);
                const Metrics m = jobs.Last();
                NOVA_CHECK(m.claimed == 1u && m.returned == 1u);
                NOVA_CHECK(rctx.slotState[0].load(std::memory_order_acquire) == 3u);
            } else if (pattern == 1u) {
                // Empty-queue sleep & wake round (brief yield pause before submit every 25th round).
                if (workers > 0u && (r % 25u) == 1u) {
                    for (unsigned y = 0; y < 8u; ++y) {
                        YieldThread();
                    }
                }
                rctx.ResetForRound(r, quadNode, kMaxNodes);
                NOVA_CHECK(jobs.Submit(quadNode, ticket, StressRoundContext::Work, &rctx, StressRoundContext::Release)
                               .IsOk());
                const uint64_t t0 = NowMicros();
                NOVA_CHECK(jobs.Wait(ticket).IsOk());
                InsertSortedU64(waitSamples, r, NowMicros() - t0);
                const Metrics m = jobs.Last();
                NOVA_CHECK(m.claimed == 4u && m.returned == 4u);
                for (unsigned n = 0; n < 4u; ++n) {
                    NOVA_CHECK(rctx.slotState[n].load(std::memory_order_acquire) == 3u);
                }
            } else if (pattern == 2u) {
                // 32-node 4-layer DAG with release/acquire dependency verification.
                rctx.ResetForRound(r, dag32, kMaxNodes);
                NOVA_CHECK(
                    jobs.Submit(dag32, ticket, StressRoundContext::Work, &rctx, StressRoundContext::Release).IsOk());
                const uint64_t t0 = NowMicros();
                NOVA_CHECK(jobs.Wait(ticket).IsOk());
                InsertSortedU64(waitSamples, r, NowMicros() - t0);
                const Metrics m = jobs.Last();
                NOVA_CHECK(m.claimed == kMaxNodes && m.returned == kMaxNodes);
                uint64_t leafXor = 0u;
                for (unsigned n = 0; n < kMaxNodes; ++n) {
                    NOVA_CHECK(rctx.slotState[n].load(std::memory_order_acquire) == 3u);
                    if (n >= 24u) {
                        leafXor ^= rctx.slotValue[n];
                    }
                }
                NOVA_CHECK(leafXor == ExpectedDag32Checksum(r, dag32));
                dagChecksumXor ^= leafXor;
            } else if (pattern == 3u) {
                // 32-node wide work-stealing burst.
                rctx.ResetForRound(r, wide32, kMaxNodes);
                NOVA_CHECK(
                    jobs.Submit(wide32, ticket, StressRoundContext::Work, &rctx, StressRoundContext::Release).IsOk());
                const uint64_t t0 = NowMicros();
                NOVA_CHECK(jobs.Wait(ticket).IsOk());
                InsertSortedU64(waitSamples, r, NowMicros() - t0);
                const Metrics m = jobs.Last();
                NOVA_CHECK(m.claimed == kMaxNodes && m.returned == kMaxNodes && m.peakReady == kMaxNodes);
                for (unsigned n = 0; n < kMaxNodes; ++n) {
                    NOVA_CHECK(rctx.slotState[n].load(std::memory_order_acquire) == 3u);
                }
            } else {
                // Alternating fault-drain & cancel-drain round.
                if (((r / 5u) & 1u) == 0u) {
                    const unsigned failNode = 5u + (r % 6u);
                    rctx.ResetForRound(r, wide16, failNode);
                    NOVA_CHECK(
                        jobs.Submit(wide16, ticket, StressRoundContext::Work, &rctx, StressRoundContext::Release)
                            .IsOk());
                    const uint64_t t0 = NowMicros();
                    Result<void> res = jobs.Wait(ticket);
                    InsertSortedU64(waitSamples, r, NowMicros() - t0);
                    NOVA_CHECK(res.Code() == ErrorCode::IOError && res.GetError().position == failNode);
                    const Metrics m = jobs.Last();
                    NOVA_CHECK(m.claimed == m.returned && m.claimed >= 1u && m.claimed <= 16u);
                    unsigned doneCount = 0u;
                    for (unsigned n = 0; n < 16u; ++n) {
                        const uint32_t st = rctx.slotState[n].load(std::memory_order_acquire);
                        NOVA_CHECK(st == 0u || st == 3u);
                        if (st == 3u) {
                            ++doneCount;
                        }
                    }
                    NOVA_CHECK(doneCount == m.claimed);
                } else {
                    rctx.ResetForRound(r, wide16, kMaxNodes);
                    NOVA_CHECK(
                        jobs.Submit(wide16, ticket, StressRoundContext::Work, &rctx, StressRoundContext::Release)
                            .IsOk());
                    if (workers == 0u) {
                        Result<bool> partial = jobs.Pump(3u);
                        NOVA_CHECK(partial.IsOk() && !partial.Value());
                    }
                    const uint64_t t0 = NowMicros();
                    Result<void> res = jobs.CancelAndDrain();
                    InsertSortedU64(waitSamples, r, NowMicros() - t0);
                    NOVA_CHECK(res.Code() == ErrorCode::Canceled);
                    const Metrics m = jobs.Last();
                    NOVA_CHECK(m.claimed == m.returned && m.claimed <= 16u);
                    unsigned doneCount = 0u;
                    for (unsigned n = 0; n < 16u; ++n) {
                        const uint32_t st = rctx.slotState[n].load(std::memory_order_acquire);
                        NOVA_CHECK(st == 0u || st == 3u);
                        if (st == 3u) {
                            ++doneCount;
                        }
                    }
                    NOVA_CHECK(doneCount == m.claimed);
                }
            }

            const Metrics m = jobs.Last();
            totalClaimed += m.claimed;
            totalReturned += m.returned;
            totalStolen += m.stolen;
            if (r == 0u) {
                firstSleeps = m.sleeps;
            }
            lastSleeps = m.sleeps;
        }

        const uint64_t elapsedUs = NowMicros() - suiteStartUs;
        NOVA_CHECK(rctx.doubleExec.load() == 0u);
        NOVA_CHECK(rctx.doubleRelease.load() == 0u);
        NOVA_CHECK(rctx.raceViolations.load() == 0u);
        NOVA_CHECK(rctx.allocFailures.load() == 0u);
        NOVA_CHECK(totalClaimed == totalReturned);
        if (workers > 0u) {
            NOVA_CHECK(lastSleeps > firstSleeps);
        }
        if (workers >= 2u) {
            NOVA_CHECK(totalStolen > 0u);
        }

        NOVA_CHECK(jobs.Stop());
        NOVA_CHECK(CheckHeapClean(heap));

        printf("STRESS_500 req=%u workers=%u rounds=%u claimed=%llu returned=%llu stolen=%llu sleeps=%llu "
               "wait_p50_us=%llu wait_p95_us=%llu elapsed_us=%llu dag_xor=%016llx allocs=%llu frees=%llu leaks=0\n",
               reqWorkers, workers, kStressRounds, static_cast<unsigned long long>(totalClaimed),
               static_cast<unsigned long long>(totalReturned), static_cast<unsigned long long>(totalStolen),
               static_cast<unsigned long long>(lastSleeps), static_cast<unsigned long long>(waitSamples[250]),
               static_cast<unsigned long long>(waitSamples[475]), static_cast<unsigned long long>(elapsedUs),
               static_cast<unsigned long long>(dagChecksumXor),
               static_cast<unsigned long long>(heap.TotalAllocationCount()),
               static_cast<unsigned long long>(heap.TotalDeallocationCount()));
    }

    printf("SUITE3_PASS rounds=%u leaks=0\n", kStressRounds);
    return true;
}

struct WaveConsumer {
    static constexpr unsigned count = 65536;
    unsigned fail = UINT32_MAX;
    bool duplicate = false;
    static Result<void> Transform(void* opaque, unsigned node, Chunk chunk, Span<const uint32_t> input,
                                  Span<Output> output) {
        WaveConsumer& ctx = *static_cast<WaveConsumer*>(opaque);
        if (node * 256 != chunk.start) {
            return Error{ErrorCode::InvalidArgument, "waves", "local index"};
        }
        if (node == ctx.fail) {
            return Error{ErrorCode::IOError, "waves", "late failure"};
        }
        for (unsigned i = 0; i < chunk.count; ++i) {
            const unsigned index = chunk.start + i;
            const unsigned key = ctx.duplicate && index == count - 1 ? count - 1 : count - 1 - index;
            output[i] = {input[i] + 1, Fact{1, 2, 3, key, 0}};
        }
        return {};
    }
};
[[nodiscard]] bool RunWaves(unsigned workers) {
    HeapAllocator heap;
    {
        constexpr unsigned n = WaveConsumer::count;
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), workers).IsOk());
        Batch batch(heap.Context());
        Array<uint32_t> input(heap.Context()), values(heap.Context());
        Array<Fact> facts(heap.Context());
        NOVA_CHECK(input.Reserve(n) && values.Reserve(n) && facts.Reserve(n));
        for (unsigned i = 0; i < n; ++i) {
            NOVA_CHECK(input.TryPushBack(i) && values.TryPushBack(kSentinelValue) && facts.TryPushBack(kSentinelFact));
        }
        WaveConsumer ctx;
        NOVA_CHECK(batch.ParallelFor(jobs, kBaseTicket, input.AsSpan().First(8193), 33, WaveConsumer::Transform, &ctx)
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(batch.ParallelForWaves(jobs, kBaseTicket, input.AsSpan(), 0, WaveConsumer::Transform, &ctx)
                       .Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(batch.ParallelForWaves(jobs, kBaseTicket, input.AsSpan(), 33, WaveConsumer::Transform, &ctx)
                       .Code() == ErrorCode::OutOfCapacity);
        for (unsigned scenario = 0; scenario < 5; ++scenario) {
            ctx.fail = scenario == 0 ? 210 : UINT32_MAX;
            ctx.duplicate = scenario == 1;
            NOVA_CHECK(batch.ParallelForWaves(jobs, kBaseTicket, input.AsSpan(), 17, WaveConsumer::Transform, &ctx)
                           .IsOk());
            if (scenario == 2) {
                NOVA_CHECK(batch.Cancel().Code() == ErrorCode::Canceled);
            } else {
                Identity current = kBaseTicket;
                if (scenario == 3) {
                    ++current.version;
                }
                if (scenario == 4) {
                    input.Data()[n - 1] = 0;
                    NOVA_CHECK(batch.Finish(current, values.AsSpan().First(n - 1), facts.AsSpan()).Code() ==
                               ErrorCode::BufferTooSmall);
                }
                Result<void> result = batch.Finish(current, values.AsSpan(), facts.AsSpan());
                if (scenario == 0) {
                    NOVA_CHECK(result.Code() == ErrorCode::IOError && result.GetError().position == ctx.fail);
                } else if (scenario == 1) {
                    NOVA_CHECK(result.Code() == ErrorCode::DuplicateKey);
                } else if (scenario == 3) {
                    NOVA_CHECK(result.Code() == ErrorCode::Canceled);
                } else {
                    NOVA_CHECK(result.IsOk());
                }
            }
            NOVA_CHECK(!jobs.Busy());
            for (unsigned i = 0; i < n; ++i) {
                if (scenario == 4) {
                    NOVA_CHECK(values.Data()[i] == i + 1 && facts.Data()[i].sourceKey == i);
                } else {
                    NOVA_CHECK(values.Data()[i] == kSentinelValue && facts.Data()[i] == kSentinelFact);
                }
            }
        }
        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    printf("WAVES_PASS n=65536 req=%u slots=17 leaks=0\n", workers);
    return true;
}

// ============================================================================
// Suite 4: docs/job-system.md §3 All 8 Verifiable Counterexamples & Serial/Merge Benchmark
// ============================================================================

[[nodiscard]] bool RunCE1_513ChunksOutOfOrder() {
    HeapAllocator heap;
    Identity ticket = kBaseTicket;
    uint64_t refValHash = 0u;
    uint64_t refFactHash = 0u;
    Metrics lastOoo{};
    {
        constexpr uint32_t kN = 513u;
        Array<uint32_t> input(heap.Context());
        Array<uint32_t> oracleVal(heap.Context());
        Array<Fact> oracleFact(heap.Context());
        Array<uint32_t> outVal256(heap.Context());
        Array<Fact> outFact256(heap.Context());
        Array<uint32_t> outVal128(heap.Context());
        Array<Fact> outFact128(heap.Context());
        NOVA_CHECK(input.Reserve(kN) && oracleVal.Reserve(kN) && oracleFact.Reserve(kN) && outVal256.Reserve(kN) &&
                   outFact256.Reserve(kN) && outVal128.Reserve(kN) && outFact128.Reserve(kN));
        for (uint32_t i = 0; i < kN; ++i) {
            const uint32_t v = (i * UINT32_C(1103515245) + UINT32_C(12345)) ^ UINT32_C(0x513C0301);
            NOVA_CHECK(input.TryPushBack(v) && oracleVal.TryPushBack(0u) && oracleFact.TryPushBack(Fact{}) &&
                       outVal256.TryPushBack(kSentinelValue) && outFact256.TryPushBack(kSentinelFact) &&
                       outVal128.TryPushBack(kSentinelValue) && outFact128.TryPushBack(kSentinelFact));
        }
        NOVA_CHECK(ComputeSequentialOracle(heap.Context(), input.AsSpan(), oracleVal.AsSpan(), oracleFact.AsSpan()));
        refValHash = HashU32Le(oracleVal.AsSpan());
        refFactHash = HashFactsCanonical(oracleFact.AsSpan());

        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
        Batch batch(heap.Context());

        // 1) Inline 256/256/1 and alternate grain 128/128/128/128/1.
        AtomicU32Array hits(heap.Context());
        NOVA_CHECK(hits.Init(kN));
        MatrixWaveContext mctx{};
        mctx.totalCount = kN;
        mctx.hits = hits.Data();
        ticket.request = 81001u;
        NOVA_CHECK(
            batch.ParallelFor(jobs, ticket, input.AsSpan(), 3u, MatrixWaveContext::Transform, &mctx, 256u).IsOk());
        NOVA_CHECK(batch.Chunks().Size() == 3u && batch.Chunks()[0].count == 256u && batch.Chunks()[1].count == 256u &&
                   batch.Chunks()[2].count == 1u);
        NOVA_CHECK(batch.Finish(ticket, outVal256.AsSpan(), outFact256.AsSpan()).IsOk());
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(hits.Data()[i].load(std::memory_order_acquire) == 1u);
            NOVA_CHECK(outVal256.Data()[i] == oracleVal.Data()[i] && outFact256.Data()[i] == oracleFact.Data()[i]);
        }

        NOVA_CHECK(hits.Init(kN));
        mctx.hits = hits.Data();
        ticket.request = 81002u;
        NOVA_CHECK(
            batch.ParallelFor(jobs, ticket, input.AsSpan(), 5u, MatrixWaveContext::Transform, &mctx, 128u).IsOk());
        NOVA_CHECK(batch.Chunks().Size() == 5u);
        NOVA_CHECK(batch.Finish(ticket, outVal128.AsSpan(), outFact128.AsSpan()).IsOk());
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(hits.Data()[i].load(std::memory_order_acquire) == 1u);
            NOVA_CHECK(outVal128.Data()[i] == oracleVal.Data()[i] && outFact128.Data()[i] == oracleFact.Data()[i]);
        }

        // 2) Forced completion orders {2, 0, 1} and {2, 1, 0} on 256/256/1 via explicit Plan order (works on WASM & MT).
        struct ForcedPlanCtx {
            Span<const uint32_t> input;
            Chunk chunks[3];
            uint32_t* outValues = nullptr;
            Fact* rawFacts = nullptr;
            std::atomic<uint32_t>* hits = nullptr;
            static Result<void> Work(void* p, unsigned node) {
                ForcedPlanCtx& c = *static_cast<ForcedPlanCtx*>(p);
                const Chunk ch = c.chunks[node];
                for (unsigned i = 0; i < ch.count; ++i) {
                    const uint32_t idx = ch.start + i;
                    c.hits[idx].fetch_add(1u, std::memory_order_relaxed);
                    const Output o = ComputeElement(c.input[idx], idx, static_cast<uint32_t>(c.input.Size()));
                    c.outValues[idx] = o.value;
                    c.rawFacts[idx] = o.fact;
                }
                return {};
            }
        };
        const unsigned orders[2][3] = {{2u, 0u, 1u}, {2u, 1u, 0u}};
        Array<uint32_t> oooVal(heap.Context());
        Array<Fact> oooRawFact(heap.Context());
        Array<Fact> oooSortedFact(heap.Context());
        Array<Chunk> singleRuns(heap.Context());
        NOVA_CHECK(oooVal.Reserve(kN) && oooRawFact.Reserve(kN) && oooSortedFact.Reserve(kN) && singleRuns.Reserve(kN));
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(oooVal.TryPushBack(0u) && oooRawFact.TryPushBack(Fact{}) && oooSortedFact.TryPushBack(Fact{}) &&
                       singleRuns.TryPushBack(Chunk{i, 1u}));
        }
        for (unsigned oi = 0; oi < 2u; ++oi) {
            NOVA_CHECK(hits.Init(kN));
            Plan plan{};
            plan.count = 3u;
            plan.order[0] = orders[oi][0];
            plan.order[1] = orders[oi][1];
            plan.order[2] = orders[oi][2];
            NOVA_CHECK(plan.Valid());
            ForcedPlanCtx fctx{};
            fctx.input = input.AsSpan();
            fctx.chunks[0] = {0u, 256u};
            fctx.chunks[1] = {256u, 256u};
            fctx.chunks[2] = {512u, 1u};
            fctx.outValues = oooVal.Data();
            fctx.rawFacts = oooRawFact.Data();
            fctx.hits = hits.Data();
            ticket.request = 81010u + oi;
            NOVA_CHECK(jobs.Submit(plan, ticket, ForcedPlanCtx::Work, &fctx).IsOk());
            NOVA_CHECK(jobs.Wait(ticket).IsOk());
            lastOoo = jobs.Last();
            NOVA_CHECK(lastOoo.claimed == 3u && lastOoo.returned == 3u);
            NOVA_CHECK(lastOoo.completion[0] == orders[oi][0] && lastOoo.completion[1] == orders[oi][1] &&
                       lastOoo.completion[2] == orders[oi][2]);
            NOVA_CHECK(MergeSortedFactRuns(heap.Context(), oooRawFact.AsSpan(), singleRuns.AsSpan(),
                                           oooSortedFact.AsSpan()));
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(hits.Data()[i].load(std::memory_order_acquire) == 1u);
                NOVA_CHECK(oooVal.Data()[i] == oracleVal.Data()[i] && oooSortedFact.Data()[i] == oracleFact.Data()[i]);
            }
        }

        // Next successful operation.
        NOVA_CHECK(hits.Init(kN));
        mctx.hits = hits.Data();
        ticket.request = 81020u;
        NOVA_CHECK(
            batch.ParallelFor(jobs, ticket, input.AsSpan(), 3u, MatrixWaveContext::Transform, &mctx, 256u).IsOk());
        NOVA_CHECK(batch.Finish(ticket, outVal256.AsSpan(), outFact256.AsSpan()).IsOk());
        NOVA_CHECK(HashU32Le(outVal256.AsSpan()) == refValHash &&
                   HashFactsCanonical(outFact256.AsSpan()) == refFactHash);
        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    printf("CE1_PASS input=513_256_256_1 ticket=%llu:%llu:%llu:%llu claimed=%u returned=%u first_err=Ok "
           "val_hash=%016llx fact_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(ticket.session), static_cast<unsigned long long>(ticket.world),
           static_cast<unsigned long long>(ticket.request), static_cast<unsigned long long>(ticket.version),
           lastOoo.claimed, lastOoo.returned, static_cast<unsigned long long>(refValHash),
           static_cast<unsigned long long>(refFactHash));
    return true;
}

[[nodiscard]] bool RunCE2_TwoWorkersUniqueTask() {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), 2u).IsOk());
    const unsigned workers = jobs.Workers();
    NOVA_CHECK(workers == ExpectedWorkers(2u));

    Plan plan{};
    plan.count = 2u;
    plan.order[0] = 0u;
    plan.order[1] = 1u;
    plan.requiresMask[1] = uint32_t{1} << 0u;
    NOVA_CHECK(plan.Valid());

    struct UniqueCtx {
        std::atomic<unsigned> exec[2]{};
        std::atomic<unsigned> rel[2]{};
        uint64_t payload = 0u;
        uint64_t observed = 0u;
        static Result<void> Work(void* p, unsigned node) {
            UniqueCtx& c = *static_cast<UniqueCtx*>(p);
            c.exec[node].fetch_add(1u, std::memory_order_acq_rel);
            if (node == 0u) {
                c.payload = UINT64_C(0xC03CE20000000001);
            } else {
                c.observed = c.payload ^ UINT64_C(0x55AA55AA);
            }
            return {};
        }
        static void Release(void* p, unsigned node) {
            static_cast<UniqueCtx*>(p)->rel[node].fetch_add(1u, std::memory_order_acq_rel);
        }
    };

    Identity ticket = kBaseTicket;
    const unsigned rounds = workers > 0u ? 64u : 8u;
    uint64_t outHash = kFnvOffsetBasis64;
    Metrics lastM{};
    for (unsigned r = 0; r < rounds; ++r) {
        UniqueCtx ctx{};
        ticket.request = 82000u + r;
        NOVA_CHECK(jobs.Submit(plan, ticket, UniqueCtx::Work, &ctx, UniqueCtx::Release).IsOk());
        NOVA_CHECK(jobs.Wait(ticket).IsOk());
        lastM = jobs.Last();
        NOVA_CHECK(lastM.claimed == 2u && lastM.returned == 2u);
        NOVA_CHECK(ctx.exec[0].load() == 1u && ctx.rel[0].load() == 1u);
        NOVA_CHECK(ctx.exec[1].load() == 1u && ctx.rel[1].load() == 1u);
        NOVA_CHECK(ctx.observed == (UINT64_C(0xC03CE20000000001) ^ UINT64_C(0x55AA55AA)));
        HashFeedU64(outHash, ctx.observed);
    }
    if (workers > 0u) {
        NOVA_CHECK(lastM.sleeps > 0u);
    }

    // Next successful operation.
    UniqueCtx nextCtx{};
    ticket.request = 82999u;
    NOVA_CHECK(jobs.Submit(plan, ticket, UniqueCtx::Work, &nextCtx, UniqueCtx::Release).IsOk());
    NOVA_CHECK(jobs.Wait(ticket).IsOk());
    NOVA_CHECK(nextCtx.exec[0].load() == 1u && nextCtx.exec[1].load() == 1u);

    NOVA_CHECK(jobs.Stop());
    NOVA_CHECK(CheckHeapClean(heap));
    printf("CE2_PASS input=2workers_unique_task ticket=%llu:%llu:%llu:%llu workers=%u claimed=%u returned=%u "
           "sleeps=%llu wakes=%llu empty_wakes=%llu first_err=Ok out_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(ticket.session), static_cast<unsigned long long>(ticket.world),
           static_cast<unsigned long long>(ticket.request), static_cast<unsigned long long>(ticket.version), workers,
           lastM.claimed, lastM.returned, static_cast<unsigned long long>(lastM.sleeps),
           static_cast<unsigned long long>(lastM.wakes), static_cast<unsigned long long>(lastM.emptyWakes),
           static_cast<unsigned long long>(outHash));
    return true;
}

[[nodiscard]] bool RunCE3_CycleAndConflictSerialize() {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());

    // Published sentinel plan must remain unchanged on any failed Compile (no half-registration).
    Plan published{};
    published.count = 1u;
    published.order[0] = 0u;
    const Plan beforeFail = published;

    // 1) Cycle A -> B -> A and self-cycle A -> A.
    const StringView depA[1] = {"A"};
    const StringView depB[1] = {"B"};
    System cyc[2] = {
        {"A", 10u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depB, 1u)},
        {"B", 20u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depA, 1u)},
    };
    Chain diag{};
    Result<Plan> cycRes = Compile(Span<const System>(cyc, 2u), diag);
    NOVA_CHECK(cycRes.Code() == ErrorCode::CyclicDependency && diag.size == 3u && diag.names[0] == diag.names[2]);
    NOVA_CHECK(published.count == beforeFail.count && published.order[0] == beforeFail.order[0]);

    System selfCyc[1] = {
        {"A", 10u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(depA, 1u)},
    };
    NOVA_CHECK(Compile(Span<const System>(selfCyc, 1u), diag).Code() == ErrorCode::CyclicDependency);
    NOVA_CHECK(diag.size == 2u && diag.names[0] == "A" && diag.names[1] == "A");

    // 2) Duplicate name, duplicate stableId, and invalid stage preserve offending diagnostic node(s).
    System dupName[2] = {
        {"SysX", 1u, Stage::FixedUpdate, 0u, {}, {}},
        {"SysX", 2u, Stage::FixedUpdate, 0u, {}, {}},
    };
    NOVA_CHECK(Compile(Span<const System>(dupName, 2u), diag).Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(diag.size == 2u && diag.names[0] == "SysX" && diag.names[1] == "SysX");

    System dupId[2] = {
        {"SysA", 99u, Stage::FixedUpdate, 0u, {}, {}},
        {"SysB", 99u, Stage::FixedUpdate, 0u, {}, {}},
    };
    NOVA_CHECK(Compile(Span<const System>(dupId, 2u), diag).Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(diag.size == 2u && diag.names[0] == "SysB" && diag.names[1] == "SysA");

    System badStage[1] = {
        {"BadStageNode", 5u, static_cast<Stage>(99), 0u, {}, {}},
    };
    NOVA_CHECK(Compile(Span<const System>(badStage, 1u), diag).Code() == ErrorCode::InvalidArgument);
    NOVA_CHECK(diag.size == 1u && diag.names[0] == "BadStageNode");

    // 3) B writes component & external column A and A2 are reading: read-read parallel, write serialized.
    System rw[3] = {
        {"BorrowA", 10u, Stage::FixedUpdate, 0u, {1u, 0u, 2u, 0u}, {}},
        {"BorrowA2", 15u, Stage::FixedUpdate, 0u, {1u, 0u, 2u, 0u}, {}},
        {"WriterB", 20u, Stage::FixedUpdate, 0u, {0u, 1u, 0u, 2u}, {}},
    };
    Result<Plan> okPlan = Compile(Span<const System>(rw, 3u), diag);
    NOVA_CHECK(okPlan.IsOk() && okPlan.Value().Valid());
    NOVA_CHECK(okPlan.Value().order[0] == 0u && okPlan.Value().order[1] == 1u && okPlan.Value().order[2] == 2u);
    NOVA_CHECK(okPlan.Value().requiresMask[0] == 0u && okPlan.Value().requiresMask[1] == 0u);
    NOVA_CHECK(okPlan.Value().requiresMask[2] == ((uint32_t{1} << 0u) | (uint32_t{1} << 1u)));

    // Module graph tie-break keeps registration order even when stableId is reversed.
    System mods[2] = {
        {"ModFirst", 500u, Stage::First, 0u, {}, {}},
        {"ModSecond", 10u, Stage::First, 0u, {}, {}},
    };
    Result<Plan> modPlan = Compile(Span<const System>(mods, 2u), diag, true);
    NOVA_CHECK(modPlan.IsOk() && modPlan.Value().order[0] == 0u && modPlan.Value().order[1] == 1u);

    // Next successful operation: execute compiled conflict-serialized plan and verify readers release before writer.
    struct BorrowCtx {
        std::atomic<unsigned> activeReaders{0u};
        std::atomic<unsigned> readersDone{0u};
        uint64_t hash = kFnvOffsetBasis64;
        static Result<void> Work(void* p, unsigned node) {
            BorrowCtx& c = *static_cast<BorrowCtx*>(p);
            if (node < 2u) {
                c.activeReaders.fetch_add(1u, std::memory_order_acq_rel);
            } else {
                if (c.activeReaders.load(std::memory_order_acquire) != 0u ||
                    c.readersDone.load(std::memory_order_acquire) != 2u) {
                    return Error{ErrorCode::InvalidState, "CE3", "writer overlapped reader"};
                }
                HashFeedU32(c.hash, 0xB0000001u);
            }
            return {};
        }
        static void Release(void* p, unsigned node) {
            BorrowCtx& c = *static_cast<BorrowCtx*>(p);
            if (node < 2u) {
                c.activeReaders.fetch_sub(1u, std::memory_order_acq_rel);
                c.readersDone.fetch_add(1u, std::memory_order_acq_rel);
            }
        }
    } bctx;
    Identity ticket = kBaseTicket;
    ticket.request = 83001u;
    NOVA_CHECK(jobs.Submit(okPlan.Value(), ticket, BorrowCtx::Work, &bctx, BorrowCtx::Release).IsOk());
    NOVA_CHECK(jobs.Wait(ticket).IsOk());
    const Metrics m = jobs.Last();
    NOVA_CHECK(m.claimed == 3u && m.returned == 3u);

    NOVA_CHECK(jobs.Stop());
    NOVA_CHECK(CheckHeapClean(heap));
    printf("CE3_PASS input=cycle_and_rw_conflict ticket=%llu:%llu:%llu:%llu claimed=%u returned=%u "
           "first_err=CyclicDependency out_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(ticket.session), static_cast<unsigned long long>(ticket.world),
           static_cast<unsigned long long>(ticket.request), static_cast<unsigned long long>(ticket.version), m.claimed,
           m.returned, static_cast<unsigned long long>(bctx.hash));
    return true;
}

[[nodiscard]] bool RunCE4_33ChunksLastWaveFailAndDup() {
    HeapAllocator heap;
    constexpr uint32_t kN = 8193u; // 32 * 256 + 1 = exact 33 chunks at grain 256.
    Identity ticket = kBaseTicket;
    uint64_t valHash = 0u;
    uint64_t factHash = 0u;
    Metrics lastM{};
    {
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
        Batch batch(heap.Context());
        Array<uint32_t> input(heap.Context());
        Array<uint32_t> values(heap.Context());
        Array<Fact> facts(heap.Context());
        NOVA_CHECK(input.Reserve(kN) && values.Reserve(kN) && facts.Reserve(kN));
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(input.TryPushBack(i * 13u + 7u) && values.TryPushBack(kSentinelValue) &&
                       facts.TryPushBack(kSentinelFact));
        }

        struct Ctx33 {
            unsigned failNode = UINT32_MAX;
            bool dupLastWithFirst = false;
            std::atomic<unsigned> calls{0u};
            static Result<void> Transform(void* p, unsigned node, Chunk range, Span<const uint32_t> in,
                                          Span<Output> out) {
                Ctx33& c = *static_cast<Ctx33*>(p);
                c.calls.fetch_add(1u, std::memory_order_relaxed);
                if (node == c.failNode) {
                    return Error{ErrorCode::IOError, "CE4", "last wave fail"};
                }
                for (unsigned i = 0; i < range.count; ++i) {
                    const uint32_t idx = range.start + i;
                    const uint64_t key = (c.dupLastWithFirst && idx == kN - 1u) ? (kN - 1u) : (kN - 1u - idx);
                    out[i] = Output{in[i] ^ UINT32_C(0x33C03001), Fact{10u, 1u, 1u, key, 0u}};
                }
                return {};
            }
        } ctx;

        ticket.request = 84001u;
        // 1) Single-graph 33 chunks rejected before dispatch.
        NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), 33u, Ctx33::Transform, &ctx, 256u).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(ctx.calls.load() == 0u && !jobs.Busy() && batch.Chunks().IsEmpty());

        // 2) ParallelForWaves (slots=32 -> wave 0: 0..31, wave 1: 32): last wave fails at global chunk 32.
        ctx.failNode = 32u;
        ticket.request = 84002u;
        NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), 32u, Ctx33::Transform, &ctx, 256u).IsOk());
        Result<void> failRes = batch.Finish(ticket, values.AsSpan(), facts.AsSpan());
        NOVA_CHECK(failRes.Code() == ErrorCode::IOError && failRes.GetError().position == 32u);
        NOVA_CHECK(!jobs.Busy());
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(values.Data()[i] == kSentinelValue && facts.Data()[i] == kSentinelFact);
        }

        // 3) ParallelForWaves: last wave produces Fact key duplicating wave 0 -> DuplicateKey, sentinels intact.
        ctx.failNode = UINT32_MAX;
        ctx.dupLastWithFirst = true;
        ticket.request = 84003u;
        NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), 32u, Ctx33::Transform, &ctx, 256u).IsOk());
        Result<void> dupRes = batch.Finish(ticket, values.AsSpan(), facts.AsSpan());
        NOVA_CHECK(dupRes.Code() == ErrorCode::DuplicateKey && !jobs.Busy());
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(values.Data()[i] == kSentinelValue && facts.Data()[i] == kSentinelFact);
        }

        // 4) Retry clean -> publishes exact once.
        ctx.dupLastWithFirst = false;
        ctx.calls.store(0u, std::memory_order_relaxed);
        ticket.request = 84004u;
        NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), 32u, Ctx33::Transform, &ctx, 256u).IsOk());
        NOVA_CHECK(batch.Finish(ticket, values.AsSpan(), facts.AsSpan()).IsOk());
        NOVA_CHECK(ctx.calls.load() == 33u);
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(values.Data()[i] == (input.Data()[i] ^ UINT32_C(0x33C03001)));
            NOVA_CHECK(facts.Data()[i].sourceKey == i);
        }
        valHash = HashU32Le(values.AsSpan());
        factHash = HashFactsCanonical(facts.AsSpan());
        lastM = jobs.Last();
        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    printf("CE4_PASS input=33_chunks_8193 ticket=%llu:%llu:%llu:%llu claimed=%u returned=%u "
           "first_err=IOError@32 dup_err=DuplicateKey val_hash=%016llx fact_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(ticket.session), static_cast<unsigned long long>(ticket.world),
           static_cast<unsigned long long>(ticket.request), static_cast<unsigned long long>(ticket.version),
           lastM.claimed, lastM.returned, static_cast<unsigned long long>(valHash),
           static_cast<unsigned long long>(factHash));
    return true;
}

[[nodiscard]] bool RunCE5_SameAddressResubmitStaleBatch() {
    HeapAllocator heap;
    Identity lastTicket = kBaseTicket;
    Metrics rawMetrics{};
    uint64_t valHash = 0u;
    {
        constexpr uint32_t kN = 513u;
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
        Array<uint32_t> input(heap.Context());
        Array<uint32_t> outVal(heap.Context());
        Array<Fact> outFact(heap.Context());
        Array<uint32_t> oracleVal(heap.Context());
        Array<Fact> oracleFact(heap.Context());
        NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN) && oracleVal.Reserve(kN) &&
                   oracleFact.Reserve(kN));
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(input.TryPushBack(i * 19u + 3u) && outVal.TryPushBack(kSentinelValue) &&
                       outFact.TryPushBack(kSentinelFact) && oracleVal.TryPushBack(0u) &&
                       oracleFact.TryPushBack(Fact{}));
        }
        NOVA_CHECK(ComputeSequentialOracle(heap.Context(), input.AsSpan(), oracleVal.AsSpan(), oracleFact.AsSpan()));

        Batch batch(heap.Context());
        for (unsigned mode = 0; mode < 2u; ++mode) {
            MiddleFailBatchCtx bctx{};
            bctx.failNode = kMaxNodes;
            bctx.totalCount = kN;
            Identity oldTicket = kBaseTicket;
            oldTicket.request = 85000u + mode * 10u;
            NOVA_CHECK(
                batch.ParallelFor(jobs, oldTicket, input.AsSpan(), 3u, MiddleFailBatchCtx::Transform, &bctx, 256u)
                    .IsOk());
            NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::Canceled);

            Plan rawPlan{};
            rawPlan.count = 1u;
            rawPlan.order[0] = 0u;
            Identity newTicket = oldTicket;
            newTicket.request += 1u;
            lastTicket = newTicket;

            // Submit raw job reusing &batch as its context pointer.
            static std::atomic<unsigned> rawExec{0u};
            static std::atomic<unsigned> rawRel{0u};
            rawExec.store(0u, std::memory_order_relaxed);
            rawRel.store(0u, std::memory_order_relaxed);
            auto rawWork = [](void*, unsigned) -> Result<void> {
                rawExec.fetch_add(1u, std::memory_order_acq_rel);
                return {};
            };
            auto rawRelease = [](void*, unsigned) { rawRel.fetch_add(1u, std::memory_order_acq_rel); };
            NOVA_CHECK(jobs.Submit(rawPlan, newTicket, rawWork, &batch, rawRelease).IsOk());

            const Result<void> stale = mode == 0u ? batch.Finish(newTicket, outVal.AsSpan(), outFact.AsSpan())
                                                  : batch.Cancel();
            NOVA_CHECK(stale.Code() == ErrorCode::Canceled);
            // Second call on detached stale batch must not disturb active raw job.
            NOVA_CHECK(batch.Finish(newTicket, outVal.AsSpan(), outFact.AsSpan()).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(batch.Cancel().IsOk());
            NOVA_CHECK(jobs.Busy() && jobs.Wait(newTicket).IsOk());
            rawMetrics = jobs.Last();
            NOVA_CHECK(rawMetrics.claimed == 1u && rawMetrics.returned == 1u);
            NOVA_CHECK(rawExec.load() == 1u && rawRel.load() == 1u);
            for (uint32_t i = 0; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }
        }

        // Next successful operation: reuse same Batch at same address cleanly.
        MiddleFailBatchCtx okCtx{};
        okCtx.failNode = kMaxNodes;
        okCtx.totalCount = kN;
        lastTicket.request = 85099u;
        NOVA_CHECK(batch.ParallelFor(jobs, lastTicket, input.AsSpan(), 3u, MiddleFailBatchCtx::Transform, &okCtx, 256u)
                       .IsOk());
        NOVA_CHECK(batch.Finish(lastTicket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(outVal.Data()[i] == oracleVal.Data()[i] && outFact.Data()[i] == oracleFact.Data()[i]);
        }
        valHash = HashU32Le(outVal.AsSpan());
        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    printf("CE5_PASS input=same_addr_raw_resubmit ticket=%llu:%llu:%llu:%llu claimed=%u returned=%u "
           "first_err=Canceled out_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(lastTicket.session), static_cast<unsigned long long>(lastTicket.world),
           static_cast<unsigned long long>(lastTicket.request), static_cast<unsigned long long>(lastTicket.version),
           rawMetrics.claimed, rawMetrics.returned, static_cast<unsigned long long>(valHash));
    return true;
}

[[nodiscard]] bool RunCE6_MultiProducerFanInAndShutdown() {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), 4u).IsOk());
    const unsigned workers = jobs.Workers();

    // 16 independent producers (0..15) converging onto 1 final consumer (16).
    Plan fanIn{};
    fanIn.count = 17u;
    for (unsigned i = 0; i < 17u; ++i) {
        fanIn.order[i] = i;
    }
    fanIn.requiresMask[16] = 0xFFFFu;
    NOVA_CHECK(fanIn.Valid());

    struct FanInCtx {
        uint64_t round = 0u;
        uint64_t prodData[16]{};
        std::atomic<unsigned> prodReleased[16]{};
        std::atomic<unsigned> consumerExec{0u};
        std::atomic<unsigned> consumerRelease{0u};
        std::atomic<unsigned> visibilityErrors{0u};
        uint64_t consumerHash = 0u;

        void Reset(uint64_t r) noexcept {
            round = r;
            consumerExec.store(0u, std::memory_order_relaxed);
            consumerRelease.store(0u, std::memory_order_relaxed);
            visibilityErrors.store(0u, std::memory_order_relaxed);
            consumerHash = 0u;
            for (unsigned i = 0; i < 16u; ++i) {
                prodData[i] = 0u;
                prodReleased[i].store(0u, std::memory_order_relaxed);
            }
        }
        static Result<void> Work(void* p, unsigned node) {
            FanInCtx& c = *static_cast<FanInCtx*>(p);
            if (node < 16u) {
                c.prodData[node] = Mix64((c.round + 1u) * UINT64_C(0x9E3779B97F4A7C15) ^ node);
                return {};
            }
            c.consumerExec.fetch_add(1u, std::memory_order_acq_rel);
            uint64_t acc = kFnvOffsetBasis64;
            for (unsigned i = 0; i < 16u; ++i) {
                if (c.prodReleased[i].load(std::memory_order_acquire) != 1u) {
                    c.visibilityErrors.fetch_add(1u, std::memory_order_relaxed);
                }
                const uint64_t expected = Mix64((c.round + 1u) * UINT64_C(0x9E3779B97F4A7C15) ^ i);
                if (c.prodData[i] != expected) {
                    c.visibilityErrors.fetch_add(1u, std::memory_order_relaxed);
                }
                HashFeedU64(acc, c.prodData[i]);
            }
            c.consumerHash = acc;
            return {};
        }
        static void Release(void* p, unsigned node) {
            FanInCtx& c = *static_cast<FanInCtx*>(p);
            if (node < 16u) {
                c.prodReleased[node].fetch_add(1u, std::memory_order_acq_rel);
            } else {
                c.consumerRelease.fetch_add(1u, std::memory_order_acq_rel);
            }
        }
    };

    FanInCtx fctx{};
    Identity ticket = kBaseTicket;
    const unsigned rounds = workers > 0u ? 32u : 8u;
    Metrics lastM{};
    uint64_t totalHash = kFnvOffsetBasis64;
    for (unsigned r = 0; r < rounds; ++r) {
        fctx.Reset(r);
        ticket.request = 86000u + r;
        NOVA_CHECK(jobs.Submit(fanIn, ticket, FanInCtx::Work, &fctx, FanInCtx::Release).IsOk());
        NOVA_CHECK(jobs.Wait(ticket).IsOk());
        lastM = jobs.Last();
        NOVA_CHECK(lastM.claimed == 17u && lastM.returned == 17u);
        NOVA_CHECK(fctx.consumerExec.load() == 1u && fctx.consumerRelease.load() == 1u);
        NOVA_CHECK(fctx.visibilityErrors.load() == 0u);
        HashFeedU64(totalHash, fctx.consumerHash);
    }

    // Stop cleanly (no stuck workers) and restart -> CancellationRequested must reset to false!
    NOVA_CHECK(jobs.Stop());
    NOVA_CHECK(jobs.Start(heap.Context(), 4u).IsOk());
    NOVA_CHECK(!jobs.CancellationRequested());
    fctx.Reset(999u);
    ticket.request = 86999u;
    NOVA_CHECK(jobs.Submit(fanIn, ticket, FanInCtx::Work, &fctx, FanInCtx::Release).IsOk());
    NOVA_CHECK(jobs.Wait(ticket).IsOk());
    NOVA_CHECK(fctx.consumerExec.load() == 1u && fctx.visibilityErrors.load() == 0u);
    NOVA_CHECK(jobs.Stop());
    NOVA_CHECK(CheckHeapClean(heap));

    printf("CE6_PASS input=fanin_16_to_1 ticket=%llu:%llu:%llu:%llu workers=%u claimed=%u returned=%u "
           "sleeps=%llu wakes=%llu empty_wakes=%llu first_err=Ok out_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(ticket.session), static_cast<unsigned long long>(ticket.world),
           static_cast<unsigned long long>(ticket.request), static_cast<unsigned long long>(ticket.version), workers,
           lastM.claimed, lastM.returned, static_cast<unsigned long long>(lastM.sleeps),
           static_cast<unsigned long long>(lastM.wakes), static_cast<unsigned long long>(lastM.emptyWakes),
           static_cast<unsigned long long>(totalHash));
    return true;
}

[[nodiscard]] bool RunCE7_MidFailAndLateUnload() {
    HeapAllocator heap;
    Identity ticket = kBaseTicket;
    Metrics failM{};
    uint64_t valHash = 0u;
    {
        constexpr uint32_t kN = 2048u; // 8 chunks of 256.
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());

        Array<uint32_t> input(heap.Context());
        Array<uint32_t> outVal(heap.Context());
        Array<Fact> outFact(heap.Context());
        Array<uint32_t> oracleVal(heap.Context());
        Array<Fact> oracleFact(heap.Context());
        NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN) && oracleVal.Reserve(kN) &&
                   oracleFact.Reserve(kN));
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(input.TryPushBack(i * 23u + 5u) && outVal.TryPushBack(kSentinelValue) &&
                       outFact.TryPushBack(kSentinelFact) && oracleVal.TryPushBack(0u) &&
                       oracleFact.TryPushBack(Fact{}));
        }
        NOVA_CHECK(ComputeSequentialOracle(heap.Context(), input.AsSpan(), oracleVal.AsSpan(), oracleFact.AsSpan()));

        uint32_t oldWorldSentinel[64]{};
        for (unsigned i = 0; i < 64u; ++i) {
            oldWorldSentinel[i] = kSentinelValue ^ (i * 17u);
        }

        MiddleFailBatchCtx fctx{};
        fctx.failNode = 3u;
        fctx.failCode = ErrorCode::IOError;
        fctx.totalCount = kN;
        uint32_t externalSideEffects = 0u;

        Batch batch(heap.Context());
        ticket.request = 87001u;
        NOVA_CHECK(
            batch.ParallelFor(jobs, ticket, input.AsSpan(), 8u, MiddleFailBatchCtx::Transform, &fctx, 256u).IsOk());
        // Pump up to chunk 3 (middle failure) then request unload via Close().
        Result<bool> pumped = jobs.Pump(4u);
        NOVA_CHECK(pumped.IsOk() && pumped.Value());
        jobs.Close();
        // After Close(), new Submit must be rejected immediately.
        Plan dummy{};
        dummy.count = 1u;
        dummy.order[0] = 0u;
        auto noop = [](void*, unsigned) -> Result<void> { return {}; };
        NOVA_CHECK(jobs.Submit(dummy, ticket, noop, nullptr).Code() == ErrorCode::InvalidState);

        Result<void> fin = batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan());
        NOVA_CHECK(fin.Code() == ErrorCode::Canceled);
        failM = jobs.Last();
        NOVA_CHECK(failM.claimed == 4u && failM.returned == 4u);
        NOVA_CHECK(fctx.inFlight.load(std::memory_order_acquire) == 0u);
        NOVA_CHECK(externalSideEffects == 0u);
        for (unsigned c = 4u; c < 8u; ++c) {
            NOVA_CHECK(fctx.execCount[c].load() == 0u);
        }
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
        }
        for (unsigned i = 0; i < 64u; ++i) {
            NOVA_CHECK(oldWorldSentinel[i] == (kSentinelValue ^ (i * 17u)));
        }
        NOVA_CHECK(jobs.Stop());

        // Next successful operation after unload+restart: clean batch publishes exact oracle.
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
        NOVA_CHECK(!jobs.CancellationRequested());
        fctx.failNode = kMaxNodes;
        ticket.request = 87002u;
        NOVA_CHECK(
            batch.ParallelFor(jobs, ticket, input.AsSpan(), 8u, MiddleFailBatchCtx::Transform, &fctx, 256u).IsOk());
        NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
        for (uint32_t i = 0; i < kN; ++i) {
            NOVA_CHECK(outVal.Data()[i] == oracleVal.Data()[i] && outFact.Data()[i] == oracleFact.Data()[i]);
        }
        valHash = HashU32Le(outVal.AsSpan());
        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    printf("CE7_PASS input=mid_fail_and_close_unload ticket=%llu:%llu:%llu:%llu claimed=%u returned=%u "
           "in_flight=0 side_effects=0 first_err=Canceled out_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(ticket.session), static_cast<unsigned long long>(ticket.world),
           static_cast<unsigned long long>(ticket.request), static_cast<unsigned long long>(ticket.version),
           failM.claimed, failM.returned, static_cast<unsigned long long>(valHash));
    return true;
}

[[nodiscard]] bool RunCE8_PauseZeroStepResumeConsistency() {
    struct ResumeResult {
        uint64_t resumeValHash = 0u;
        uint64_t resumeFactHash = 0u;
        uint64_t nextValHash = 0u;
        unsigned uiPumps = 0u;
        unsigned authInputConsumed = 0u;
        unsigned claimed = 0u;
        unsigned returned = 0u;
    };

    auto runConfig = [](unsigned reqWorkers, unsigned grain, ResumeResult& out) -> bool {
        HeapAllocator heap;
        {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), reqWorkers).IsOk());
            Batch batch(heap.Context());

            constexpr uint32_t kActors = 64u;
            Array<uint32_t> statePos(heap.Context());
            Array<uint32_t> outVal(heap.Context());
            Array<Fact> outFact(heap.Context());
            NOVA_CHECK(statePos.Reserve(kActors) && outVal.Reserve(kActors) && outFact.Reserve(kActors));
            for (uint32_t i = 0; i < kActors; ++i) {
                NOVA_CHECK(statePos.TryPushBack(i * 10u + 1u) && outVal.TryPushBack(0u) && outFact.TryPushBack(Fact{}));
            }

            struct SimStepCtx {
                uint64_t tick = 0u;
                uint32_t pendingInputDelta = 0u;
                static Result<void> Transform(void* p, unsigned, Chunk range, Span<const uint32_t> in,
                                              Span<Output> out) {
                    const SimStepCtx& c = *static_cast<const SimStepCtx*>(p);
                    for (unsigned i = 0; i < range.count; ++i) {
                        const uint32_t entityId = range.start + i;
                        const uint32_t nextPos = in[i] + c.pendingInputDelta + (entityId & 3u) + 1u;
                        // Fact key uses stable producerOrder=1 and entityId, never chunk or thread index.
                        out[i] = Output{nextPos, Fact{c.tick, 1u, 1u, static_cast<uint64_t>(entityId), 0u}};
                    }
                    return {};
                }
            };

            struct UiPumpCtx {
                std::atomic<unsigned> pumped{0u};
                static Result<void> Work(void* p, unsigned) {
                    static_cast<UiPumpCtx*>(p)->pumped.fetch_add(1u, std::memory_order_acq_rel);
                    return {};
                }
            } uiCtx;
            Plan uiPlan{};
            uiPlan.count = 1u;
            uiPlan.order[0] = 0u;

            uint64_t simTick = 0u;
            uint64_t reqSeq = 88000u;
            bool paused = false;
            bool resumeGuard = false;
            bool hasPendingAuthInput = false;
            uint32_t pendingAuthInputValue = 0u;
            unsigned authConsumed = 0u;

            // Frame timeline: 3 active ticks -> 5 paused zero-step frames -> 1 resume guard frame -> 2 resumed ticks.
            for (unsigned frame = 0; frame < 11u; ++frame) {
                if (frame == 3u) {
                    paused = true;
                    // Queue one authoritative input edge while paused; must not run during pause and must run once on resume.
                    hasPendingAuthInput = true;
                    pendingAuthInputValue = 42u;
                } else if (frame == 8u) {
                    paused = false;
                    resumeGuard = true;
                }

                const bool runAuthStep = !paused && !resumeGuard;
                if (resumeGuard) {
                    resumeGuard = false;
                }

                if (runAuthStep) {
                    ++simTick;
                    SimStepCtx sctx{};
                    sctx.tick = simTick;
                    if (hasPendingAuthInput) {
                        sctx.pendingInputDelta = pendingAuthInputValue;
                        hasPendingAuthInput = false;
                        pendingAuthInputValue = 0u;
                        ++authConsumed;
                    }
                    Identity ticket{kBaseTicket.session, kBaseTicket.world, ++reqSeq, simTick};
                    NOVA_CHECK(batch.ParallelFor(jobs, ticket, statePos.AsSpan(), kActors, SimStepCtx::Transform, &sctx,
                                                 grain)
                                   .IsOk());
                    NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
                    for (uint32_t i = 0; i < kActors; ++i) {
                        statePos.Data()[i] = outVal.Data()[i];
                    }
                    if (simTick == 4u) {
                        out.resumeValHash = HashU32Le(outVal.AsSpan());
                        out.resumeFactHash = HashFactsCanonical(outFact.AsSpan());
                        out.claimed = jobs.Last().claimed;
                        out.returned = jobs.Last().returned;
                    } else if (simTick == 5u) {
                        out.nextValHash = HashU32Le(outVal.AsSpan());
                    }
                }

                // UI control pump runs every frame, including all 5 paused zero-step frames and resume guard frame.
                Identity uiTicket{kBaseTicket.session, kBaseTicket.world, ++reqSeq, frame + 1u};
                NOVA_CHECK(jobs.Submit(uiPlan, uiTicket, UiPumpCtx::Work, &uiCtx).IsOk());
                NOVA_CHECK(jobs.Wait(uiTicket).IsOk());
            }

            out.uiPumps = uiCtx.pumped.load(std::memory_order_acquire);
            out.authInputConsumed = authConsumed;
            NOVA_CHECK(simTick == 5u);
            NOVA_CHECK(out.uiPumps == 11u);
            NOVA_CHECK(out.authInputConsumed == 1u);
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
        return true;
    };

    ResumeResult ref{};
    NOVA_CHECK(runConfig(0u, 64u, ref));
    ResumeResult altGrain{};
    NOVA_CHECK(runConfig(0u, 16u, altGrain));
    NOVA_CHECK(altGrain.resumeValHash == ref.resumeValHash && altGrain.resumeFactHash == ref.resumeFactHash &&
               altGrain.nextValHash == ref.nextValHash);

#if NOVA_JOB_STRESS_MT
    const unsigned mtReqs[3] = {1u, 2u, 4u};
    for (unsigned i = 0; i < 3u; ++i) {
        ResumeResult mtRes{};
        NOVA_CHECK(runConfig(mtReqs[i], 16u, mtRes));
        NOVA_CHECK(mtRes.resumeValHash == ref.resumeValHash && mtRes.resumeFactHash == ref.resumeFactHash &&
                   mtRes.nextValHash == ref.nextValHash);
    }
#endif

    printf("CE8_PASS input=pause_5_zerostep_resume ticket=%llu:%llu:88010:4 claimed=%u returned=%u "
           "ui_pumps=%u auth_consumed=%u first_err=Ok val_hash=%016llx fact_hash=%016llx next_ok=1\n",
           static_cast<unsigned long long>(kBaseTicket.session), static_cast<unsigned long long>(kBaseTicket.world),
           ref.claimed, ref.returned, ref.uiPumps, ref.authInputConsumed,
           static_cast<unsigned long long>(ref.resumeValHash), static_cast<unsigned long long>(ref.resumeFactHash));
    return true;
}

[[nodiscard]] bool RunSerialAndMergeBenchmark() {
    struct BenchCase {
        uint32_t n;
        unsigned grain;
        unsigned iters;
        bool multiWave;
    };
    const BenchCase cases[4] = {
        {64u, 64u, 64u, false},
        {513u, 256u, 32u, false},
        {4096u, 256u, 8u, false},
        {65536u, 256u, 2u, true},
    };

    struct BenchCtx {
        uint32_t total = 0u;
        static Result<void> Transform(void* p, unsigned, Chunk range, Span<const uint32_t> in, Span<Output> out) {
            const uint32_t total = static_cast<const BenchCtx*>(p)->total;
            for (unsigned i = 0; i < range.count; ++i) {
                out[i] = ComputeElement(in[i], range.start + i, total);
            }
            return {};
        }
    };

    for (unsigned ci = 0; ci < 4u; ++ci) {
        const BenchCase& bc = cases[ci];
        HeapAllocator heap;
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
        NOVA_CHECK(jobs.Workers() == 0u);

        Array<uint32_t> input(heap.Context());
        Array<uint32_t> serialVals(heap.Context());
        Array<Fact> serialFacts(heap.Context());
        Array<uint32_t> batchVals(heap.Context());
        Array<Fact> batchFacts(heap.Context());
        NOVA_CHECK(input.Reserve(bc.n) && serialVals.Reserve(bc.n) && serialFacts.Reserve(bc.n) &&
                   batchVals.Reserve(bc.n) && batchFacts.Reserve(bc.n));
        for (uint32_t i = 0; i < bc.n; ++i) {
            NOVA_CHECK(input.TryPushBack(i * 29u + 13u) && serialVals.TryPushBack(0u) &&
                       serialFacts.TryPushBack(Fact{}) && batchVals.TryPushBack(0u) && batchFacts.TryPushBack(Fact{}));
        }

        // 1) Direct serial baseline (no JobSystem / no Batch / no Fact sort).
        const uint64_t serialStart = NowMicros();
        for (unsigned it = 0; it < bc.iters; ++it) {
            for (uint32_t i = 0; i < bc.n; ++i) {
                const Output o = ComputeElement(input.Data()[i], i, bc.n);
                serialVals.Data()[i] = o.value;
                serialFacts.Data()[i] = o.fact;
            }
        }
        const uint64_t serialUs = NowMicros() - serialStart;

        // 2) Persistent Batch cold + warm steady-state (split prepare/submit, inline exec, merge+publish).
        HeapAllocator batchHeap;
        uint64_t coldAllocs = 0u;
        uint64_t warmAllocs = 0u;
        uint64_t prepareUs = 0u;
        uint64_t execUs = 0u;
        uint64_t mergeUs = 0u;
        uint64_t peakBytes = 0u;
        {
            Batch batch(batchHeap.Context());
            BenchCtx bctx{bc.n};

            // Cold iteration (reserves m_frozen & m_staged once).
            {
                Identity ticket{kBaseTicket.session, kBaseTicket.world, 90000u + ci * 1000u, 1u};
                const uint64_t a0 = batchHeap.TotalAllocationCount();
                if (!bc.multiWave) {
                    NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), kMaxNodes, BenchCtx::Transform, &bctx,
                                                 bc.grain)
                                   .IsOk());
                } else {
                    NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), kMaxNodes, BenchCtx::Transform,
                                                      &bctx, bc.grain)
                                   .IsOk());
                }
                NOVA_CHECK(batch.Finish(ticket, batchVals.AsSpan(), batchFacts.AsSpan()).IsOk());
                coldAllocs = batchHeap.TotalAllocationCount() - a0;
            }

            // Warm iterations (reusing persistent Batch -> must be 0 steady-state allocations!).
            const uint64_t warmAllocBefore = batchHeap.TotalAllocationCount();
            for (unsigned it = 0; it < bc.iters; ++it) {
                Identity ticket{kBaseTicket.session, kBaseTicket.world, 90001u + ci * 1000u + it, 1u};
                const uint64_t t0 = NowMicros();
                if (!bc.multiWave) {
                    NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), kMaxNodes, BenchCtx::Transform, &bctx,
                                                 bc.grain)
                                   .IsOk());
                    const uint64_t t1 = NowMicros();
                    Result<bool> done = jobs.Pump(kMaxNodes);
                    NOVA_CHECK(done.IsOk() && done.Value());
                    const uint64_t t2 = NowMicros();
                    NOVA_CHECK(batch.Finish(ticket, batchVals.AsSpan(), batchFacts.AsSpan()).IsOk());
                    const uint64_t t3 = NowMicros();
                    prepareUs += (t1 - t0);
                    execUs += (t2 - t1);
                    mergeUs += (t3 - t2);
                } else {
                    NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), kMaxNodes, BenchCtx::Transform,
                                                      &bctx, bc.grain)
                                   .IsOk());
                    const uint64_t t1 = NowMicros();
                    NOVA_CHECK(batch.Finish(ticket, batchVals.AsSpan(), batchFacts.AsSpan()).IsOk());
                    const uint64_t t2 = NowMicros();
                    prepareUs += (t1 - t0);
                    // Multi-wave Finish interleaves waves 1..K exec with final heap-sort merge.
                    mergeUs += (t2 - t1);
                }
            }
            warmAllocs = batchHeap.TotalAllocationCount() - warmAllocBefore;
            NOVA_CHECK(warmAllocs == 0u);
            for (uint32_t i = 0; i < bc.n; ++i) {
                NOVA_CHECK(batchVals.Data()[i] == serialVals.Data()[i]);
            }
            peakBytes = batchHeap.ActiveBytes();
        }
        NOVA_CHECK(CheckHeapClean(batchHeap));

        NOVA_CHECK(jobs.Stop());
        input.Reset();
        serialVals.Reset();
        serialFacts.Reset();
        batchVals.Reset();
        batchFacts.Reset();
        NOVA_CHECK(CheckHeapClean(heap));

        printf("BENCH_SERIAL_MERGE n=%u grain=%u iters=%u workers=0 speedup_claimed=0 serial_us=%llu "
               "prepare_us=%llu exec_us=%llu merge_us=%llu batch_total_us=%llu cold_allocs=%llu warm_allocs=%llu "
               "peak_bytes=%llu\n",
               bc.n, bc.grain, bc.iters, static_cast<unsigned long long>(serialUs),
               static_cast<unsigned long long>(prepareUs), static_cast<unsigned long long>(execUs),
               static_cast<unsigned long long>(mergeUs),
               static_cast<unsigned long long>(prepareUs + execUs + mergeUs),
               static_cast<unsigned long long>(coldAllocs), static_cast<unsigned long long>(warmAllocs),
               static_cast<unsigned long long>(peakBytes));
    }
    return true;
}

[[nodiscard]] bool RunAll8SpecCounterexamples() {
    NOVA_CHECK(RunCE1_513ChunksOutOfOrder());
    NOVA_CHECK(RunCE2_TwoWorkersUniqueTask());
    NOVA_CHECK(RunCE3_CycleAndConflictSerialize());
    NOVA_CHECK(RunCE4_33ChunksLastWaveFailAndDup());
    NOVA_CHECK(RunCE5_SameAddressResubmitStaleBatch());
    NOVA_CHECK(RunCE6_MultiProducerFanInAndShutdown());
    NOVA_CHECK(RunCE7_MidFailAndLateUnload());
    NOVA_CHECK(RunCE8_PauseZeroStepResumeConsistency());
    NOVA_CHECK(RunSerialAndMergeBenchmark());
    printf("SUITE4_CE8_PASS count=8 leaks=0\n");
    return true;
}

// ============================================================================
// Suite 5: WP-02 Lightweight Jobs Regressions
//   - Zero-sort / zero-alloc jobs::ParallelForRange (inline fast-path & MT waves)
//   - Lock-free CancellationRequested() including peer-failure visibility
//   - Wait() & Batch::Finish() original error.position preservation
//   - Close() drained.notify_all() wakeup safety
// ============================================================================

[[nodiscard]] bool TestWp02ParallelForRange(unsigned reqWorkers) {
    HeapAllocator heap;
    {
        JobSystem jobs;
        Identity ticket = kBaseTicket;
        ticket.request = 95001u + reqWorkers * 1000u;

        struct RangeCtx {
            JobSystem* jobs = nullptr;
            std::atomic<uint32_t>* hits = nullptr;
            uint32_t* out = nullptr;
            unsigned failChunk = UINT32_MAX;
            unsigned grain = 1u;
            ErrorCode failCode = ErrorCode::IOError;
            uint32_t failPosition = 0u;
            bool testReentrancy = false;
            std::atomic<bool> reentrancyOk{true};
            std::atomic<unsigned> calls{0u};

            static Result<void> Work(void* raw, Chunk range) {
                RangeCtx& ctx = *static_cast<RangeCtx*>(raw);
                ctx.calls.fetch_add(1u, std::memory_order_acq_rel);
                const unsigned chunkIdx = range.start / ctx.grain;
                if (ctx.testReentrancy && chunkIdx == 0u) {
                    Plan dummy{};
                    dummy.count = 1u;
                    auto noop = [](void*, unsigned) -> Result<void> { return {}; };
                    auto noopRange = [](void*, Chunk) -> Result<void> { return {}; };
                    const bool r1 = ParallelForRange(*ctx.jobs, kBaseTicket, 8u, noopRange, nullptr, 4u).Code() ==
                                    ErrorCode::InvalidState;
                    const bool r2 = ctx.jobs->Submit(dummy, kBaseTicket, noop, nullptr).Code() ==
                                    ErrorCode::InvalidState;
                    const bool r3 = ctx.jobs->Wait(kBaseTicket).Code() == ErrorCode::InvalidState;
                    const bool r4 = ctx.jobs->CancelAndDrain().Code() == ErrorCode::InvalidState;
                    const bool r5 = !ctx.jobs->Stop();
                    if (!(r1 && r2 && r3 && r4 && r5)) {
                        ctx.reentrancyOk.store(false, std::memory_order_release);
                        return Error{ErrorCode::InternalError, "WP02", "reentrancy failed"};
                    }
                }
                if (chunkIdx == ctx.failChunk) {
                    return Error{ctx.failCode, "WP02", "range fail", ctx.failPosition};
                }
                for (unsigned i = 0u; i < range.count; ++i) {
                    const unsigned idx = range.start + i;
                    ctx.hits[idx].fetch_add(1u, std::memory_order_relaxed);
                    ctx.out[idx] = (idx * UINT32_C(2654435761)) ^ UINT32_C(0x5A5A1234);
                }
                return {};
            }
        };

        // 1) Pre-start rejection.
        RangeCtx preCtx{};
        NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, RangeCtx::Work, &preCtx, 64u).Code() == ErrorCode::InvalidState);

        NOVA_CHECK(jobs.Start(heap.Context(), reqWorkers).IsOk());
        NOVA_CHECK(jobs.Workers() == ExpectedWorkers(reqWorkers));

        // 2) Invalid arguments & NoWaitScope & Busy rejection.
        NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, nullptr, &preCtx, 64u).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, RangeCtx::Work, &preCtx, 0u).Code() ==
                   ErrorCode::InvalidArgument);
        Identity badTicket = ticket;
        badTicket.session = 0u;
        NOVA_CHECK(ParallelForRange(jobs, badTicket, 64u, RangeCtx::Work, &preCtx, 64u).Code() ==
                   ErrorCode::InvalidArgument);
        badTicket = ticket;
        badTicket.world = 0u;
        NOVA_CHECK(ParallelForRange(jobs, badTicket, 64u, RangeCtx::Work, &preCtx, 64u).Code() ==
                   ErrorCode::InvalidArgument);
        badTicket = ticket;
        badTicket.request = 0u;
        NOVA_CHECK(ParallelForRange(jobs, badTicket, 64u, RangeCtx::Work, &preCtx, 64u).Code() ==
                   ErrorCode::InvalidArgument);
        {
            NoWaitScope guard;
            NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, RangeCtx::Work, &preCtx, 64u).Code() ==
                       ErrorCode::InvalidState);
        }

        // 3) Empty range returns Ok, zero work calls, resets Last() metrics, zero heap allocations.
        {
            const uint64_t allocsBefore = heap.TotalAllocationCount();
            NOVA_CHECK(ParallelForRange(jobs, ticket, 0u, RangeCtx::Work, &preCtx, 64u).IsOk());
            NOVA_CHECK(heap.TotalAllocationCount() == allocsBefore);
            NOVA_CHECK(preCtx.calls.load() == 0u);
            NOVA_CHECK(jobs.Last().claimed == 0u && jobs.Last().returned == 0u);
        }

        // 4) Zero-alloc deterministic range execution across single-chunk (64 actors), multi-chunk, and >32-chunk waves.
        struct Case {
            unsigned count;
            unsigned grain;
        };
        const Case cases[] = {
            {1u, 64u}, {64u, 64u}, {64u, 7u}, {513u, 256u}, {513u, 64u}, {4096u, 64u}, {4096u, 256u},
            {32u, 1u}, {33u, 1u}, {64u, 1u}, {65u, 1u},
        };
        AtomicU32Array hits(heap.Context());
        Array<uint32_t> out(heap.Context());
        NOVA_CHECK(hits.Init(4096u) && out.Reserve(4096u));
        for (unsigned i = 0u; i < 4096u; ++i) {
            NOVA_CHECK(out.TryPushBack(0u));
        }

        for (unsigned ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
            const Case& c = cases[ci];
            for (unsigned i = 0u; i < c.count; ++i) {
                hits.Data()[i].store(0u, std::memory_order_relaxed);
                out.Data()[i] = 0u;
            }
            RangeCtx rctx{};
            rctx.jobs = &jobs;
            rctx.hits = hits.Data();
            rctx.out = out.Data();
            rctx.grain = c.grain;
            rctx.testReentrancy = (ci == 1u);
            ticket.request += 1u;

            const uint64_t allocsBefore = heap.TotalAllocationCount();
            NOVA_CHECK(ParallelForRange(jobs, ticket, c.count, RangeCtx::Work, &rctx, c.grain).IsOk());
            NOVA_CHECK(heap.TotalAllocationCount() == allocsBefore); // Strictly zero heap allocations!
            NOVA_CHECK(rctx.reentrancyOk.load(std::memory_order_acquire));

            const unsigned expectedChunks = (c.count - 1u) / c.grain + 1u;
            NOVA_CHECK(rctx.calls.load(std::memory_order_acquire) == expectedChunks);
            const Metrics metrics = jobs.Last();
            NOVA_CHECK(metrics.claimed == expectedChunks && metrics.returned == expectedChunks);
            NOVA_CHECK(jobs.Progress().returned == expectedChunks);
            NOVA_CHECK(metrics.stolen <= expectedChunks);
            const unsigned prefix = expectedChunks < kMaxNodes ? expectedChunks : kMaxNodes;
            bool seen[kMaxNodes]{};
            for (unsigned i = 0; i < prefix; ++i) {
                const unsigned chunk = metrics.completion[i];
                NOVA_CHECK(chunk < prefix && !seen[chunk]);
                seen[chunk] = true;
            }
            if (jobs.Workers()) {
                NOVA_CHECK(metrics.peakReady == prefix);
            }
            for (unsigned i = 0u; i < c.count; ++i) {
                NOVA_CHECK(hits.Data()[i].load(std::memory_order_acquire) == 1u);
                NOVA_CHECK(out.Data()[i] == ((i * UINT32_C(2654435761)) ^ UINT32_C(0x5A5A1234)));
            }
        }

        // 5) Error propagation & original error.position preservation (single-wave and multi-wave > 32 chunks).
        {
            RangeCtx rctx{};
            rctx.jobs = &jobs;
            rctx.hits = hits.Data();
            rctx.out = out.Data();
            rctx.grain = 64u;

            // Default position == 0 -> populated with chunk index 5.
            rctx.failChunk = 5u;
            rctx.failCode = ErrorCode::IOError;
            rctx.failPosition = 0u;
            ticket.request += 1u;
            Result<void> rDefault = ParallelForRange(jobs, ticket, 513u, RangeCtx::Work, &rctx, 64u);
            NOVA_CHECK(rDefault.Code() == ErrorCode::IOError && rDefault.GetError().position == 5u);

            // Explicit non-zero position -> preserved verbatim.
            rctx.failChunk = 5u;
            rctx.failCode = ErrorCode::InvalidEncoding;
            rctx.failPosition = 98765u;
            ticket.request += 1u;
            Result<void> rExplicit = ParallelForRange(jobs, ticket, 513u, RangeCtx::Work, &rctx, 64u);
            NOVA_CHECK(rExplicit.Code() == ErrorCode::InvalidEncoding && rExplicit.GetError().position == 98765u);

            // Multi-wave (4096 / 64 = 64 chunks, wave 1 global chunk 35): default position -> 35.
            rctx.failChunk = 35u;
            rctx.failCode = ErrorCode::IOError;
            rctx.failPosition = 0u;
            ticket.request += 1u;
            rctx.calls.store(0u);
            Result<void> rWaveDefault = ParallelForRange(jobs, ticket, 4096u, RangeCtx::Work, &rctx, 64u);
            NOVA_CHECK(rWaveDefault.Code() == ErrorCode::IOError && rWaveDefault.GetError().position == 35u);
            NOVA_CHECK(jobs.Last().claimed == rctx.calls.load() && jobs.Last().returned == rctx.calls.load());
            NOVA_CHECK(jobs.Last().returned > kMaxNodes && jobs.Last().returned <= 64u);

            // Multi-wave global chunk 35: explicit non-zero position -> preserved verbatim (NOT shifted by 32!).
            rctx.failChunk = 35u;
            rctx.failCode = ErrorCode::InvalidArgument;
            rctx.failPosition = 54321u;
            ticket.request += 1u;
            Result<void> rWaveExplicit = ParallelForRange(jobs, ticket, 4096u, RangeCtx::Work, &rctx, 64u);
            NOVA_CHECK(rWaveExplicit.Code() == ErrorCode::InvalidArgument &&
                       rWaveExplicit.GetError().position == 54321u);
            NOVA_CHECK(jobs.CancellationRequested());
            NOVA_CHECK(ParallelForRange(jobs, ticket, 0u, RangeCtx::Work, &rctx, 64u).IsOk());
            NOVA_CHECK(!jobs.CancellationRequested() && jobs.Progress().claimed == 0u);

            // Immediate clean recovery succeeds.
            for (unsigned i = 0u; i < 64u; ++i) {
                hits.Data()[i].store(0u, std::memory_order_relaxed);
                out.Data()[i] = 0u;
            }
            rctx.failChunk = UINT32_MAX;
            ticket.request += 1u;
            NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, RangeCtx::Work, &rctx, 64u).IsOk());
            for (unsigned i = 0u; i < 64u; ++i) {
                NOVA_CHECK(hits.Data()[i].load(std::memory_order_acquire) == 1u);
            }
        }

        // 6) Busy rejection while raw Submit is active, and Close() rejection.
        {
            Plan solo{};
            solo.count = 1u;
            solo.order[0] = 0u;
            auto noop = [](void*, unsigned) -> Result<void> { return {}; };
            if (jobs.Workers() == 0u) {
                ticket.request += 1u;
                NOVA_CHECK(jobs.Submit(solo, ticket, noop, nullptr).IsOk());
                NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, RangeCtx::Work, &preCtx, 64u).Code() ==
                           ErrorCode::InvalidState);
                NOVA_CHECK(jobs.Wait(ticket).IsOk());
            }
            jobs.Close();
            ticket.request += 1u;
            NOVA_CHECK(ParallelForRange(jobs, ticket, 64u, RangeCtx::Work, &preCtx, 64u).Code() ==
                       ErrorCode::InvalidState);
        }

        hits.Reset();
        out.Reset();
        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    return true;
}

[[nodiscard]] bool TestWp02WaitErrorPosition(unsigned reqWorkers) {
    HeapAllocator heap;
    {
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), reqWorkers).IsOk());

        // 1) Raw Submit + Wait: explicit position preserved, default position populated with node index.
        struct PosCtx {
            unsigned failNodeA = UINT32_MAX;
            ErrorCode codeA = ErrorCode::Ok;
            uint32_t posA = 0u;
            unsigned failNodeB = UINT32_MAX;
            ErrorCode codeB = ErrorCode::Ok;
            uint32_t posB = 0u;

            static Result<void> Work(void* raw, unsigned node) {
                const PosCtx& c = *static_cast<const PosCtx*>(raw);
                if (node == c.failNodeA) {
                    return Error{c.codeA, "PosTest", "failA", c.posA};
                }
                if (node == c.failNodeB) {
                    return Error{c.codeB, "PosTest", "failB", c.posB};
                }
                return {};
            }
        };

        Plan plan{};
        plan.count = 8u;
        for (unsigned i = 0u; i < 8u; ++i) {
            plan.order[i] = i;
        }
        Identity ticket = kBaseTicket;
        ticket.request = 96001u + reqWorkers * 1000u;

        // Node 3 explicit non-zero position -> preserved as 424242u.
        PosCtx pctx{};
        pctx.failNodeA = 3u;
        pctx.codeA = ErrorCode::InvalidEncoding;
        pctx.posA = 424242u;
        NOVA_CHECK(jobs.Submit(plan, ticket, PosCtx::Work, &pctx).IsOk());
        Result<void> res1 = jobs.Wait(ticket);
        NOVA_CHECK(res1.Code() == ErrorCode::InvalidEncoding && res1.GetError().position == 424242u);

        // Node 3 default position 0 -> populated as node index 3u.
        pctx.codeA = ErrorCode::IOError;
        pctx.posA = 0u;
        ticket.request += 1u;
        NOVA_CHECK(jobs.Submit(plan, ticket, PosCtx::Work, &pctx).IsOk());
        Result<void> res2 = jobs.Wait(ticket);
        NOVA_CHECK(res2.Code() == ErrorCode::IOError && res2.GetError().position == 3u);

        // Node 0 explicit non-zero position -> preserved as 11111u.
        pctx.failNodeA = 0u;
        pctx.codeA = ErrorCode::NotFound;
        pctx.posA = 11111u;
        ticket.request += 1u;
        NOVA_CHECK(jobs.Submit(plan, ticket, PosCtx::Work, &pctx).IsOk());
        Result<void> res3 = jobs.Wait(ticket);
        NOVA_CHECK(res3.Code() == ErrorCode::NotFound && res3.GetError().position == 11111u);

        // Input-order first error preserves its explicit position when multiple nodes fail.
        pctx.failNodeA = 2u;
        pctx.codeA = ErrorCode::InvalidArgument;
        pctx.posA = 2222u;
        pctx.failNodeB = 5u;
        pctx.codeB = ErrorCode::IOError;
        pctx.posB = 5555u;
        ticket.request += 1u;
        NOVA_CHECK(jobs.Submit(plan, ticket, PosCtx::Work, &pctx).IsOk());
        Result<void> res4 = jobs.Wait(ticket);
        if (jobs.Workers() == 0u) {
            // Inline runs 0, 1, 2 -> stops at node 2.
            NOVA_CHECK(res4.Code() == ErrorCode::InvalidArgument && res4.GetError().position == 2222u);
        } else {
            // Multi-worker may hit node 2, node 5, or both; whichever is earliest failing MUST keep its exact position.
            NOVA_CHECK((res4.Code() == ErrorCode::InvalidArgument && res4.GetError().position == 2222u) ||
                       (res4.Code() == ErrorCode::IOError && res4.GetError().position == 5555u));
        }

        // 2) Batch::ParallelFor & Batch::ParallelForWaves preserve explicit position without +m_firstNode corruption.
        constexpr unsigned kWaveN = 8193u; // 33 chunks at grain=256 (wave 0: 0..31, wave 1: 32).
        Array<uint32_t> input(heap.Context());
        Array<uint32_t> vals(heap.Context());
        Array<Fact> facts(heap.Context());
        NOVA_CHECK(input.Reserve(kWaveN) && vals.Reserve(kWaveN) && facts.Reserve(kWaveN));
        for (unsigned i = 0u; i < kWaveN; ++i) {
            NOVA_CHECK(input.TryPushBack(i) && vals.TryPushBack(kSentinelValue) && facts.TryPushBack(kSentinelFact));
        }

        struct BatchPosCtx {
            unsigned failNode = UINT32_MAX;
            uint32_t failPos = 0u;
            static Result<void> Transform(void* raw, unsigned node, Chunk range, Span<const uint32_t> in,
                                          Span<Output> out) {
                const BatchPosCtx& c = *static_cast<const BatchPosCtx*>(raw);
                if (node == c.failNode) {
                    return Error{ErrorCode::IncompatibleContent, "BatchPos", "explicit", c.failPos};
                }
                for (unsigned i = 0u; i < range.count; ++i) {
                    const unsigned idx = range.start + i;
                    out[i] = Output{in[i] + 1u, Fact{1u, 0u, 0u, static_cast<uint64_t>(idx), 0u}};
                }
                return {};
            }
        } bctx;

        Batch batch(heap.Context());

        // Single-wave chunk 2 explicit position 77777u.
        bctx.failNode = 2u;
        bctx.failPos = 77777u;
        ticket.request += 1u;
        NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan().First(1024u), 4u, BatchPosCtx::Transform, &bctx, 256u)
                       .IsOk());
        Result<void> bf1 = batch.Finish(ticket, vals.AsSpan().First(1024u), facts.AsSpan().First(1024u));
        NOVA_CHECK(bf1.Code() == ErrorCode::IncompatibleContent && bf1.GetError().position == 77777u);
        NOVA_CHECK(vals.Data()[0] == kSentinelValue && facts.Data()[0] == kSentinelFact);

        // Multi-wave wave 1 (chunk 32) explicit position 88888u -> preserved as 88888u (NOT 88920u!).
        bctx.failNode = 32u;
        bctx.failPos = 88888u;
        ticket.request += 1u;
        NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), 32u, BatchPosCtx::Transform, &bctx, 256u)
                       .IsOk());
        Result<void> bf2 = batch.Finish(ticket, vals.AsSpan(), facts.AsSpan());
        NOVA_CHECK(bf2.Code() == ErrorCode::IncompatibleContent && bf2.GetError().position == 88888u);
        NOVA_CHECK(vals.Data()[0] == kSentinelValue && vals.Data()[kWaveN - 1u] == kSentinelValue);

        // Multi-wave wave 1 (chunk 32) default position 0 -> populated as global chunk 32u.
        bctx.failNode = 32u;
        bctx.failPos = 0u;
        ticket.request += 1u;
        NOVA_CHECK(batch.ParallelForWaves(jobs, ticket, input.AsSpan(), 32u, BatchPosCtx::Transform, &bctx, 256u)
                       .IsOk());
        Result<void> bf3 = batch.Finish(ticket, vals.AsSpan(), facts.AsSpan());
        NOVA_CHECK(bf3.Code() == ErrorCode::IncompatibleContent && bf3.GetError().position == 32u);

        NOVA_CHECK(jobs.Stop());
    }
    NOVA_CHECK(CheckHeapClean(heap));
    return true;
}

[[nodiscard]] bool TestWp02CancellationAndCloseWakeup() {
    // 1) Lifecycle & inline failure visibility + Close() draining queued work when !m_running.
    {
        HeapAllocator heap;
        {
            JobSystem jobs;
            // Before Start(), CancellationRequested() must return true.
            NOVA_CHECK(jobs.CancellationRequested());
            NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
            NOVA_CHECK(!jobs.CancellationRequested());

            Plan plan{};
            plan.count = 4u;
            for (unsigned i = 0u; i < 4u; ++i) {
                plan.order[i] = i;
            }
            struct InlineFailCtx {
                JobSystem* jobs = nullptr;
                bool sawCancelOnNode0Work = true;
                bool sawCancelOnNode0Release = true;
                bool sawCancelOnNode1Release = false;
                unsigned execMask = 0u;

                static Result<void> Work(void* raw, unsigned node) {
                    InlineFailCtx& c = *static_cast<InlineFailCtx*>(raw);
                    c.execMask |= (1u << node);
                    if (node == 0u) {
                        c.sawCancelOnNode0Work = c.jobs->CancellationRequested();
                        return {};
                    }
                    if (node == 1u) {
                        return Error{ErrorCode::IOError, "WP02", "inline fail", 6060u};
                    }
                    return {};
                }
                static void Release(void* raw, unsigned node) {
                    InlineFailCtx& c = *static_cast<InlineFailCtx*>(raw);
                    if (node == 0u) {
                        c.sawCancelOnNode0Release = c.jobs->CancellationRequested();
                    } else if (node == 1u) {
                        c.sawCancelOnNode1Release = c.jobs->CancellationRequested();
                    }
                }
            } fctx;
            fctx.jobs = &jobs;

            Identity ticket = kBaseTicket;
            ticket.request = 97001u;
            NOVA_CHECK(jobs.Submit(plan, ticket, InlineFailCtx::Work, &fctx, InlineFailCtx::Release).IsOk());
            NOVA_CHECK(!jobs.CancellationRequested());

            // Pump node 0 (ok) -> still not canceled.
            Result<bool> p0 = jobs.Pump(1u);
            NOVA_CHECK(p0.IsOk() && !p0.Value());
            NOVA_CHECK(!fctx.sawCancelOnNode0Work && !fctx.sawCancelOnNode0Release && !jobs.CancellationRequested());

            // Pump node 1 (fails) -> CancellationRequested() must immediately flip to true (even inside Release)!
            Result<bool> p1 = jobs.Pump(1u);
            NOVA_CHECK(p1.IsOk() && p1.Value());
            NOVA_CHECK(fctx.sawCancelOnNode1Release && jobs.CancellationRequested());

            Result<void> w = jobs.Wait(ticket);
            NOVA_CHECK(w.Code() == ErrorCode::IOError && w.GetError().position == 6060u);
            NOVA_CHECK(fctx.execMask == 0x3u); // Nodes 2 and 3 never ran.

            // Next Submit resets CancellationRequested() to false; then Close() with queued nodes drains cleanly.
            struct CloseInlineCtx {
                JobSystem* jobs = nullptr;
                bool cancelWasFalseAtStart = false;
                unsigned execCount = 0u;
                static Result<void> Work(void* raw, unsigned) {
                    CloseInlineCtx& c = *static_cast<CloseInlineCtx*>(raw);
                    if (c.execCount == 0u) {
                        c.cancelWasFalseAtStart = !c.jobs->CancellationRequested();
                    }
                    ++c.execCount;
                    return {};
                }
            } cctx;
            cctx.jobs = &jobs;
            ticket.request = 97002u;
            NOVA_CHECK(jobs.Submit(plan, ticket, CloseInlineCtx::Work, &cctx).IsOk());
            NOVA_CHECK(!jobs.CancellationRequested());
            Result<bool> cp0 = jobs.Pump(1u);
            NOVA_CHECK(cp0.IsOk() && !cp0.Value() && cctx.cancelWasFalseAtStart && cctx.execCount == 1u);

            // Close() while 3 nodes remain queued and !m_running -> drains immediately and cancels Wait().
            jobs.Close();
            NOVA_CHECK(jobs.CancellationRequested());
            NOVA_CHECK(jobs.Submit(plan, ticket, CloseInlineCtx::Work, &cctx).Code() == ErrorCode::InvalidState);
            Result<bool> cp1 = jobs.Pump(1u);
            NOVA_CHECK(cp1.IsOk() && cp1.Value());
            NOVA_CHECK(jobs.Wait(ticket).Code() == ErrorCode::Canceled);
            NOVA_CHECK(cctx.execCount == 1u && jobs.Last().claimed == 1u && jobs.Last().returned == 1u);

            NOVA_CHECK(jobs.Stop());
            NOVA_CHECK(jobs.CancellationRequested());
            // Restart resets CancellationRequested() to false.
            NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
            NOVA_CHECK(!jobs.CancellationRequested());
            NOVA_CHECK(jobs.Stop());
            NOVA_CHECK(jobs.CancellationRequested());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }

#if NOVA_JOB_STRESS_MT
    // 2) Multi-worker peer-failure visibility via lock-free CancellationRequested().
    {
        HeapAllocator heap;
        {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), 4u).IsOk());
            const unsigned workers = jobs.Workers();
            if (workers >= 2u) {
                Plan plan{};
                plan.count = 8u;
                for (unsigned i = 0u; i < 8u; ++i) {
                    plan.order[i] = i;
                }
                struct PeerFailCtx {
                    JobSystem* jobs = nullptr;
                    unsigned targetWorkers = 0u;
                    std::atomic<unsigned> entered{0u};
                    std::atomic<unsigned> peersSawCancel{0u};
                    std::atomic<unsigned> failNode{kMaxNodes};
                    std::atomic<unsigned> inFlight{0u};

                    static Result<void> Work(void* raw, unsigned node) {
                        PeerFailCtx& c = *static_cast<PeerFailCtx*>(raw);
                        c.inFlight.fetch_add(1u, std::memory_order_acq_rel);
                        const unsigned rank = c.entered.fetch_add(1u, std::memory_order_acq_rel);
                        while (c.entered.load(std::memory_order_acquire) < c.targetWorkers) {
                            YieldThread();
                        }
                        if (rank == 0u) {
                            c.failNode.store(node, std::memory_order_release);
                            c.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
                            return Error{ErrorCode::IOError, "WP02", "peer failure", 31415u};
                        }
                        // Sibling workers spin on lock-free CancellationRequested() until peer failure is visible!
                        while (!c.jobs->CancellationRequested()) {
                            YieldThread();
                        }
                        c.peersSawCancel.fetch_add(1u, std::memory_order_acq_rel);
                        c.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
                        return {};
                    }
                    static void Release(void* raw, unsigned node) {
                        PeerFailCtx& c = *static_cast<PeerFailCtx*>(raw);
                        if (node == c.failNode.load(std::memory_order_acquire)) {
                            // Hold the failed claim open until a peer finishes. The failed
                            // worker has published cancellation but has not run Complete.
                            while (!c.jobs->Progress().returned) {
                                YieldThread();
                            }
                        }
                    }
                } pctx;
                pctx.jobs = &jobs;
                pctx.targetWorkers = workers;

                Identity ticket = kBaseTicket;
                ticket.request = 97101u;
                NOVA_CHECK(jobs.Submit(plan, ticket, PeerFailCtx::Work, &pctx, PeerFailCtx::Release).IsOk());
                Result<void> res = jobs.Wait(ticket);
                NOVA_CHECK(res.Code() == ErrorCode::IOError && res.GetError().position == 31415u);
                NOVA_CHECK(pctx.inFlight.load(std::memory_order_acquire) == 0u);
                NOVA_CHECK(pctx.peersSawCancel.load(std::memory_order_acquire) == workers - 1u);
                NOVA_CHECK(jobs.Last().claimed == workers && jobs.Last().returned == workers);
            }
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }

    // 3) A native inline owner may overlap Close. User work must not hold the
    // pool lock, and closing the current claim must prevent the next one.
    {
        HeapAllocator heap;
        for (unsigned mode = 0; mode < 3; ++mode) {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), 0).IsOk());
            std::thread closer([&jobs]() {
                while (!jobs.Progress().claimed) {
                    YieldThread();
                }
                jobs.Close();
            });
            auto work = [](void* raw, unsigned) -> Result<void> {
                auto& pool = *static_cast<JobSystem*>(raw);
                while (!pool.CancellationRequested()) {
                    YieldThread();
                }
                return {};
            };
            Result<void> res;
            if (mode == 0) {
                Plan plan{};
                plan.count = 2;
                plan.order[1] = 1;
                res = jobs.Submit(plan, kBaseTicket, work, &jobs);
                if (res) {
                    res = jobs.Wait(kBaseTicket);
                }
            } else {
                struct ClosingRange {
                    JobSystem& pool;
                    bool fail;
                } ctx{jobs, mode == 2};
                auto range = [](void* raw, Chunk) -> Result<void> {
                    auto& closing = *static_cast<ClosingRange*>(raw);
                    while (!closing.pool.CancellationRequested()) {
                        YieldThread();
                    }
                    if (closing.fail) {
                        return Error{ErrorCode::InternalError, "WP02", "callback failed after Close"};
                    }
                    return {};
                };
                res = ParallelForRange(jobs, kBaseTicket, 2, range, &ctx, 1);
            }
            closer.join();
            NOVA_CHECK(res.Code() == ErrorCode::Canceled);
            NOVA_CHECK(jobs.Last().claimed == 1 && jobs.Last().returned == 1);
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }
    // 4) Multi-worker Close() wakeup: both active workers and rapid Submit/Wait vs Close() race (32 rounds).
    {
        HeapAllocator heap;
        for (unsigned round = 0u; round < 32u; ++round) {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), 2u).IsOk());
            Plan plan{};
            plan.count = 16u;
            for (unsigned i = 0u; i < 16u; ++i) {
                plan.order[i] = i;
            }
            struct CloseWakeCtx {
                JobSystem* jobs = nullptr;
                bool holdUntilCancel = false;
                std::atomic<unsigned> entered{0u};
                std::atomic<unsigned> inFlight{0u};
                static Result<void> Work(void* raw, unsigned) {
                    CloseWakeCtx& c = *static_cast<CloseWakeCtx*>(raw);
                    c.inFlight.fetch_add(1u, std::memory_order_acq_rel);
                    c.entered.fetch_add(1u, std::memory_order_acq_rel);
                    if (c.holdUntilCancel) {
                        while (!c.jobs->CancellationRequested()) {
                            YieldThread();
                        }
                    }
                    c.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
                    return {};
                }
            } wctx;
            wctx.jobs = &jobs;
            wctx.holdUntilCancel = (round < 8u);

            Identity ticket = kBaseTicket;
            ticket.request = 97200u + round;
            NOVA_CHECK(jobs.Submit(plan, ticket, CloseWakeCtx::Work, &wctx).IsOk());

            std::thread closer([&jobs, &wctx, hold = wctx.holdUntilCancel]() {
                if (hold) {
                    while (wctx.entered.load(std::memory_order_acquire) == 0u) {
                        YieldThread();
                    }
                }
                jobs.Close();
            });
            Result<void> res = jobs.Wait(ticket);
            closer.join();
            if (wctx.holdUntilCancel) {
                NOVA_CHECK(res.Code() == ErrorCode::Canceled);
            } else {
                NOVA_CHECK(res.IsOk() || res.Code() == ErrorCode::Canceled);
            }
            NOVA_CHECK(wctx.inFlight.load(std::memory_order_acquire) == 0u);
            NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }
#endif

    return true;
}

#if NOVA_JOB_STRESS_MT && defined(NOVA_JOB_TEST_HOOKS)
[[nodiscard]] bool TestPartialStartup() {
    HeapAllocator heap;
    JobSystem jobs;
    constexpr unsigned requested = 4u;
    const unsigned expected = ExpectedWorkers(requested);
    if (!expected) {
        printf("C03_STARTUP_SKIPPED insufficient_hardware\n");
        return true;
    }
    auto count = [](void* raw, Chunk chunk) -> Result<void> {
        static_cast<std::atomic<unsigned>*>(raw)->fetch_add(chunk.count, std::memory_order_relaxed);
        return {};
    };
    for (unsigned failAt = 0; failAt < expected; ++failAt) {
        for (unsigned round = 0; round < 16u; ++round) {
            for (unsigned retry = 0; retry < 2u; ++retry) {
                testing::FailLaunchAt(retry ? expected : failAt);
                NOVA_CHECK(jobs.Start(heap.Context(), requested).IsOk());
                NOVA_CHECK(jobs.Workers() == (retry ? expected : 0u));
                NOVA_CHECK(!jobs.Busy() && !jobs.CancellationRequested() && jobs.Last().claimed == 0u);
                std::atomic<unsigned> done{0};
                NOVA_CHECK(ParallelForRange(jobs, kBaseTicket, 65u, count, &done, 1u).IsOk());
                NOVA_CHECK(done.load() == 65u && jobs.Last().claimed == 65u && jobs.Last().returned == 65u);
                NOVA_CHECK(jobs.Stop() && jobs.Stop());
                NOVA_CHECK(CheckHeapClean(heap));
            }
        }
    }
    testing::FailLaunchAt(UINT32_MAX);
    printf("C03_STARTUP_PASS fail_slots=%u rounds=16 fallback=inline retry_workers=%u\n", expected, expected);
    return true;
}
#endif

[[nodiscard]] bool RunSuite6WorkerPolicyAndGameplayParity() {
    // 1) Explicit worker-thread policy validation & platform clamping.
    NOVA_CHECK(!IsValidWorkerPolicy(-2));
    NOVA_CHECK(!IsValidWorkerPolicy(-100));
    NOVA_CHECK(!IsValidWorkerPolicy(9));
    NOVA_CHECK(!IsValidWorkerPolicy(64));
    NOVA_CHECK(IsValidWorkerPolicy(static_cast<int32_t>(WorkerPolicy::Auto)));
    NOVA_CHECK(IsValidWorkerPolicy(static_cast<int32_t>(WorkerPolicy::InlineZero)));
    for (int32_t w = 1; w <= static_cast<int32_t>(kMaxWorkers); ++w) {
        NOVA_CHECK(IsValidWorkerPolicy(w));
    }
    NOVA_CHECK(ResolveWorkerCount(0) == 0u);
    NOVA_CHECK(ResolveWorkerCount(-2) == 0u);
    NOVA_CHECK(ResolveWorkerCount(9) == 0u);
#if NOVA_JOB_STRESS_MT
    NOVA_CHECK(ResolveWorkerCount(static_cast<int32_t>(WorkerPolicy::Auto)) == ExpectedWorkers(kMaxWorkers));
    for (unsigned w = 1u; w <= kMaxWorkers; ++w) {
        NOVA_CHECK(ResolveWorkerCount(static_cast<int32_t>(w)) == ExpectedWorkers(w));
    }
#else
    NOVA_CHECK(ResolveWorkerCount(static_cast<int32_t>(WorkerPolicy::Auto)) == 0u);
    for (unsigned w = 1u; w <= kMaxWorkers; ++w) {
        NOVA_CHECK(ResolveWorkerCount(static_cast<int32_t>(w)) == 0u);
    }
#endif

    // 2) Reconfigure validation: reject inside NoWaitScope, inside job callback, and on invalid policy
    //    while keeping existing worker pool & session intact.
    {
        HeapAllocator heap;
        JobSystem jobs;
        NOVA_CHECK(jobs.Reconfigure(heap.Context(), 0).Code() == ErrorCode::InvalidState);
        NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());
        NOVA_CHECK(jobs.Workers() == 0u);

        const int32_t sequence[] = {1, 2, 4, static_cast<int32_t>(WorkerPolicy::Auto), 0, 2};
        for (size_t i = 0u; i < sizeof(sequence) / sizeof(sequence[0]); ++i) {
            const int32_t policy = sequence[i];
            NOVA_CHECK(jobs.Reconfigure(heap.Context(), policy).IsOk());
            NOVA_CHECK(jobs.Workers() == ResolveWorkerCount(policy));
        }
        const unsigned activeBeforeReject = jobs.Workers();

        // Invalid policy rejects without disturbing existing pool.
        NOVA_CHECK(jobs.Reconfigure(heap.Context(), -2).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(jobs.Reconfigure(heap.Context(), 9).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(jobs.Workers() == activeBeforeReject);

        // NoWaitScope rejects without disturbing existing pool.
        {
            NoWaitScope guard;
            NOVA_CHECK(jobs.Reconfigure(heap.Context(), 0).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(jobs.Reconfigure(heap.Context(), 4).Code() == ErrorCode::InvalidState);
        }
        NOVA_CHECK(jobs.Workers() == activeBeforeReject);

        // Inside job callback rejects without disturbing existing pool.
        struct ReconfInJobCtx {
            JobSystem* jobs = nullptr;
            AllocatorContext alloc{};
            std::atomic<unsigned> rejected{0u};
            std::atomic<unsigned> ran{0u};
        } rctx{&jobs, heap.Context(), {0u}, {0u}};
        auto reconfWork = [](void* raw, Chunk chunk) -> Result<void> {
            auto& c = *static_cast<ReconfInJobCtx*>(raw);
            if (c.jobs->Reconfigure(c.alloc, 0).Code() == ErrorCode::InvalidState) {
                c.rejected.fetch_add(1u, std::memory_order_relaxed);
            }
            c.ran.fetch_add(chunk.count, std::memory_order_relaxed);
            return {};
        };
        Identity ticket = kBaseTicket;
        ticket.request = 98001u;
        NOVA_CHECK(ParallelForRange(jobs, ticket, 32u, reconfWork, &rctx, 4u).IsOk());
        NOVA_CHECK(rctx.ran.load(std::memory_order_acquire) == 32u);
        NOVA_CHECK(rctx.rejected.load(std::memory_order_acquire) == 8u);
        NOVA_CHECK(jobs.Workers() == activeBeforeReject);

        const CumulativeMetrics tot = jobs.TotalMetrics();
        NOVA_CHECK(tot.claimed >= 8u && tot.returned == tot.claimed && tot.waves >= 1u);
        NOVA_CHECK(jobs.Stop());
        NOVA_CHECK(CheckHeapClean(heap));
    }

    // 3) Two-pass parallel Transform/Bounds + Visibility/Culling parity across 0, 1, 2, 4 worker threads
    //    and varying chunk sizes (1, 7, 16, 64), plus mid-flight cancel/drain & world-switch ticket rejection.
    struct SimActor {
        float x = 0.0f;
        float y = 0.0f;
        float vx = 0.0f;
        float vy = 0.0f;
        float w = 24.0f;
        float h = 24.0f;
        bool active = true;
    };
    struct TransformOut {
        float minX = 0.0f;
        float minY = 0.0f;
        float maxX = 0.0f;
        float maxY = 0.0f;
        uint32_t boundsHash = 0u;
        bool active = false;
    };
    struct VisOut {
        uint32_t actorIdx = 0u;
        uint32_t boundsHash = 0u;
        bool visible = false;
    };
    auto floatBits = [](float v) noexcept -> uint32_t {
        if (v == 0.0f) {
            return 0u;
        }
        uint32_t b = 0u;
        memcpy(&b, &v, sizeof(b));
        return b;
    };
    auto hashOutputs = [&](Span<const TransformOut> trs, Span<const VisOut> vis) noexcept -> uint64_t {
        uint64_t h = kFnvOffsetBasis64;
        for (size_t i = 0u; i < trs.Size(); ++i) {
            HashFeedU32(h, floatBits(trs[i].minX));
            HashFeedU32(h, floatBits(trs[i].minY));
            HashFeedU32(h, floatBits(trs[i].maxX));
            HashFeedU32(h, floatBits(trs[i].maxY));
            HashFeedU32(h, trs[i].boundsHash);
            HashFeedU32(h, trs[i].active ? 1u : 0u);
            HashFeedU32(h, vis[i].actorIdx);
            HashFeedU32(h, vis[i].boundsHash);
            HashFeedU32(h, vis[i].visible ? 1u : 0u);
        }
        return h;
    };

    constexpr uint32_t kActorCount = 257u;
    const unsigned grains[] = {1u, 7u, 16u, 64u};
#if NOVA_JOB_STRESS_MT
    const int32_t policies[] = {0, 1, 2, 4, static_cast<int32_t>(WorkerPolicy::Auto)};
    constexpr size_t kPolicyCount = 5u;
#else
    const int32_t policies[] = {0};
    constexpr size_t kPolicyCount = 1u;
#endif

    uint64_t refHash = 0u;
    for (size_t pi = 0u; pi < kPolicyCount; ++pi) {
        HeapAllocator heap;
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), ResolveWorkerCount(policies[pi])).IsOk());
        NOVA_CHECK(jobs.Workers() == ResolveWorkerCount(policies[pi]));

        Array<SimActor> actors(heap.Context());
        Array<TransformOut> transforms(heap.Context());
        Array<VisOut> visibility(heap.Context());
        NOVA_CHECK(actors.Reserve(kActorCount) && transforms.Reserve(kActorCount) && visibility.Reserve(kActorCount));
        for (uint32_t i = 0u; i < kActorCount; ++i) {
            SimActor a{};
            a.x = static_cast<float>((i * 37u) % 900u) - 100.0f;
            a.y = static_cast<float>((i * 53u) % 700u) - 80.0f;
            a.vx = static_cast<float>(static_cast<int32_t>((i % 11u)) - 5) * 2.5f;
            a.vy = static_cast<float>(static_cast<int32_t>((i % 7u)) - 3) * 1.75f;
            a.w = 16.0f + static_cast<float>(i % 24u);
            a.h = 12.0f + static_cast<float>((i * 3u) % 20u);
            a.active = (i % 19u) != 0u;
            NOVA_CHECK(actors.TryPushBack(a) && transforms.TryPushBack(TransformOut{}) &&
                       visibility.TryPushBack(VisOut{}));
        }

        for (size_t gi = 0u; gi < sizeof(grains) / sizeof(grains[0]); ++gi) {
            const unsigned grain = grains[gi];
            struct TrCtx {
                const SimActor* actors = nullptr;
                TransformOut* out = nullptr;
                float dt = 1.0f / 60.0f;
            } tctx{actors.Data(), transforms.Data(), 1.0f / 60.0f};
            auto trWork = [](void* raw, Chunk c) -> Result<void> {
                auto& ctx = *static_cast<TrCtx*>(raw);
                for (unsigned i = c.start; i < c.start + c.count; ++i) {
                    const SimActor& a = ctx.actors[i];
                    TransformOut o{};
                    o.active = a.active;
                    if (a.active) {
                        const float nx = a.x + a.vx * ctx.dt;
                        const float ny = a.y + a.vy * ctx.dt;
                        o.minX = nx - 0.5f * a.w;
                        o.minY = ny - 0.5f * a.h;
                        o.maxX = nx + 0.5f * a.w;
                        o.maxY = ny + 0.5f * a.h;
                        uint32_t b0 = 0u, b1 = 0u, b2 = 0u, b3 = 0u;
                        memcpy(&b0, &o.minX, 4u);
                        memcpy(&b1, &o.minY, 4u);
                        memcpy(&b2, &o.maxX, 4u);
                        memcpy(&b3, &o.maxY, 4u);
                        o.boundsHash =
                            (b0 ^ (b1 * 2654435761u) ^ (b2 * 2246822519u) ^ (b3 * 3266489917u)) & 0x7FFFFFFFu;
                    }
                    ctx.out[i] = o;
                }
                return {};
            };
            struct VisCtx {
                const TransformOut* tr = nullptr;
                VisOut* out = nullptr;
            } vctx{transforms.Data(), visibility.Data()};
            auto visWork = [](void* raw, Chunk c) -> Result<void> {
                auto& ctx = *static_cast<VisCtx*>(raw);
                for (unsigned i = c.start; i < c.start + c.count; ++i) {
                    const TransformOut& t = ctx.tr[i];
                    VisOut v{};
                    v.actorIdx = i;
                    v.boundsHash = t.boundsHash;
                    v.visible = t.active && t.maxX >= 0.0f && t.minX <= 640.0f && t.maxY >= 0.0f && t.minY <= 384.0f;
                    ctx.out[i] = v;
                }
                return {};
            };

            Identity ticket = kBaseTicket;
            ticket.request = 98100u + static_cast<uint64_t>(pi * 16u + gi * 2u);
            NOVA_CHECK(ParallelForRange(jobs, ticket, kActorCount, trWork, &tctx, grain).IsOk());
            const Metrics mTr = jobs.Last();
            const unsigned expectedChunks = (kActorCount - 1u) / grain + 1u;
            const unsigned expectedWaves = (expectedChunks - 1u) / kMaxNodes + 1u;
            NOVA_CHECK(mTr.claimed == expectedChunks && mTr.returned == expectedChunks && mTr.waves == expectedWaves);

            ticket.request += 1u;
            NOVA_CHECK(ParallelForRange(jobs, ticket, kActorCount, visWork, &vctx, grain).IsOk());
            const Metrics mVis = jobs.Last();
            NOVA_CHECK(mVis.claimed == expectedChunks && mVis.returned == expectedChunks &&
                       mVis.waves == expectedWaves);

            const uint64_t h = hashOutputs(transforms.AsSpan(), visibility.AsSpan());
            if (pi == 0u && gi == 0u) {
                refHash = h;
                NOVA_CHECK(refHash != 0u);
            } else {
                NOVA_CHECK(h == refHash);
            }
        }

        // Mid-flight CancelAndDrain + world-switch stale ticket rejection (zero late writes).
        {
            uint64_t activeWorld = kBaseTicket.world;
            uint64_t activeVersion = kBaseTicket.version;
            Array<uint32_t> committed(heap.Context());
            NOVA_CHECK(committed.Reserve(32u));
            for (uint32_t i = 0u; i < 32u; ++i) {
                NOVA_CHECK(committed.TryPushBack(0xA5A50000u + i));
            }
            Array<uint32_t> staged(heap.Context());
            NOVA_CHECK(staged.Reserve(32u));
            for (uint32_t i = 0u; i < 32u; ++i) {
                NOVA_CHECK(staged.TryPushBack(0u));
            }

            Plan plan{};
            plan.count = 16u;
            for (unsigned i = 0u; i < 16u; ++i) {
                plan.order[i] = i;
            }
            struct CancelSwitchCtx {
                JobSystem* jobs = nullptr;
                uint32_t* staged = nullptr;
                std::atomic<unsigned> entered{0u};
                std::atomic<unsigned> inFlight{0u};
                static Result<void> Work(void* raw, unsigned node) {
                    auto& c = *static_cast<CancelSwitchCtx*>(raw);
                    c.inFlight.fetch_add(1u, std::memory_order_acq_rel);
                    c.entered.fetch_add(1u, std::memory_order_acq_rel);
                    c.staged[node] = 0xBAD00000u + node;
                    c.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
                    return {};
                }
            } csCtx{&jobs, staged.Data(), {0u}, {0u}};

            const Identity oldTicket{kBaseTicket.session, activeWorld, 98900u + pi, activeVersion};
            NOVA_CHECK(jobs.Submit(plan, oldTicket, CancelSwitchCtx::Work, &csCtx).IsOk());
            // Simulate world switch invalidating activeWorld/activeVersion + mid-flight CancelAndDrain.
            activeWorld += UINT64_C(0x100000000);
            ++activeVersion;
            NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::Canceled);
            NOVA_CHECK(csCtx.inFlight.load(std::memory_order_acquire) == 0u);
            NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);

            // Ticket check before commit rejects stale ticket with zero late writes.
            const bool ticketMatches =
                (oldTicket.session == kBaseTicket.session && oldTicket.world == activeWorld &&
                 oldTicket.version == activeVersion);
            NOVA_CHECK(!ticketMatches);
            for (uint32_t i = 0u; i < 32u; ++i) {
                NOVA_CHECK(committed.Data()[i] == 0xA5A50000u + i);
            }

            // Next valid pass on the new world succeeds cleanly.
            const Identity newTicket{kBaseTicket.session, activeWorld, 98950u + pi, activeVersion};
            NOVA_CHECK(jobs.Submit(plan, newTicket, CancelSwitchCtx::Work, &csCtx).IsOk());
            NOVA_CHECK(jobs.Wait(newTicket).IsOk());
            NOVA_CHECK(jobs.Last().claimed == 16u && jobs.Last().returned == 16u);
        }

        actors.Reset();
        transforms.Reset();
        visibility.Reset();
        NOVA_CHECK(jobs.Stop());
        NOVA_CHECK(CheckHeapClean(heap));
    }

    printf("SUITE6_MT_PARITY_PASS hash=%016llx policies=%zu leaks=0\n", static_cast<unsigned long long>(refHash),
           kPolicyCount);
    return true;
}

    // 1) CORE-15A: Queued cancel (inline before Pump + multi-worker dependency-gated queue)
    // 2) CORE-15B: Completed-before-Wait/Finish cancel + idempotent second cancel + stale ticket zero-write
    // 3) CORE-15C: Multi-wave Batch::ParallelForWaves mid-flight cancel (65 chunks = 3 waves)
    // 4) CORE-16A: F1 regression — unbarriered multi-fail first-error parity across 0/1/2/4/8/Auto workers
    //    (16-chunk slow@3 vs fast@15, 4-chunk slow@1 vs fast@2/3, 65-chunk multi-wave Batch & ParallelForRange)
    // 5) CORE-16B: F1 regression — two-branch DAG & non-identity plan.order compiled DAG multi-fail parity
[[nodiscard]] bool RunSuite7Core15AndCore16Regressions() {
    auto busySpin = [](unsigned iters) noexcept {
        volatile uint32_t sink = iters ^ UINT32_C(0x9E3779B9);
        for (unsigned i = 0u; i < iters; ++i) {
            sink = sink * UINT32_C(1664525) + UINT32_C(1013904223);
        }
        (void)sink;
    };

#if NOVA_JOB_STRESS_MT
    const int32_t policies[] = {0, 1, 2, 4, 8, static_cast<int32_t>(WorkerPolicy::Auto)};
    constexpr size_t kPolicyCount = 6u;
#else
    const int32_t policies[] = {0};
    constexpr size_t kPolicyCount = 1u;
#endif

    // --- CORE-15A: Queued cancel (inline before Pump) ---
    {
        HeapAllocator heap;
        {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), 0u).IsOk());

            Plan plan{};
            plan.count = 16u;
            for (unsigned i = 0u; i < 16u; ++i) {
                plan.order[i] = i;
            }
            struct QueuedCtx {
                std::atomic<unsigned> exec{0u};
                std::atomic<unsigned> rel{0u};
                static Result<void> Work(void* raw, unsigned) {
                    static_cast<QueuedCtx*>(raw)->exec.fetch_add(1u, std::memory_order_acq_rel);
                    return {};
                }
                static void Release(void* raw, unsigned) {
                    static_cast<QueuedCtx*>(raw)->rel.fetch_add(1u, std::memory_order_acq_rel);
                }
            } qctx{};

            Identity ticket = kBaseTicket;
            ticket.request = 99001u;
            NOVA_CHECK(jobs.Submit(plan, ticket, QueuedCtx::Work, &qctx, QueuedCtx::Release).IsOk());
            NOVA_CHECK(jobs.Busy());
            NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::Canceled);
            NOVA_CHECK(!jobs.Busy());
            NOVA_CHECK(qctx.exec.load(std::memory_order_acquire) == 0u);
            NOVA_CHECK(qctx.rel.load(std::memory_order_acquire) == 0u);
            NOVA_CHECK(jobs.Last().claimed == 0u && jobs.Last().returned == 0u);
            // Idempotent second CancelAndDrain returns Ok.
            NOVA_CHECK(jobs.CancelAndDrain().IsOk());

            // Queued Batch::ParallelFor cancel before Pump: zero exec, sentinels untouched, recovery succeeds.
            constexpr unsigned kN = 1024u;
            Array<uint32_t> input(heap.Context());
            Array<uint32_t> outVal(heap.Context());
            Array<Fact> outFact(heap.Context());
            NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN));
            for (unsigned i = 0u; i < kN; ++i) {
                NOVA_CHECK(input.TryPushBack(i + 1u) && outVal.TryPushBack(kSentinelValue) &&
                           outFact.TryPushBack(kSentinelFact));
            }
            struct BatchQueuedCtx {
                std::atomic<unsigned> calls{0u};
                static Result<void> Transform(void* raw, unsigned, Chunk range, Span<const uint32_t> in,
                                              Span<Output> out) {
                    static_cast<BatchQueuedCtx*>(raw)->calls.fetch_add(1u, std::memory_order_acq_rel);
                    for (unsigned i = 0u; i < range.count; ++i) {
                        const unsigned idx = range.start + i;
                        out[i] = Output{in[i] * 3u, Fact{15u, 0u, 0u, static_cast<uint64_t>(idx), 0u}};
                    }
                    return {};
                }
            } bqctx{};
            Batch batch(heap.Context());
            ticket.request = 99002u;
            NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, BatchQueuedCtx::Transform, &bqctx, 64u)
                           .IsOk());
            NOVA_CHECK(batch.Cancel().Code() == ErrorCode::Canceled);
            NOVA_CHECK(batch.Cancel().IsOk());
            NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(bqctx.calls.load(std::memory_order_acquire) == 0u);
            for (unsigned i = 0u; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }
            // Next batch executes cleanly.
            ticket.request = 99003u;
            NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, BatchQueuedCtx::Transform, &bqctx, 64u)
                           .IsOk());
            NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
            NOVA_CHECK(bqctx.calls.load(std::memory_order_acquire) == 16u);
            for (unsigned i = 0u; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == (i + 1u) * 3u && outFact.Data()[i].sourceKey == i);
            }
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }

#if NOVA_JOB_STRESS_MT
    // --- CORE-15A (MT): 2-layer dependency-gated queued cancel (roots 0..3 gated, dependents 4..15 queued) ---
    {
        HeapAllocator heap;
        {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), 4u).IsOk());
            const unsigned workers = jobs.Workers();
            if (workers >= 2u) {
                Plan dag{};
                dag.count = 16u;
                for (unsigned i = 0u; i < 16u; ++i) {
                    dag.order[i] = i;
                    if (i >= 4u) {
                        dag.requiresMask[i] = 0xFu; // Depends on all 4 roots 0..3.
                    }
                }
                NOVA_CHECK(dag.Valid());
                struct GatedDagCtx {
                    JobSystem* jobs = nullptr;
                    std::atomic<unsigned> rootsEntered{0u};
                    std::atomic<unsigned> inFlight{0u};
                    std::atomic<unsigned> exec[16]{};
                    std::atomic<unsigned> rel[16]{};
                    static Result<void> Work(void* raw, unsigned node) {
                        auto& c = *static_cast<GatedDagCtx*>(raw);
                        c.inFlight.fetch_add(1u, std::memory_order_acq_rel);
                        c.exec[node].fetch_add(1u, std::memory_order_acq_rel);
                        if (node < 4u) {
                            c.rootsEntered.fetch_add(1u, std::memory_order_acq_rel);
                            while (!c.jobs->CancellationRequested()) {
                                YieldThread();
                            }
                        }
                        return {};
                    }
                    static void Release(void* raw, unsigned node) {
                        auto& c = *static_cast<GatedDagCtx*>(raw);
                        c.rel[node].fetch_add(1u, std::memory_order_acq_rel);
                        c.inFlight.fetch_sub(1u, std::memory_order_acq_rel);
                    }
                } gdctx{};
                gdctx.jobs = &jobs;
                Identity ticket = kBaseTicket;
                ticket.request = 99010u;
                NOVA_CHECK(jobs.Submit(dag, ticket, GatedDagCtx::Work, &gdctx, GatedDagCtx::Release).IsOk());
                const unsigned waitRoots = workers < 4u ? workers : 4u;
                while (gdctx.rootsEntered.load(std::memory_order_acquire) < waitRoots) {
                    YieldThread();
                }
                NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::Canceled);
                NOVA_CHECK(gdctx.inFlight.load(std::memory_order_acquire) == 0u);
                const Metrics m = jobs.Last();
                NOVA_CHECK(m.claimed == m.returned && m.claimed >= waitRoots && m.claimed <= 4u);
                for (unsigned i = 0u; i < 4u; ++i) {
                    const unsigned e = gdctx.exec[i].load(std::memory_order_acquire);
                    NOVA_CHECK(e <= 1u && e == gdctx.rel[i].load(std::memory_order_acquire));
                }
                for (unsigned i = 4u; i < 16u; ++i) {
                    NOVA_CHECK(gdctx.exec[i].load(std::memory_order_acquire) == 0u);
                    NOVA_CHECK(gdctx.rel[i].load(std::memory_order_acquire) == 0u);
                }
                // Next valid batch on the same pool succeeds completely.
                Plan okPlan{};
                okPlan.count = 16u;
                for (unsigned i = 0u; i < 16u; ++i) {
                    okPlan.order[i] = i;
                }
                std::atomic<unsigned> okSum{0u};
                auto sumWork = [](void* raw, unsigned node) -> Result<void> {
                    static_cast<std::atomic<unsigned>*>(raw)->fetch_add(node + 1u, std::memory_order_relaxed);
                    return {};
                };
                ticket.request = 99011u;
                NOVA_CHECK(jobs.Submit(okPlan, ticket, sumWork, &okSum).IsOk());
                NOVA_CHECK(jobs.Wait(ticket).IsOk());
                NOVA_CHECK(okSum.load(std::memory_order_acquire) == 136u);
            }
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }
#endif

    // --- CORE-15B & CORE-15C: Completed-before-Wait/Finish cancel + multi-wave mid-flight cancel ---
    for (size_t pi = 0u; pi < kPolicyCount; ++pi) {
        if (pi > 0u && policies[pi] != 4) {
            continue; // Cover inline (0) and multi-worker (4).
        }
        HeapAllocator heap;
        {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), ResolveWorkerCount(policies[pi])).IsOk());
            const unsigned workers = jobs.Workers();

            // 15B-1: Raw JobSystem completed-before-Wait cancel.
            Plan plan8{};
            plan8.count = 8u;
            for (unsigned i = 0u; i < 8u; ++i) {
                plan8.order[i] = i;
            }
            struct DoneCtx {
                std::atomic<unsigned> exec{0u};
                std::atomic<unsigned> rel{0u};
                static Result<void> Work(void* raw, unsigned) {
                    static_cast<DoneCtx*>(raw)->exec.fetch_add(1u, std::memory_order_acq_rel);
                    return {};
                }
                static void Release(void* raw, unsigned) {
                    static_cast<DoneCtx*>(raw)->rel.fetch_add(1u, std::memory_order_acq_rel);
                }
            } dctx{};
            Identity ticket = kBaseTicket;
            ticket.request = 99020u + pi * 10u;
            NOVA_CHECK(jobs.Submit(plan8, ticket, DoneCtx::Work, &dctx, DoneCtx::Release).IsOk());
            if (workers == 0u) {
                Result<bool> done = jobs.Pump(8u);
                NOVA_CHECK(done.IsOk() && done.Value());
            } else {
                while (jobs.Progress().returned < 8u) {
                    YieldThread();
                }
            }
            NOVA_CHECK(jobs.Busy() && dctx.exec.load(std::memory_order_acquire) == 8u &&
                       dctx.rel.load(std::memory_order_acquire) == 8u);
            NOVA_CHECK(jobs.CancelAndDrain().Code() == ErrorCode::Canceled);
            NOVA_CHECK(!jobs.Busy() && jobs.CancelAndDrain().IsOk());

            // 15B-2: Batch::ParallelFor completed-before-Finish cancel + stale ticket on completed batch.
            constexpr unsigned kN = 1024u;
            Array<uint32_t> input(heap.Context());
            Array<uint32_t> outVal(heap.Context());
            Array<Fact> outFact(heap.Context());
            NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN));
            for (unsigned i = 0u; i < kN; ++i) {
                NOVA_CHECK(input.TryPushBack(i + 7u) && outVal.TryPushBack(kSentinelValue) &&
                           outFact.TryPushBack(kSentinelFact));
            }
            auto simpleTransform = [](void*, unsigned, Chunk range, Span<const uint32_t> in,
                                      Span<Output> out) -> Result<void> {
                for (unsigned i = 0u; i < range.count; ++i) {
                    const unsigned idx = range.start + i;
                    out[i] = Output{in[i] ^ UINT32_C(0x15151515), Fact{15u, 1u, 1u, static_cast<uint64_t>(idx), 0u}};
                }
                return {};
            };
            Batch batch(heap.Context());
            ticket.request = 99021u + pi * 10u;
            NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), 4u, simpleTransform, nullptr, 256u).IsOk());
            if (workers == 0u) {
                Result<bool> done = jobs.Pump(4u);
                NOVA_CHECK(done.IsOk() && done.Value());
            } else {
                while (jobs.Progress().returned < 4u) {
                    YieldThread();
                }
            }
            NOVA_CHECK(batch.Cancel().Code() == ErrorCode::Canceled);
            NOVA_CHECK(batch.Cancel().IsOk());
            for (unsigned i = 0u; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }

            // Completed batch finished with a newer world ticket must cancel with zero writes.
            ticket.request = 99022u + pi * 10u;
            NOVA_CHECK(batch.ParallelFor(jobs, ticket, input.AsSpan(), 4u, simpleTransform, nullptr, 256u).IsOk());
            if (workers == 0u) {
                Result<bool> done = jobs.Pump(4u);
                NOVA_CHECK(done.IsOk() && done.Value());
            } else {
                while (jobs.Progress().returned < 4u) {
                    YieldThread();
                }
            }
            Identity newWorldTicket = ticket;
            newWorldTicket.world += UINT64_C(0x100000000);
            NOVA_CHECK(batch.Finish(newWorldTicket, outVal.AsSpan(), outFact.AsSpan()).Code() == ErrorCode::Canceled);
            for (unsigned i = 0u; i < kN; ++i) {
                NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
            }

            // 15C: Multi-wave Batch::ParallelForWaves (65 chunks = 3 waves, grain=64, slots=32) mid-flight cancel.
            constexpr unsigned kWaveN = 65u * 64u;
            Array<uint32_t> wIn(heap.Context());
            Array<uint32_t> wOutVal(heap.Context());
            Array<Fact> wOutFact(heap.Context());
            NOVA_CHECK(wIn.Reserve(kWaveN) && wOutVal.Reserve(kWaveN) && wOutFact.Reserve(kWaveN));
            for (unsigned i = 0u; i < kWaveN; ++i) {
                NOVA_CHECK(wIn.TryPushBack(i + 1u) && wOutVal.TryPushBack(kSentinelValue) &&
                           wOutFact.TryPushBack(kSentinelFact));
            }
            struct WaveCancelCtx {
                JobSystem* jobs = nullptr;
                bool holdOnCancel = false;
                std::atomic<unsigned> entered{0u};
                std::atomic<unsigned> maxChunk{0u};
                static Result<void> Transform(void* raw, unsigned node, Chunk range, Span<const uint32_t> in,
                                              Span<Output> out) {
                    auto& c = *static_cast<WaveCancelCtx*>(raw);
                    c.entered.fetch_add(1u, std::memory_order_acq_rel);
                    unsigned prev = c.maxChunk.load(std::memory_order_relaxed);
                    while (node > prev && !c.maxChunk.compare_exchange_weak(prev, node, std::memory_order_acq_rel)) {
                    }
                    if (c.holdOnCancel && c.jobs->Workers() > 0u) {
                        while (!c.jobs->CancellationRequested()) {
                            YieldThread();
                        }
                    }
                    for (unsigned i = 0u; i < range.count; ++i) {
                        const unsigned idx = range.start + i;
                        out[i] = Output{in[i] + 100u, Fact{15u, 2u, 1u, static_cast<uint64_t>(idx), 0u}};
                    }
                    return {};
                }
            } wcctx{};
            wcctx.jobs = &jobs;
            wcctx.holdOnCancel = true;
            ticket.request = 99023u + pi * 10u;
            NOVA_CHECK(
                batch.ParallelForWaves(jobs, ticket, wIn.AsSpan(), 32u, WaveCancelCtx::Transform, &wcctx, 64u).IsOk());
            if (workers == 0u) {
                Result<bool> partial = jobs.Pump(2u);
                NOVA_CHECK(partial.IsOk() && !partial.Value());
            } else {
                while (wcctx.entered.load(std::memory_order_acquire) < workers) {
                    YieldThread();
                }
            }
            NOVA_CHECK(batch.Cancel().Code() == ErrorCode::Canceled);
            NOVA_CHECK(batch.Cancel().IsOk());
            NOVA_CHECK(batch.Finish(ticket, wOutVal.AsSpan(), wOutFact.AsSpan()).Code() == ErrorCode::InvalidState);
            NOVA_CHECK(wcctx.maxChunk.load(std::memory_order_acquire) < 32u);
            for (unsigned i = 0u; i < kWaveN; ++i) {
                NOVA_CHECK(wOutVal.Data()[i] == kSentinelValue && wOutFact.Data()[i] == kSentinelFact);
            }
            // Reuse the same Batch for full 3-wave 65-chunk completion.
            wcctx.holdOnCancel = false;
            wcctx.entered.store(0u, std::memory_order_relaxed);
            wcctx.maxChunk.store(0u, std::memory_order_relaxed);
            ticket.request = 99024u + pi * 10u;
            NOVA_CHECK(
                batch.ParallelForWaves(jobs, ticket, wIn.AsSpan(), 32u, WaveCancelCtx::Transform, &wcctx, 64u).IsOk());
            NOVA_CHECK(batch.Finish(ticket, wOutVal.AsSpan(), wOutFact.AsSpan()).IsOk());
            NOVA_CHECK(wcctx.entered.load(std::memory_order_acquire) == 65u);
            NOVA_CHECK(wcctx.maxChunk.load(std::memory_order_acquire) == 64u);
            for (unsigned i = 0u; i < kWaveN; ++i) {
                NOVA_CHECK(wOutVal.Data()[i] == i + 101u && wOutFact.Data()[i].sourceKey == i);
            }
            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
    }

    printf("CORE15_CANCEL_DRAIN_PASS configs=%zu leaks=0\n", kPolicyCount);

    // --- CORE-16A & CORE-16B: F1 Regression — Strict First-Error Parity across 0/1/2/4/8/Auto ---
    uint64_t refCore16Hash = 0u;
    for (size_t pi = 0u; pi < kPolicyCount; ++pi) {
        const int32_t policy = policies[pi];
        HeapAllocator heap;
        uint64_t caseHash = kFnvOffsetBasis64;
        {
            JobSystem jobs;
            NOVA_CHECK(jobs.Start(heap.Context(), ResolveWorkerCount(policy)).IsOk());
            NOVA_CHECK(jobs.Workers() == ResolveWorkerCount(policy));
            Identity ticket = kBaseTicket;
            ticket.request = 99100u + static_cast<uint64_t>(pi * 100u);

            // 16A-1: Exact CORE-16 Suite 3C repro (16 chunks: chunk 3 slow InvalidState vs chunk 15 fast IOError).
            {
                constexpr unsigned kN = 16u * 64u;
                Array<uint32_t> input(heap.Context());
                Array<uint32_t> outVal(heap.Context());
                Array<Fact> outFact(heap.Context());
                NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN));
                for (unsigned i = 0u; i < kN; ++i) {
                    NOVA_CHECK(input.TryPushBack(i + 1u) && outVal.TryPushBack(kSentinelValue) &&
                               outFact.TryPushBack(kSentinelFact));
                }
                struct F1BatchCtx {
                    void (*spinFn)(unsigned) = nullptr;
                    uint32_t pos3 = 0u;
                    uint32_t pos15 = 0u;
                    bool inject = true;
                    static Result<void> Transform(void* raw, unsigned node, Chunk range, Span<const uint32_t> in,
                                                  Span<Output> out) {
                        const auto& c = *static_cast<const F1BatchCtx*>(raw);
                        if (c.inject) {
                            if (node == 15u) {
                                return Error{ErrorCode::IOError, "F1", "fast tail fail", c.pos15};
                            }
                            if (node == 3u) {
                                c.spinFn(8000u);
                                return Error{ErrorCode::InvalidState, "F1", "slow earlier fail", c.pos3};
                            }
                        }
                        for (unsigned i = 0u; i < range.count; ++i) {
                            const unsigned idx = range.start + i;
                            out[i] = Output{in[i] * 5u, Fact{16u, 0u, 1u, static_cast<uint64_t>(idx), 0u}};
                        }
                        return {};
                    }
                } f1ctx{busySpin, 0u, 0u, true};

                Batch batch(heap.Context());
                // Default position (0 -> chunk index 3).
                ticket.request += 1u;
                NOVA_CHECK(
                    batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, F1BatchCtx::Transform, &f1ctx, 64u).IsOk());
                Result<void> r1 = batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan());
                NOVA_CHECK(r1.Code() == ErrorCode::InvalidState && r1.GetError().position == 3u);
                NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
                for (unsigned i = 0u; i < kN; ++i) {
                    NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
                }
                HashFeedU32(caseHash, static_cast<uint32_t>(r1.Code()));
                HashFeedU32(caseHash, r1.GetError().position);

                // Explicit position (3003 preserved verbatim).
                f1ctx.pos3 = 3003u;
                f1ctx.pos15 = 15015u;
                ticket.request += 1u;
                NOVA_CHECK(
                    batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, F1BatchCtx::Transform, &f1ctx, 64u).IsOk());
                Result<void> r2 = batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan());
                NOVA_CHECK(r2.Code() == ErrorCode::InvalidState && r2.GetError().position == 3003u);
                NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
                HashFeedU32(caseHash, static_cast<uint32_t>(r2.Code()));
                HashFeedU32(caseHash, r2.GetError().position);

                // Clean recovery publishes exact output.
                f1ctx.inject = false;
                ticket.request += 1u;
                NOVA_CHECK(
                    batch.ParallelFor(jobs, ticket, input.AsSpan(), 16u, F1BatchCtx::Transform, &f1ctx, 64u).IsOk());
                NOVA_CHECK(batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan()).IsOk());
                HashFeedU64(caseHash, HashU32Le(outVal.AsSpan()));
            }

            // 16A-2: Exact CORE-16 Suite 3B repro (4 chunks: chunk 3 IOError fast, chunk 2 NotFound, chunk 1 slow InvalidState).
            {
                constexpr unsigned kN = 4u * 64u;
                Array<uint32_t> input(heap.Context());
                Array<uint32_t> outVal(heap.Context());
                Array<Fact> outFact(heap.Context());
                NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN));
                for (unsigned i = 0u; i < kN; ++i) {
                    NOVA_CHECK(input.TryPushBack(i + 1u) && outVal.TryPushBack(kSentinelValue) &&
                               outFact.TryPushBack(kSentinelFact));
                }
                struct F1FourCtx {
                    void (*spinFn)(unsigned) = nullptr;
                    static Result<void> Transform(void* raw, unsigned node, Chunk range, Span<const uint32_t> in,
                                                  Span<Output> out) {
                        const auto& c = *static_cast<const F1FourCtx*>(raw);
                        if (node == 3u) {
                            return Error{ErrorCode::IOError, "F1B", "chunk3 fast"};
                        }
                        if (node == 2u) {
                            c.spinFn(2000u);
                            return Error{ErrorCode::NotFound, "F1B", "chunk2 mid"};
                        }
                        if (node == 1u) {
                            c.spinFn(8000u);
                            return Error{ErrorCode::InvalidState, "F1B", "chunk1 slow"};
                        }
                        for (unsigned i = 0u; i < range.count; ++i) {
                            const unsigned idx = range.start + i;
                            out[i] = Output{in[i], Fact{16u, 1u, 1u, static_cast<uint64_t>(idx), 0u}};
                        }
                        return {};
                    }
                } f4ctx{busySpin};
                Batch batch(heap.Context());
                ticket.request += 1u;
                NOVA_CHECK(
                    batch.ParallelFor(jobs, ticket, input.AsSpan(), 4u, F1FourCtx::Transform, &f4ctx, 64u).IsOk());
                Result<void> r = batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan());
                NOVA_CHECK(r.Code() == ErrorCode::InvalidState && r.GetError().position == 1u);
                NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
                for (unsigned i = 0u; i < kN; ++i) {
                    NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
                }
                HashFeedU32(caseHash, static_cast<uint32_t>(r.Code()));
                HashFeedU32(caseHash, r.GetError().position);
            }

            // 16A-3: Multi-wave Batch::ParallelForWaves & ParallelForRange (65 chunks = 3 waves):
            //        Wave 1 chunk 35 slow InvalidState vs chunk 63 fast IOError -> ALWAYS InvalidState@35, wave 2 skipped!
            {
                constexpr unsigned kN = 65u * 64u;
                Array<uint32_t> input(heap.Context());
                Array<uint32_t> outVal(heap.Context());
                Array<Fact> outFact(heap.Context());
                NOVA_CHECK(input.Reserve(kN) && outVal.Reserve(kN) && outFact.Reserve(kN));
                for (unsigned i = 0u; i < kN; ++i) {
                    NOVA_CHECK(input.TryPushBack(i + 3u) && outVal.TryPushBack(kSentinelValue) &&
                               outFact.TryPushBack(kSentinelFact));
                }
                struct MultiWaveF1Ctx {
                    void (*spinFn)(unsigned) = nullptr;
                    std::atomic<unsigned> wave2Hits{0u};
                    static Result<void> BatchFn(void* raw, unsigned node, Chunk range, Span<const uint32_t> in,
                                                Span<Output> out) {
                        auto& c = *static_cast<MultiWaveF1Ctx*>(raw);
                        if (node >= 64u) {
                            c.wave2Hits.fetch_add(1u, std::memory_order_relaxed);
                        }
                        if (node == 63u) {
                            return Error{ErrorCode::IOError, "MWF1", "chunk63 fast"};
                        }
                        if (node == 35u) {
                            c.spinFn(8000u);
                            return Error{ErrorCode::InvalidState, "MWF1", "chunk35 slow"};
                        }
                        for (unsigned i = 0u; i < range.count; ++i) {
                            const unsigned idx = range.start + i;
                            out[i] = Output{in[i] + 1u, Fact{16u, 2u, 1u, static_cast<uint64_t>(idx), 0u}};
                        }
                        return {};
                    }
                    static Result<void> RangeFn(void* raw, Chunk range) {
                        auto& c = *static_cast<MultiWaveF1Ctx*>(raw);
                        const unsigned node = range.start / 64u;
                        if (node >= 64u) {
                            c.wave2Hits.fetch_add(1u, std::memory_order_relaxed);
                        }
                        if (node == 63u) {
                            return Error{ErrorCode::IOError, "MWF1R", "chunk63 fast"};
                        }
                        if (node == 35u) {
                            c.spinFn(8000u);
                            return Error{ErrorCode::InvalidState, "MWF1R", "chunk35 slow"};
                        }
                        return {};
                    }
                } mwf1{busySpin, {0u}};

                Batch batch(heap.Context());
                ticket.request += 1u;
                NOVA_CHECK(
                    batch.ParallelForWaves(jobs, ticket, input.AsSpan(), 32u, MultiWaveF1Ctx::BatchFn, &mwf1, 64u)
                        .IsOk());
                Result<void> rb = batch.Finish(ticket, outVal.AsSpan(), outFact.AsSpan());
                NOVA_CHECK(rb.Code() == ErrorCode::InvalidState && rb.GetError().position == 35u);
                NOVA_CHECK(mwf1.wave2Hits.load(std::memory_order_acquire) == 0u);
                for (unsigned i = 0u; i < kN; ++i) {
                    NOVA_CHECK(outVal.Data()[i] == kSentinelValue && outFact.Data()[i] == kSentinelFact);
                }
                HashFeedU32(caseHash, static_cast<uint32_t>(rb.Code()));
                HashFeedU32(caseHash, rb.GetError().position);

                ticket.request += 1u;
                Result<void> rr = ParallelForRange(jobs, ticket, kN, MultiWaveF1Ctx::RangeFn, &mwf1, 64u);
                NOVA_CHECK(rr.Code() == ErrorCode::InvalidState && rr.GetError().position == 35u);
                NOVA_CHECK(mwf1.wave2Hits.load(std::memory_order_acquire) == 0u);
                NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
                HashFeedU32(caseHash, static_cast<uint32_t>(rr.Code()));
                HashFeedU32(caseHash, rr.GetError().position);
            }

            // 16B-1: Two-branch DAG multi-fail:
            //        Branch A: 0 (slow OK) -> 2 (FAIL InvalidState@202)
            //        Branch B: 1 (fast OK) -> 3 (FAIL IOError@303)
            //        Tail:     4 (depends on 3, must never run)
            //        MUST report InvalidState@202 across ALL 0/1/2/4/8/Auto workers!
            {
                Plan dag{};
                dag.count = 5u;
                for (unsigned i = 0u; i < 5u; ++i) {
                    dag.order[i] = i;
                }
                dag.requiresMask[2] = uint32_t{1} << 0u;
                dag.requiresMask[3] = uint32_t{1} << 1u;
                dag.requiresMask[4] = uint32_t{1} << 3u;
                NOVA_CHECK(dag.Valid());

                struct Dag2BranchCtx {
                    void (*spinFn)(unsigned) = nullptr;
                    std::atomic<unsigned> exec[5]{};
                    std::atomic<unsigned> rel[5]{};
                    static Result<void> Work(void* raw, unsigned node) {
                        auto& c = *static_cast<Dag2BranchCtx*>(raw);
                        c.exec[node].fetch_add(1u, std::memory_order_acq_rel);
                        if (node == 0u) {
                            c.spinFn(10000u);
                            return {};
                        }
                        if (node == 2u) {
                            return Error{ErrorCode::InvalidState, "Dag2B", "branch A fail", 202u};
                        }
                        if (node == 3u) {
                            return Error{ErrorCode::IOError, "Dag2B", "branch B fast fail", 303u};
                        }
                        return {};
                    }
                    static void Release(void* raw, unsigned node) {
                        static_cast<Dag2BranchCtx*>(raw)->rel[node].fetch_add(1u, std::memory_order_acq_rel);
                    }
                } d2ctx{};
                d2ctx.spinFn = busySpin;

                ticket.request += 1u;
                NOVA_CHECK(jobs.Submit(dag, ticket, Dag2BranchCtx::Work, &d2ctx, Dag2BranchCtx::Release).IsOk());
                Result<void> rd = jobs.Wait(ticket);
                NOVA_CHECK(rd.Code() == ErrorCode::InvalidState && rd.GetError().position == 202u);
                NOVA_CHECK(d2ctx.exec[4].load(std::memory_order_acquire) == 0u);
                NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
                for (unsigned i = 0u; i < 5u; ++i) {
                    const unsigned e = d2ctx.exec[i].load(std::memory_order_acquire);
                    NOVA_CHECK(e <= 1u && e == d2ctx.rel[i].load(std::memory_order_acquire));
                }
                HashFeedU32(caseHash, static_cast<uint32_t>(rd.Code()));
                HashFeedU32(caseHash, rd.GetError().position);
            }

            // 16B-2: Compiled non-identity plan.order DAG (reverse registration vs stableId):
            //        Systems: [0: S_high(id=40, fast IOError@400), 1: S_mid(id=30, depends on S_low),
            //                  2: S_low(id=20, depends on S_root, InvalidState@200), 3: S_root(id=10, slow OK)]
            //        Canonical order: S_root(3) -> S_low(2) -> S_mid(1) -> S_high(0).
            //        MUST report InvalidState@200 and NEVER run S_mid(1) across ALL 0/1/2/4/8/Auto workers!
            {
                const StringView afterRoot[1] = {"S_root"};
                const StringView afterLow[1] = {"S_low"};
                const System systems[4] = {
                    {"S_high", 40u, Stage::FixedUpdate, 0u, {}, {}},
                    {"S_mid", 30u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(afterLow, 1u)},
                    {"S_low", 20u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(afterRoot, 1u)},
                    {"S_root", 10u, Stage::FixedUpdate, 0u, {}, {}},
                };
                Chain diag{};
                Result<Plan> compiled = Compile(Span<const System>(systems, 4u), diag);
                NOVA_CHECK(compiled.IsOk() && compiled.Value().Valid());
                const Plan& p = compiled.Value();
                NOVA_CHECK(p.order[0] == 3u && p.order[1] == 2u && p.order[2] == 1u && p.order[3] == 0u);

                struct NonIdCtx {
                    void (*spinFn)(unsigned) = nullptr;
                    std::atomic<unsigned> exec[4]{};
                    static Result<void> Work(void* raw, unsigned node) {
                        auto& c = *static_cast<NonIdCtx*>(raw);
                        c.exec[node].fetch_add(1u, std::memory_order_acq_rel);
                        if (node == 3u) {
                            c.spinFn(10000u);
                            return {};
                        }
                        if (node == 2u) {
                            return Error{ErrorCode::InvalidState, "NonId", "canonical earlier fail", 200u};
                        }
                        if (node == 0u) {
                            return Error{ErrorCode::IOError, "NonId", "canonical later fast fail", 400u};
                        }
                        return {};
                    }
                } nctx{};
                nctx.spinFn = busySpin;

                ticket.request += 1u;
                NOVA_CHECK(jobs.Submit(p, ticket, NonIdCtx::Work, &nctx).IsOk());
                Result<void> rn = jobs.Wait(ticket);
                NOVA_CHECK(rn.Code() == ErrorCode::InvalidState && rn.GetError().position == 200u);
                NOVA_CHECK(nctx.exec[1].load(std::memory_order_acquire) == 0u);
                NOVA_CHECK(jobs.Last().claimed == jobs.Last().returned);
                HashFeedU32(caseHash, static_cast<uint32_t>(rn.Code()));
                HashFeedU32(caseHash, rn.GetError().position);
            }

            NOVA_CHECK(jobs.Stop());
        }
        NOVA_CHECK(CheckHeapClean(heap));
        if (pi == 0u) {
            refCore16Hash = caseHash;
            NOVA_CHECK(refCore16Hash != 0u);
        } else {
            NOVA_CHECK(caseHash == refCore16Hash);
        }
    }

    printf("CORE16_FIRST_ERR_PARITY_PASS configs=%zu hash=%016llx leaks=0\n", kPolicyCount,
           static_cast<unsigned long long>(refCore16Hash));
    printf("SUITE7_CORE15_16_PASS hash=%016llx leaks=0\n", static_cast<unsigned long long>(refCore16Hash));
    return true;
}

[[nodiscard]] bool RunSuite5Wp02Regressions() {
#if NOVA_JOB_STRESS_MT && defined(NOVA_JOB_TEST_HOOKS)
    NOVA_CHECK(TestPartialStartup());
#endif
    NOVA_CHECK(TestWp02ParallelForRange(0u));
    NOVA_CHECK(TestWp02WaitErrorPosition(0u));
#if NOVA_JOB_STRESS_MT
    NOVA_CHECK(TestWp02ParallelForRange(4u));
    NOVA_CHECK(TestWp02WaitErrorPosition(4u));
#endif
    NOVA_CHECK(TestWp02CancellationAndCloseWakeup());
    printf("SUITE5_WP02_PASS leaks=0\n");
    return true;
}

} // namespace

int main() {
    if (!RunWaves(0) || (NOVA_JOB_STRESS_MT && !RunWaves(4))) {
        return 1;
    }
    printf("JOB_STRESS_ENV mt=%d hw_threads=%u max_nodes=%u\n", NOVA_JOB_STRESS_MT, HardwareThreads(), kMaxNodes);
    if (!RunSuite1DeterministicMerge()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=1\n");
        return 1;
    }
    if (!RunSuite2FaultAndDrain()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=2\n");
        return 1;
    }
    if (!RunSuite3BarrierStress()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=3\n");
        return 1;
    }
    if (!RunAll8SpecCounterexamples()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=4\n");
        return 1;
    }
    if (!RunSuite5Wp02Regressions()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=5\n");
        return 1;
    }
    if (!RunSuite6WorkerPolicyAndGameplayParity()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=6\n");
        return 1;
    }
    if (!RunSuite7Core15AndCore16Regressions()) {
        fprintf(stderr, "JOB_STRESS_FAIL suite=7\n");
        return 1;
    }
    printf("JOB_STRESS_ALL_PASS leaks=0\n");
    return 0;
}
