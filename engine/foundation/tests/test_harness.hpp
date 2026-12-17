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

struct TestContext {
    uint64_t cases = 0;
    uint64_t failedCases = 0;
    uint64_t checks = 0;
    uint64_t failures = 0;
    const char* currentCase = "";
    uint64_t caseChecks = 0;
    uint64_t caseFailures = 0;

    void BeginCase(const char* name) noexcept {
        currentCase = name;
        caseChecks = 0;
        caseFailures = 0;
    }

    void Check(bool condition, const char* expression, const char* file, int line) noexcept {
        ++checks;
        ++caseChecks;
        if (!condition) {
            ++failures;
            ++caseFailures;
            printf("FAIL %s: %s (%s:%d)\n", currentCase, expression, file, line);
        }
    }

    void EndCase() noexcept {
        ++cases;
        if (caseFailures != 0) {
            ++failedCases;
        }
        printf("%s %s (%llu checks)\n", caseFailures == 0 ? "PASS" : "FAIL", currentCase,
               static_cast<unsigned long long>(caseChecks));
    }
};

inline void RunCase(TestContext& context, const char* name, void (*function)(TestContext&)) {
    context.BeginCase(name);
    function(context);
    context.EndCase();
}

// Scriptable allocator for failure injection and leak accounting (MEM/ARR tests).
class TestAllocator final : public IAllocator {
public:
    TestAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~TestAllocator() override = default;

    TestAllocator(const TestAllocator&) = delete;
    TestAllocator& operator=(const TestAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failAll || (m_failOnAttempt > 0 && static_cast<int64_t>(m_attempts) == m_failOnAttempt)) {
            ++m_failures;
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            ++m_failures;
            return nullptr;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        size_t total = 0;
        if (!CheckAddSize(sizeof(Header), effective - 1, total) || !CheckAddSize(total, sizeBytes, total)) {
            ++m_failures;
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            ++m_failures;
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(Header);
        const uintptr_t aligned = (start + (effective - 1)) & ~(static_cast<uintptr_t>(effective) - 1);
        Header header;
        header.magic = kMagic;
        header.owner = m_instanceId;
        header.size = sizeBytes;
        header.alignment = alignment;
        header.base = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        ++m_activeBlocks;
        m_activeBytes += sizeBytes;
        if (m_activeBytes > m_peakBytes) {
            m_peakBytes = m_activeBytes;
        }
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            return false;
        }
        Header header;
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(Header)),
               sizeof(Header));
        if (header.magic != kMagic || header.owner != m_instanceId || header.size != sizeBytes ||
            header.alignment != alignment) {
            return false;
        }
        free(header.base);
        ++m_deallocations;
        --m_activeBlocks;
        m_activeBytes -= sizeBytes;
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void FailOnAttempt(uint64_t attempt) noexcept { m_failOnAttempt = static_cast<int64_t>(attempt); }
    void FailNext() noexcept { m_failOnAttempt = static_cast<int64_t>(m_attempts + 1); }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = -1;
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }
    [[nodiscard]] uint64_t Deallocations() const noexcept { return m_deallocations; }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }
    [[nodiscard]] uint64_t PeakBytes() const noexcept { return m_peakBytes; }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static_assert(sizeof(Header) % alignof(Header) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x54455354414C4C31);

    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_failures = 0;
    uint64_t m_deallocations = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
    uint64_t m_peakBytes = 0;
    int64_t m_failOnAttempt = -1;
    bool m_failAll = false;
};

// Tracks live objects to detect leaks and double-destruction.
struct Counted {
    inline static int live = 0;
    int value = 0;

    Counted() noexcept { ++live; }
    explicit Counted(int initial) noexcept : value(initial) { ++live; }
    Counted(const Counted& other) noexcept : value(other.value) { ++live; }
    Counted(Counted&& other) noexcept : value(other.value) {
        ++live;
        other.value = -1;
    }
    Counted& operator=(const Counted& other) noexcept {
        value = other.value;
        return *this;
    }
    Counted& operator=(Counted&& other) noexcept {
        value = other.value;
        other.value = -1;
        return *this;
    }
    ~Counted() { --live; }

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

    FragileElement() noexcept { ++live; }
    explicit FragileElement(int initial) noexcept : value(initial) { ++live; }
    FragileElement(const FragileElement& other) noexcept : value(other.value) { ++live; }
    FragileElement(FragileElement&& other) noexcept : value(other.value) {
        ++live;
        other.value = -1;
    }
    FragileElement& operator=(const FragileElement& other) noexcept {
        value = other.value;
        return *this;
    }
    FragileElement& operator=(FragileElement&& other) noexcept {
        value = other.value;
        other.value = -1;
        return *this;
    }
    ~FragileElement() { --live; }

    static void ResetAll() noexcept {
        live = 0;
        relocateCalls = 0;
        failAtCall = -1;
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
        ++test::FragileElement::relocateCalls;
        if (test::FragileElement::failAtCall > 0 &&
            test::FragileElement::relocateCalls == test::FragileElement::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(destination)) test::FragileElement(source);
        return true;
    }

    [[nodiscard]] static bool CopyConstruct(test::FragileElement* destination,
                                            const test::FragileElement& source) noexcept {
        ++test::FragileElement::relocateCalls;
        if (test::FragileElement::failAtCall > 0 &&
            test::FragileElement::relocateCalls == test::FragileElement::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(destination)) test::FragileElement(source);
        return true;
    }

    static void Destroy(test::FragileElement* object) noexcept {
        if (test::FragileElement::destroyLogCount < 32) {
            test::FragileElement::destroyLog[test::FragileElement::destroyLogCount++] = object->value;
        }
        object->~FragileElement();
    }
};

} // namespace nova

#define NOVA_CHECK(context, ...) \
    (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
