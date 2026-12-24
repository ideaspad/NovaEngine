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

namespace nova::sust01 {

inline void SaturatingIncU64(uint64_t& value) noexcept {
    if (value < UINT64_MAX) {
        ++value;
    }
}

inline void SaturatingAddU64(uint64_t& target, uint64_t delta) noexcept {
    if (delta > UINT64_MAX - target) {
        target = UINT64_MAX;
    } else {
        target += delta;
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

struct TestStats {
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
            if (failures <= 48u) {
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

#define SUST01_CHECK(ctx, ...)                                                                        \
    do {                                                                                              \
        (ctx).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__);                \
    } while (0)

inline void RunCase(TestStats& ctx, const char* name, void (*fn)(TestStats&)) {
    ctx.BeginCase(name);
    if (fn == nullptr) {
        ctx.Check(false, "RunCase(fn != nullptr)", __FILE__, __LINE__);
    } else {
        fn(ctx);
    }
    ctx.EndCase();
}

// Scriptable AllocationGate over Foundation's real HeapAllocator.
// Supports exact attempt failure, remaining-budget countdown, byte quota, and
// fail-all injection while tracking active blocks/bytes, peaks, alignment, and
// cross-context deallocation rejections.
class AllocationGate final : public IAllocator {
public:
    AllocationGate() noexcept = default;
    ~AllocationGate() override = default;

    AllocationGate(const AllocationGate&) = delete;
    AllocationGate& operator=(const AllocationGate&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        SaturatingIncU64(m_attempts);
        if (m_failAll) {
            SaturatingIncU64(m_injectedFailures);
            return nullptr;
        }
        if (m_hasFailOnAttempt && m_attempts == m_failOnAttempt) {
            SaturatingIncU64(m_injectedFailures);
            return nullptr;
        }
        if (m_failAfterRemaining >= 0) {
            if (m_failAfterRemaining == 0) {
                SaturatingIncU64(m_injectedFailures);
                return nullptr;
            }
            --m_failAfterRemaining;
        }
        const uint64_t reqBytes = static_cast<uint64_t>(sizeBytes);
        if (m_hasByteQuota && (reqBytes > m_byteQuota || m_heap.ActiveBytes() > m_byteQuota - reqBytes)) {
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
        m_failAll = false;
        m_failAfterRemaining = -1;
        if (m_attempts == UINT64_MAX) {
            m_hasFailOnAttempt = false;
            m_failOnAttempt = 0u;
            return;
        }
        m_hasFailOnAttempt = true;
        m_failOnAttempt = m_attempts + UINT64_C(1);
    }

    void FailAfterSuccesses(int64_t allowedSuccesses) noexcept {
        m_failAll = false;
        m_hasFailOnAttempt = false;
        m_failOnAttempt = 0u;
        m_failAfterRemaining = allowedSuccesses;
    }

    void SetByteQuota(uint64_t maxActiveBytes) noexcept {
        m_hasByteQuota = true;
        m_byteQuota = maxActiveBytes;
    }

    void ClearByteQuota() noexcept {
        m_hasByteQuota = false;
        m_byteQuota = 0;
    }

    void FailAll() noexcept { m_failAll = true; }

    void AllowAll() noexcept {
        m_failAll = false;
        m_hasFailOnAttempt = false;
        m_failOnAttempt = 0u;
        m_failAfterRemaining = -1;
        m_hasByteQuota = false;
        m_byteQuota = 0;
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

    [[nodiscard]] bool IsClean(bool allowExpectedCross = false) const noexcept {
        return ActiveCount() == 0 && ActiveBytes() == 0 && TotalAllocs() == TotalFrees() &&
               InvalidDeallocs() == 0 && (allowExpectedCross || CrossDeallocs() == 0) &&
               AlignmentViolations() == 0;
    }

private:
    HeapAllocator m_heap;
    uint64_t m_attempts = 0;
    uint64_t m_injectedFailures = 0;
    uint64_t m_alignmentViolations = 0;
    uint64_t m_peakBytes = 0;
    uint64_t m_failOnAttempt = 0;
    int64_t m_failAfterRemaining = -1;
    uint64_t m_byteQuota = 0;
    bool m_hasFailOnAttempt = false;
    bool m_hasByteQuota = false;
    bool m_failAll = false;
};

struct AllocLedger {
    uint64_t totalAllocs = 0;
    uint64_t totalFrees = 0;
    uint64_t activeCount = 0;
    uint64_t activeBytes = 0;
    uint64_t invalidDeallocs = 0;
    uint64_t unexpectedCrossDeallocs = 0;
    uint64_t alignmentViolations = 0;

    void Absorb(const AllocationGate& gate, uint64_t expectedCross = 0) noexcept {
        SaturatingAddU64(totalAllocs, gate.TotalAllocs());
        SaturatingAddU64(totalFrees, gate.TotalFrees());
        SaturatingAddU64(activeCount, gate.ActiveCount());
        SaturatingAddU64(activeBytes, gate.ActiveBytes());
        SaturatingAddU64(invalidDeallocs, gate.InvalidDeallocs());
        if (gate.CrossDeallocs() > expectedCross) {
            SaturatingAddU64(unexpectedCrossDeallocs, gate.CrossDeallocs() - expectedCross);
        }
        SaturatingAddU64(alignmentViolations, gate.AlignmentViolations());
    }
};

// ----------------------------------------------------------------------------
// 1. MoveOnlyResourcePayload:
//    Move-only type owning a real Foundation-allocated heap buffer.
//    Its ArrayRelocator::MoveConstruct destructively steals ownership from
//    source on items 1..k-1 and fails on item k (either via scripted call
//    index or via real AllocationGate auxiliary failure), directly testing the
//    "first item steals ownership, k-th item fails" rollback invariant.
// ----------------------------------------------------------------------------
struct MoveOnlyResourcePayload {
    static constexpr uint32_t kLiveCanary = UINT32_C(0x4D4F5631);
    static constexpr uint32_t kMovedCanary = UINT32_C(0x4D4F5630);
    static constexpr uint32_t kDeadCanary = UINT32_C(0xDEAD7701);
    static constexpr int kMaxLog = 64;

    inline static int64_t live = 0;
    inline static uint64_t corruptions = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;
    inline static int destroyLog[kMaxLog] = {};
    inline static int destroyLogCount = 0;
    inline static AllocatorContext auxGate{};

    AllocatorContext allocator{};
    uint64_t* buffer = nullptr;
    size_t words = 0;
    int id = 0;
    uint32_t canary = kLiveCanary;

    MoveOnlyResourcePayload() noexcept : canary(kLiveCanary) { SaturatingIncI64(live); }

    MoveOnlyResourcePayload(AllocatorContext alloc, int itemId, size_t wordCount = 4) noexcept
        : allocator(alloc), id(itemId), canary(kLiveCanary) {
        SaturatingIncI64(live);
        size_t byteCount = 0u;
        if (alloc.IsValid() && wordCount > 0u && CheckedByteSize(wordCount, sizeof(uint64_t), byteCount)) {
            void* mem = alloc.AllocateRaw(byteCount, alignof(uint64_t));
            if (mem != nullptr) {
                buffer = static_cast<uint64_t*>(mem);
                words = wordCount;
                for (size_t i = 0u; i < wordCount; ++i) {
                    buffer[i] = MakeWord(itemId, i);
                }
            }
        }
    }

    MoveOnlyResourcePayload(const MoveOnlyResourcePayload&) = delete;
    MoveOnlyResourcePayload& operator=(const MoveOnlyResourcePayload&) = delete;

    MoveOnlyResourcePayload(MoveOnlyResourcePayload&& other) noexcept
        : allocator(other.allocator), buffer(other.buffer), words(other.words), id(other.id), canary(kLiveCanary) {
        if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        other.buffer = nullptr;
        other.words = 0;
        other.id = -1;
        other.canary = kMovedCanary;
        SaturatingIncI64(live);
    }

    MoveOnlyResourcePayload& operator=(MoveOnlyResourcePayload&& other) noexcept {
        if (this != &other) {
            if ((canary != kLiveCanary && canary != kMovedCanary) ||
                (other.canary != kLiveCanary && other.canary != kMovedCanary)) {
                SaturatingIncU64(corruptions);
            }
            ReleaseBuffer();
            allocator = other.allocator;
            buffer = other.buffer;
            words = other.words;
            id = other.id;
            canary = kLiveCanary;
            other.buffer = nullptr;
            other.words = 0;
            other.id = -1;
            other.canary = kMovedCanary;
        }
        return *this;
    }

    ~MoveOnlyResourcePayload() noexcept {
        if (canary != kLiveCanary && canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        ReleaseBuffer();
        canary = kDeadCanary;
        SaturatingDecI64(live);
    }

    void ReleaseBuffer() noexcept {
        size_t byteCount = 0u;
        if (buffer != nullptr && allocator.IsValid() && CheckedByteSize(words, sizeof(uint64_t), byteCount)) {
            (void)allocator.DeallocateRaw(buffer, byteCount, alignof(uint64_t));
        }
        buffer = nullptr;
        words = 0;
    }

    [[nodiscard]] static uint64_t MakeWord(int itemId, size_t i) noexcept {
        return (static_cast<uint64_t>(static_cast<uint32_t>(itemId)) << 16) ^
               (static_cast<uint64_t>(i + 1) * UINT64_C(0x9E3779B97F4A7C15));
    }

    [[nodiscard]] bool VerifyIntact(int expectedId, size_t expectedWords = 4) const noexcept {
        if (canary != kLiveCanary || id != expectedId || buffer == nullptr || words != expectedWords) {
            return false;
        }
        for (size_t i = 0; i < words; ++i) {
            if (buffer[i] != MakeWord(expectedId, i)) {
                return false;
            }
        }
        return true;
    }

    static void Reset() noexcept {
        live = 0;
        corruptions = 0;
        relocateCalls = 0;
        failAtCall = -1;
        memset(destroyLog, 0, sizeof(destroyLog));
        destroyLogCount = 0;
        auxGate = AllocatorContext{};
    }
};

static_assert(!std::is_copy_constructible_v<MoveOnlyResourcePayload>);
static_assert(!std::is_copy_assignable_v<MoveOnlyResourcePayload>);
static_assert(std::is_nothrow_move_constructible_v<MoveOnlyResourcePayload>);
static_assert(std::is_nothrow_move_assignable_v<MoveOnlyResourcePayload>);

// ----------------------------------------------------------------------------
// 2. CopyPreferredResourcePayload:
//    Copyable + destructively movable resource owner that opts into
//    ArrayRelocator::kPreferCopyOnRelocate = true so fallible paths NEVER
//    perform destructive moves. CopyConstruct allocates a real buffer from the
//    payload's AllocationGate, allowing genuine OOM k-th failure injection.
// ----------------------------------------------------------------------------
struct CopyPreferredResourcePayload {
    static constexpr uint32_t kLiveCanary = UINT32_C(0x43505931);
    static constexpr uint32_t kMovedCanary = UINT32_C(0x43505930);
    static constexpr uint32_t kDeadCanary = UINT32_C(0xDEAD7702);
    static constexpr int kMaxLog = 64;

    inline static int64_t live = 0;
    inline static uint64_t corruptions = 0;
    inline static uint64_t destructiveMoves = 0;
    inline static uint64_t copyAttempts = 0;
    inline static int destroyLog[kMaxLog] = {};
    inline static int destroyLogCount = 0;

    AllocatorContext allocator{};
    uint64_t* buffer = nullptr;
    size_t words = 0;
    int id = 0;
    uint32_t canary = kLiveCanary;

    CopyPreferredResourcePayload() noexcept : canary(kLiveCanary) { SaturatingIncI64(live); }

    CopyPreferredResourcePayload(AllocatorContext alloc, int itemId, size_t wordCount = 4) noexcept
        : allocator(alloc), id(itemId), canary(kLiveCanary) {
        SaturatingIncI64(live);
        size_t byteCount = 0u;
        if (alloc.IsValid() && wordCount > 0u && CheckedByteSize(wordCount, sizeof(uint64_t), byteCount)) {
            void* mem = alloc.AllocateRaw(byteCount, alignof(uint64_t));
            if (mem != nullptr) {
                buffer = static_cast<uint64_t*>(mem);
                words = wordCount;
                for (size_t i = 0u; i < wordCount; ++i) {
                    buffer[i] = MakeWord(itemId, i);
                }
            }
        }
    }

    CopyPreferredResourcePayload(const CopyPreferredResourcePayload& other) noexcept
        : allocator(other.allocator), id(other.id), canary(kLiveCanary) {
        if (other.canary != kLiveCanary) {
            SaturatingIncU64(corruptions);
        }
        SaturatingIncI64(live);
        size_t byteCount = 0u;
        if (other.buffer != nullptr && other.words > 0u && allocator.IsValid() &&
            CheckedByteSize(other.words, sizeof(uint64_t), byteCount)) {
            void* mem = allocator.AllocateRaw(byteCount, alignof(uint64_t));
            if (mem != nullptr) {
                buffer = static_cast<uint64_t*>(mem);
                words = other.words;
                memcpy(buffer, other.buffer, byteCount);
            }
        }
    }

    CopyPreferredResourcePayload(CopyPreferredResourcePayload&& other) noexcept
        : allocator(other.allocator), buffer(other.buffer), words(other.words), id(other.id), canary(kLiveCanary) {
        if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        other.buffer = nullptr;
        other.words = 0;
        other.id = -1;
        other.canary = kMovedCanary;
        SaturatingIncU64(destructiveMoves);
        SaturatingIncI64(live);
    }

    CopyPreferredResourcePayload& operator=(const CopyPreferredResourcePayload& other) noexcept {
        if (this != &other) {
            if ((canary != kLiveCanary && canary != kMovedCanary) || other.canary != kLiveCanary) {
                SaturatingIncU64(corruptions);
            }
            ReleaseBuffer();
            allocator = other.allocator;
            id = other.id;
            canary = kLiveCanary;
            size_t byteCount = 0u;
            if (other.buffer != nullptr && other.words > 0u && allocator.IsValid() &&
                CheckedByteSize(other.words, sizeof(uint64_t), byteCount)) {
                void* mem = allocator.AllocateRaw(byteCount, alignof(uint64_t));
                if (mem != nullptr) {
                    buffer = static_cast<uint64_t*>(mem);
                    words = other.words;
                    memcpy(buffer, other.buffer, byteCount);
                }
            }
        }
        return *this;
    }

    CopyPreferredResourcePayload& operator=(CopyPreferredResourcePayload&& other) noexcept {
        if (this != &other) {
            if ((canary != kLiveCanary && canary != kMovedCanary) ||
                (other.canary != kLiveCanary && other.canary != kMovedCanary)) {
                SaturatingIncU64(corruptions);
            }
            ReleaseBuffer();
            allocator = other.allocator;
            buffer = other.buffer;
            words = other.words;
            id = other.id;
            canary = kLiveCanary;
            other.buffer = nullptr;
            other.words = 0;
            other.id = -1;
            other.canary = kMovedCanary;
            SaturatingIncU64(destructiveMoves);
        }
        return *this;
    }

    ~CopyPreferredResourcePayload() noexcept {
        if (canary != kLiveCanary && canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        ReleaseBuffer();
        canary = kDeadCanary;
        SaturatingDecI64(live);
    }

    void ReleaseBuffer() noexcept {
        size_t byteCount = 0u;
        if (buffer != nullptr && allocator.IsValid() && CheckedByteSize(words, sizeof(uint64_t), byteCount)) {
            (void)allocator.DeallocateRaw(buffer, byteCount, alignof(uint64_t));
        }
        buffer = nullptr;
        words = 0;
    }

    [[nodiscard]] static uint64_t MakeWord(int itemId, size_t i) noexcept {
        return (static_cast<uint64_t>(static_cast<uint32_t>(itemId)) << 20) ^
               (static_cast<uint64_t>(i + 3) * UINT64_C(0xBF58476D1CE4E5B9));
    }

    [[nodiscard]] bool VerifyIntact(int expectedId, size_t expectedWords = 4) const noexcept {
        if (canary != kLiveCanary || id != expectedId || buffer == nullptr || words != expectedWords) {
            return false;
        }
        for (size_t i = 0; i < words; ++i) {
            if (buffer[i] != MakeWord(expectedId, i)) {
                return false;
            }
        }
        return true;
    }

    static void Reset() noexcept {
        live = 0;
        corruptions = 0;
        destructiveMoves = 0;
        copyAttempts = 0;
        memset(destroyLog, 0, sizeof(destroyLog));
        destroyLogCount = 0;
    }
};

// ----------------------------------------------------------------------------
// 3. CustomRollbackPayload:
//    Copyable type whose ArrayRelocator performs a destructive move AND
//    provides an explicit RollbackMove(source, candidate) hook.
// ----------------------------------------------------------------------------
struct CustomRollbackPayload {
    static constexpr int kMaxLog = 64;

    inline static int64_t live = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;
    inline static int rollbackLog[kMaxLog] = {};
    inline static int rollbackLogCount = 0;
    inline static int destroyLog[kMaxLog] = {};
    inline static int destroyLogCount = 0;

    int value = 0;
    bool ownsToken = false;

    CustomRollbackPayload() noexcept { SaturatingIncI64(live); }
    explicit CustomRollbackPayload(int v) noexcept : value(v), ownsToken(true) { SaturatingIncI64(live); }
    CustomRollbackPayload(const CustomRollbackPayload& other) noexcept
        : value(other.value), ownsToken(other.ownsToken) {
        SaturatingIncI64(live);
    }
    CustomRollbackPayload(CustomRollbackPayload&& other) noexcept
        : value(other.value), ownsToken(other.ownsToken) {
        other.value = -1;
        other.ownsToken = false;
        SaturatingIncI64(live);
    }
    CustomRollbackPayload& operator=(const CustomRollbackPayload&) noexcept = default;
    CustomRollbackPayload& operator=(CustomRollbackPayload&& other) noexcept {
        if (this != &other) {
            value = other.value;
            ownsToken = other.ownsToken;
            other.value = -1;
            other.ownsToken = false;
        }
        return *this;
    }
    ~CustomRollbackPayload() noexcept { SaturatingDecI64(live); }

    static void Reset() noexcept {
        live = 0;
        relocateCalls = 0;
        failAtCall = -1;
        memset(rollbackLog, 0, sizeof(rollbackLog));
        rollbackLogCount = 0;
        memset(destroyLog, 0, sizeof(destroyLog));
        destroyLogCount = 0;
    }
};

// ----------------------------------------------------------------------------
// 4. MoveConstructOnlyResourcePayload:
//    Move-construct-only (deleted copy AND deleted move-assignment) owning a
//    real Foundation-allocated heap buffer. Exercises the in-place placement
//    move-construct branch of detail::RollbackRelocatedElement.
// ----------------------------------------------------------------------------
struct MoveConstructOnlyResourcePayload {
    static constexpr uint32_t kLiveCanary = UINT32_C(0x4D434F31);
    static constexpr uint32_t kMovedCanary = UINT32_C(0x4D434F30);
    static constexpr uint32_t kDeadCanary = UINT32_C(0xDEAD7704);

    inline static int64_t live = 0;
    inline static uint64_t destroyed = 0;
    inline static uint64_t corruptions = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;

    AllocatorContext allocator{};
    uint64_t* buffer = nullptr;
    size_t words = 0;
    int id = 0;
    uint32_t canary = kLiveCanary;

    MoveConstructOnlyResourcePayload(AllocatorContext alloc, int itemId, size_t wordCount = 4) noexcept
        : allocator(alloc), id(itemId), canary(kLiveCanary) {
        SaturatingIncI64(live);
        size_t byteCount = 0u;
        if (alloc.IsValid() && wordCount > 0u && CheckedByteSize(wordCount, sizeof(uint64_t), byteCount)) {
            void* mem = alloc.AllocateRaw(byteCount, alignof(uint64_t));
            if (mem != nullptr) {
                buffer = static_cast<uint64_t*>(mem);
                words = wordCount;
                for (size_t i = 0u; i < wordCount; ++i) {
                    buffer[i] = MakeWord(itemId, i);
                }
            }
        }
    }

    MoveConstructOnlyResourcePayload(const MoveConstructOnlyResourcePayload&) = delete;
    MoveConstructOnlyResourcePayload& operator=(const MoveConstructOnlyResourcePayload&) = delete;
    MoveConstructOnlyResourcePayload& operator=(MoveConstructOnlyResourcePayload&&) = delete;

    MoveConstructOnlyResourcePayload(MoveConstructOnlyResourcePayload&& other) noexcept
        : allocator(other.allocator), buffer(other.buffer), words(other.words), id(other.id), canary(kLiveCanary) {
        if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        other.buffer = nullptr;
        other.words = 0;
        other.id = -1;
        other.canary = kMovedCanary;
        SaturatingIncI64(live);
    }

    ~MoveConstructOnlyResourcePayload() noexcept {
        if (canary != kLiveCanary && canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        size_t byteCount = 0u;
        if (buffer != nullptr && allocator.IsValid() && CheckedByteSize(words, sizeof(uint64_t), byteCount)) {
            (void)allocator.DeallocateRaw(buffer, byteCount, alignof(uint64_t));
            buffer = nullptr;
        }
        words = 0;
        canary = kDeadCanary;
        SaturatingDecI64(live);
        SaturatingIncU64(destroyed);
    }

    [[nodiscard]] static uint64_t MakeWord(int itemId, size_t i) noexcept {
        return (static_cast<uint64_t>(static_cast<uint32_t>(itemId)) << 18) ^
               (static_cast<uint64_t>(i + 5) * UINT64_C(0x94D049BB133111EB));
    }

    [[nodiscard]] bool VerifyIntact(int expectedId, size_t expectedWords = 4) const noexcept {
        if (canary != kLiveCanary || id != expectedId || buffer == nullptr || words != expectedWords) {
            return false;
        }
        for (size_t i = 0; i < words; ++i) {
            if (buffer[i] != MakeWord(expectedId, i)) {
                return false;
            }
        }
        return true;
    }

    static void Reset() noexcept {
        live = 0;
        destroyed = 0;
        corruptions = 0;
        relocateCalls = 0;
        failAtCall = -1;
    }
};

static_assert(!std::is_copy_constructible_v<MoveConstructOnlyResourcePayload>);
static_assert(!std::is_nothrow_move_assignable_v<MoveConstructOnlyResourcePayload>);
static_assert(std::is_nothrow_move_constructible_v<MoveConstructOnlyResourcePayload>);

// ----------------------------------------------------------------------------
// 5. MoveOnlyCollideKey:
//    Move-only FlatHashMap key owning a real heap tag buffer, hashing to a
//    constant value to force 100% Robin Hood collisions during rehash.
// ----------------------------------------------------------------------------
struct MoveOnlyCollideKey {
    static constexpr uint32_t kLiveCanary = UINT32_C(0x4B455931);
    static constexpr uint32_t kMovedCanary = UINT32_C(0x4B455930);
    static constexpr uint32_t kDeadCanary = UINT32_C(0xDEAD7705);

    inline static int64_t live = 0;
    inline static uint64_t corruptions = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;

    AllocatorContext allocator{};
    uint64_t* tagBuf = nullptr;
    uint64_t id = 0;
    uint32_t canary = kLiveCanary;

    MoveOnlyCollideKey() noexcept : canary(kLiveCanary) { SaturatingIncI64(live); }
    MoveOnlyCollideKey(AllocatorContext alloc, uint64_t keyId) noexcept
        : allocator(alloc), id(keyId), canary(kLiveCanary) {
        SaturatingIncI64(live);
        if (alloc.IsValid()) {
            void* mem = alloc.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                tagBuf = static_cast<uint64_t*>(mem);
                *tagBuf = keyId ^ UINT64_C(0xC3C3C3C3C3C3C3C3);
            }
        }
    }
    MoveOnlyCollideKey(const MoveOnlyCollideKey&) = delete;
    MoveOnlyCollideKey& operator=(const MoveOnlyCollideKey&) = delete;

    MoveOnlyCollideKey(MoveOnlyCollideKey&& other) noexcept
        : allocator(other.allocator), tagBuf(other.tagBuf), id(other.id), canary(kLiveCanary) {
        if (other.canary != kLiveCanary && other.canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        other.tagBuf = nullptr;
        other.id = UINT64_MAX;
        other.canary = kMovedCanary;
        SaturatingIncI64(live);
    }

    MoveOnlyCollideKey& operator=(MoveOnlyCollideKey&& other) noexcept {
        if (this != &other) {
            if ((canary != kLiveCanary && canary != kMovedCanary) ||
                (other.canary != kLiveCanary && other.canary != kMovedCanary)) {
                SaturatingIncU64(corruptions);
            }
            if (tagBuf != nullptr && allocator.IsValid()) {
                (void)allocator.DeallocateRaw(tagBuf, sizeof(uint64_t), alignof(uint64_t));
            }
            allocator = other.allocator;
            tagBuf = other.tagBuf;
            id = other.id;
            canary = kLiveCanary;
            other.tagBuf = nullptr;
            other.id = UINT64_MAX;
            other.canary = kMovedCanary;
        }
        return *this;
    }

    ~MoveOnlyCollideKey() noexcept {
        if (canary != kLiveCanary && canary != kMovedCanary) {
            SaturatingIncU64(corruptions);
        }
        if (tagBuf != nullptr && allocator.IsValid()) {
            (void)allocator.DeallocateRaw(tagBuf, sizeof(uint64_t), alignof(uint64_t));
            tagBuf = nullptr;
        }
        canary = kDeadCanary;
        SaturatingDecI64(live);
    }

    [[nodiscard]] bool VerifyIntact(uint64_t expectedId) const noexcept {
        return canary == kLiveCanary && id == expectedId && tagBuf != nullptr &&
               *tagBuf == (expectedId ^ UINT64_C(0xC3C3C3C3C3C3C3C3));
    }

    [[nodiscard]] bool operator==(const MoveOnlyCollideKey& other) const noexcept { return id == other.id; }

    static void Reset() noexcept {
        live = 0;
        corruptions = 0;
        relocateCalls = 0;
        failAtCall = -1;
    }
};

inline uint64_t HashKey(const MoveOnlyCollideKey&) noexcept { return UINT64_C(0x24681357); }

static_assert(!std::is_copy_constructible_v<MoveOnlyCollideKey>);
static_assert(std::is_nothrow_move_constructible_v<MoveOnlyCollideKey>);
static_assert(std::is_nothrow_move_assignable_v<MoveOnlyCollideKey>);

} // namespace nova::sust01

namespace nova {

template <>
struct ArrayRelocator<sust01::MoveOnlyResourcePayload> {
    [[nodiscard]] static bool MoveConstruct(sust01::MoveOnlyResourcePayload* dest,
                                            sust01::MoveOnlyResourcePayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        sust01::SaturatingIncInt(sust01::MoveOnlyResourcePayload::relocateCalls);
        if (sust01::MoveOnlyResourcePayload::failAtCall > 0 &&
            sust01::MoveOnlyResourcePayload::relocateCalls == sust01::MoveOnlyResourcePayload::failAtCall) {
            return false;
        }
        if (sust01::MoveOnlyResourcePayload::auxGate.IsValid()) {
            void* probe = sust01::MoveOnlyResourcePayload::auxGate.AllocateRaw(16, 8);
            if (probe == nullptr) {
                return false;
            }
            (void)sust01::MoveOnlyResourcePayload::auxGate.DeallocateRaw(probe, 16, 8);
        }
        // Destructive move: steals heap buffer ownership from src.
        ::new (static_cast<void*>(dest)) sust01::MoveOnlyResourcePayload(std::move(src));
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(sust01::MoveOnlyResourcePayload*,
                                            const sust01::MoveOnlyResourcePayload&) noexcept {
        return false;
    }

    static void Destroy(sust01::MoveOnlyResourcePayload* obj) noexcept {
        if (obj == nullptr) {
            return;
        }
        if (sust01::MoveOnlyResourcePayload::destroyLogCount >= 0 &&
            sust01::MoveOnlyResourcePayload::destroyLogCount < sust01::MoveOnlyResourcePayload::kMaxLog) {
            sust01::MoveOnlyResourcePayload::destroyLog[sust01::MoveOnlyResourcePayload::destroyLogCount++] = obj->id;
        }
        obj->~MoveOnlyResourcePayload();
    }
};

template <>
struct ArrayRelocator<sust01::CopyPreferredResourcePayload> {
    static constexpr bool kPreferCopyOnRelocate = true;

    [[nodiscard]] static bool MoveConstruct(sust01::CopyPreferredResourcePayload* dest,
                                            sust01::CopyPreferredResourcePayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        ::new (static_cast<void*>(dest)) sust01::CopyPreferredResourcePayload(std::move(src));
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(sust01::CopyPreferredResourcePayload* dest,
                                            const sust01::CopyPreferredResourcePayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        sust01::SaturatingIncU64(sust01::CopyPreferredResourcePayload::copyAttempts);
        ::new (static_cast<void*>(dest)) sust01::CopyPreferredResourcePayload(src);
        if (src.buffer != nullptr && dest->buffer == nullptr) {
            // Deep-copy allocation failed through AllocationGate: clean up partial object and fail.
            dest->~CopyPreferredResourcePayload();
            return false;
        }
        return true;
    }

    static void Destroy(sust01::CopyPreferredResourcePayload* obj) noexcept {
        if (obj == nullptr) {
            return;
        }
        if (sust01::CopyPreferredResourcePayload::destroyLogCount >= 0 &&
            sust01::CopyPreferredResourcePayload::destroyLogCount < sust01::CopyPreferredResourcePayload::kMaxLog) {
            sust01::CopyPreferredResourcePayload::destroyLog[sust01::CopyPreferredResourcePayload::destroyLogCount++] =
                    obj->id;
        }
        obj->~CopyPreferredResourcePayload();
    }
};

template <>
struct ArrayRelocator<sust01::CustomRollbackPayload> {
    [[nodiscard]] static bool MoveConstruct(sust01::CustomRollbackPayload* dest,
                                            sust01::CustomRollbackPayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        sust01::SaturatingIncInt(sust01::CustomRollbackPayload::relocateCalls);
        if (sust01::CustomRollbackPayload::failAtCall > 0 &&
            sust01::CustomRollbackPayload::relocateCalls == sust01::CustomRollbackPayload::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) sust01::CustomRollbackPayload(std::move(src));
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(sust01::CustomRollbackPayload* dest,
                                            const sust01::CustomRollbackPayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        ::new (static_cast<void*>(dest)) sust01::CustomRollbackPayload(src);
        return true;
    }

    static void RollbackMove(sust01::CustomRollbackPayload* source,
                             sust01::CustomRollbackPayload* candidate) noexcept {
        if (source == nullptr || candidate == nullptr) {
            return;
        }
        if (sust01::CustomRollbackPayload::rollbackLogCount >= 0 &&
            sust01::CustomRollbackPayload::rollbackLogCount < sust01::CustomRollbackPayload::kMaxLog) {
            sust01::CustomRollbackPayload::rollbackLog[sust01::CustomRollbackPayload::rollbackLogCount++] =
                    candidate->value;
        }
        *source = std::move(*candidate);
    }

    static void Destroy(sust01::CustomRollbackPayload* obj) noexcept {
        if (obj == nullptr) {
            return;
        }
        if (sust01::CustomRollbackPayload::destroyLogCount >= 0 &&
            sust01::CustomRollbackPayload::destroyLogCount < sust01::CustomRollbackPayload::kMaxLog) {
            sust01::CustomRollbackPayload::destroyLog[sust01::CustomRollbackPayload::destroyLogCount++] = obj->value;
        }
        obj->~CustomRollbackPayload();
    }
};

template <>
struct ArrayRelocator<sust01::MoveConstructOnlyResourcePayload> {
    [[nodiscard]] static bool MoveConstruct(sust01::MoveConstructOnlyResourcePayload* dest,
                                            sust01::MoveConstructOnlyResourcePayload& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        sust01::SaturatingIncInt(sust01::MoveConstructOnlyResourcePayload::relocateCalls);
        if (sust01::MoveConstructOnlyResourcePayload::failAtCall > 0 &&
            sust01::MoveConstructOnlyResourcePayload::relocateCalls ==
                    sust01::MoveConstructOnlyResourcePayload::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) sust01::MoveConstructOnlyResourcePayload(std::move(src));
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(sust01::MoveConstructOnlyResourcePayload*,
                                            const sust01::MoveConstructOnlyResourcePayload&) noexcept {
        return false;
    }

    static void Destroy(sust01::MoveConstructOnlyResourcePayload* obj) noexcept {
        if (obj == nullptr) {
            return;
        }
        obj->~MoveConstructOnlyResourcePayload();
    }
};

template <>
struct ArrayRelocator<sust01::MoveOnlyCollideKey> {
    [[nodiscard]] static bool MoveConstruct(sust01::MoveOnlyCollideKey* dest,
                                            sust01::MoveOnlyCollideKey& src) noexcept {
        if (dest == nullptr) {
            return false;
        }
        sust01::SaturatingIncInt(sust01::MoveOnlyCollideKey::relocateCalls);
        if (sust01::MoveOnlyCollideKey::failAtCall > 0 &&
            sust01::MoveOnlyCollideKey::relocateCalls == sust01::MoveOnlyCollideKey::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dest)) sust01::MoveOnlyCollideKey(std::move(src));
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(sust01::MoveOnlyCollideKey*,
                                            const sust01::MoveOnlyCollideKey&) noexcept {
        return false;
    }

    static void Destroy(sust01::MoveOnlyCollideKey* obj) noexcept {
        if (obj == nullptr) {
            return;
        }
        obj->~MoveOnlyCollideKey();
    }
};

} // namespace nova
