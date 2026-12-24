#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "../sequence/array.hpp"

namespace nova::test {

namespace harness_detail {

inline void SaturatingIncU64(uint64_t& value, bool* overflowed = nullptr) noexcept {
    if (value == UINT64_MAX) {
        if (overflowed != nullptr) {
            *overflowed = true;
        }
        return;
    }
    ++value;
}

inline void SaturatingAddU64(uint64_t& value, uint64_t delta, bool* overflowed = nullptr) noexcept {
    if (delta > UINT64_MAX - value) {
        value = UINT64_MAX;
        if (overflowed != nullptr) {
            *overflowed = true;
        }
        return;
    }
    value += delta;
}

inline void SaturatingSubU64(uint64_t& value, uint64_t delta, bool* underflowed = nullptr) noexcept {
    if (delta > value) {
        value = 0u;
        if (underflowed != nullptr) {
            *underflowed = true;
        }
        return;
    }
    value -= delta;
}

[[nodiscard]] inline const char* SafeText(const char* text, const char* fallback) noexcept {
    return (text != nullptr && text[0] != '\0') ? text : fallback;
}

} // namespace harness_detail

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;
    bool inCase = false;
    bool counterOverflow = false;

    ~TestContext() noexcept {
        fflush(stdout);
        fflush(stderr);
    }

    void BeginCase(const char* name) noexcept {
        if (inCase) {
            const char* previousCase = harness_detail::SafeText(currentCase, "<unnamed>");
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            harness_detail::SaturatingIncU64(cases, &counterOverflow);
            harness_detail::SaturatingIncU64(failedCases, &counterOverflow);
            printf("FAIL %s: BeginCase called before EndCase\n", previousCase);
            fflush(stdout);
        }
        currentCase = harness_detail::SafeText(name, "<unnamed>");
        caseChecks = 0;
        caseFailures = 0;
        inCase = true;
    }

    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        harness_detail::SaturatingIncU64(checks, &counterOverflow);
        harness_detail::SaturatingIncU64(caseChecks, &counterOverflow);
        if (!condition) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            printf("FAIL %s: %s (%s:%d)\n",
                   harness_detail::SafeText(currentCase, "<unnamed>"),
                   harness_detail::SafeText(expression, "<null-expr>"),
                   harness_detail::SafeText(file, "<unknown-file>"),
                   line);
            fflush(stdout);
        }
    }

    void ReportInvariantFailure(const char* message) noexcept {
        harness_detail::SaturatingIncU64(failures, &counterOverflow);
        if (inCase) {
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
        }
        printf("FAIL %s: %s\n",
               harness_detail::SafeText(currentCase, "<suite>"),
               harness_detail::SafeText(message, "<invariant-failure>"));
        fflush(stdout);
    }

    void EndCase() noexcept {
        const char* safeCase = harness_detail::SafeText(currentCase, "<unnamed>");
        if (!inCase) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            printf("FAIL %s: EndCase called without matching BeginCase\n", safeCase);
        }
        if (caseChecks == 0u) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            printf("FAIL %s: vacuous test case executed 0 checks\n", safeCase);
        }
        harness_detail::SaturatingIncU64(cases, &counterOverflow);
        const bool casePassed = (caseFailures == 0u && !counterOverflow);
        if (!casePassed) {
            harness_detail::SaturatingIncU64(failedCases, &counterOverflow);
        }
        printf("%s %s (%llu checks)\n", casePassed ? "PASS" : "FAIL", safeCase,
               static_cast<unsigned long long>(caseChecks));
        fflush(stdout);
        inCase = false;
        currentCase = "";
    }

    [[nodiscard]] bool Finalize() noexcept {
        if (inCase) {
            const char* safeCase = harness_detail::SafeText(currentCase, "<unnamed>");
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            harness_detail::SaturatingIncU64(caseFailures, &counterOverflow);
            harness_detail::SaturatingIncU64(cases, &counterOverflow);
            harness_detail::SaturatingIncU64(failedCases, &counterOverflow);
            printf("FAIL %s: unclosed test case (missing EndCase)\n", safeCase);
            inCase = false;
            currentCase = "";
        }
        if (cases == 0u) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            printf("FAIL <suite>: vacuous test suite executed 0 cases\n");
        }
        if (checks == 0u) {
            harness_detail::SaturatingIncU64(failures, &counterOverflow);
            printf("FAIL <suite>: vacuous test suite executed 0 checks\n");
        }
        if (counterOverflow) {
            if (failures == 0u) {
                failures = 1u;
            }
            printf("FAIL <suite>: test counter overflow detected\n");
        }
        fflush(stdout);
        return Passed();
    }

    [[nodiscard]] bool Passed() const noexcept {
        return cases > 0u && checks > 0u && failures == 0u && failedCases == 0u && !counterOverflow && !inCase;
    }
};

inline void RunCase(TestContext& context, const char* name, void (*function)(TestContext&)) {
    context.BeginCase(name);
    if (function == nullptr) {
        context.Check(false, "test case function pointer must not be null", __FILE__, __LINE__);
    } else {
        function(context);
    }
    context.EndCase();
}

// Scriptable allocator for failure injection and leak accounting (MEM/ARR tests).
class TestAllocator final : public IAllocator {
public:
    TestAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~TestAllocator() override {
        if (HasLeaks() || HasCounterErrors()) {
            fprintf(stderr,
                    "LEAK TestAllocator(id=%llu): active_blocks=%llu active_bytes=%llu overflow=%d underflow=%d\n",
                    static_cast<unsigned long long>(m_instanceId),
                    static_cast<unsigned long long>(m_activeBlocks),
                    static_cast<unsigned long long>(m_activeBytes),
                    m_counterOverflow ? 1 : 0,
                    m_counterUnderflow ? 1 : 0);
            fflush(stderr);
        }
    }

    TestAllocator(const TestAllocator&) = delete;
    TestAllocator& operator=(const TestAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        harness_detail::SaturatingIncU64(m_attempts, &m_counterOverflow);
        if (m_failAll || (m_hasFailTarget && m_attempts == m_failOnAttempt)) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        size_t total = 0;
        if (!CheckAddSize(sizeof(Header), effective - 1u, total) || !CheckAddSize(total, sizeBytes, total)) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            harness_detail::SaturatingIncU64(m_failures, &m_counterOverflow);
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(Header);
        const uintptr_t aligned = (start + (effective - 1u)) & ~(static_cast<uintptr_t>(effective) - 1u);
        Header header{};
        header.magic = kMagic;
        header.owner = m_instanceId;
        header.size = sizeBytes;
        header.alignment = alignment;
        header.base = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        harness_detail::SaturatingIncU64(m_activeBlocks, &m_counterOverflow);
        harness_detail::SaturatingAddU64(m_activeBytes, static_cast<uint64_t>(sizeBytes), &m_counterOverflow);
        if (m_activeBytes > m_peakBytes) {
            m_peakBytes = m_activeBytes;
        }
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (addr < sizeof(Header) || (addr & (static_cast<uintptr_t>(effective) - 1u)) != 0u) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        const uintptr_t headerAddr = addr - sizeof(Header);
        void* headerPtr = reinterpret_cast<void*>(headerAddr);
        Header header{};
        memcpy(&header, headerPtr, sizeof(Header));
        if (header.magic != kMagic) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        if (header.owner != m_instanceId) {
            harness_detail::SaturatingIncU64(m_crossContextDeallocations, &m_counterOverflow);
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(header.base);
        if (header.size != sizeBytes || header.alignment != alignment || header.base == nullptr ||
            baseAddr > headerAddr || (headerAddr - baseAddr) >= effective) {
            harness_detail::SaturatingIncU64(m_invalidDeallocations, &m_counterOverflow);
            return false;
        }
        static_assert(offsetof(Header, magic) == 0);
        volatile unsigned char* magicBytes = static_cast<volatile unsigned char*>(headerPtr);
        for (size_t i = 0; i < sizeof(header.magic); ++i) {
            magicBytes[i] = 0;
        }
        free(header.base);
        harness_detail::SaturatingIncU64(m_deallocations, &m_counterOverflow);
        harness_detail::SaturatingSubU64(m_activeBlocks, UINT64_C(1), &m_counterUnderflow);
        harness_detail::SaturatingSubU64(m_activeBytes, static_cast<uint64_t>(sizeBytes), &m_counterUnderflow);
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void FailOnAttempt(uint64_t attempt) noexcept {
        if (attempt == 0u) {
            m_hasFailTarget = false;
            m_failOnAttempt = 0u;
            return;
        }
        m_hasFailTarget = true;
        m_failOnAttempt = attempt;
    }
    void FailNext() noexcept {
        if (m_attempts == UINT64_MAX) {
            m_failAll = true;
            m_hasFailTarget = false;
            m_failOnAttempt = 0u;
            return;
        }
        m_hasFailTarget = true;
        m_failOnAttempt = m_attempts + UINT64_C(1);
    }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_hasFailTarget = false;
        m_failOnAttempt = 0u;
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }
    [[nodiscard]] uint64_t Deallocations() const noexcept { return m_deallocations; }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }
    [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes; }
    [[nodiscard]] uint64_t InvalidDeallocations() const noexcept { return m_invalidDeallocations; }
    [[nodiscard]] uint64_t CrossContextDeallocations() const noexcept { return m_crossContextDeallocations; }
    [[nodiscard]] bool HasLeaks() const noexcept { return m_activeBlocks != 0u || m_activeBytes != 0u; }
    [[nodiscard]] bool HasCounterErrors() const noexcept { return m_counterOverflow || m_counterUnderflow; }
    [[nodiscard]] bool IsClean() const noexcept { return !HasLeaks() && !HasCounterErrors(); }

    [[nodiscard]] bool VerifyNoLeaks(TestContext& context, const char* label = nullptr) const noexcept {
        if (IsClean()) {
            return true;
        }
        printf("FAIL %s: leak/accounting invariant violated for %s (id=%llu active_blocks=%llu "
               "active_bytes=%llu overflow=%d underflow=%d)\n",
               harness_detail::SafeText(context.currentCase, "<suite>"),
               harness_detail::SafeText(label, "TestAllocator"),
               static_cast<unsigned long long>(m_instanceId),
               static_cast<unsigned long long>(m_activeBlocks),
               static_cast<unsigned long long>(m_activeBytes),
               m_counterOverflow ? 1 : 0,
               m_counterUnderflow ? 1 : 0);
        context.ReportInvariantFailure("allocator leak or counter error detected");
        return false;
    }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static_assert(sizeof(Header) % alignof(Header) == 0);
    static_assert(offsetof(Header, magic) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x54455354414C4C31);

    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_failures = 0;
    uint64_t m_deallocations = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
    uint64_t m_peakBytes = 0;
    uint64_t m_invalidDeallocations = 0;
    uint64_t m_crossContextDeallocations = 0;
    uint64_t m_failOnAttempt = 0;
    bool m_hasFailTarget = false;
    bool m_failAll = false;
    bool m_counterOverflow = false;
    bool m_counterUnderflow = false;
};

// Tracks live objects to detect leaks and double-destruction.
struct Counted {
    inline static int live = 0;
    int value = 0;

    Counted() noexcept {
        if (live < INT32_MAX) {
            ++live;
        }
    }
    explicit Counted(int initial) noexcept : value(initial) {
        if (live < INT32_MAX) {
            ++live;
        }
    }
    Counted(const Counted& other) noexcept : value(other.value) {
        if (live < INT32_MAX) {
            ++live;
        }
    }
    Counted(Counted&& other) noexcept : value(other.value) {
        if (live < INT32_MAX) {
            ++live;
        }
        other.value = -1;
    }
    Counted& operator=(const Counted& other) noexcept {
        value = other.value;
        return *this;
    }
    Counted& operator=(Counted&& other) noexcept {
        if (this != &other) {
            value = other.value;
            other.value = -1;
        }
        return *this;
    }
    ~Counted() {
        if (live > INT32_MIN) {
            --live;
        }
    }

    static void ResetLive() noexcept { live = 0; }
};

// Non-trivial element with scripted relocation/copy failure and destroy logging.
struct FragileElement {
    inline static int live = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;
    inline static int destroyLog[32] = {};
    inline static int destroyLogCount = 0;
    int value = 0;

    FragileElement() noexcept {
        if (live < INT32_MAX) {
            ++live;
        }
    }
    explicit FragileElement(int initial) noexcept : value(initial) {
        if (live < INT32_MAX) {
            ++live;
        }
    }
    FragileElement(const FragileElement& other) noexcept : value(other.value) {
        if (live < INT32_MAX) {
            ++live;
        }
    }
    FragileElement(FragileElement&& other) noexcept : value(other.value) {
        if (live < INT32_MAX) {
            ++live;
        }
        other.value = -1;
    }
    FragileElement& operator=(const FragileElement& other) noexcept {
        value = other.value;
        return *this;
    }
    FragileElement& operator=(FragileElement&& other) noexcept {
        if (this != &other) {
            value = other.value;
            other.value = -1;
        }
        return *this;
    }
    ~FragileElement() {
        if (live > INT32_MIN) {
            --live;
        }
    }

    static void ResetAll() noexcept {
        live = 0;
        relocateCalls = 0;
        failAtCall = -1;
        memset(destroyLog, 0, sizeof(destroyLog));
        destroyLogCount = 0;
    }
};

} // namespace nova::test

namespace nova {

// Specialization that lets tests fail the k-th relocation or copy and records
// the order in which candidate objects are destroyed during rollback.
template <>
struct ArrayRelocator<test::FragileElement> {
    [[nodiscard]] static bool MoveConstruct(test::FragileElement* destination, test::FragileElement& source) noexcept {
        if (destination == nullptr) {
            return false;
        }
        if (test::FragileElement::relocateCalls < INT32_MAX) {
            ++test::FragileElement::relocateCalls;
        }
        if (test::FragileElement::failAtCall > 0 &&
            test::FragileElement::relocateCalls == test::FragileElement::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(destination)) test::FragileElement(source);
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(test::FragileElement* destination,
                                            const test::FragileElement& source) noexcept {
        if (destination == nullptr) {
            return false;
        }
        if (test::FragileElement::relocateCalls < INT32_MAX) {
            ++test::FragileElement::relocateCalls;
        }
        if (test::FragileElement::failAtCall > 0 &&
            test::FragileElement::relocateCalls == test::FragileElement::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(destination)) test::FragileElement(source);
        return true;
    }

    static void Destroy(test::FragileElement* object) noexcept {
        if (object == nullptr) {
            return;
        }
        if (test::FragileElement::destroyLogCount >= 0 && test::FragileElement::destroyLogCount < 32) {
            test::FragileElement::destroyLog[test::FragileElement::destroyLogCount++] = object->value;
        }
        object->~FragileElement();
    }
};

} // namespace nova

#define NOVA_CHECK(context, ...) \
    do { \
        (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__); \
    } while (0)
