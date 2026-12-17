#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "foundation.hpp"

namespace nova::harden {

struct HardenContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;
    uint64_t suiteHash = kFnvOffsetBasis64;
    const char* currentCase = "";

    void ResetSuiteHash() noexcept { suiteHash = kFnvOffsetBasis64; }

    void MixU64(uint64_t value) noexcept {
        for (int i = 0; i < 8; ++i) {
            suiteHash ^= static_cast<uint64_t>((value >> (i * 8)) & UINT64_C(0xFF));
            suiteHash *= kFnvPrime64;
        }
    }

    void MixBytes(const void* data, size_t size) noexcept {
        const unsigned char* bytes = static_cast<const unsigned char*>(data);
        if (bytes == nullptr) {
            return;
        }
        for (size_t i = 0; i < size; ++i) {
            suiteHash ^= static_cast<uint64_t>(bytes[i]);
            suiteHash *= kFnvPrime64;
        }
    }

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
    }

    void Check(bool condition, const char* expr, const char* file, int line) noexcept {
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            if (failures <= 32) {
                printf("FAIL %s: %s (%s:%d)\n", currentCase, expr, file, line);
            }
        }
    }

    void EndCase() noexcept {
        ++cases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        MixU64(caseChecks);
        MixU64(caseFailures);
    }
};

#define HARDEN_CHECK(ctx, ...) (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)

inline void RunCase(HardenContext& ctx, const char* name, void (*fn)(HardenContext&)) {
    ctx.BeginCase(name);
    fn(ctx);
    ctx.EndCase();
}

[[nodiscard]] inline uint32_t DrawBound(Pcg32& rng, uint32_t bound) noexcept {
    uint32_t out = 0;
    (void)rng.NextBound(bound, out);
    return out;
}

// Fault-injecting wrapper over Foundation's real HeapAllocator.
// Every non-faulted allocation goes through HeapAllocator (header magic, ownerId,
// size/alignment matching, cross-context detection) and is accounted for leak checks.
class FaultAllocator final : public IAllocator {
public:
    FaultAllocator() noexcept = default;
    ~FaultAllocator() override = default;

    FaultAllocator(const FaultAllocator&) = delete;
    FaultAllocator& operator=(const FaultAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failAll || (m_failOnAttempt > 0 && static_cast<int64_t>(m_attempts) == m_failOnAttempt)) {
            ++m_injectedFailures;
            return nullptr;
        }
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (ptr != nullptr) {
            if (IsValidAlignment(alignment) && (reinterpret_cast<uintptr_t>(ptr) % alignment) != 0) {
                ++m_alignmentViolations;
            }
            const uint64_t active = m_heap.ActiveBytes();
            if (active > m_peakBytes) {
                m_peakBytes = active;
            }
        }
        return ptr;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_heap.Deallocate(ptr, sizeBytes, alignment);
    }

    void FailNext() noexcept { m_failOnAttempt = static_cast<int64_t>(m_attempts + 1); }
    void FailOnAttempt(uint64_t attempt) noexcept { m_failOnAttempt = static_cast<int64_t>(attempt); }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = -1;
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }
    [[nodiscard]] uint64_t AlignmentViolations() const noexcept { return m_alignmentViolations; }
    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_heap.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_heap.ActiveBytes(); }
    [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes; }
    [[nodiscard]] uint64_t TotalAllocs() const noexcept { return m_heap.TotalAllocationCount(); }
    [[nodiscard]] uint64_t TotalFrees() const noexcept { return m_heap.TotalDeallocationCount(); }
    [[nodiscard]] uint64_t InvalidDeallocs() const noexcept { return m_heap.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossDeallocs() const noexcept { return m_heap.CrossContextDeallocationCount(); }

    [[nodiscard]] bool IsClean() const noexcept {
        return ActiveCount() == 0 && ActiveBytes() == 0 && TotalAllocs() == TotalFrees() &&
               InvalidDeallocs() == 0 && CrossDeallocs() == 0 && AlignmentViolations() == 0;
    }

private:
    HeapAllocator m_heap;
    uint64_t m_attempts = 0;
    uint64_t m_injectedFailures = 0;
    uint64_t m_alignmentViolations = 0;
    uint64_t m_peakBytes = 0;
    int64_t m_failOnAttempt = -1;
    bool m_failAll = false;
};

// Move-only tracked object with magic canary to catch double-destroy,
// missing destruction, or use-after-destroy.
struct MoveOnlyTracked {
    static constexpr uint32_t kLiveCanary = UINT32_C(0x4C495645);
    static constexpr uint32_t kMovedCanary = UINT32_C(0x4D4F5644);
    static constexpr uint32_t kDeadCanary = UINT32_C(0xDEAD5EED);

    inline static int64_t live = 0;
    inline static uint64_t constructed = 0;
    inline static uint64_t moveConstructed = 0;
    inline static uint64_t moveAssigned = 0;
    inline static uint64_t destroyed = 0;
    inline static uint64_t corruptions = 0;

    uint32_t canary = kLiveCanary;
    int64_t value = 0;
    uint64_t tag = 0;

    MoveOnlyTracked() noexcept : canary(kLiveCanary), value(0), tag(0) {
        ++live;
        ++constructed;
    }
    explicit MoveOnlyTracked(int64_t v, uint64_t t = 0) noexcept : canary(kLiveCanary), value(v), tag(t) {
        ++live;
        ++constructed;
    }
    MoveOnlyTracked(const MoveOnlyTracked&) = delete;
    MoveOnlyTracked& operator=(const MoveOnlyTracked&) = delete;

    MoveOnlyTracked(MoveOnlyTracked&& other) noexcept : canary(kLiveCanary), value(other.value), tag(other.tag) {
        if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
            ++corruptions;
        }
        other.canary = kMovedCanary;
        other.value = -999999;
        other.tag = 0;
        ++live;
        ++moveConstructed;
    }

    MoveOnlyTracked& operator=(MoveOnlyTracked&& other) noexcept {
        if (this != &other) {
            if (canary != kLiveCanary && canary != kMovedCanary) {
                ++corruptions;
            }
            if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
                ++corruptions;
            }
            canary = kLiveCanary;
            value = other.value;
            tag = other.tag;
            other.canary = kMovedCanary;
            other.value = -999999;
            other.tag = 0;
            ++moveAssigned;
        }
        return *this;
    }

    ~MoveOnlyTracked() noexcept {
        if (canary != kLiveCanary && canary != kMovedCanary) {
            ++corruptions;
        }
        canary = kDeadCanary;
        --live;
        ++destroyed;
    }

    [[nodiscard]] bool IsAliveValue() const noexcept { return canary == kLiveCanary; }

    static void ResetCounters() noexcept {
        live = 0;
        constructed = 0;
        moveConstructed = 0;
        moveAssigned = 0;
        destroyed = 0;
        corruptions = 0;
    }
};

static_assert(!std::is_copy_constructible_v<MoveOnlyTracked>);
static_assert(!std::is_copy_assignable_v<MoveOnlyTracked>);
static_assert(std::is_nothrow_move_constructible_v<MoveOnlyTracked>);
static_assert(std::is_nothrow_move_assignable_v<MoveOnlyTracked>);

// Move-only type whose move constructor is intentionally NOT noexcept,
// exercising ArrayRelocator's third branch (move-only without noexcept).
struct MoveOnlyPotentiallyThrowing {
    inline static int64_t live = 0;
    inline static uint64_t moves = 0;
    int64_t value = 0;

    explicit MoveOnlyPotentiallyThrowing(int64_t v) noexcept : value(v) { ++live; }
    MoveOnlyPotentiallyThrowing(const MoveOnlyPotentiallyThrowing&) = delete;
    MoveOnlyPotentiallyThrowing& operator=(const MoveOnlyPotentiallyThrowing&) = delete;
    MoveOnlyPotentiallyThrowing(MoveOnlyPotentiallyThrowing&& other) : value(other.value) {
        other.value = -1;
        ++live;
        ++moves;
    }
    MoveOnlyPotentiallyThrowing& operator=(MoveOnlyPotentiallyThrowing&& other) noexcept {
        if (this != &other) {
            value = other.value;
            other.value = -1;
        }
        return *this;
    }
    ~MoveOnlyPotentiallyThrowing() noexcept { --live; }

    static void Reset() noexcept {
        live = 0;
        moves = 0;
    }
};

static_assert(!std::is_copy_constructible_v<MoveOnlyPotentiallyThrowing>);
static_assert(!std::is_nothrow_move_constructible_v<MoveOnlyPotentiallyThrowing>);

// Copyable type whose move ctor is NOT noexcept; ArrayRelocator must pick copy branch.
struct CopyFallbackOnRelocate {
    inline static int64_t live = 0;
    inline static uint64_t copies = 0;
    inline static uint64_t moves = 0;
    int64_t value = 0;

    explicit CopyFallbackOnRelocate(int64_t v) noexcept : value(v) { ++live; }
    CopyFallbackOnRelocate(const CopyFallbackOnRelocate& other) : value(other.value) {
        ++live;
        ++copies;
    }
    CopyFallbackOnRelocate(CopyFallbackOnRelocate&& other) : value(other.value) {
        other.value = -1;
        ++live;
        ++moves;
    }
    CopyFallbackOnRelocate& operator=(const CopyFallbackOnRelocate&) = default;
    CopyFallbackOnRelocate& operator=(CopyFallbackOnRelocate&&) noexcept = default;
    ~CopyFallbackOnRelocate() noexcept { --live; }

    static void Reset() noexcept {
        live = 0;
        copies = 0;
        moves = 0;
    }
};

// Over-aligned (64B) move-only type verifying alignment on inline, heap, ring, and pool slots.
struct alignas(64) AlignedMoveOnly64 {
    inline static int64_t live = 0;
    inline static uint64_t misaligns = 0;

    uint64_t words[8] = {};

    AlignedMoveOnly64() noexcept {
        CheckSelfAlignment();
        ++live;
    }
    explicit AlignedMoveOnly64(uint64_t seed) noexcept {
        CheckSelfAlignment();
        for (uint64_t i = 0; i < 8; ++i) {
            words[i] = seed + i * 17;
        }
        ++live;
    }
    AlignedMoveOnly64(const AlignedMoveOnly64&) = delete;
    AlignedMoveOnly64& operator=(const AlignedMoveOnly64&) = delete;

    AlignedMoveOnly64(AlignedMoveOnly64&& other) noexcept {
        CheckSelfAlignment();
        other.CheckSelfAlignment();
        for (uint64_t i = 0; i < 8; ++i) {
            words[i] = other.words[i];
            other.words[i] = 0;
        }
        ++live;
    }
    AlignedMoveOnly64& operator=(AlignedMoveOnly64&& other) noexcept {
        if (this != &other) {
            CheckSelfAlignment();
            other.CheckSelfAlignment();
            for (uint64_t i = 0; i < 8; ++i) {
                words[i] = other.words[i];
                other.words[i] = 0;
            }
        }
        return *this;
    }
    ~AlignedMoveOnly64() noexcept {
        CheckSelfAlignment();
        --live;
    }

    void CheckSelfAlignment() const noexcept {
        if ((reinterpret_cast<uintptr_t>(this) % 64u) != 0) {
            ++misaligns;
        }
    }

    static void Reset() noexcept {
        live = 0;
        misaligns = 0;
    }
};

static_assert(alignof(AlignedMoveOnly64) == 64);
static_assert(!std::is_copy_constructible_v<AlignedMoveOnly64>);
static_assert(std::is_nothrow_move_constructible_v<AlignedMoveOnly64>);

// Copyable & movable value that owns a Foundation-allocated payload buffer.
// Ideal for testing FlatHashMap and Queue destructors, moves, overwrites, and leak checks.
struct OwnedHeapValue {
    static constexpr uint32_t kLiveCanary = UINT32_C(0x4F574E44);
    static constexpr uint32_t kDeadCanary = UINT32_C(0xDEAD1001);

    inline static int64_t live = 0;
    inline static uint64_t corruptions = 0;

    AllocatorContext allocator{};
    uint64_t* payload = nullptr;
    size_t words = 0;
    uint64_t value = 0;
    uint32_t canary = kLiveCanary;

    OwnedHeapValue() noexcept { ++live; }

    OwnedHeapValue(AllocatorContext alloc, uint64_t v, size_t wordCount = 2) noexcept
        : allocator(alloc), value(v), canary(kLiveCanary) {
        ++live;
        if (alloc.IsValid() && wordCount > 0) {
            void* mem = alloc.AllocateRaw(wordCount * sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                payload = static_cast<uint64_t*>(mem);
                words = wordCount;
                for (size_t i = 0; i < wordCount; ++i) {
                    payload[i] = v ^ (i * UINT64_C(0x9E3779B97F4A7C15));
                }
            }
        }
    }

    OwnedHeapValue(const OwnedHeapValue& other) noexcept : allocator(other.allocator), value(other.value), canary(kLiveCanary) {
        if (other.canary != kLiveCanary) {
            ++corruptions;
        }
        ++live;
        if (other.payload != nullptr && other.words > 0 && allocator.IsValid()) {
            void* mem = allocator.AllocateRaw(other.words * sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                payload = static_cast<uint64_t*>(mem);
                words = other.words;
                memcpy(payload, other.payload, words * sizeof(uint64_t));
            }
        }
    }

    OwnedHeapValue(OwnedHeapValue&& other) noexcept
        : allocator(other.allocator), payload(other.payload), words(other.words), value(other.value), canary(kLiveCanary) {
        if (other.canary != kLiveCanary) {
            ++corruptions;
        }
        other.payload = nullptr;
        other.words = 0;
        other.value = 0;
        ++live;
    }

    OwnedHeapValue& operator=(const OwnedHeapValue& other) noexcept {
        if (this != &other) {
            if (canary != kLiveCanary || other.canary != kLiveCanary) {
                ++corruptions;
            }
            ReleaseBuffer();
            allocator = other.allocator;
            value = other.value;
            if (other.payload != nullptr && other.words > 0 && allocator.IsValid()) {
                void* mem = allocator.AllocateRaw(other.words * sizeof(uint64_t), alignof(uint64_t));
                if (mem != nullptr) {
                    payload = static_cast<uint64_t*>(mem);
                    words = other.words;
                    memcpy(payload, other.payload, words * sizeof(uint64_t));
                }
            }
        }
        return *this;
    }

    OwnedHeapValue& operator=(OwnedHeapValue&& other) noexcept {
        if (this != &other) {
            if (canary != kLiveCanary || other.canary != kLiveCanary) {
                ++corruptions;
            }
            ReleaseBuffer();
            allocator = other.allocator;
            payload = other.payload;
            words = other.words;
            value = other.value;
            other.payload = nullptr;
            other.words = 0;
            other.value = 0;
        }
        return *this;
    }

    ~OwnedHeapValue() noexcept {
        if (canary != kLiveCanary) {
            ++corruptions;
        }
        ReleaseBuffer();
        canary = kDeadCanary;
        --live;
    }

    void ReleaseBuffer() noexcept {
        if (payload != nullptr && allocator.IsValid()) {
            (void)allocator.DeallocateRaw(payload, words * sizeof(uint64_t), alignof(uint64_t));
        }
        payload = nullptr;
        words = 0;
    }

    [[nodiscard]] bool VerifyPayload() const noexcept {
        if (canary != kLiveCanary) {
            return false;
        }
        if (payload == nullptr) {
            return words == 0;
        }
        for (size_t i = 0; i < words; ++i) {
            if (payload[i] != (value ^ (i * UINT64_C(0x9E3779B97F4A7C15)))) {
                return false;
            }
        }
        return true;
    }

    static void Reset() noexcept {
        live = 0;
        corruptions = 0;
    }
};

// Fallible relocation element for testing rollback at every k in [1..N].
struct FragilePayload {
    inline static int64_t live = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;
    inline static int destroyLog[64] = {};
    inline static int destroyLogCount = 0;

    int value = 0;

    FragilePayload() noexcept { ++live; }
    explicit FragilePayload(int v) noexcept : value(v) { ++live; }
    FragilePayload(const FragilePayload& other) noexcept : value(other.value) { ++live; }
    FragilePayload(FragilePayload&& other) noexcept : value(other.value) {
        other.value = -1;
        ++live;
    }
    FragilePayload& operator=(const FragilePayload& other) noexcept {
        value = other.value;
        return *this;
    }
    FragilePayload& operator=(FragilePayload&& other) noexcept {
        value = other.value;
        other.value = -1;
        return *this;
    }
    ~FragilePayload() noexcept { --live; }

    static void Reset() noexcept {
        live = 0;
        relocateCalls = 0;
        failAtCall = -1;
        destroyLogCount = 0;
    }
};

} // namespace nova::harden

namespace nova {

template <>
struct ArrayRelocator<harden::FragilePayload> {
    [[nodiscard]] static bool MoveConstruct(harden::FragilePayload* dest, harden::FragilePayload& src) noexcept {
        ++harden::FragilePayload::relocateCalls;
        if (harden::FragilePayload::failAtCall > 0 &&
            harden::FragilePayload::relocateCalls == harden::FragilePayload::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) harden::FragilePayload(src);
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(harden::FragilePayload* dest, const harden::FragilePayload& src) noexcept {
        ++harden::FragilePayload::relocateCalls;
        if (harden::FragilePayload::failAtCall > 0 &&
            harden::FragilePayload::relocateCalls == harden::FragilePayload::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) harden::FragilePayload(src);
        return true;
    }

    static void Destroy(harden::FragilePayload* obj) noexcept {
        if (harden::FragilePayload::destroyLogCount < 64) {
            harden::FragilePayload::destroyLog[harden::FragilePayload::destroyLogCount++] = obj->value;
        }
        obj->~FragilePayload();
    }
};

} // namespace nova
