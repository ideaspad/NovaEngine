#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "memory/capacity.hpp"
#include "rhi.hpp"

namespace nova::rhi::test {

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
        Header header{};
        header.magic = kMagic;
        header.owner = m_instanceId;
        header.size = sizeBytes;
        header.alignment = alignment;
        header.base = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        ++m_activeBlocks;
        m_activeBytes += sizeBytes;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            return false;
        }
        Header header{};
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(Header)),
               sizeof(Header));
        if (header.magic != kMagic || header.owner != m_instanceId || header.size != sizeBytes ||
            header.alignment != alignment) {
            return false;
        }
        free(header.base);
        --m_activeBlocks;
        m_activeBytes -= sizeBytes;
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    void FailAll() noexcept { m_failAll = true; }
    void AllowAll() noexcept {
        m_failAll = false;
        m_failOnAttempt = -1;
    }
    void FailOnAttempt(uint64_t attemptNumber) noexcept { m_failOnAttempt = static_cast<int64_t>(attemptNumber); }
    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }
    [[nodiscard]] uint64_t Failures() const noexcept { return m_failures; }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static constexpr uint64_t kMagic = UINT64_C(0x5248495445535431);

    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_failures = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
    int64_t m_failOnAttempt = -1;
    bool m_failAll = false;
};

[[nodiscard]] inline rhi::TextureDesc ColorTextureDesc(rhi::u32 width, rhi::u32 height, rhi::Format format,
                                                       rhi::TextureUsage usage = rhi::TextureUsage::ColorAttachment |
                                                                                 rhi::TextureUsage::Sampled |
                                                                                 rhi::TextureUsage::CopySrc |
                                                                                 rhi::TextureUsage::CopyDst,
                                                       rhi::u32 mipLevels = 1, rhi::u32 arrayLayers = 1) noexcept {
    rhi::TextureDesc desc;
    desc.dimension = rhi::TextureDimension::Dim2D;
    desc.format = format;
    desc.extent.width = width;
    desc.extent.height = height;
    desc.extent.depth = 1;
    desc.mipLevels = mipLevels;
    desc.arrayLayers = arrayLayers;
    desc.sampleCount = 1;
    desc.usage = usage;
    return desc;
}

[[nodiscard]] inline rhi::ShaderModuleDesc ShaderDesc(rhi::ShaderStage stage) noexcept {
    rhi::ShaderModuleDesc desc;
    desc.stage = stage;
    desc.entryPoint = StringView("main");
    desc.source = StringView("/* shader source */");
    return desc;
}

} // namespace nova::rhi::test

#define NOVA_CHECK(context, ...) \
    (context).Check(static_cast<bool>(__VA_ARGS__), #__VA_ARGS__, __FILE__, __LINE__)
