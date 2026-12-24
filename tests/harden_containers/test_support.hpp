#pragma once

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "foundation.hpp"

namespace nova::harden {

inline void SaturatingIncU64(uint64_t& value) noexcept {
    if (value < UINT64_MAX) {
        ++value;
    }
}

inline void SaturatingIncI64(int64_t& value) noexcept {
    if (value < INT64_MAX) {
        ++value;
    }
}

inline void SaturatingDecI64(int64_t& value) noexcept {
    if (value > INT64_MIN) {
        --value;
    }
}

inline void SaturatingIncInt(int& value) noexcept {
    if (value < INT_MAX) {
        ++value;
    }
}

[[nodiscard]] constexpr bool CheckedByteSize(size_t count, size_t elemSize, size_t& outBytes) noexcept {
    if (elemSize == 0u) {
        outBytes = 0u;
        return true;
    }
    if (count > SIZE_MAX / elemSize) {
        return false;
    }
    outBytes = count * elemSize;
    return true;
}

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
        if (size == 0u || data == nullptr) {
            return;
        }
        const unsigned char* bytes = static_cast<const unsigned char*>(data);
        for (size_t i = 0u; i < size; ++i) {
            suiteHash ^= static_cast<uint64_t>(bytes[i]);
            suiteHash *= kFnvPrime64;
        }
    }

    void BeginCase(const char* name) noexcept {
        currentCase = (name != nullptr) ? name : "<unnamed>";
        caseChecks = 0;
        caseFailures = 0;
    }

    void Check(bool condition, const char* expr, const char* file, int line) noexcept {
        SaturatingIncU64(checks);
        SaturatingIncU64(caseChecks);
        if (!condition) {
            SaturatingIncU64(failures);
            SaturatingIncU64(caseFailures);
            if (failures <= 32u) {
                printf("FAIL %s: %s (%s:%d)\n",
                       currentCase != nullptr ? currentCase : "<unnamed>",
                       expr != nullptr ? expr : "<null-expr>",
                       file != nullptr ? file : "<unknown-file>",
                       line);
                fflush(stdout);
            }
        }
    }

    void EndCase() noexcept {
        SaturatingIncU64(cases);
        if (caseFailures != 0u) {
            SaturatingIncU64(failedCases);
        }
        MixU64(caseChecks);
        MixU64(caseFailures);
    }
};

#define HARDEN_CHECK(ctx, ...)                                                                        \
    do {                                                                                              \
        (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__);                \
    } while (0)

inline void RunCase(HardenContext& ctx, const char* name, void (*fn)(HardenContext&)) {
    ctx.BeginCase(name);
    if (fn == nullptr) {
        ctx.Check(false, "RunCase(fn != nullptr)", __FILE__, __LINE__);
    } else {
        fn(ctx);
    }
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
        SaturatingIncU64(m_attempts);
        if (m_failAll || (m_hasFailOnAttempt && m_attempts == m_failOnAttempt)) {
            SaturatingIncU64(m_injectedFailures);
            return nullptr;
        }
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (ptr != nullptr) {
            if (IsValidAlignment(alignment) && (reinterpret_cast<uintptr_t>(ptr) % alignment) != 0u) {
                SaturatingIncU64(m_alignmentViolations);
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

    void FailNext() noexcept {
        if (m_attempts == UINT64_MAX) {
            m_hasFailOnAttempt = false;
            m_failOnAttempt = 0u;
            return;
        }
        m_hasFailOnAttempt = true;
        m_failOnAttempt = m_attempts + UINT64_C(1);
    }
    void FailOnAttempt(uint64_t attempt) noexcept {
        m_hasFailOnAttempt = (attempt > 0u);
        m_failOnAttempt = attempt;
    }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_hasFailOnAttempt = false;
        m_failOnAttempt = 0u;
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
    uint64_t m_failOnAttempt = 0;
    bool m_hasFailOnAttempt = false;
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
        SaturatingIncI64(live);
        SaturatingIncU64(constructed);
    }
    explicit MoveOnlyTracked(int64_t v, uint64_t t = 0) noexcept : canary(kLiveCanary), value(v), tag(t) {
        SaturatingIncI64(live);
        SaturatingIncU64(constructed);
    }
    MoveOnlyTracked(const MoveOnlyTracked&) = delete;
    MoveOnlyTracked& operator=(const MoveOnlyTracked&) = delete;

    MoveOnlyTracked(MoveOnlyTracked&& other) noexcept : canary(kLiveCanary), value(other.value), tag(other.tag) {
        if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        other.canary = kMovedCanary;
        other.value = -999999;
        other.tag = 0;
        SaturatingIncI64(live);
        SaturatingIncU64(moveConstructed);
    }

    MoveOnlyTracked& operator=(MoveOnlyTracked&& other) noexcept {
        if (this != &other) {
            if (canary != kLiveCanary && canary != kMovedCanary) {
                SaturatingIncU64(corruptions);
            }
            if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
                SaturatingIncU64(corruptions);
            }
            canary = kLiveCanary;
            value = other.value;
            tag = other.tag;
            other.canary = kMovedCanary;
            other.value = -999999;
            other.tag = 0;
            SaturatingIncU64(moveAssigned);
        }
        return *this;
    }

    ~MoveOnlyTracked() noexcept {
        if (canary != kLiveCanary && canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        canary = kDeadCanary;
        SaturatingDecI64(live);
        SaturatingIncU64(destroyed);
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

    explicit MoveOnlyPotentiallyThrowing(int64_t v) noexcept : value(v) { SaturatingIncI64(live); }
    MoveOnlyPotentiallyThrowing(const MoveOnlyPotentiallyThrowing&) = delete;
    MoveOnlyPotentiallyThrowing& operator=(const MoveOnlyPotentiallyThrowing&) = delete;
    MoveOnlyPotentiallyThrowing(MoveOnlyPotentiallyThrowing&& other) : value(other.value) {
        other.value = -1;
        SaturatingIncI64(live);
        SaturatingIncU64(moves);
    }
    MoveOnlyPotentiallyThrowing& operator=(MoveOnlyPotentiallyThrowing&& other) noexcept {
        if (this != &other) {
            value = other.value;
            other.value = -1;
        }
        return *this;
    }
    ~MoveOnlyPotentiallyThrowing() noexcept { SaturatingDecI64(live); }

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

    explicit CopyFallbackOnRelocate(int64_t v) noexcept : value(v) { SaturatingIncI64(live); }
    CopyFallbackOnRelocate(const CopyFallbackOnRelocate& other) : value(other.value) {
        SaturatingIncI64(live);
        SaturatingIncU64(copies);
    }
    CopyFallbackOnRelocate(CopyFallbackOnRelocate&& other) : value(other.value) {
        other.value = -1;
        SaturatingIncI64(live);
        SaturatingIncU64(moves);
    }
    CopyFallbackOnRelocate& operator=(const CopyFallbackOnRelocate&) = default;
    CopyFallbackOnRelocate& operator=(CopyFallbackOnRelocate&&) noexcept = default;
    ~CopyFallbackOnRelocate() noexcept { SaturatingDecI64(live); }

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
        SaturatingIncI64(live);
    }
    explicit AlignedMoveOnly64(uint64_t seed) noexcept {
        CheckSelfAlignment();
        for (uint64_t i = 0; i < 8; ++i) {
            words[i] = seed + i * 17;
        }
        SaturatingIncI64(live);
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
        SaturatingIncI64(live);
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
        SaturatingDecI64(live);
    }

    void CheckSelfAlignment() const noexcept {
        if ((reinterpret_cast<uintptr_t>(this) % 64u) != 0u) {
            SaturatingIncU64(misaligns);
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

    OwnedHeapValue() noexcept { SaturatingIncI64(live); }

    OwnedHeapValue(AllocatorContext alloc, uint64_t v, size_t wordCount = 2) noexcept
        : allocator(alloc), value(v), canary(kLiveCanary) {
        SaturatingIncI64(live);
        size_t byteCount = 0u;
        if (alloc.IsValid() && wordCount > 0u && CheckedByteSize(wordCount, sizeof(uint64_t), byteCount)) {
            void* mem = alloc.AllocateRaw(byteCount, alignof(uint64_t));
            if (mem != nullptr) {
                payload = static_cast<uint64_t*>(mem);
                words = wordCount;
                for (size_t i = 0u; i < wordCount; ++i) {
                    payload[i] = v ^ (i * UINT64_C(0x9E3779B97F4A7C15));
                }
            }
        }
    }

    OwnedHeapValue(const OwnedHeapValue& other) noexcept
        : allocator(other.allocator), value(other.value), canary(kLiveCanary) {
        if (other.canary != kLiveCanary) {
            SaturatingIncU64(corruptions);
        }
        SaturatingIncI64(live);
        size_t byteCount = 0u;
        if (other.payload != nullptr && other.words > 0u && allocator.IsValid() &&
            CheckedByteSize(other.words, sizeof(uint64_t), byteCount)) {
            void* mem = allocator.AllocateRaw(byteCount, alignof(uint64_t));
            if (mem != nullptr) {
                payload = static_cast<uint64_t*>(mem);
                words = other.words;
                memcpy(payload, other.payload, byteCount);
            }
        }
    }

    OwnedHeapValue(OwnedHeapValue&& other) noexcept
        : allocator(other.allocator), payload(other.payload), words(other.words), value(other.value),
          canary(kLiveCanary) {
        if (other.canary != kLiveCanary) {
            SaturatingIncU64(corruptions);
        }
        other.payload = nullptr;
        other.words = 0;
        other.value = 0;
        SaturatingIncI64(live);
    }

    OwnedHeapValue& operator=(const OwnedHeapValue& other) noexcept {
        if (this != &other) {
            if (canary != kLiveCanary || other.canary != kLiveCanary) {
                SaturatingIncU64(corruptions);
            }
            ReleaseBuffer();
            allocator = other.allocator;
            value = other.value;
            size_t byteCount = 0u;
            if (other.payload != nullptr && other.words > 0u && allocator.IsValid() &&
                CheckedByteSize(other.words, sizeof(uint64_t), byteCount)) {
                void* mem = allocator.AllocateRaw(byteCount, alignof(uint64_t));
                if (mem != nullptr) {
                    payload = static_cast<uint64_t*>(mem);
                    words = other.words;
                    memcpy(payload, other.payload, byteCount);
                }
            }
        }
        return *this;
    }

    OwnedHeapValue& operator=(OwnedHeapValue&& other) noexcept {
        if (this != &other) {
            if (canary != kLiveCanary || other.canary != kLiveCanary) {
                SaturatingIncU64(corruptions);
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
            SaturatingIncU64(corruptions);
        }
        ReleaseBuffer();
        canary = kDeadCanary;
        SaturatingDecI64(live);
    }

    void ReleaseBuffer() noexcept {
        size_t byteCount = 0u;
        if (payload != nullptr && allocator.IsValid() && CheckedByteSize(words, sizeof(uint64_t), byteCount)) {
            (void)allocator.DeallocateRaw(payload, byteCount, alignof(uint64_t));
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

    FragilePayload() noexcept { SaturatingIncI64(live); }
    explicit FragilePayload(int v) noexcept : value(v) { SaturatingIncI64(live); }
    FragilePayload(const FragilePayload& other) noexcept : value(other.value) { SaturatingIncI64(live); }
    FragilePayload(FragilePayload&& other) noexcept : value(other.value) {
        other.value = -1;
        SaturatingIncI64(live);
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
    ~FragilePayload() noexcept { SaturatingDecI64(live); }

    static void Reset() noexcept {
        live = 0;
        relocateCalls = 0;
        failAtCall = -1;
        memset(destroyLog, 0, sizeof(destroyLog));
        destroyLogCount = 0;
    }
};

} // namespace nova::harden

namespace nova {

template <>
struct ArrayRelocator<harden::FragilePayload> {
    [[nodiscard]] static bool MoveConstruct(harden::FragilePayload* dest, harden::FragilePayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        harden::SaturatingIncInt(harden::FragilePayload::relocateCalls);
        if (harden::FragilePayload::failAtCall > 0 &&
            harden::FragilePayload::relocateCalls == harden::FragilePayload::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) harden::FragilePayload(src);
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(harden::FragilePayload* dest, const harden::FragilePayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        harden::SaturatingIncInt(harden::FragilePayload::relocateCalls);
        if (harden::FragilePayload::failAtCall > 0 &&
            harden::FragilePayload::relocateCalls == harden::FragilePayload::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) harden::FragilePayload(src);
        return true;
    }

    static void Destroy(harden::FragilePayload* obj) noexcept {
        if (obj == nullptr) {
            return;
        }
        if (harden::FragilePayload::destroyLogCount >= 0 && harden::FragilePayload::destroyLogCount < 64) {
            harden::FragilePayload::destroyLog[harden::FragilePayload::destroyLogCount++] = obj->value;
        }
        obj->~FragilePayload();
    }
};

} // namespace nova
