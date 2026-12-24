#pragma once

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

#include "accounting/domain_bound_allocator.hpp"
#include "accounting/memory_accounting.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "sequence/array.hpp"

namespace nova::memtest {

inline void SaturatingIncU64(uint64_t& value) noexcept {
    if (value != UINT64_MAX) {
        ++value;
    }
}

inline void SaturatingIncInt(int& value) noexcept {
    if (value < INT_MAX) {
        ++value;
    }
}

inline void SaturatingDecInt(int& value) noexcept {
    if (value > INT_MIN) {
        --value;
    }
}

[[nodiscard]] inline const char* SafeLabel(const char* text, const char* fallback) noexcept {
    return (text != nullptr) ? text : fallback;
}

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;
    uint64_t digest = kFnvOffsetBasis64;

    void BeginCase(const char* name) noexcept {
        currentCase = SafeLabel(name, "<unnamed>");
        caseChecks = 0;
        caseFailures = 0;
    }

    void MixDigest(uint64_t value) noexcept {
        digest = Mix64(digest ^ value);
    }

    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        SaturatingIncU64(checks);
        SaturatingIncU64(caseChecks);
        if (!condition) {
            SaturatingIncU64(failures);
            SaturatingIncU64(caseFailures);
            printf("FAIL %s: %s (%s:%d)\n",
                   SafeLabel(currentCase, "<unnamed>"),
                   SafeLabel(expression, "<null>"),
                   SafeLabel(file, "<unknown>"),
                   line);
            fflush(stdout);
        }
    }

    void EndCase() noexcept {
        SaturatingIncU64(cases);
        if (caseFailures != 0) {
            SaturatingIncU64(failedCases);
        }
        MixDigest(caseChecks);
        MixDigest(caseFailures);
        printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL",
               SafeLabel(currentCase, "<unnamed>"),
               static_cast<unsigned long long>(caseChecks));
        fflush(stdout);
    }
};

inline void RunCase(TestContext& context, const char* name, void (*function)(TestContext&)) noexcept {
    context.BeginCase(name);
    if (function != nullptr) {
        function(context);
    } else {
        context.Check(false, "RunCase: null function pointer", __FILE__, __LINE__);
    }
    context.EndCase();
}

// Fault injection is test-only. All successful allocations and releases use
// the production implementation, including the deferred-release path.
class FailingAllocator final : public DomainBoundAllocator {
public:
    using DomainBoundAllocator::DomainBoundAllocator;

    [[nodiscard]] void* Allocate(size_t bytes, size_t alignment) noexcept override {
        SaturatingIncU64(m_attempts);
        if (m_failAll || (m_failOnAttempt != 0 && m_attempts == m_failOnAttempt)) {
            RecordFailure(bytes, alignment, ErrorCode::OutOfMemory);
            return nullptr;
        }
        return DomainBoundAllocator::Allocate(bytes, alignment);
    }

    void FailOnAttempt(uint64_t attempt) noexcept { m_failOnAttempt = attempt; }
    void FailNext() noexcept {
        if (m_attempts == UINT64_MAX) {
            m_failAll = true;
            return;
        }
        FailOnAttempt(m_attempts + 1u);
    }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = 0;
    }
    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }

private:
    uint64_t m_attempts = 0;
    uint64_t m_failOnAttempt = 0;
    bool m_failAll = false;
};

// Non-trivial tracked element with deterministic k-th relocation failure
// injection and destruction-order logging for strong-guarantee tests.
struct TrackedElement {
    static constexpr int kMaxDestroyLog = 64;

    inline static int live = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;
    inline static int destroyLog[kMaxDestroyLog] = {};
    inline static int destroyLogCount = 0;

    int value = 0;
    uint32_t tag = 0;

    TrackedElement() noexcept { SaturatingIncInt(live); }
    explicit TrackedElement(int initial, uint32_t initialTag = 0) noexcept : value(initial), tag(initialTag) {
        SaturatingIncInt(live);
    }
    TrackedElement(const TrackedElement& other) noexcept : value(other.value), tag(other.tag) {
        SaturatingIncInt(live);
    }
    TrackedElement(TrackedElement&& other) noexcept : value(other.value), tag(other.tag) {
        SaturatingIncInt(live);
        other.value = -1;
        other.tag = 0;
    }
    TrackedElement& operator=(const TrackedElement& other) noexcept {
        value = other.value;
        tag = other.tag;
        return *this;
    }
    TrackedElement& operator=(TrackedElement&& other) noexcept {
        value = other.value;
        tag = other.tag;
        other.value = -1;
        other.tag = 0;
        return *this;
    }
    ~TrackedElement() { SaturatingDecInt(live); }

    static void ResetAll() noexcept {
        live = 0;
        relocateCalls = 0;
        failAtCall = -1;
        destroyLogCount = 0;
        memset(destroyLog, 0, sizeof(destroyLog));
    }

    static void ResetFaultLog() noexcept {
        relocateCalls = 0;
        failAtCall = -1;
        destroyLogCount = 0;
        memset(destroyLog, 0, sizeof(destroyLog));
    }
};

// Growable sparse set built strictly on nova::Array with transactional
// strong-guarantee multi-buffer growth (values + denseKeys + sparseTable).
// Any OOM or k-th relocation failure rolls back all candidate storage and
// leaves existing pointers, capacities, generations, values and sparse<->dense
// mappings untouched.
template <typename T>
class GrowableSparseSet {
public:
    static constexpr uint32_t kInvalidSlot = 0xFFFFFFFFu;

    explicit GrowableSparseSet(AllocatorContext allocator) noexcept
        : m_allocator(allocator), m_values(allocator), m_denseKeys(allocator), m_sparse(allocator) {}

    ~GrowableSparseSet() = default;

    GrowableSparseSet(const GrowableSparseSet&) = delete;
    GrowableSparseSet& operator=(const GrowableSparseSet&) = delete;

    // Transactional 3-allocation growth (sparse, denseKeys, denseValues) so
    // point-by-point OOM injection hits allocations #1, #2, #3 cleanly and
    // k-th relocation hits elements 1..size with strict reverse-order rollback.
    [[nodiscard]] bool Grow(size_t newDenseCap, size_t newSparseCap) noexcept {
        if (!m_allocator.IsValid()) {
            return false;
        }
        const size_t targetDenseCap = newDenseCap > m_values.Capacity() ? newDenseCap : m_values.Capacity();
        const size_t targetSparseCap = newSparseCap > m_sparse.Size() ? newSparseCap : m_sparse.Size();
        if (targetDenseCap == m_values.Capacity() && targetSparseCap == m_sparse.Size()) {
            return true;
        }
        return CommitGrowth(targetDenseCap, targetSparseCap);
    }

    [[nodiscard]] bool TryInsert(uint32_t key, const T& value) noexcept {
        if (!m_allocator.IsValid() || key == kInvalidSlot || Contains(key)) {
            return false;
        }
        if (m_values.Size() == SIZE_MAX || m_values.Size() >= static_cast<size_t>(kInvalidSlot) ||
            static_cast<size_t>(key) == SIZE_MAX) {
            return false;
        }
        const size_t neededDense = m_values.Size() + 1u;
        const size_t neededSparse = static_cast<size_t>(key) + 1u;
        if (neededDense > m_values.Capacity() || neededSparse > m_sparse.Size()) {
            size_t nextDense = 4u;
            if (m_values.Capacity() != 0u) {
                nextDense = (m_values.Capacity() <= (SIZE_MAX / 2u)) ? (m_values.Capacity() * 2u) : neededDense;
            }
            while (nextDense < neededDense) {
                if (nextDense > (SIZE_MAX / 2u)) {
                    nextDense = neededDense;
                    break;
                }
                nextDense *= 2u;
            }
            size_t nextSparse = 8u;
            if (m_sparse.Size() != 0u) {
                nextSparse = (m_sparse.Size() <= (SIZE_MAX / 2u)) ? (m_sparse.Size() * 2u) : neededSparse;
            }
            while (nextSparse < neededSparse) {
                if (nextSparse > (SIZE_MAX / 2u)) {
                    nextSparse = neededSparse;
                    break;
                }
                nextSparse *= 2u;
            }
            if (!Grow(nextDense, nextSparse)) {
                return false;
            }
        }
        const uint32_t denseIndex = static_cast<uint32_t>(m_values.Size());
        if (!m_values.TryPushBack(value)) {
            return false;
        }
        if (!m_denseKeys.TryPushBack(key)) {
            m_values.PopBack();
            return false;
        }
        m_sparse.Data()[key] = denseIndex;
        return true;
    }

    [[nodiscard]] bool TrySwapRemove(uint32_t key) noexcept {
        if (!Contains(key) || m_values.Size() == 0u || m_values.Size() != m_denseKeys.Size()) {
            return false;
        }
        const uint32_t denseIndex = m_sparse.Data()[key];
        const uint32_t lastIndex = static_cast<uint32_t>(m_values.Size() - 1u);
        const uint32_t movedKey = m_denseKeys.Data()[lastIndex];

        SwapRemoveResult keyMove{};
        SwapRemoveResult valMove{};
        if (!m_denseKeys.TrySwapRemove(denseIndex, keyMove) || !m_values.TrySwapRemove(denseIndex, valMove)) {
            return false;
        }
        m_sparse.Data()[key] = kInvalidSlot;
        if (keyMove.moved) {
            m_sparse.Data()[movedKey] = denseIndex;
        }
        return true;
    }

    [[nodiscard]] bool Contains(uint32_t key) const noexcept {
        if (key >= m_sparse.Size()) {
            return false;
        }
        const uint32_t denseIndex = m_sparse.Data()[key];
        return denseIndex < m_denseKeys.Size() && m_denseKeys.Data()[denseIndex] == key;
    }

    [[nodiscard]] const T* Find(uint32_t key) const noexcept {
        if (!Contains(key)) {
            return nullptr;
        }
        return m_values.Data() + m_sparse.Data()[key];
    }

    [[nodiscard]] T* Find(uint32_t key) noexcept {
        if (!Contains(key)) {
            return nullptr;
        }
        return m_values.Data() + m_sparse.Data()[key];
    }

    [[nodiscard]] bool VerifyBijection() const noexcept {
        if (m_values.Size() != m_denseKeys.Size()) {
            return false;
        }
        size_t occupiedSparse = 0;
        for (size_t k = 0; k < m_sparse.Size(); ++k) {
            const uint32_t slot = m_sparse.Data()[k];
            if (slot != kInvalidSlot) {
                if (slot >= m_denseKeys.Size() || m_denseKeys.Data()[slot] != static_cast<uint32_t>(k)) {
                    return false;
                }
                ++occupiedSparse;
            }
        }
        if (occupiedSparse != m_denseKeys.Size()) {
            return false;
        }
        for (size_t i = 0; i < m_denseKeys.Size(); ++i) {
            const uint32_t key = m_denseKeys.Data()[i];
            if (key >= m_sparse.Size() || m_sparse.Data()[key] != static_cast<uint32_t>(i)) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_values.Size(); }
    [[nodiscard]] size_t DenseCapacity() const noexcept { return m_values.Capacity(); }
    [[nodiscard]] size_t SparseCapacity() const noexcept { return m_sparse.Size(); }
    [[nodiscard]] const T* ValuesData() const noexcept { return m_values.Data(); }
    [[nodiscard]] const uint32_t* DenseKeysData() const noexcept { return m_denseKeys.Data(); }
    [[nodiscard]] const uint32_t* SparseData() const noexcept { return m_sparse.Data(); }
    [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }

private:
    [[nodiscard]] bool CommitGrowth(size_t targetDenseCap, size_t targetSparseCap) noexcept {
        // Allocation #1: candidate sparse reverse index table (if growing sparse)
        Array<uint32_t> candidateSparse(m_allocator);
        const bool growSparse = targetSparseCap > m_sparse.Size();
        if (growSparse) {
            if (!candidateSparse.Reserve(targetSparseCap)) {
                return false;
            }
            for (size_t i = 0; i < targetSparseCap; ++i) {
                const uint32_t slot = i < m_sparse.Size() ? m_sparse.Data()[i] : kInvalidSlot;
                if (!candidateSparse.TryPushBack(slot)) {
                    return false;
                }
            }
        }

        // Allocation #2: candidate dense keys table (if growing dense)
        Array<uint32_t> candidateKeys(m_allocator);
        const bool growDense = targetDenseCap > m_values.Capacity();
        if (growDense) {
            if (!candidateKeys.Reserve(targetDenseCap)) {
                return false;
            }
            for (size_t i = 0; i < m_denseKeys.Size(); ++i) {
                if (!candidateKeys.TryPushBack(m_denseKeys.Data()[i])) {
                    return false;
                }
            }

            // Allocation #3: candidate dense values buffer (using Array::Reserve's
            // exact k-th relocation reverse-order rollback!)
            if (!m_values.Reserve(targetDenseCap)) {
                // candidateKeys and candidateSparse automatically free on scope exit;
                // m_values, m_denseKeys and m_sparse remain untouched.
                return false;
            }
            // All fallible steps succeeded! Commit dense keys atomically.
            m_denseKeys = std::move(candidateKeys);
        }

        if (growSparse) {
            m_sparse = std::move(candidateSparse);
        }
        SaturatingIncU64(m_generation);
        return true;
    }

    AllocatorContext m_allocator{};
    Array<T> m_values;
    Array<uint32_t> m_denseKeys;
    Array<uint32_t> m_sparse;
    uint64_t m_generation = 0;
};

void RunDomainAccountingSuite(TestContext& context) noexcept;
void RunCapacityBoundariesSuite(TestContext& context) noexcept;
void RunLedgerOrderSuite(TestContext& context) noexcept;
void RunTrackedSessionSuite(TestContext& context) noexcept;
void RunArenaAndLeaseSuite(TestContext& context) noexcept;
void RunDeferredFenceSuite(TestContext& context) noexcept;
void RunOomContainerSuite(TestContext& context) noexcept;

} // namespace nova::memtest

namespace nova {

template <>
struct ArrayRelocator<memtest::TrackedElement> {
    [[nodiscard]] static bool MoveConstruct(memtest::TrackedElement* destination,
                                            memtest::TrackedElement& source) noexcept {
        if (destination == nullptr) {
            return false;
        }
        memtest::SaturatingIncInt(memtest::TrackedElement::relocateCalls);
        if (memtest::TrackedElement::failAtCall > 0 &&
            memtest::TrackedElement::relocateCalls == memtest::TrackedElement::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(destination)) memtest::TrackedElement(source);
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(memtest::TrackedElement* destination,
                                            const memtest::TrackedElement& source) noexcept {
        if (destination == nullptr) {
            return false;
        }
        memtest::SaturatingIncInt(memtest::TrackedElement::relocateCalls);
        if (memtest::TrackedElement::failAtCall > 0 &&
            memtest::TrackedElement::relocateCalls == memtest::TrackedElement::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(destination)) memtest::TrackedElement(source);
        return true;
    }

    static void Destroy(memtest::TrackedElement* object) noexcept {
        if (object == nullptr) {
            return;
        }
        if (memtest::TrackedElement::destroyLogCount >= 0 &&
            memtest::TrackedElement::destroyLogCount < memtest::TrackedElement::kMaxDestroyLog) {
            memtest::TrackedElement::destroyLog[memtest::TrackedElement::destroyLogCount++] = object->value;
        }
        object->~TrackedElement();
    }
};

} // namespace nova

#define NOVA_MCHECK(context, ...) \
    do { \
        (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__); \
    } while (0)
