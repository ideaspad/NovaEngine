// Foundation Generational Handles & Pools Hardening & Property Regression Runner.
// Zero-STL C++20 (ADR-0012): Foundation headers + C standard headers + <new>/<type_traits>/<utility>.

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "foundation.hpp"

namespace {

using namespace nova;

// Deterministic FNV-1a 64-bit stream over platform-independent logical observables.
struct HashStream {
    uint64_t state = kFnvOffsetBasis64;

    void FeedU8(uint8_t value) noexcept {
        state ^= static_cast<uint64_t>(value);
        state *= kFnvPrime64;
    }

    void FeedU32(uint32_t value) noexcept {
        for (uint32_t shift = 0; shift < 32u; shift += 8u) {
            FeedU8(static_cast<uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void FeedU64(uint64_t value) noexcept {
        for (uint32_t shift = 0; shift < 64u; shift += 8u) {
            FeedU8(static_cast<uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void FeedBool(bool value) noexcept { FeedU8(value ? 1u : 0u); }
};

struct SuiteReport {
    uint64_t checks = 0;
    uint64_t failures = 0;
    HashStream digest{};

    void Check(bool condition, const char* expr, int line) noexcept {
        ++checks;
        if (!condition) {
            ++failures;
            if (failures <= 20u) {
                printf("FAIL line=%d expr=%s\n", line, expr);
            }
        }
    }
};

#define HARDEN_CHECK(report, cond) (report).Check(static_cast<bool>(cond), #cond, __LINE__)

// Scriptable failure-injecting wrapper backed by Foundation HeapAllocator.
class FaultAllocator final : public IAllocator {
public:
    explicit FaultAllocator(HeapAllocator& backing) noexcept
        : m_backing(backing), m_instanceId(NextAllocatorInstanceId()) {}
    ~FaultAllocator() override = default;

    FaultAllocator(const FaultAllocator&) = delete;
    FaultAllocator& operator=(const FaultAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failAll || (m_failOnAttempt > 0 && static_cast<int64_t>(m_attempts) == m_failOnAttempt)) {
            ++m_injectedFailures;
            return nullptr;
        }
        return m_backing.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_backing.Deallocate(ptr, sizeBytes, alignment);
    }

    void FailNext() noexcept { m_failOnAttempt = static_cast<int64_t>(m_attempts + 1u); }
    void FailAfter(uint64_t successfulAllocs) noexcept {
        m_failOnAttempt = static_cast<int64_t>(m_attempts + successfulAllocs + 1u);
    }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = -1;
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }

private:
    HeapAllocator& m_backing;
    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_injectedFailures = 0;
    int64_t m_failOnAttempt = -1;
    bool m_failAll = false;
};

// Allocator wrapper returning misaligned (+1 byte) pointers after an optional aligned budget,
// backed by HeapAllocator so all rejected allocations are verified freed with zero leaks.
class MisalignedAllocator final : public IAllocator {
public:
    explicit MisalignedAllocator(HeapAllocator& backing, uint64_t alignedBudget = 0u) noexcept
        : m_backing(backing), m_instanceId(NextAllocatorInstanceId()), m_alignedBudget(alignedBudget) {}
    ~MisalignedAllocator() override = default;

    MisalignedAllocator(const MisalignedAllocator&) = delete;
    MisalignedAllocator& operator=(const MisalignedAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_alignedBudget > 0u) {
            --m_alignedBudget;
            void* aligned = m_backing.Allocate(sizeBytes, alignment);
            if (aligned != nullptr) {
                ++m_liveAligned;
            }
            return aligned;
        }
        size_t total = 0u;
        if (!CheckAddSize(sizeBytes, 16u, total)) {
            return nullptr;
        }
        const size_t backAlign = alignment > 16u ? alignment : 16u;
        void* raw = m_backing.Allocate(total, backAlign);
        if (raw == nullptr) {
            return nullptr;
        }
        ++m_liveMisaligned;
        return static_cast<unsigned char*>(raw) + 1u;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr) {
            return false;
        }
        const size_t backAlign = alignment > 16u ? alignment : 16u;
        if ((reinterpret_cast<uintptr_t>(ptr) & 1u) != 0u) {
            size_t total = 0u;
            if (!CheckAddSize(sizeBytes, 16u, total)) {
                return false;
            }
            void* raw = static_cast<unsigned char*>(ptr) - 1u;
            const bool ok = m_backing.Deallocate(raw, total, backAlign);
            if (ok && m_liveMisaligned > 0u) {
                --m_liveMisaligned;
            }
            return ok;
        }
        const bool ok = m_backing.Deallocate(ptr, sizeBytes, alignment);
        if (ok && m_liveAligned > 0u) {
            --m_liveAligned;
        }
        return ok;
    }

    [[nodiscard]] bool IsBalanced() const noexcept { return m_liveAligned == 0u && m_liveMisaligned == 0u; }
    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }

private:
    HeapAllocator& m_backing;
    uint64_t m_instanceId = 0;
    uint64_t m_alignedBudget = 0;
    uint64_t m_attempts = 0;
    uint64_t m_liveAligned = 0;
    uint64_t m_liveMisaligned = 0;
};

// Non-trivial payload tracking exact live count, ctor/dtor balance, and corruption guard.
struct TrackedPayload {
    static constexpr uint64_t kAliveMagic = UINT64_C(0x4E4F5641484E444C);
    static constexpr uint64_t kDeadMagic = UINT64_C(0xDEADDEADDEADDEAD);

    inline static int64_t live = 0;
    inline static uint64_t constructed = 0;
    inline static uint64_t destroyed = 0;
    inline static uint64_t doubleDestroys = 0;

    uint64_t magic = kAliveMagic;
    uint64_t id = 0;
    uint64_t value = 0;
    uint32_t expectedIndex = 0;
    uint32_t expectedGeneration = 0;

    TrackedPayload() noexcept {
        ++live;
        ++constructed;
    }

    TrackedPayload(uint64_t inId, uint64_t inValue) noexcept : id(inId), value(inValue) {
        ++live;
        ++constructed;
    }

    TrackedPayload(const TrackedPayload& other) noexcept
        : magic(kAliveMagic), id(other.id), value(other.value), expectedIndex(other.expectedIndex),
          expectedGeneration(other.expectedGeneration) {
        ++live;
        ++constructed;
    }

    TrackedPayload(TrackedPayload&& other) noexcept
        : magic(kAliveMagic), id(other.id), value(other.value), expectedIndex(other.expectedIndex),
          expectedGeneration(other.expectedGeneration) {
        other.id = 0;
        other.value = 0;
        ++live;
        ++constructed;
    }

    TrackedPayload& operator=(const TrackedPayload& other) noexcept {
        id = other.id;
        value = other.value;
        expectedIndex = other.expectedIndex;
        expectedGeneration = other.expectedGeneration;
        return *this;
    }

    ~TrackedPayload() {
        if (magic != kAliveMagic) {
            ++doubleDestroys;
        }
        magic = kDeadMagic;
        --live;
        ++destroyed;
    }

    static void ResetCounters() noexcept {
        live = 0;
        constructed = 0;
        destroyed = 0;
        doubleDestroys = 0;
    }
};

struct alignas(64) OverAlignedPayload {
    static constexpr uint64_t kMagic = UINT64_C(0xA1164E6400C0FFEE);
    inline static int64_t live = 0;

    uint64_t magic = kMagic;
    uint64_t tag = 0;
    uint64_t lanes[6] = {1u, 2u, 3u, 4u, 5u, 6u};

    explicit OverAlignedPayload(uint64_t inTag) noexcept : tag(inTag) {
        for (uint64_t i = 0; i < 6u; ++i) {
            lanes[i] = Mix64(inTag + i);
        }
        ++live;
    }

    ~OverAlignedPayload() {
        magic = 0u;
        --live;
    }
};
static_assert(alignof(OverAlignedPayload) == 64u);

struct CustomDeleterTracker {
    uint64_t calls = 0;
    uint64_t lastValue = 0;
};

void TrackedRawDeleter(uint64_t* ptr, void* ctx) noexcept {
    CustomDeleterTracker* tracker = static_cast<CustomDeleterTracker*>(ctx);
    ++tracker->calls;
    tracker->lastValue = *ptr;
    free(ptr);
}

// ---------------------------------------------------------------------------
// Suite 1: 100,000+ cycles model-checked PagedPool churn + multi-page quarantine
// ---------------------------------------------------------------------------
struct CyclesMetrics {
    uint64_t cycles = 0;
    uint64_t acquires = 0;
    uint64_t releases = 0;
    uint64_t resolves = 0;
    uint64_t staleRejects = 0;
    uint64_t abaRejects = 0;
    uint64_t maxPages = 0;
    uint64_t totalQuarantined = 0;
};

void RunSuiteCycles100K(uint64_t seed, uint64_t targetCycles, HeapAllocator& heap, SuiteReport& report,
                        CyclesMetrics& metrics) noexcept {
    TrackedPayload::ResetCounters();
    const uint64_t activeBefore = heap.ActiveCount();
    const uint64_t bytesBefore = heap.ActiveBytes();

    Pcg32 rng(seed, 0x1001u);

    // Part 1A: targetCycles (>= 100,000) model-checked churn on default MaxGeneration=0xFFFFu.
    {
        using Pool = PagedPool<TrackedPayload>;
        using Ticket = Pool::Ticket;
        constexpr size_t kMaxLive = 160u;
        constexpr size_t kStaleRingSize = 512u;
        constexpr size_t kTrackedSlots = 512u;

        struct OracleEntry {
            Ticket ticket{};
            uint64_t id = 0;
            uint64_t value = 0;
        };

        Pool pool(heap.Context());
        const Pool& constPool = pool;

        Array<OracleEntry> liveList(heap.Context());
        HARDEN_CHECK(report, liveList.Reserve(kMaxLive));

        FixedArray<Ticket, kStaleRingSize> staleRing{};
        size_t staleCount = 0;
        size_t staleWrite = 0;

        FixedArray<uint8_t, kTrackedSlots> slotLive{};
        FixedArray<uint32_t, kTrackedSlots> slotLastGen{};
        for (size_t i = 0; i < kTrackedSlots; ++i) {
            slotLive[i] = 0u;
            slotLastGen[i] = 0u;
        }

        uint64_t nextId = 1u;

        for (uint64_t step = 0; step < targetCycles; ++step) {
            ++metrics.cycles;
            const uint32_t roll = rng.NextU32() % 100u;

            // Choose operation: Acquire (48%), Release (38%), Resolve+Mutate (14%)
            const bool doAcquire = (liveList.Size() == 0u) || (liveList.Size() < kMaxLive && roll < 48u);
            const bool doRelease = !doAcquire && (liveList.Size() > 0u) && (roll < 86u || liveList.Size() >= kMaxLive);

            if (doAcquire) {
                Ticket t{};
                const uint64_t id = nextId++;
                const uint64_t val = Mix64(id ^ seed);
                TrackedPayload* obj = pool.AcquireWith(t, id, val);
                HARDEN_CHECK(report, obj != nullptr);
                HARDEN_CHECK(report, t.IsValid());
                HARDEN_CHECK(report, t.generation >= 1u && t.generation <= 0xFFFFu);
                if (obj != nullptr) {
                    obj->expectedIndex = t.index;
                    obj->expectedGeneration = t.generation;
                    HARDEN_CHECK(report, obj->magic == TrackedPayload::kAliveMagic);
                    HARDEN_CHECK(report, obj->id == id && obj->value == val);
                    HARDEN_CHECK(report, pool.Resolve(t) == obj);
                    HARDEN_CHECK(report, constPool.Resolve(t) == obj);
                    if (t.index < kTrackedSlots) {
                        HARDEN_CHECK(report, slotLive[t.index] == 0u);
                        HARDEN_CHECK(report, t.generation > slotLastGen[t.index]);
                        slotLive[t.index] = 1u;
                        slotLastGen[t.index] = t.generation;
                    }
                    OracleEntry entry{t, id, val};
                    HARDEN_CHECK(report, liveList.TryPushBack(entry));
                    ++metrics.acquires;
                    if ((step & 0x3Fu) == 0u) {
                        report.digest.FeedU32(t.index);
                        report.digest.FeedU32(t.generation);
                        report.digest.FeedU64(val);
                    }
                }
            } else if (doRelease) {
                uint32_t pick = 0u;
                (void)rng.NextBound(static_cast<uint32_t>(liveList.Size()), pick);
                const OracleEntry entry = liveList.Data()[pick];
                TrackedPayload* obj = pool.Resolve(entry.ticket);
                HARDEN_CHECK(report, obj != nullptr);
                if (obj != nullptr) {
                    HARDEN_CHECK(report, obj->magic == TrackedPayload::kAliveMagic);
                    HARDEN_CHECK(report, obj->id == entry.id && obj->value == entry.value);
                    HARDEN_CHECK(report, obj->expectedIndex == entry.ticket.index);
                    HARDEN_CHECK(report, obj->expectedGeneration == entry.ticket.generation);
                }
                HARDEN_CHECK(report, pool.Release(entry.ticket));
                HARDEN_CHECK(report, pool.Resolve(entry.ticket) == nullptr);
                HARDEN_CHECK(report, constPool.Resolve(entry.ticket) == nullptr);
                HARDEN_CHECK(report, !pool.Release(entry.ticket));
                ++metrics.releases;
                ++metrics.staleRejects;

                if (entry.ticket.index < kTrackedSlots) {
                    slotLive[entry.ticket.index] = 0u;
                }
                staleRing[staleWrite] = entry.ticket;
                staleWrite = (staleWrite + 1u) % kStaleRingSize;
                if (staleCount < kStaleRingSize) {
                    ++staleCount;
                }
                SwapRemoveResult sr{};
                HARDEN_CHECK(report, liveList.TrySwapRemove(pick, sr));
            } else {
                uint32_t pick = 0u;
                (void)rng.NextBound(static_cast<uint32_t>(liveList.Size()), pick);
                OracleEntry& entry = liveList.Data()[pick];
                TrackedPayload* obj = pool.Resolve(entry.ticket);
                const TrackedPayload* cobj = constPool.Resolve(entry.ticket);
                HARDEN_CHECK(report, obj != nullptr && obj == cobj);
                if (obj != nullptr) {
                    HARDEN_CHECK(report, obj->id == entry.id && obj->value == entry.value);
                    entry.value = Mix64(entry.value ^ step);
                    obj->value = entry.value;
                    const TrackedPayload* recheck = constPool.Resolve(entry.ticket);
                    HARDEN_CHECK(report, recheck == obj && recheck->value == entry.value);
                }
                ++metrics.resolves;
            }

            // Stale / ABA probe on EVERY cycle.
            if (staleCount > 0u) {
                uint32_t spick = 0u;
                (void)rng.NextBound(static_cast<uint32_t>(staleCount), spick);
                const Ticket stale = staleRing[spick];
                const bool isAba = (stale.index < kTrackedSlots) && (slotLive[stale.index] != 0u);
                HARDEN_CHECK(report, pool.Resolve(stale) == nullptr);
                HARDEN_CHECK(report, constPool.Resolve(stale) == nullptr);
                HARDEN_CHECK(report, !pool.Release(stale));
                ++metrics.staleRejects;
                if (isAba) {
                    ++metrics.abaRejects;
                }
            }

            // Periodic forged handle probe.
            if ((step & 0xFFu) == 0u) {
                Ticket forged{};
                forged.index = static_cast<uint32_t>(pool.TotalSlotCount());
                forged.generation = 1u;
                HARDEN_CHECK(report, pool.Resolve(forged) == nullptr);
                HARDEN_CHECK(report, !pool.Release(forged));
                forged.index = 0u;
                forged.generation = 0u;
                HARDEN_CHECK(report, !forged.IsValid());
                HARDEN_CHECK(report, pool.Resolve(forged) == nullptr);
                forged.index = Pool::kInvalidIndex;
                forged.generation = 1u;
                HARDEN_CHECK(report, !forged.IsValid());
                HARDEN_CHECK(report, pool.Resolve(forged) == nullptr);
            }

            // Core invariants every cycle.
            HARDEN_CHECK(report, pool.LiveCount() == liveList.Size());
            HARDEN_CHECK(report, static_cast<int64_t>(pool.LiveCount()) == TrackedPayload::live);
            HARDEN_CHECK(report, pool.TotalSlotCount() == pool.PageCount() * Pool::kSlotsPerPage);
            HARDEN_CHECK(report, pool.LiveCount() + pool.QuarantinedSlotCount() <= pool.TotalSlotCount());
            if (pool.PageCount() > metrics.maxPages) {
                metrics.maxPages = pool.PageCount();
            }
        }

        // Drain all remaining live items in deterministic shuffled order.
        while (liveList.Size() > 0u) {
            uint32_t pick = 0u;
            (void)rng.NextBound(static_cast<uint32_t>(liveList.Size()), pick);
            const OracleEntry entry = liveList.Data()[pick];
            const TrackedPayload* obj = constPool.Resolve(entry.ticket);
            HARDEN_CHECK(report, obj != nullptr && obj->id == entry.id && obj->value == entry.value);
            HARDEN_CHECK(report, pool.Release(entry.ticket));
            HARDEN_CHECK(report, pool.Resolve(entry.ticket) == nullptr);
            ++metrics.releases;
            SwapRemoveResult sr{};
            HARDEN_CHECK(report, liveList.TrySwapRemove(pick, sr));
        }

        // Verify all historical stale tickets still reject after full drain.
        for (size_t i = 0; i < staleCount; ++i) {
            HARDEN_CHECK(report, pool.Resolve(staleRing[i]) == nullptr);
            HARDEN_CHECK(report, !pool.Release(staleRing[i]));
        }

        HARDEN_CHECK(report, pool.LiveCount() == 0u);
        HARDEN_CHECK(report, TrackedPayload::live == 0);
        HARDEN_CHECK(report, TrackedPayload::doubleDestroys == 0u);
        HARDEN_CHECK(report, TrackedPayload::constructed == TrackedPayload::destroyed);
        metrics.totalQuarantined += pool.QuarantinedSlotCount();

        report.digest.FeedU64(metrics.acquires);
        report.digest.FeedU64(metrics.releases);
        report.digest.FeedU64(metrics.resolves);
        report.digest.FeedU64(metrics.abaRejects);
        report.digest.FeedU64(pool.PageCount());
        report.digest.FeedU64(pool.QuarantinedSlotCount());
    }

    // Part 1B: 20,000 cycles on MaxGeneration=16 to drive heavy quarantine & page-table growth (4 -> 8 -> 16).
    TrackedPayload::ResetCounters();
    {
        using SmallGenPool = PagedPool<TrackedPayload, 16u>;
        using Ticket = SmallGenPool::Ticket;
        constexpr uint64_t kQuarantineCycles = 20000u;
        constexpr size_t kWindow = 48u;

        SmallGenPool pool(heap.Context());
        Array<Ticket> liveTickets(heap.Context());
        HARDEN_CHECK(report, liveTickets.Reserve(kWindow));

        Array<Ticket> retiredSamples(heap.Context());
        HARDEN_CHECK(report, retiredSamples.Reserve(256u));

        size_t prevQuarantined = 0u;
        for (uint64_t step = 0; step < kQuarantineCycles; ++step) {
            const bool doAcq = (liveTickets.Size() == 0u) || (liveTickets.Size() < kWindow && (rng.NextU32() & 1u) != 0u);
            if (doAcq) {
                Ticket t{};
                TrackedPayload* p = pool.AcquireWith(t, step + 1u, Mix64(step));
                HARDEN_CHECK(report, p != nullptr && t.IsValid() && t.generation >= 1u && t.generation <= 16u);
                if (p != nullptr) {
                    HARDEN_CHECK(report, liveTickets.TryPushBack(t));
                }
            } else {
                uint32_t pick = 0u;
                (void)rng.NextBound(static_cast<uint32_t>(liveTickets.Size()), pick);
                const Ticket t = liveTickets.Data()[pick];
                HARDEN_CHECK(report, pool.Release(t));
                HARDEN_CHECK(report, pool.Resolve(t) == nullptr);
                if (t.generation == 16u && retiredSamples.Size() < 256u) {
                    HARDEN_CHECK(report, retiredSamples.TryPushBack(t));
                }
                SwapRemoveResult sr{};
                HARDEN_CHECK(report, liveTickets.TrySwapRemove(pick, sr));
            }
            const size_t q = pool.QuarantinedSlotCount();
            HARDEN_CHECK(report, q >= prevQuarantined); // Quarantined count never decreases.
            prevQuarantined = q;
            HARDEN_CHECK(report, pool.LiveCount() == liveTickets.Size());
            HARDEN_CHECK(report, pool.LiveCount() + q <= pool.TotalSlotCount());
        }

        // Verify page-table grew past initial capacity 4 and quarantined slots are permanently dead.
        HARDEN_CHECK(report, pool.PageCount() >= 8u);
        HARDEN_CHECK(report, pool.QuarantinedSlotCount() >= 500u);
        if (pool.PageCount() > metrics.maxPages) {
            metrics.maxPages = pool.PageCount();
        }
        metrics.totalQuarantined += pool.QuarantinedSlotCount();

        for (size_t i = 0; i < retiredSamples.Size(); ++i) {
            const Ticket base = retiredSamples.Data()[i];
            for (uint32_t g = 0u; g <= 17u; ++g) {
                Ticket probe{base.index, g};
                HARDEN_CHECK(report, pool.Resolve(probe) == nullptr);
                HARDEN_CHECK(report, !pool.Release(probe));
            }
        }

        report.digest.FeedU64(pool.PageCount());
        report.digest.FeedU64(pool.QuarantinedSlotCount());
        report.digest.FeedU64(pool.LiveCount());
        // Intentionally destroy pool with remaining live items to prove destructor cleans up all.
    }

    HARDEN_CHECK(report, TrackedPayload::live == 0);
    HARDEN_CHECK(report, TrackedPayload::doubleDestroys == 0u);
    HARDEN_CHECK(report, TrackedPayload::constructed == TrackedPayload::destroyed);
    HARDEN_CHECK(report, heap.ActiveCount() == activeBefore);
    HARDEN_CHECK(report, heap.ActiveBytes() == bytesBefore);
}

// ---------------------------------------------------------------------------
// Suite 2: Exact Generation Wrap & Permanent Quarantine Boundary
// ---------------------------------------------------------------------------
struct WrapMetrics {
    uint64_t fullWrapSteps = 0;
    uint64_t quarantinedVerified = 0;
    uint64_t staleProbesRejected = 0;
};

template <uint32_t MaxGen>
void VerifyExactWrapLimit(HeapAllocator& heap, SuiteReport& report, WrapMetrics& metrics) noexcept {
    TrackedPayload::ResetCounters();
    {
        using Pool = PagedPool<TrackedPayload, MaxGen>;
        using Ticket = typename Pool::Ticket;
        Pool pool(heap.Context());
        const Pool& constPool = pool;

        // Acquire slot 0 and slot 1 (sentinel canary on slot 1).
        Ticket t0{};
        TrackedPayload* p0 = pool.AcquireWith(t0, 1u, UINT64_C(0x1111));
        HARDEN_CHECK(report, p0 != nullptr && t0.index == 0u && t0.generation == 1u);

        Ticket sentinel{};
        TrackedPayload* pSentinel = pool.AcquireWith(sentinel, 999u, UINT64_C(0x5E4714E1));
        HARDEN_CHECK(report, pSentinel != nullptr && sentinel.index == 1u && sentinel.generation == 1u);
        HARDEN_CHECK(report, pool.Release(t0));

        // Exhaust generations 2 .. MaxGen on slot 0.
        for (uint32_t g = 2u; g <= MaxGen; ++g) {
            Ticket t{};
            TrackedPayload* p = pool.AcquireWith(t, g, Mix64(g));
            HARDEN_CHECK(report, p == p0);
            HARDEN_CHECK(report, t.index == 0u && t.generation == g);
            HARDEN_CHECK(report, pool.QuarantinedSlotCount() == 0u);

            // Immediately verify previous generation is stale (with real poolId to test generation guard).
            Ticket prev{0u, g - 1u, pool.PoolId()};
            HARDEN_CHECK(report, pool.Resolve(prev) == nullptr);
            HARDEN_CHECK(report, !pool.Release(prev));
            ++metrics.staleProbesRejected;

            // Sentinel slot 1 must remain completely untouched.
            if ((g & 0xFFu) == 0u || g == MaxGen) {
                const TrackedPayload* s = constPool.Resolve(sentinel);
                HARDEN_CHECK(report, s == pSentinel && s != nullptr && s->value == UINT64_C(0x5E4714E1));
            }
            HARDEN_CHECK(report, pool.Release(t));
            ++metrics.fullWrapSteps;
        }

        // Next acquire MUST quarantine slot 0 and allocate slot 2 (since slot 1 holds sentinel).
        Ticket afterWrap{};
        TrackedPayload* pAfter = pool.AcquireWith(afterWrap, 7777u, UINT64_C(0xAF7E2));
        HARDEN_CHECK(report, pAfter != nullptr && pAfter != p0);
        HARDEN_CHECK(report, afterWrap.index == 2u && afterWrap.generation == 1u);
        HARDEN_CHECK(report, pool.QuarantinedSlotCount() == 1u);
        ++metrics.quarantinedVerified;

        // Exhaustive boundary generation sweep on quarantined slot 0 (with live poolId and zero poolId).
        const uint32_t probeGens[] = {
            0u, 1u, 2u, MaxGen > 1u ? MaxGen - 1u : 1u, MaxGen,
            MaxGen < 0xFFFFFFFFu ? MaxGen + 1u : 0xFFFFFFFFu,
            0x7FFFFFFFu, 0xFFFFFFFFu
        };
        for (size_t i = 0; i < sizeof(probeGens) / sizeof(probeGens[0]); ++i) {
            Ticket forged{0u, probeGens[i], pool.PoolId()};
            HARDEN_CHECK(report, pool.Resolve(forged) == nullptr);
            HARDEN_CHECK(report, constPool.Resolve(forged) == nullptr);
            HARDEN_CHECK(report, !pool.Release(forged));
            Ticket forgedZeroPool{0u, probeGens[i]};
            HARDEN_CHECK(report, pool.Resolve(forgedZeroPool) == nullptr);
            HARDEN_CHECK(report, !pool.Release(forgedZeroPool));
            ++metrics.staleProbesRejected;
        }

        // Sentinel & new slot still valid.
        HARDEN_CHECK(report, constPool.Resolve(sentinel) == pSentinel);
        HARDEN_CHECK(report, constPool.Resolve(afterWrap) == pAfter);

        report.digest.FeedU32(MaxGen);
        report.digest.FeedU32(afterWrap.index);
        report.digest.FeedU32(afterWrap.generation);
        report.digest.FeedU64(pool.QuarantinedSlotCount());
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);
    HARDEN_CHECK(report, TrackedPayload::doubleDestroys == 0u);
}

void RunSuiteGenWrap(HeapAllocator& heap, SuiteReport& report, WrapMetrics& metrics) noexcept {
    const uint64_t activeBefore = heap.ActiveCount();
    const uint64_t bytesBefore = heap.ActiveBytes();

    // 2A: MaxGeneration = 1 (single-use slots): exhaust entire Page 0 -> quarantine all 64 -> open Page 1.
    TrackedPayload::ResetCounters();
    {
        using OneShotPool = PagedPool<TrackedPayload, 1u>;
        using Ticket = OneShotPool::Ticket;
        OneShotPool pool(heap.Context());
        FixedArray<Ticket, OneShotPool::kSlotsPerPage> page0Tickets{};

        for (uint32_t i = 0; i < OneShotPool::kSlotsPerPage; ++i) {
            Ticket t{};
            TrackedPayload* p = pool.AcquireWith(t, i, Mix64(i));
            HARDEN_CHECK(report, p != nullptr && t.index == i && t.generation == 1u);
            page0Tickets[i] = t;
        }
        HARDEN_CHECK(report, pool.PageCount() == 1u && pool.LiveCount() == 64u && pool.QuarantinedSlotCount() == 0u);

        for (uint32_t i = 0; i < OneShotPool::kSlotsPerPage; ++i) {
            HARDEN_CHECK(report, pool.Release(page0Tickets[i]));
        }
        HARDEN_CHECK(report, pool.LiveCount() == 0u);

        // Next acquire scans all 64 slots of page 0, quarantines all 64, and appends page 1!
        Ticket page1First{};
        TrackedPayload* p64 = pool.AcquireWith(page1First, 64u, UINT64_C(0x64));
        HARDEN_CHECK(report, p64 != nullptr);
        HARDEN_CHECK(report, page1First.index == 64u && page1First.generation == 1u);
        HARDEN_CHECK(report, pool.PageCount() == 2u);
        HARDEN_CHECK(report, pool.QuarantinedSlotCount() == 64u);
        HARDEN_CHECK(report, pool.LiveCount() == 1u);
        metrics.quarantinedVerified += 64u;

        // Every single page-0 ticket (gen 0, 1, 2) must fail.
        for (uint32_t i = 0; i < OneShotPool::kSlotsPerPage; ++i) {
            HARDEN_CHECK(report, pool.Resolve(page0Tickets[i]) == nullptr);
            HARDEN_CHECK(report, !pool.Release(page0Tickets[i]));
            Ticket bumped{i, 2u};
            HARDEN_CHECK(report, pool.Resolve(bumped) == nullptr);
            metrics.staleProbesRejected += 2u;
        }
        report.digest.FeedU64(pool.PageCount());
        report.digest.FeedU64(pool.QuarantinedSlotCount());
        report.digest.FeedU32(page1First.index);
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);

    // 2B: Exact wrap limits for small, byte, FULL 16-bit (0xFFFFu), and 32-bit-ticket (0x10000u) MaxGeneration!
    VerifyExactWrapLimit<2u>(heap, report, metrics);
    VerifyExactWrapLimit<3u>(heap, report, metrics);
    VerifyExactWrapLimit<255u>(heap, report, metrics);
    VerifyExactWrapLimit<0xFFFFu>(heap, report, metrics);
    VerifyExactWrapLimit<0x10000u>(heap, report, metrics);

    // 2B-2: Multi-page full retirement (2 full pages = 128 slots retired -> Page 3 opened cleanly).
    TrackedPayload::ResetCounters();
    {
        using TwoGenPool = PagedPool<TrackedPayload, 2u>;
        using Ticket = TwoGenPool::Ticket;
        TwoGenPool pool(heap.Context());
        FixedArray<Ticket, 128u> gen1{};
        for (uint32_t i = 0u; i < 128u; ++i) {
            HARDEN_CHECK(report, pool.AcquireWith(gen1[i], i, Mix64(i)) != nullptr && gen1[i].generation == 1u);
        }
        HARDEN_CHECK(report, pool.PageCount() == 2u && pool.LiveCount() == 128u);
        for (uint32_t i = 0u; i < 128u; ++i) {
            HARDEN_CHECK(report, pool.Release(gen1[i]));
        }
        FixedArray<Ticket, 128u> gen2{};
        for (uint32_t i = 0u; i < 128u; ++i) {
            HARDEN_CHECK(report, pool.AcquireWith(gen2[i], 1000u + i, Mix64(1000u + i)) != nullptr &&
                                     gen2[i].index == i && gen2[i].generation == 2u);
        }
        for (uint32_t i = 0u; i < 128u; ++i) {
            HARDEN_CHECK(report, pool.Release(gen2[i]));
        }
        HARDEN_CHECK(report, pool.QuarantinedSlotCount() == 128u && pool.LiveCount() == 0u);
        Ticket page2First{};
        HARDEN_CHECK(report, pool.AcquireWith(page2First, 9999u, UINT64_C(0x9999)) != nullptr &&
                                 page2First.index == 128u && page2First.generation == 1u && pool.PageCount() == 3u);
        for (uint32_t i = 0u; i < 128u; ++i) {
            HARDEN_CHECK(report, pool.Resolve(gen1[i]) == nullptr && pool.Resolve(gen2[i]) == nullptr);
            Ticket forged{i, 3u, pool.PoolId()};
            HARDEN_CHECK(report, pool.Resolve(forged) == nullptr && !pool.Release(forged));
            metrics.staleProbesRejected += 2u;
        }
        metrics.quarantinedVerified += 128u;
        report.digest.FeedU64(pool.PageCount());
        report.digest.FeedU64(pool.QuarantinedSlotCount());
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);

    // 2C: MaxGeneration = UINT32_MAX (0xFFFFFFFFu) — verify no 32-bit overflow & forged max-gen rejection.
    TrackedPayload::ResetCounters();
    {
        using Max32Pool = PagedPool<TrackedPayload, 0xFFFFFFFFu>;
        using Ticket = Max32Pool::Ticket;
        Max32Pool pool(heap.Context());
        Ticket t{};
        TrackedPayload* p = pool.AcquireWith(t, 1u, 2u);
        HARDEN_CHECK(report, p != nullptr && t.index == 0u && t.generation == 1u);
        Ticket forgedMax{0u, 0xFFFFFFFFu};
        HARDEN_CHECK(report, pool.Resolve(forgedMax) == nullptr);
        HARDEN_CHECK(report, !pool.Release(forgedMax));
        ++metrics.staleProbesRejected;
        HARDEN_CHECK(report, pool.Release(t));
        report.digest.FeedU32(t.generation);
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);

    HARDEN_CHECK(report, heap.ActiveCount() == activeBefore);
    HARDEN_CHECK(report, heap.ActiveBytes() == bytesBefore);
}

// ---------------------------------------------------------------------------
// Suite 3: Adversarial ABA, Malformed Tickets, Cross-Pool, Alignment & OOM
// ---------------------------------------------------------------------------
struct AbaMetrics {
    uint64_t abaChainDepth = 0;
    uint64_t malformedRejects = 0;
    uint64_t oomInjections = 0;
    uint64_t alignedChecked = 0;
};

void RunSuiteAbaAndOom(HeapAllocator& heap, SuiteReport& report, AbaMetrics& metrics) noexcept {
    const uint64_t activeBefore = heap.ActiveCount();
    const uint64_t bytesBefore = heap.ActiveBytes();

    // 3A: 512-deep same-address ABA chain on slot 0, checking ALL prior tickets after every reuse.
    TrackedPayload::ResetCounters();
    {
        using Pool = PagedPool<TrackedPayload>;
        using Ticket = Pool::Ticket;
        constexpr uint32_t kDepth = 512u;

        Pool pool(heap.Context());
        const Pool& constPool = pool;
        Array<Ticket> history(heap.Context());
        HARDEN_CHECK(report, history.Reserve(kDepth));

        TrackedPayload* firstAddress = nullptr;
        for (uint32_t g = 1u; g <= kDepth; ++g) {
            Ticket t{};
            const uint64_t marker = Mix64(UINT64_C(0xABA00000) + g);
            TrackedPayload* p = pool.AcquireWith(t, g, marker);
            HARDEN_CHECK(report, p != nullptr && t.index == 0u && t.generation == g);
            if (g == 1u) {
                firstAddress = p;
            } else {
                HARDEN_CHECK(report, p == firstAddress); // True same-address ABA reuse!
            }

            // Probe ALL prior tickets (0, 1..g-1) AND future ticket (0, g+1).
            for (size_t h = 0; h < history.Size(); ++h) {
                HARDEN_CHECK(report, pool.Resolve(history.Data()[h]) == nullptr);
                HARDEN_CHECK(report, constPool.Resolve(history.Data()[h]) == nullptr);
                HARDEN_CHECK(report, !pool.Release(history.Data()[h]));
            }
            Ticket future{0u, g + 1u};
            HARDEN_CHECK(report, pool.Resolve(future) == nullptr);
            HARDEN_CHECK(report, !pool.Release(future));

            // Current occupant must remain untouched.
            HARDEN_CHECK(report, pool.LiveCount() == 1u);
            HARDEN_CHECK(report, pool.Resolve(t) == p && p != nullptr && p->value == marker);
            HARDEN_CHECK(report, history.TryPushBack(t));
            HARDEN_CHECK(report, pool.Release(t));
            ++metrics.abaChainDepth;
        }
        report.digest.FeedU64(metrics.abaChainDepth);
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);

    // 3B: Malformed ticket matrix on empty, single-page, and multi-page pools.
    TrackedPayload::ResetCounters();
    {
        using Pool = PagedPool<TrackedPayload>;
        using Ticket = Pool::Ticket;
        Pool pool(heap.Context());
        const Pool& constPool = pool;

        const Ticket badEmpty[] = {
            Ticket{},
            Ticket{Pool::kInvalidIndex, 1u},
            Ticket{Pool::kInvalidIndex, 0xFFFFu},
            Ticket{Pool::kInvalidIndex, 0xFFFFFFFFu},
            Ticket{0u, 0u},
            Ticket{0u, 1u},
            Ticket{1u, 0u},
            Ticket{64u, 1u},
            Ticket{0x7FFFFFFFu, 1u},
            Ticket{0xFFFFFFFEu, 1u},
        };
        for (size_t i = 0; i < sizeof(badEmpty) / sizeof(badEmpty[0]); ++i) {
            HARDEN_CHECK(report, pool.Resolve(badEmpty[i]) == nullptr);
            HARDEN_CHECK(report, constPool.Resolve(badEmpty[i]) == nullptr);
            HARDEN_CHECK(report, !pool.Release(badEmpty[i]));
            ++metrics.malformedRejects;
        }

        // Populate 2 pages (128 slots) and probe exact boundary indices (128, 129, 0xFFFFFFFE, kInvalidIndex)
        // plus gen=0 and gen=0xFFFFFFFF on live slot 0.
        Ticket t0{};
        HARDEN_CHECK(report, pool.AcquireWith(t0, 0u, 100u) != nullptr);
        for (uint32_t i = 1u; i < 128u; ++i) {
            Ticket ti{};
            HARDEN_CHECK(report, pool.AcquireWith(ti, i, i * 10u) != nullptr);
        }
        HARDEN_CHECK(report, pool.PageCount() == 2u && pool.TotalSlotCount() == 128u);

        const Ticket badFull[] = {
            Ticket{},
            Ticket{0u, 0u},
            Ticket{0u, 2u},
            Ticket{0u, 0xFFFFu},
            Ticket{0u, 0xFFFFFFFFu},
            Ticket{127u, 0u},
            Ticket{127u, 2u},
            Ticket{128u, 1u},
            Ticket{129u, 1u},
            Ticket{0x7FFFFFFFu, 1u},
            Ticket{0xFFFFFFFEu, 1u},
            Ticket{Pool::kInvalidIndex, 1u},
        };
        for (size_t i = 0; i < sizeof(badFull) / sizeof(badFull[0]); ++i) {
            HARDEN_CHECK(report, pool.Resolve(badFull[i]) == nullptr);
            HARDEN_CHECK(report, constPool.Resolve(badFull[i]) == nullptr);
            HARDEN_CHECK(report, !pool.Release(badFull[i]));
            ++metrics.malformedRejects;
        }
        HARDEN_CHECK(report, pool.LiveCount() == 128u);
        HARDEN_CHECK(report, pool.Resolve(t0) != nullptr && pool.Resolve(t0)->value == 100u);
        report.digest.FeedU64(metrics.malformedRejects);
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);

    // 3C: Cross-pool isolation & live-object destructor teardown across 3 pages.
    TrackedPayload::ResetCounters();
    {
        using Pool = PagedPool<TrackedPayload>;
        using Ticket = Pool::Ticket;
        Pool poolA(heap.Context());
        Pool poolB(heap.Context());

        Ticket a0{};
        Ticket b0{};
        TrackedPayload* pa = poolA.AcquireWith(a0, 1u, UINT64_C(0xAAAA));
        TrackedPayload* pb = poolB.AcquireWith(b0, 2u, UINT64_C(0xBBBB));
        HARDEN_CHECK(report, pa != nullptr && pb != nullptr && pa != pb);
        HARDEN_CHECK(report, a0.index == b0.index && a0.generation == b0.generation && a0 != b0);
        HARDEN_CHECK(report, poolA.PoolId() != poolB.PoolId() && a0.poolId == poolA.PoolId() &&
                                 b0.poolId == poolB.PoolId());
        HARDEN_CHECK(report, poolB.Resolve(a0) == nullptr && !poolB.Release(a0));
        HARDEN_CHECK(report, poolA.Resolve(b0) == nullptr && !poolA.Release(b0));
        HARDEN_CHECK(report, poolA.Release(a0));
        HARDEN_CHECK(report, poolA.Resolve(a0) == nullptr);
        HARDEN_CHECK(report, poolB.Resolve(b0) == pb && pb != nullptr && pb->value == UINT64_C(0xBBBB));

        // Pool C: leave 173 live objects across 3 pages on scope exit.
        Pool poolC(heap.Context());
        for (uint32_t i = 0u; i < 173u; ++i) {
            Ticket tc{};
            HARDEN_CHECK(report, poolC.AcquireWith(tc, i, Mix64(i)) != nullptr);
        }
        HARDEN_CHECK(report, poolC.PageCount() == 3u && poolC.LiveCount() == 173u);
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);
    HARDEN_CHECK(report, TrackedPayload::doubleDestroys == 0u);

    // 3D: Over-aligned (64-byte) non-trivial payload type across 4 pages (200 slots).
    OverAlignedPayload::live = 0;
    {
        using AlignedPool = PagedPool<OverAlignedPayload>;
        using Ticket = AlignedPool::Ticket;
        AlignedPool pool(heap.Context());
        Array<Ticket> tickets(heap.Context());
        HARDEN_CHECK(report, tickets.Reserve(200u));

        for (uint64_t i = 0u; i < 200u; ++i) {
            Ticket t{};
            OverAlignedPayload* p = pool.AcquireWith(t, i + 1u);
            HARDEN_CHECK(report, p != nullptr && t.IsValid());
            HARDEN_CHECK(report, (reinterpret_cast<uintptr_t>(p) % 64u) == 0u);
            if (p != nullptr) {
                HARDEN_CHECK(report, p->magic == OverAlignedPayload::kMagic && p->tag == i + 1u);
                HARDEN_CHECK(report, tickets.TryPushBack(t));
                ++metrics.alignedChecked;
            }
        }
        HARDEN_CHECK(report, pool.PageCount() == 4u && OverAlignedPayload::live == 200);
        // Release every second item and reacquire to check alignment on reused slots.
        for (size_t i = 0; i < tickets.Size(); i += 2u) {
            HARDEN_CHECK(report, pool.Release(tickets.Data()[i]));
            Ticket reused{};
            OverAlignedPayload* p = pool.AcquireWith(reused, 1000u + i);
            HARDEN_CHECK(report, p != nullptr && reused.index == tickets.Data()[i].index && reused.generation == 2u);
            HARDEN_CHECK(report, (reinterpret_cast<uintptr_t>(p) % 64u) == 0u);
            HARDEN_CHECK(report, pool.Resolve(tickets.Data()[i]) == nullptr);
            ++metrics.alignedChecked;
        }
        report.digest.FeedU64(metrics.alignedChecked);
    }
    HARDEN_CHECK(report, OverAlignedPayload::live == 0);

    // 3E: Invalid allocator & OOM failure injection across initial page, Page** resize (4->8, 8->16), and recovery.
    TrackedPayload::ResetCounters();
    {
        using Pool = PagedPool<TrackedPayload>;
        using Ticket = Pool::Ticket;

        // Default-constructed pool (invalid AllocatorContext).
        Pool invalidPool{};
        Ticket badT{};
        HARDEN_CHECK(report, invalidPool.Acquire(badT) == nullptr);
        HARDEN_CHECK(report, invalidPool.AcquireWith(badT, 1u, 2u) == nullptr);
        HARDEN_CHECK(report, !badT.IsValid());
        HARDEN_CHECK(report, invalidPool.Resolve(Ticket{0u, 1u}) == nullptr);
        HARDEN_CHECK(report, !invalidPool.Release(Ticket{0u, 1u}));
        HARDEN_CHECK(report, invalidPool.LiveCount() == 0u && invalidPool.PageCount() == 0u);

        FaultAllocator fault(heap);
        {
            Pool pool(fault.Context());

            // Fail attempt 1: Page** table allocation.
            fault.FailNext();
            Ticket tFail1{};
            HARDEN_CHECK(report, pool.AcquireWith(tFail1, 1u, 1u) == nullptr);
            HARDEN_CHECK(report, !tFail1.IsValid());
            HARDEN_CHECK(report, pool.PageCount() == 0u && pool.LiveCount() == 0u && TrackedPayload::live == 0);
            ++metrics.oomInjections;

            // Fail attempt 2: Page 0 allocation after Page** table succeeds.
            fault.FailAfter(1u);
            Ticket tFail2{};
            HARDEN_CHECK(report, pool.AcquireWith(tFail2, 2u, 2u) == nullptr);
            HARDEN_CHECK(report, !tFail2.IsValid());
            HARDEN_CHECK(report, pool.PageCount() == 0u && pool.LiveCount() == 0u && TrackedPayload::live == 0);
            ++metrics.oomInjections;

            // Recover and fill 4 full pages (256 slots = initial m_pageCapacity).
            fault.AllowAll();
            Array<Ticket> saved(heap.Context());
            HARDEN_CHECK(report, saved.Reserve(600u));
            for (uint32_t i = 0u; i < 256u; ++i) {
                Ticket t{};
                TrackedPayload* p = pool.AcquireWith(t, i + 1u, Mix64(i + 1u));
                HARDEN_CHECK(report, p != nullptr && t.index == i && t.generation == 1u);
                HARDEN_CHECK(report, saved.TryPushBack(t));
            }
            HARDEN_CHECK(report, pool.PageCount() == 4u && pool.LiveCount() == 256u);

            // Fail Page** growth from capacity 4 -> 8 (next allocation).
            fault.FailNext();
            Ticket tFailResize{};
            HARDEN_CHECK(report, pool.AcquireWith(tFailResize, 257u, 257u) == nullptr);
            HARDEN_CHECK(report, !tFailResize.IsValid());
            HARDEN_CHECK(report, pool.PageCount() == 4u && pool.LiveCount() == 256u);
            ++metrics.oomInjections;

            // Verify all 256 existing tickets survived OOM intact.
            for (uint32_t i = 0u; i < 256u; ++i) {
                const TrackedPayload* p = pool.Resolve(saved.Data()[i]);
                HARDEN_CHECK(report, p != nullptr && p->id == i + 1u && p->value == Mix64(i + 1u));
            }

            // Fail Page 4 storage right AFTER Page** grows 4 -> 8!
            fault.FailAfter(1u);
            Ticket tFailPage4{};
            HARDEN_CHECK(report, pool.AcquireWith(tFailPage4, 257u, 257u) == nullptr);
            HARDEN_CHECK(report, !tFailPage4.IsValid());
            HARDEN_CHECK(report, pool.PageCount() == 4u && pool.LiveCount() == 256u);
            ++metrics.oomInjections;

            // Recover: fill pages 5..8 (slots 256..511), then inject failure at 8 -> 16 boundary.
            fault.AllowAll();
            for (uint32_t i = 256u; i < 512u; ++i) {
                Ticket t{};
                TrackedPayload* p = pool.AcquireWith(t, i + 1u, Mix64(i + 1u));
                HARDEN_CHECK(report, p != nullptr && t.index == i && t.generation == 1u);
                HARDEN_CHECK(report, saved.TryPushBack(t));
            }
            HARDEN_CHECK(report, pool.PageCount() == 8u && pool.LiveCount() == 512u);

            fault.FailNext();
            Ticket tFail16{};
            HARDEN_CHECK(report, pool.AcquireWith(tFail16, 513u, 513u) == nullptr);
            HARDEN_CHECK(report, pool.PageCount() == 8u && pool.LiveCount() == 512u);
            ++metrics.oomInjections;

            fault.AllowAll();
            Ticket t512{};
            TrackedPayload* p512 = pool.AcquireWith(t512, 513u, Mix64(513u));
            HARDEN_CHECK(report, p512 != nullptr && t512.index == 512u && t512.generation == 1u);
            HARDEN_CHECK(report, pool.PageCount() == 9u && pool.LiveCount() == 513u);
            HARDEN_CHECK(report, fault.InjectedFailures() == 5u);
            report.digest.FeedU64(fault.InjectedFailures());
            report.digest.FeedU64(pool.PageCount());

            // R7 failed AcquireWith must clear a pre-populated valid outTicket (both OOM and invalid pool).
            Ticket preFilled = saved.Data()[0];
            HARDEN_CHECK(report, preFilled.IsValid());
            Ticket invalidOut = preFilled;
            HARDEN_CHECK(report, invalidPool.AcquireWith(invalidOut, 7u, 8u) == nullptr && !invalidOut.IsValid());
            // Fill remaining slots of page 9 (slots 513..575) then inject OOM on page 10.
            for (uint32_t i = 513u; i < 576u; ++i) {
                Ticket fillT{};
                HARDEN_CHECK(report, pool.AcquireWith(fillT, i + 1u, Mix64(i + 1u)) != nullptr);
            }
            fault.FailNext();
            Ticket oomCleared = preFilled;
            HARDEN_CHECK(report, pool.AcquireWith(oomCleared, 600u, 600u) == nullptr && !oomCleared.IsValid());
            fault.AllowAll();
            HARDEN_CHECK(report, pool.Resolve(preFilled) != nullptr && pool.Resolve(preFilled)->id == 1u);
            ++metrics.oomInjections;
        }
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0);

    // 3F: Same-address placement-new PagedPool ABA, re-entrant PagedPool destructor (Release & DestroyAll),
    //     and misaligned allocator rejection on both page-table and page allocations (R7).
    {
        using Pool = PagedPool<TrackedPayload, 2u>;
        using Ticket = Pool::Ticket;
        alignas(Pool) unsigned char rawPoolBuf[sizeof(Pool)] = {};
        Ticket tFirst{};
        uint16_t firstPoolId = 0u;
        {
            Pool* p1 = ::new (static_cast<void*>(rawPoolBuf)) Pool(heap.Context());
            firstPoolId = p1->PoolId();
            TrackedPayload* obj1 = p1->AcquireWith(tFirst, 11u, UINT64_C(0x1111));
            HARDEN_CHECK(report, obj1 != nullptr && tFirst.IsValid() && tFirst.index == 0u &&
                                     tFirst.generation == 1u && tFirst.poolId == firstPoolId);
            p1->~Pool();
        }
        {
            Pool* p2 = ::new (static_cast<void*>(rawPoolBuf)) Pool(heap.Context());
            Ticket tSecond{};
            TrackedPayload* obj2 = p2->AcquireWith(tSecond, 22u, UINT64_C(0x2222));
            HARDEN_CHECK(report, obj2 != nullptr && tSecond.index == 0u && tSecond.generation == 1u &&
                                     p2->PoolId() != firstPoolId && tFirst != tSecond);
            // Stale ticket from destroyed pool at identical address must be rejected!
            HARDEN_CHECK(report, p2->Resolve(tFirst) == nullptr && !p2->Release(tFirst));
            HARDEN_CHECK(report, p2->Resolve(tSecond) == obj2 && obj2->value == UINT64_C(0x2222));
            p2->~Pool();
        }
        HARDEN_CHECK(report, TrackedPayload::live == 0);

        // Re-entrant destructor during both Release() (including final-gen quarantine) and ~PagedPool() DestroyAll().
        struct ReentrantItem;
        using RePool = PagedPool<ReentrantItem, 1u>;
        struct ReentrantItem {
            RePool* owner = nullptr;
            RePool::Ticket self{};
            int* dtorCount = nullptr;
            bool* sawResolveNull = nullptr;
            bool* sawReleaseFalse = nullptr;
            size_t* sawLive = nullptr;
            ~ReentrantItem() noexcept {
                if (dtorCount != nullptr) {
                    ++(*dtorCount);
                }
                if (owner != nullptr && self.IsValid()) {
                    if (sawLive != nullptr) {
                        *sawLive = owner->LiveCount();
                    }
                    if (sawResolveNull != nullptr) {
                        *sawResolveNull = (owner->Resolve(self) == nullptr);
                    }
                    if (sawReleaseFalse != nullptr) {
                        *sawReleaseFalse = !owner->Release(self);
                    }
                }
            }
        };
        int dtor1 = 0, dtor2 = 0;
        bool resNull1 = false, relFalse1 = false, resNull2 = false, relFalse2 = false;
        size_t live1 = 99u, live2 = 99u;
        {
            RePool rePool(heap.Context());
            RePool::Ticket tk1{};
            RePool::Ticket tk2{};
            ReentrantItem* it1 = rePool.Acquire(tk1);
            ReentrantItem* it2 = rePool.Acquire(tk2);
            HARDEN_CHECK(report, it1 != nullptr && it2 != nullptr && rePool.LiveCount() == 2u);
            it1->owner = &rePool;
            it1->self = tk1;
            it1->dtorCount = &dtor1;
            it1->sawResolveNull = &resNull1;
            it1->sawReleaseFalse = &relFalse1;
            it1->sawLive = &live1;
            HARDEN_CHECK(report, rePool.Release(tk1));
            HARDEN_CHECK(report, dtor1 == 1 && resNull1 && relFalse1 && live1 == 1u &&
                                     rePool.QuarantinedSlotCount() == 1u && rePool.LiveCount() == 1u);

            it2->owner = &rePool;
            it2->self = tk2;
            it2->dtorCount = &dtor2;
            it2->sawResolveNull = &resNull2;
            it2->sawReleaseFalse = &relFalse2;
            it2->sawLive = &live2;
        }
        HARDEN_CHECK(report, dtor2 == 1 && resNull2 && relFalse2 && live2 == 0u);

        // Misaligned allocator rejected on both table alloc (budget=0) and page alloc (budget=1).
        for (uint64_t budget = 0u; budget < 2u; ++budget) {
            MisalignedAllocator misalign(heap, budget);
            {
                PagedPool<OverAlignedPayload, 2u> badPool(misalign.Context());
                PagedPool<OverAlignedPayload, 2u>::Ticket bt{0u, 1u, badPool.PoolId()};
                HARDEN_CHECK(report, badPool.AcquireWith(bt, UINT64_C(42)) == nullptr && !bt.IsValid() &&
                                         badPool.PageCount() == 0u && badPool.LiveCount() == 0u);
            }
            HARDEN_CHECK(report, misalign.IsBalanced());
        }
        report.digest.FeedU64(static_cast<uint64_t>(dtor1 + dtor2));
    }
    HARDEN_CHECK(report, OverAlignedPayload::live == 0);
    HARDEN_CHECK(report, heap.ActiveCount() == activeBefore);
    HARDEN_CHECK(report, heap.ActiveBytes() == bytesBefore);
}

// ---------------------------------------------------------------------------
// Suite 4: LeaseSpace Generational Tokens & SlabAllocator Pool Hardening
// ---------------------------------------------------------------------------
struct LeaseSlabMetrics {
    uint64_t leaseFrames = 0;
    uint64_t leaseRejects = 0;
    uint64_t zeroSizeEndVerified = 0;
    uint64_t slabOps = 0;
    uint64_t slabBadFreesRejected = 0;
};

void RunSuiteLeaseAndSlab(uint64_t seed, HeapAllocator& heap, SuiteReport& report,
                          LeaseSlabMetrics& metrics) noexcept {
    const uint64_t activeBefore = heap.ActiveCount();
    const uint64_t bytesBefore = heap.ActiveBytes();
    Pcg32 rng(seed, 0x4004u);

    // 4A: LeaseSpace 10,000 frames + same-address ABA + tampered/forged/cross-space leases + OOM.
    {
        LeaseSpace spaceA(heap.Context(), 2048u, 2048u);
        LeaseSpace spaceB(heap.Context(), 512u, 512u);
        HARDEN_CHECK(report, spaceA.IsValid() && spaceB.IsValid());

        // Frame allocation before first BeginFrame must fail.
        LeaseSpace::Lease preLease{};
        HARDEN_CHECK(report, !spaceA.AllocateFrame(32u, 8u, preLease));
        HARDEN_CHECK(report, !preLease.IsValid());
        ++metrics.leaseRejects;

        // Invalid alignments & overflow requests.
        HARDEN_CHECK(report, spaceA.BeginFrame());
        HARDEN_CHECK(report, spaceB.BeginFrame());
        const size_t badAligns[] = {0u, 3u, 5u, 128u, 256u};
        for (size_t i = 0; i < sizeof(badAligns) / sizeof(badAligns[0]); ++i) {
            LeaseSpace::Lease tmp{};
            HARDEN_CHECK(report, !spaceA.AllocateFrame(16u, badAligns[i], tmp));
            HARDEN_CHECK(report, !spaceA.AllocateCrossFrame(16u, badAligns[i], tmp));
            metrics.leaseRejects += 2u;
        }
        {
            LeaseSpace::Lease ovf{};
            HARDEN_CHECK(report, !spaceA.AllocateFrame(SIZE_MAX, 8u, ovf));
            HARDEN_CHECK(report, !spaceA.AllocateFrame(SIZE_MAX - 32u, 8u, ovf));
            HARDEN_CHECK(report, !spaceA.AllocateCrossFrame(SIZE_MAX - 16u, 8u, ovf));
            metrics.leaseRejects += 3u;
        }

        // Same-address Frame ABA across epochs.
        LeaseSpace::Lease f1{};
        HARDEN_CHECK(report, spaceA.AllocateFrame(64u, 16u, f1));
        void* f1Ptr = spaceA.Resolve(f1);
        HARDEN_CHECK(report, f1Ptr != nullptr);
        memset(f1Ptr, 0x11, 64u);

        HARDEN_CHECK(report, spaceA.BeginFrame());
        LeaseSpace::Lease f2{};
        HARDEN_CHECK(report, spaceA.AllocateFrame(64u, 16u, f2));
        void* f2Ptr = spaceA.Resolve(f2);
        HARDEN_CHECK(report, f2Ptr == f1Ptr); // Exact same address reused!
        memset(f2Ptr, 0x22, 64u);

        // Stale frame lease f1 pointing to f2's exact address must be rejected without touching f2!
        HARDEN_CHECK(report, spaceA.Resolve(f1) == nullptr);
        HARDEN_CHECK(report, !spaceA.Release(f1));
        HARDEN_CHECK(report, spaceA.FrameLeaseCount() == 1u);
        HARDEN_CHECK(report, spaceA.Resolve(f2) == f2Ptr);
        HARDEN_CHECK(report, static_cast<unsigned char*>(f2Ptr)[0] == 0x22u);
        metrics.leaseRejects += 2u;

        // Same-address Cross-Frame ABA after Release + ResetCrossFrameIfIdle.
        LeaseSpace::Lease c1{};
        HARDEN_CHECK(report, spaceA.AllocateCrossFrame(64u, 32u, c1));
        void* c1Ptr = spaceA.Resolve(c1);
        HARDEN_CHECK(report, c1Ptr != nullptr && (reinterpret_cast<uintptr_t>(c1Ptr) % 32u) == 0u);
        memset(c1Ptr, 0x33, 64u);
        HARDEN_CHECK(report, !spaceA.ResetCrossFrameIfIdle()); // Active cross lease blocks reset!
        ++metrics.leaseRejects;
        HARDEN_CHECK(report, spaceA.Release(c1));
        HARDEN_CHECK(report, spaceA.ResetCrossFrameIfIdle());

        LeaseSpace::Lease c2{};
        HARDEN_CHECK(report, spaceA.AllocateCrossFrame(64u, 32u, c2));
        void* c2Ptr = spaceA.Resolve(c2);
        HARDEN_CHECK(report, c2Ptr == c1Ptr); // Exact same address reused in cross arena!
        memset(c2Ptr, 0x44, 64u);
        HARDEN_CHECK(report, spaceA.Resolve(c1) == nullptr);
        HARDEN_CHECK(report, !spaceA.Release(c1));
        HARDEN_CHECK(report, spaceA.CrossFrameLeaseCount() == 1u);
        HARDEN_CHECK(report, spaceA.Resolve(c2) == c2Ptr);
        HARDEN_CHECK(report, static_cast<unsigned char*>(c2Ptr)[0] == 0x44u);
        metrics.leaseRejects += 2u;

        // Forged & tampered lease rejection matrix against live f2 and c2.
        LeaseSpace::Lease foreignB{};
        HARDEN_CHECK(report, spaceB.AllocateFrame(32u, 8u, foreignB));
        HARDEN_CHECK(report, spaceA.Resolve(foreignB) == nullptr);
        HARDEN_CHECK(report, !spaceA.Release(foreignB));
        HARDEN_CHECK(report, spaceB.Resolve(foreignB) != nullptr);
        metrics.leaseRejects += 2u;

        auto checkTampered = [&](const LeaseSpace::Lease& bad) noexcept {
            HARDEN_CHECK(report, spaceA.Resolve(bad) == nullptr);
            HARDEN_CHECK(report, !spaceA.Release(bad));
            metrics.leaseRejects += 2u;
        };

        // Null, token tampered, epoch tampered, size tampered, kind flipped, shifted interior, stack ptr.
        checkTampered(LeaseSpace::Lease{});
        { LeaseSpace::Lease t = f2; t.token = 0u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.token += 1u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.epoch -= 1u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.epoch += 1u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.sizeBytes += 1u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.kind = LeaseSpace::LeaseKind::CrossFrame; checkTampered(t); }
        { LeaseSpace::Lease t = c2; t.kind = LeaseSpace::LeaseKind::Frame; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.payload = static_cast<unsigned char*>(f2.payload) + 1u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.payload = static_cast<unsigned char*>(f2.payload) + 8u; checkTampered(t); }
        { LeaseSpace::Lease t = f2; t.payload = static_cast<unsigned char*>(f2.payload) - 1u; checkTampered(t); }
        {
            unsigned char stackBuf[128] = {};
            LeaseSpace::Lease t = f2;
            t.payload = stackBuf + 64u;
            checkTampered(t);
        }

        // f2 and c2 must still be intact after all tampering attacks.
        HARDEN_CHECK(report, spaceA.Resolve(f2) == f2Ptr && spaceA.Resolve(c2) == c2Ptr);
        HARDEN_CHECK(report, spaceA.Release(c2));
        HARDEN_CHECK(report, spaceA.ResetCrossFrameIfIdle());

        // 10,000 frame epochs with interleaved cross-frame persistence & stale frame rejection.
        LeaseSpace::Lease persistentCross{};
        HARDEN_CHECK(report, spaceA.AllocateCrossFrame(96u, 64u, persistentCross));
        unsigned char* pCross = static_cast<unsigned char*>(spaceA.Resolve(persistentCross));
        HARDEN_CHECK(report, pCross != nullptr && (reinterpret_cast<uintptr_t>(pCross) % 64u) == 0u);
        for (size_t b = 0; b < 96u; ++b) {
            pCross[b] = static_cast<unsigned char>(b ^ 0xA5u);
        }

        LeaseSpace::Lease prevFrameLease{};
        const size_t validAligns[] = {1u, 2u, 4u, 8u, 16u, 32u, 64u};
        for (uint64_t frame = 0u; frame < 10000u; ++frame) {
            HARDEN_CHECK(report, spaceA.BeginFrame());
            ++metrics.leaseFrames;
            if (prevFrameLease.IsValid()) {
                HARDEN_CHECK(report, spaceA.Resolve(prevFrameLease) == nullptr);
                HARDEN_CHECK(report, !spaceA.Release(prevFrameLease));
                ++metrics.leaseRejects;
            }
            const size_t align = validAligns[rng.NextU32() % 7u];
            const size_t sz = 8u + static_cast<size_t>(rng.NextU32() % 256u);
            LeaseSpace::Lease cur{};
            HARDEN_CHECK(report, spaceA.AllocateFrame(sz, align, cur));
            void* curPtr = spaceA.Resolve(cur);
            HARDEN_CHECK(report, curPtr != nullptr && (reinterpret_cast<uintptr_t>(curPtr) % align) == 0u);
            if (curPtr != nullptr) {
                static_cast<unsigned char*>(curPtr)[0] = static_cast<unsigned char>(frame & 0xFFu);
            }
            prevFrameLease = cur;

            if ((frame & 0x3FFu) == 0u) {
                unsigned char* cp = static_cast<unsigned char*>(spaceA.Resolve(persistentCross));
                HARDEN_CHECK(report, cp == pCross && cp != nullptr && cp[0] == 0xA5u && cp[95] == (95u ^ 0xA5u));
                report.digest.FeedU64(spaceA.FrameEpoch());
                report.digest.FeedU64(cur.token);
            }
        }
        HARDEN_CHECK(report, spaceA.Release(persistentCross));
        HARDEN_CHECK(report, spaceA.ResetCrossFrameIfIdle());

        // Zero-size boundary check (fixed in lease.hpp): both interior and exact arenaEnd zero-size
        // leases resolve & release cleanly for Frame and CrossFrame arenas, leaving counts at zero.
        {
            LeaseSpace tiny(heap.Context(), 128u, 128u);
            HARDEN_CHECK(report, tiny.IsValid() && tiny.BeginFrame());
            LeaseSpace::Lease z1{};
            HARDEN_CHECK(report, tiny.AllocateFrame(0u, 8u, z1));
            HARDEN_CHECK(report, tiny.Resolve(z1) == z1.payload && z1.payload != nullptr);
            HARDEN_CHECK(report, tiny.Release(z1));
            HARDEN_CHECK(report, tiny.FrameLeaseCount() == 0u);

            LeaseSpace::Lease z2{};
            HARDEN_CHECK(report, tiny.AllocateFrame(0u, 8u, z2));
            // z2.payload == arenaEnd -> must resolve & release cleanly; forged non-zero size must still reject.
            LeaseSpace::Lease forgedNonZero = z2;
            forgedNonZero.sizeBytes = 1u;
            HARDEN_CHECK(report, tiny.Resolve(forgedNonZero) == nullptr);
            HARDEN_CHECK(report, !tiny.Release(forgedNonZero));
            ++metrics.leaseRejects;

            const bool frameEndOk = (tiny.Resolve(z2) == z2.payload) && tiny.Release(z2) &&
                                    (tiny.Resolve(z2) == nullptr) && !tiny.Release(z2) &&
                                    (tiny.FrameLeaseCount() == 0u);
            HARDEN_CHECK(report, frameEndOk);

            LeaseSpace::Lease cz1{};
            HARDEN_CHECK(report, tiny.AllocateCrossFrame(0u, 8u, cz1));
            HARDEN_CHECK(report, tiny.Resolve(cz1) == cz1.payload && cz1.payload != nullptr);
            HARDEN_CHECK(report, tiny.Release(cz1));
            HARDEN_CHECK(report, tiny.CrossFrameLeaseCount() == 0u);

            LeaseSpace::Lease cz2{};
            HARDEN_CHECK(report, tiny.AllocateCrossFrame(0u, 8u, cz2));
            HARDEN_CHECK(report, !tiny.ResetCrossFrameIfIdle());
            const bool crossEndOk = (tiny.Resolve(cz2) == cz2.payload) && tiny.Release(cz2) &&
                                    (tiny.Resolve(cz2) == nullptr) && !tiny.Release(cz2) &&
                                    (tiny.CrossFrameLeaseCount() == 0u) && tiny.ResetCrossFrameIfIdle() &&
                                    (tiny.CrossFrameUsedBytes() == 0u);
            HARDEN_CHECK(report, crossEndOk);

            if (frameEndOk && crossEndOk) {
                metrics.zeroSizeEndVerified = 1u;
            }
            HARDEN_CHECK(report, metrics.zeroSizeEndVerified == 1u);
            HARDEN_CHECK(report, tiny.BeginFrame());
            HARDEN_CHECK(report, tiny.FrameLeaseCount() == 0u && tiny.FrameUsedBytes() == 0u);
        }

        // OOM during LeaseSpace construction (fail 1st arena, fail 2nd arena, and 0-capacity rollback).
        FaultAllocator fault(heap);
        {
            fault.FailNext();
            LeaseSpace bad1(fault.Context(), 256u, 256u);
            HARDEN_CHECK(report, !bad1.IsValid());
            fault.FailAfter(1u);
            LeaseSpace bad2(fault.Context(), 256u, 256u);
            HARDEN_CHECK(report, !bad2.IsValid());
            LeaseSpace zeroCross(fault.Context(), 256u, 0u);
            HARDEN_CHECK(report, !zeroCross.IsValid());
            LeaseSpace zeroFrame(fault.Context(), 0u, 256u);
            HARDEN_CHECK(report, !zeroFrame.IsValid());
        }

        // Same-address placement-new LeaseSpace ABA (new space at exact same address rejects old leases).
        {
            alignas(LeaseSpace) unsigned char rawSpace[sizeof(LeaseSpace)] = {};
            LeaseSpace::Lease oldFrame{};
            LeaseSpace::Lease oldCross{};
            {
                LeaseSpace* s1 = ::new (static_cast<void*>(rawSpace)) LeaseSpace(heap.Context(), 512u, 512u);
                HARDEN_CHECK(report, s1->IsValid() && s1->BeginFrame());
                HARDEN_CHECK(report, s1->AllocateFrame(64u, 16u, oldFrame));
                HARDEN_CHECK(report, s1->AllocateCrossFrame(64u, 16u, oldCross));
                s1->~LeaseSpace();
            }
            {
                LeaseSpace* s2 = ::new (static_cast<void*>(rawSpace)) LeaseSpace(heap.Context(), 512u, 512u);
                HARDEN_CHECK(report, s2->IsValid() && s2->BeginFrame());
                LeaseSpace::Lease newFrame{};
                LeaseSpace::Lease newCross{};
                HARDEN_CHECK(report, s2->AllocateFrame(64u, 16u, newFrame));
                HARDEN_CHECK(report, s2->AllocateCrossFrame(64u, 16u, newCross));
                HARDEN_CHECK(report, (oldFrame.token >> 32u) != (newFrame.token >> 32u));
                HARDEN_CHECK(report, s2->Resolve(oldFrame) == nullptr && !s2->Release(oldFrame));
                HARDEN_CHECK(report, s2->Resolve(oldCross) == nullptr && !s2->Release(oldCross));
                HARDEN_CHECK(report, s2->Resolve(newFrame) != nullptr && s2->Resolve(newCross) != nullptr);
                HARDEN_CHECK(report, s2->Release(newCross));
                s2->~LeaseSpace();
                metrics.leaseRejects += 4u;
            }
        }

        // R7 LinearArena::Rewind(0) on invalid/default/moved-from arenas, valid Rewind(0), and MisalignedAllocator.
        {
            LinearArena defArena;
            HARDEN_CHECK(report, !defArena.IsValid() && !defArena.Rewind(0u) && !defArena.Rewind(1u));
            LinearArena badAlignArena(heap.Context(), 256u, 3u);
            HARDEN_CHECK(report, !badAlignArena.IsValid() && !badAlignArena.Rewind(0u));
            LinearArena zeroArena(heap.Context(), 0u, 64u);
            HARDEN_CHECK(report, !zeroArena.IsValid() && !zeroArena.Rewind(0u));

            MisalignedAllocator misalign(heap);
            {
                LinearArena misArena(misalign.Context(), 256u, 64u);
                HARDEN_CHECK(report, !misArena.IsValid() && !misArena.Rewind(0u));
            }
            HARDEN_CHECK(report, misalign.IsBalanced());

            LinearArena arena(heap.Context(), 512u, 256u);
            HARDEN_CHECK(report, arena.IsValid() && (reinterpret_cast<uintptr_t>(arena.Base()) % 256u) == 0u);
            HARDEN_CHECK(report, arena.Rewind(0u) && arena.UsedBytes() == 0u);
            void* a1 = arena.Allocate(32u, 16u);
            HARDEN_CHECK(report, a1 != nullptr && arena.UsedBytes() == 32u);
            const size_t mk = arena.Mark();
            void* a2 = arena.Allocate(64u, 64u);
            HARDEN_CHECK(report, a2 != nullptr && (reinterpret_cast<uintptr_t>(a2) % 64u) == 0u);
            HARDEN_CHECK(report, !arena.Rewind(arena.UsedBytes() + 1u));
            HARDEN_CHECK(report, arena.Rewind(mk) && arena.UsedBytes() == mk);
            HARDEN_CHECK(report, arena.Rewind(0u) && arena.UsedBytes() == 0u);
            LinearArena moved(std::move(arena));
            HARDEN_CHECK(report, !arena.IsValid() && !arena.Rewind(0u) && arena.Allocate(16u) == nullptr);
            HARDEN_CHECK(report, moved.IsValid() && moved.Rewind(0u));
        }
    }

    // 4B: SlabAllocator 25,000 randomized alloc/dealloc cycles + adversarial free rejection + OOM.
    {
        struct SlabEntry {
            void* ptr = nullptr;
            size_t reqSize = 0;
            size_t classBytes = 0;
            uint8_t fill = 0;
        };

        SlabAllocator slab(heap.Context());
        SlabAllocator foreignSlab(heap.Context());

        Array<SlabEntry> active(heap.Context());
        HARDEN_CHECK(report, active.Reserve(256u));

        void* foreignPtr = foreignSlab.Allocate(64u);
        HARDEN_CHECK(report, foreignPtr != nullptr);

        // Adversarial free attempts on empty/populated slab.
        HARDEN_CHECK(report, !slab.Deallocate(nullptr, 16u));
        HARDEN_CHECK(report, !slab.Deallocate(foreignPtr, 64u));
        unsigned char stackMem[64] = {};
        HARDEN_CHECK(report, !slab.Deallocate(stackMem, 64u));
        metrics.slabBadFreesRejected += 3u;

        // Invalid sizes must fail and increment FailureCount.
        HARDEN_CHECK(report, slab.Allocate(0u) == nullptr);
        HARDEN_CHECK(report, slab.Allocate(257u) == nullptr);
        HARDEN_CHECK(report, slab.Allocate(SIZE_MAX) == nullptr);
        HARDEN_CHECK(report, slab.FailureCount() == 3u);

        size_t expectedBytes = 0u;
        void* lastFreedPtr = nullptr;
        size_t lastFreedSize = 0u;

        for (uint64_t op = 0u; op < 25000u; ++op) {
            ++metrics.slabOps;
            const bool doAlloc = (active.Size() == 0u) || (active.Size() < 220u && (rng.NextU32() % 100u) < 55u);
            if (doAlloc) {
                const size_t reqSize = 1u + static_cast<size_t>(rng.NextU32() % 256u);
                const int cls = SlabAllocator::ClassIndexOf(reqSize);
                HARDEN_CHECK(report, cls >= 0 && cls < static_cast<int>(SlabAllocator::kClassCount));
                const size_t chunkSize = SlabAllocator::ChunkSizeOf(static_cast<size_t>(cls));
                void* p = slab.Allocate(reqSize);
                HARDEN_CHECK(report, p != nullptr);
                HARDEN_CHECK(report, (reinterpret_cast<uintptr_t>(p) % chunkSize) == 0u);
                const uint8_t pattern = static_cast<uint8_t>((op * 37u + 13u) & 0xFFu);
                if (p != nullptr) {
                    memset(p, pattern, reqSize);
                    expectedBytes += chunkSize;
                    SlabEntry e{p, reqSize, chunkSize, pattern};
                    HARDEN_CHECK(report, active.TryPushBack(e));
                }
            } else {
                uint32_t pick = 0u;
                (void)rng.NextBound(static_cast<uint32_t>(active.Size()), pick);
                const SlabEntry e = active.Data()[pick];
                const unsigned char* bytes = static_cast<const unsigned char*>(e.ptr);
                HARDEN_CHECK(report, bytes[0] == e.fill && bytes[e.reqSize - 1u] == e.fill);

                // Adversarial wrong-size & interior pointer checks on periodic ops.
                if ((op & 0x3Fu) == 0u) {
                    const size_t wrongSize = (e.classBytes == 16u) ? 32u : 16u;
                    HARDEN_CHECK(report, !slab.Deallocate(e.ptr, wrongSize));
                    HARDEN_CHECK(report, !slab.Deallocate(e.ptr, 0u));
                    HARDEN_CHECK(report, !slab.Deallocate(e.ptr, 257u));
                    HARDEN_CHECK(report, !slab.Deallocate(static_cast<unsigned char*>(e.ptr) + 1u, e.reqSize));
                    HARDEN_CHECK(report, !slab.Deallocate(foreignPtr, 64u));
                    metrics.slabBadFreesRejected += 5u;
                }

                HARDEN_CHECK(report, slab.Deallocate(e.ptr, e.reqSize));
                HARDEN_CHECK(report, !slab.Deallocate(e.ptr, e.reqSize)); // Immediate double-free rejected.
                ++metrics.slabBadFreesRejected;
                expectedBytes -= e.classBytes;
                lastFreedPtr = e.ptr;
                lastFreedSize = e.reqSize;

                SwapRemoveResult sr{};
                HARDEN_CHECK(report, active.TrySwapRemove(pick, sr));
            }

            HARDEN_CHECK(report, slab.ActiveCount() == active.Size());
            HARDEN_CHECK(report, slab.ActiveBytes() == expectedBytes);
            if ((op & 0x3FFu) == 0u) {
                report.digest.FeedU64(slab.ActiveCount());
                report.digest.FeedU64(slab.ActiveBytes());
                report.digest.FeedU64(slab.PageCount());
            }
        }

        // ABA double-free check on slab: allocate same class, free, then try freeing stale pointer again.
        if (lastFreedPtr != nullptr) {
            void* pNew = slab.Allocate(lastFreedSize);
            HARDEN_CHECK(report, pNew != nullptr);
            if (pNew != nullptr) {
                HARDEN_CHECK(report, slab.Deallocate(pNew, lastFreedSize));
                HARDEN_CHECK(report, !slab.Deallocate(pNew, lastFreedSize));
                ++metrics.slabBadFreesRejected;
            }
        }

        // Drain remaining active chunks.
        for (size_t i = 0; i < active.Size(); ++i) {
            HARDEN_CHECK(report, slab.Deallocate(active.Data()[i].ptr, active.Data()[i].reqSize));
        }
        HARDEN_CHECK(report, slab.ActiveCount() == 0u && slab.ActiveBytes() == 0u);
        HARDEN_CHECK(report, foreignSlab.Deallocate(foreignPtr, 64u));

        // OOM during new slab page allocation, metadata/one-past-end rejection, and 2nd-page OOM recovery (R7).
        FaultAllocator fault(heap);
        {
            SlabAllocator oomSlab(fault.Context());
            fault.FailNext();
            HARDEN_CHECK(report, oomSlab.Allocate(64u) == nullptr);
            HARDEN_CHECK(report, oomSlab.PageCount() == 0u && oomSlab.FailureCount() == 1u);
            fault.AllowAll();
            void* ok = oomSlab.Allocate(64u);
            HARDEN_CHECK(report, ok != nullptr && oomSlab.PageCount() == 1u && oomSlab.ActiveCount() == 1u);
            unsigned char* okBytes = static_cast<unsigned char*>(ok);
            HARDEN_CHECK(report, !oomSlab.Deallocate(okBytes - 16u, 64u));
            HARDEN_CHECK(report, !oomSlab.Deallocate(okBytes + 64u * SlabAllocator::kChunksPerPage, 64u));
            metrics.slabBadFreesRejected += 2u;
            HARDEN_CHECK(report, oomSlab.Deallocate(ok, 64u));

            // Fill 1 full page (32 chunks of 32B), fail 2nd page expansion, then recover cleanly.
            void* page1[32] = {};
            for (int i = 0; i < 32; ++i) {
                page1[i] = oomSlab.Allocate(32u);
                HARDEN_CHECK(report, page1[i] != nullptr);
            }
            fault.FailNext();
            HARDEN_CHECK(report, oomSlab.Allocate(32u) == nullptr && oomSlab.ClassPageCount(1u) == 1u);
            fault.AllowAll();
            void* p33 = oomSlab.Allocate(32u);
            HARDEN_CHECK(report, p33 != nullptr && oomSlab.ClassPageCount(1u) == 2u && oomSlab.ActiveCount() == 33u);
            for (int i = 0; i < 32; ++i) {
                HARDEN_CHECK(report, oomSlab.Deallocate(page1[i], 32u));
            }
            HARDEN_CHECK(report, oomSlab.Deallocate(p33, 32u) && oomSlab.ActiveCount() == 0u);
        }

        report.digest.FeedU64(metrics.leaseFrames);
        report.digest.FeedU64(metrics.leaseRejects);
        report.digest.FeedU64(metrics.zeroSizeEndVerified);
        report.digest.FeedU64(metrics.slabOps);
        report.digest.FeedU64(metrics.slabBadFreesRejected);
    }

    HARDEN_CHECK(report, heap.ActiveCount() == activeBefore);
    HARDEN_CHECK(report, heap.ActiveBytes() == bytesBefore);
}

// ---------------------------------------------------------------------------
// Suite 5: Ownership & Snapshot Handle Lifecycles (SharedCount/Unique/Snapshot)
// ---------------------------------------------------------------------------
struct OwnershipMetrics {
    uint64_t refCycles = 0;
    uint64_t doubleReleaseBlocked = 0;
    uint64_t resurrectionBlocked = 0;
    uint64_t snapshotPublishes = 0;
};

void RunSuiteOwnership(HeapAllocator& heap, SuiteReport& report, OwnershipMetrics& metrics) noexcept {
    const uint64_t activeBefore = heap.ActiveCount();
    const uint64_t bytesBefore = heap.ActiveBytes();

    // 5A: SharedCount non-resurrection & double-release rejection across 10,000 cycles.
    for (uint64_t i = 0u; i < 2000u; ++i) {
        SharedCount count(1u);
        HARDEN_CHECK(report, count.TryRetain() && count.Count() == 2u);
        HARDEN_CHECK(report, count.TryRetain() && count.Count() == 3u);
        HARDEN_CHECK(report, count.TryRelease() == RefReleaseResult::NotLast && count.Count() == 2u);
        HARDEN_CHECK(report, count.TryRelease() == RefReleaseResult::NotLast && count.Count() == 1u);
        HARDEN_CHECK(report, count.TryRelease() == RefReleaseResult::DroppedToZero && count.Count() == 0u);
        HARDEN_CHECK(report, !count.TryRetain());
        HARDEN_CHECK(report, count.TryRelease() == RefReleaseResult::DoubleRelease);
        HARDEN_CHECK(report, count.Count() == 0u);
        SharedCount maxCount(UINT32_MAX);
        HARDEN_CHECK(report, !maxCount.TryRetain() && maxCount.Count() == UINT32_MAX);
        HARDEN_CHECK(report, maxCount.TryRelease() == RefReleaseResult::NotLast && maxCount.Count() == UINT32_MAX - 1u);
        metrics.refCycles += 5u;
        ++metrics.resurrectionBlocked;
        ++metrics.doubleReleaseBlocked;
    }

    // 5B: Unique<T> and Shared<T> move/copy/reset/custom-deleter/OOM.
    TrackedPayload::ResetCounters();
    {
        FaultAllocator fault(heap);
        for (uint64_t i = 0u; i < 500u; ++i) {
            Unique<TrackedPayload> u1 = MakeUnique<TrackedPayload>(fault.Context(), i, Mix64(i));
            HARDEN_CHECK(report, static_cast<bool>(u1) && u1->id == i);
            Unique<TrackedPayload> u2 = std::move(u1);
            HARDEN_CHECK(report, !u1 && static_cast<bool>(u2) && u2->id == i);
            u2.Reset();
            HARDEN_CHECK(report, !u2);

            Shared<TrackedPayload> s1 = MakeShared<TrackedPayload>(fault.Context(), i, Mix64(i));
            Shared<TrackedPayload> s2 = s1;
            Shared<TrackedPayload> s3 = std::move(s2);
            HARDEN_CHECK(report, !s2.IsValid() && s1.UseCount() == 2u && s3.UseCount() == 2u);
            s1 = Shared<TrackedPayload>();
            HARDEN_CHECK(report, s3.UseCount() == 1u);
            s3 = Shared<TrackedPayload>();
        }
        fault.FailNext();
        Unique<TrackedPayload> uOom = MakeUnique<TrackedPayload>(fault.Context(), 1u, 2u);
        HARDEN_CHECK(report, !uOom);
        fault.FailNext();
        Shared<TrackedPayload> sOom = MakeShared<TrackedPayload>(fault.Context(), 1u, 2u);
        HARDEN_CHECK(report, !sOom.IsValid());

        // Custom deleter fires exactly once even across moves and repeated Reset().
        uint64_t* raw = static_cast<uint64_t*>(malloc(sizeof(uint64_t)));
        HARDEN_CHECK(report, raw != nullptr);
        if (raw != nullptr) {
            *raw = UINT64_C(0x123456789ABCDEF0);
            CustomDeleterTracker tracker{};
            Unique<uint64_t> cu(raw, &TrackedRawDeleter, &tracker);
            Unique<uint64_t> cuMoved = std::move(cu);
            HARDEN_CHECK(report, !cu && cuMoved.Get() == raw && tracker.calls == 0u);
            cuMoved.Reset();
            cuMoved.Reset();
            HARDEN_CHECK(report, tracker.calls == 1u && tracker.lastValue == UINT64_C(0x123456789ABCDEF0));
        }
    }
    HARDEN_CHECK(report, TrackedPayload::live == 0 && TrackedPayload::doubleDestroys == 0u);

    // 5C: SnapshotPublisher generational isolation + OOM rollback.
    {
        FaultAllocator fault(heap);
        SnapshotPublisher<uint64_t> pub(fault.Context());
        Array<uint64_t> writer(heap.Context());
        HARDEN_CHECK(report, writer.Reserve(16u));

        Snapshot<uint64_t> pinnedOld{};
        for (uint64_t g = 1u; g <= 32u; ++g) {
            writer.Clear();
            for (uint64_t k = 0u; k < 8u; ++k) {
                HARDEN_CHECK(report, writer.TryPushBack(g * 100u + k));
            }
            HARDEN_CHECK(report, pub.TryPublish(writer));
            HARDEN_CHECK(report, pub.PublishedGeneration() == g);
            ++metrics.snapshotPublishes;
            if (g == 1u) {
                pinnedOld = pub.Current();
            }
        }
        // Old reader still sees generation 1 intact while publisher is at generation 32!
        HARDEN_CHECK(report, pinnedOld.IsValid() && pinnedOld.Size() == 8u && pinnedOld.Data()[0] == 100u);
        Snapshot<uint64_t> latest = pub.Current();
        HARDEN_CHECK(report, latest.IsValid() && latest.Size() == 8u && latest.Data()[0] == 3200u);

        // OOM during publish leaves generation 32 untouched.
        writer.Data()[0] = 99999u;
        fault.FailNext();
        HARDEN_CHECK(report, !pub.TryPublish(writer));
        HARDEN_CHECK(report, pub.PublishedGeneration() == 32u);
        HARDEN_CHECK(report, pub.Current().Data()[0] == 3200u);

        // R7 ownership hardening: same-control Shared move-assign, same-control Snapshot copy-assign,
        // over-aligned MakeUnique/MakeShared, MisalignedAllocator rejection, and local HeapAllocator low-addr reject.
        {
            Shared<TrackedPayload> sh1 = MakeShared<TrackedPayload>(heap.Context(), 55u, 77u);
            Shared<TrackedPayload> sh2 = sh1;
            HARDEN_CHECK(report, sh1.UseCount() == 2u && sh2.UseCount() == 2u);
            sh1 = std::move(sh2);
            HARDEN_CHECK(report, sh1.IsValid() && sh1->id == 55u && sh1.UseCount() == 1u && !sh2.IsValid());

            Snapshot<uint64_t> snapCopy = latest;
            const uint32_t readersBefore = latest.ReaderCount();
            latest = snapCopy;
            HARDEN_CHECK(report, latest.IsValid() && latest.ReaderCount() == readersBefore);

            OverAlignedPayload::live = 0;
            {
                Unique<OverAlignedPayload> okU = MakeUnique<OverAlignedPayload>(heap.Context(), UINT64_C(0xA1));
                Shared<OverAlignedPayload> okS = MakeShared<OverAlignedPayload>(heap.Context(), UINT64_C(0xA2));
                HARDEN_CHECK(report, static_cast<bool>(okU) &&
                                         (reinterpret_cast<uintptr_t>(okU.Get()) % 64u) == 0u && okU->tag == 0xA1u);
                HARDEN_CHECK(report, okS.IsValid() && (reinterpret_cast<uintptr_t>(okS.Get()) % 64u) == 0u &&
                                         okS->tag == 0xA2u);
            }
            HARDEN_CHECK(report, OverAlignedPayload::live == 0);

            MisalignedAllocator misalign(heap);
            {
                Unique<OverAlignedPayload> badU = MakeUnique<OverAlignedPayload>(misalign.Context(), UINT64_C(1));
                Shared<OverAlignedPayload> badS = MakeShared<OverAlignedPayload>(misalign.Context(), UINT64_C(2));
                HARDEN_CHECK(report, !badU && !badS.IsValid());
            }
            HARDEN_CHECK(report, misalign.IsBalanced() && OverAlignedPayload::live == 0);

            // Local HeapAllocator misaligned low-address deallocation & partial AllocatorContext rejection.
            HeapAllocator localHeap;
            AllocatorContext localCtx = localHeap.Context();
            const uint64_t invBefore = localHeap.InvalidDeallocationCount();
            HARDEN_CHECK(report,
                         !localCtx.DeallocateRaw(reinterpret_cast<void*>(static_cast<uintptr_t>(65)), 16u, 1u));
            HARDEN_CHECK(report, localHeap.InvalidDeallocationCount() == invBefore + 1u);
            AllocatorContext partialCtx = localCtx;
            partialCtx.deallocate = nullptr;
            HARDEN_CHECK(report, !partialCtx.IsValid() && partialCtx.AllocateRaw(32u, 16u) == nullptr);
            HARDEN_CHECK(report, localHeap.ActiveCount() == 0u && localHeap.ActiveBytes() == 0u);
        }

        report.digest.FeedU64(metrics.refCycles);
        report.digest.FeedU64(metrics.doubleReleaseBlocked);
        report.digest.FeedU64(metrics.resurrectionBlocked);
        report.digest.FeedU64(metrics.snapshotPublishes);
    }

    HARDEN_CHECK(report, heap.ActiveCount() == activeBefore);
    HARDEN_CHECK(report, heap.ActiveBytes() == bytesBefore);
}

bool ParseU64Arg(const char* text, uint64_t& out) noexcept {
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    char* end = nullptr;
    const unsigned long long parsed = strtoull(text, &end, 0);
    if (end == text || *end != '\0') {
        return false;
    }
    out = static_cast<uint64_t>(parsed);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    uint64_t seed = UINT64_C(0x20261215484E444C);
    uint64_t cycles = 100000u;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            if (!ParseU64Arg(argv[++i], seed)) {
                fprintf(stderr, "Invalid --seed argument\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--cycles") == 0 && i + 1 < argc) {
            if (!ParseU64Arg(argv[++i], cycles) || cycles < 100000u) {
                fprintf(stderr, "Invalid --cycles argument (must be >= 100000)\n");
                return 2;
            }
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    // Touch Foundation static library symbol to verify link integrity.
    const char* versionTag = nova::FoundationVersionTag();
    if (versionTag == nullptr || versionTag[0] == '\0') {
        fprintf(stderr, "Missing FoundationVersionTag\n");
        return 3;
    }

    nova::HeapAllocator heap;

    SuiteReport rCycles{};
    CyclesMetrics mCycles{};
    RunSuiteCycles100K(seed, cycles, heap, rCycles, mCycles);

    SuiteReport rWrap{};
    WrapMetrics mWrap{};
    RunSuiteGenWrap(heap, rWrap, mWrap);

    SuiteReport rAba{};
    AbaMetrics mAba{};
    RunSuiteAbaAndOom(heap, rAba, mAba);

    SuiteReport rLeaseSlab{};
    LeaseSlabMetrics mLeaseSlab{};
    RunSuiteLeaseAndSlab(seed, heap, rLeaseSlab, mLeaseSlab);

    SuiteReport rOwner{};
    OwnershipMetrics mOwner{};
    RunSuiteOwnership(heap, rOwner, mOwner);

    const uint64_t totalChecks =
        rCycles.checks + rWrap.checks + rAba.checks + rLeaseSlab.checks + rOwner.checks;
    const uint64_t totalFailures =
        rCycles.failures + rWrap.failures + rAba.failures + rLeaseSlab.failures + rOwner.failures;

    const bool allocBalanced = (heap.ActiveCount() == 0u) && (heap.ActiveBytes() == 0u) &&
                               (heap.InvalidDeallocationCount() == 0u) &&
                               (heap.CrossContextDeallocationCount() == 0u) &&
                               (heap.TotalAllocationCount() == heap.TotalDeallocationCount()) &&
                               (heap.TotalAllocationCount() > 0u);

    HashStream overall{};
    overall.FeedU64(rCycles.digest.state);
    overall.FeedU64(rWrap.digest.state);
    overall.FeedU64(rAba.digest.state);
    overall.FeedU64(rLeaseSlab.digest.state);
    overall.FeedU64(rOwner.digest.state);
    overall.FeedU64(totalChecks);
    overall.FeedU64(totalFailures);
    overall.FeedBool(allocBalanced);

    printf("SUITE_CYCLES_100K cycles=%llu acquires=%llu releases=%llu resolves=%llu stale_rejects=%llu aba_rejects=%llu max_pages=%llu quarantined=%llu checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(mCycles.cycles),
           static_cast<unsigned long long>(mCycles.acquires),
           static_cast<unsigned long long>(mCycles.releases),
           static_cast<unsigned long long>(mCycles.resolves),
           static_cast<unsigned long long>(mCycles.staleRejects),
           static_cast<unsigned long long>(mCycles.abaRejects),
           static_cast<unsigned long long>(mCycles.maxPages),
           static_cast<unsigned long long>(mCycles.totalQuarantined),
           static_cast<unsigned long long>(rCycles.checks),
           static_cast<unsigned long long>(rCycles.failures),
           static_cast<unsigned long long>(rCycles.digest.state));

    printf("SUITE_GEN_WRAP wrap_steps=%llu quarantined=%llu stale_rejects=%llu checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(mWrap.fullWrapSteps),
           static_cast<unsigned long long>(mWrap.quarantinedVerified),
           static_cast<unsigned long long>(mWrap.staleProbesRejected),
           static_cast<unsigned long long>(rWrap.checks),
           static_cast<unsigned long long>(rWrap.failures),
           static_cast<unsigned long long>(rWrap.digest.state));

    printf("SUITE_ABA_STALE aba_depth=%llu malformed_rejects=%llu oom_injections=%llu aligned_checked=%llu checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(mAba.abaChainDepth),
           static_cast<unsigned long long>(mAba.malformedRejects),
           static_cast<unsigned long long>(mAba.oomInjections),
           static_cast<unsigned long long>(mAba.alignedChecked),
           static_cast<unsigned long long>(rAba.checks),
           static_cast<unsigned long long>(rAba.failures),
           static_cast<unsigned long long>(rAba.digest.state));

    printf("SUITE_LEASE_SLAB lease_frames=%llu lease_rejects=%llu zero_end_verified=%llu slab_ops=%llu slab_bad_frees=%llu checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(mLeaseSlab.leaseFrames),
           static_cast<unsigned long long>(mLeaseSlab.leaseRejects),
           static_cast<unsigned long long>(mLeaseSlab.zeroSizeEndVerified),
           static_cast<unsigned long long>(mLeaseSlab.slabOps),
           static_cast<unsigned long long>(mLeaseSlab.slabBadFreesRejected),
           static_cast<unsigned long long>(rLeaseSlab.checks),
           static_cast<unsigned long long>(rLeaseSlab.failures),
           static_cast<unsigned long long>(rLeaseSlab.digest.state));

    printf("SUITE_OWNERSHIP ref_cycles=%llu double_release_blocked=%llu resurrection_blocked=%llu snapshots=%llu checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(mOwner.refCycles),
           static_cast<unsigned long long>(mOwner.doubleReleaseBlocked),
           static_cast<unsigned long long>(mOwner.resurrectionBlocked),
           static_cast<unsigned long long>(mOwner.snapshotPublishes),
           static_cast<unsigned long long>(rOwner.checks),
           static_cast<unsigned long long>(rOwner.failures),
           static_cast<unsigned long long>(rOwner.digest.state));

    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu invalid_deallocs=%llu cross_deallocs=%llu\n",
           static_cast<unsigned long long>(heap.TotalAllocationCount()),
           static_cast<unsigned long long>(heap.TotalDeallocationCount()),
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.InvalidDeallocationCount()),
           static_cast<unsigned long long>(heap.CrossContextDeallocationCount()));

    printf("NOVA_HARDEN_HANDLES_PASS foundation=%s seed=0x%016llx cycles=%llu checks=%llu failures=%llu alloc_balanced=%u active_count=%llu active_bytes=%llu invalid_deallocs=%llu cross_deallocs=%llu overall_hash=%016llx\n",
           versionTag,
           static_cast<unsigned long long>(seed),
           static_cast<unsigned long long>(cycles),
           static_cast<unsigned long long>(totalChecks),
           static_cast<unsigned long long>(totalFailures),
           allocBalanced ? 1u : 0u,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.InvalidDeallocationCount()),
           static_cast<unsigned long long>(heap.CrossContextDeallocationCount()),
           static_cast<unsigned long long>(overall.state));

    return (totalFailures == 0u && allocBalanced) ? 0 : 1;
}
