#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>

#include "capacity.hpp"

namespace nova {

// Injectable allocation boundary (MEM-01). Foundation never reaches a global
// memory entry point; every owner receives an AllocatorContext by value.

enum class AllocStatus : uint8_t {
    Ok = 0,
    OutOfMemory,
    InvalidAlignment,
    SizeOverflow,
    CrossContext,
    InvalidPointer,
    NotSupported,
};

using AllocateFn = void* (*)(void* state, size_t sizeBytes, size_t alignment) noexcept;
using DeallocateFn = bool (*)(void* state, void* ptr, size_t sizeBytes, size_t alignment) noexcept;

struct AllocatorContext {
    void* state = nullptr;
    AllocateFn allocate = nullptr;
    DeallocateFn deallocate = nullptr;
    uint64_t instanceId = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return allocate != nullptr && deallocate != nullptr && instanceId != 0;
    }

    [[nodiscard]] void* AllocateRaw(size_t sizeBytes, size_t alignment) const noexcept {
        if (!IsValid()) {
            return nullptr;
        }
        return allocate(state, sizeBytes, alignment);
    }

    bool DeallocateRaw(void* ptr, size_t sizeBytes, size_t alignment) const noexcept {
        if (deallocate == nullptr || ptr == nullptr || instanceId == 0) {
            return false;
        }
        return deallocate(state, ptr, sizeBytes, alignment);
    }
};

// Monotonic source of allocator instance identities. This is an identity
// counter, not a memory entry point or service registry.
[[nodiscard]] inline uint64_t NextAllocatorInstanceId() noexcept {
    static std::atomic<uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

class IAllocator {
public:
    virtual ~IAllocator() = default;
    [[nodiscard]] virtual void* Allocate(size_t sizeBytes, size_t alignment) noexcept = 0;
    virtual bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept = 0;
    [[nodiscard]] virtual uint64_t InstanceId() const noexcept = 0;
};

namespace detail {

inline void* AllocatorThunkAllocate(void* state, size_t sizeBytes, size_t alignment) noexcept {
    return static_cast<IAllocator*>(state)->Allocate(sizeBytes, alignment);
}

inline bool AllocatorThunkDeallocate(void* state, void* ptr, size_t sizeBytes, size_t alignment) noexcept {
    return static_cast<IAllocator*>(state)->Deallocate(ptr, sizeBytes, alignment);
}

} // namespace detail

[[nodiscard]] inline AllocatorContext MakeAllocatorContext(IAllocator& allocator) noexcept {
    AllocatorContext ctx;
    ctx.state = &allocator;
    ctx.allocate = &detail::AllocatorThunkAllocate;
    ctx.deallocate = &detail::AllocatorThunkDeallocate;
    ctx.instanceId = allocator.InstanceId();
    return ctx;
}

// Concrete heap-backed allocator with per-allocation ownership records.
// Deallocating through a different instance is rejected without freeing.
class HeapAllocator final : public IAllocator {
public:
    HeapAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~HeapAllocator() override = default;

    HeapAllocator(const HeapAllocator&) = delete;
    HeapAllocator& operator=(const HeapAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (!IsValidAlignment(alignment)) {
            m_failureCount.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        const size_t headerAlignment = alignof(AllocationHeader);
        const size_t effectiveAlignment = alignment > headerAlignment ? alignment : headerAlignment;
        size_t total = 0;
        if (!CheckAddSize(sizeof(AllocationHeader), effectiveAlignment - 1, total) ||
            !CheckAddSize(total, sizeBytes, total)) {
            m_failureCount.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            m_failureCount.fetch_add(1, std::memory_order_relaxed);
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(AllocationHeader);
        const uintptr_t aligned =
                (start + (effectiveAlignment - 1)) & ~(static_cast<uintptr_t>(effectiveAlignment) - 1);
        AllocationHeader header;
        header.magic = kMagic;
        header.ownerId = m_instanceId;
        header.requestedSize = sizeBytes;
        header.requestedAlignment = alignment;
        header.baseAllocation = base;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(AllocationHeader)), &header, sizeof(AllocationHeader));
        m_activeCount.fetch_add(1, std::memory_order_relaxed);
        m_activeBytes.fetch_add(static_cast<uint64_t>(sizeBytes), std::memory_order_relaxed);
        m_totalAllocationCount.fetch_add(1, std::memory_order_relaxed);
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            m_invalidDeallocationCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const size_t effectiveAlignment =
                alignment > alignof(AllocationHeader) ? alignment : alignof(AllocationHeader);
        if (addr < sizeof(AllocationHeader) ||
            (addr & (static_cast<uintptr_t>(effectiveAlignment) - 1u)) != 0u) {
            m_invalidDeallocationCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const uintptr_t headerAddr = addr - sizeof(AllocationHeader);
        void* headerPtr = reinterpret_cast<void*>(headerAddr);
        AllocationHeader header;
        memcpy(&header, headerPtr, sizeof(AllocationHeader));
        if (header.magic != kMagic) {
            m_invalidDeallocationCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (header.ownerId != m_instanceId) {
            m_crossContextDeallocationCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const uintptr_t baseAddr = reinterpret_cast<uintptr_t>(header.baseAllocation);
        if (header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.baseAllocation == nullptr || baseAddr > headerAddr ||
            (headerAddr - baseAddr) >= effectiveAlignment) {
            m_invalidDeallocationCount.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        // Zero header magic before freeing so stale/reused blocks cannot match
        // kMagic. Volatile byte writes avoid aliasing UB and prevent DSE.
        static_assert(offsetof(AllocationHeader, magic) == 0);
        volatile unsigned char* magicBytes = static_cast<volatile unsigned char*>(headerPtr);
        for (size_t i = 0; i < sizeof(header.magic); ++i) {
            magicBytes[i] = 0;
        }
        free(header.baseAllocation);
        m_activeCount.fetch_sub(1, std::memory_order_relaxed);
        m_activeBytes.fetch_sub(static_cast<uint64_t>(sizeBytes), std::memory_order_relaxed);
        m_totalDeallocationCount.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_activeCount.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t FailureCount() const noexcept { return m_failureCount.load(std::memory_order_relaxed); }
    [[nodiscard]] uint64_t CrossContextDeallocationCount() const noexcept {
        return m_crossContextDeallocationCount.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t InvalidDeallocationCount() const noexcept {
        return m_invalidDeallocationCount.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t TotalAllocationCount() const noexcept {
        return m_totalAllocationCount.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t TotalDeallocationCount() const noexcept {
        return m_totalDeallocationCount.load(std::memory_order_relaxed);
    }

private:
    struct AllocationHeader {
        uint64_t magic;
        uint64_t ownerId;
        size_t requestedSize;
        size_t requestedAlignment;
        void* baseAllocation;
    };
    static_assert(sizeof(AllocationHeader) % alignof(AllocationHeader) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x4E4F56414D454D31);

    uint64_t m_instanceId = 0;
    std::atomic<uint64_t> m_activeCount{0};
    std::atomic<uint64_t> m_activeBytes{0};
    std::atomic<uint64_t> m_failureCount{0};
    std::atomic<uint64_t> m_totalAllocationCount{0};
    std::atomic<uint64_t> m_totalDeallocationCount{0};
    std::atomic<uint64_t> m_crossContextDeallocationCount{0};
    std::atomic<uint64_t> m_invalidDeallocationCount{0};
};

} // namespace nova
