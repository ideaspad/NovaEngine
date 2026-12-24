#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "memory_accounting.hpp"
#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"

namespace nova {

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING

// Test-only / non-shipping per-domain wrapper allocator (RFC-0012 / memory.md §4).
// Production code uses TrackedMemorySession directly without per-block headers.
// The ledger lock serializes accounting, block transitions and counters.
// Owners must serialize access to the same block and never reuse freed pointers.
// The ledger outlives the allocator, which outlives its contexts and all blocks.
// Bind one leaf per allocator. An unknown domain yields an invalid context.
// Reserved bytes count aligned payload capacity, excluding headers, alignment
// gaps and host heap overhead. Only pass live blocks from this allocator family.
// The caller must wait for readers and fences before completing a deferred free.
class DomainBoundAllocator : public IAllocator {
public:
    DomainBoundAllocator(MemoryAccounting& accounting, MemoryDomainId domain) noexcept
        : m_instanceId(ResolveInstanceId(accounting, domain)),
          m_accounting(accounting), m_domain(domain) {}

    ~DomainBoundAllocator() override = default;

    DomainBoundAllocator(const DomainBoundAllocator&) = delete;
    DomainBoundAllocator& operator=(const DomainBoundAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    [[nodiscard]] MemoryDomainId Domain() const noexcept { return m_domain; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_instanceId == 0) {
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            RecordFailure(sizeBytes, alignment, ErrorCode::InvalidAlignment);
            return nullptr;
        }
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        const size_t reservedBytes = ReservedSizeFor(sizeBytes, alignment);
        size_t total = 0;
        if (reservedBytes == 0 || !CheckAddSize(sizeof(BlockHeader), effectiveAlignment - 1, total) ||
            !CheckAddSize(total, reservedBytes, total)) {
            RecordFailure(sizeBytes, alignment, ErrorCode::SizeOverflow);
            return nullptr;
        }
        void* rawBase = malloc(total);
        if (rawBase == nullptr) {
            RecordFailure(sizeBytes, alignment, ErrorCode::OutOfMemory);
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(rawBase) + sizeof(BlockHeader);
        const uintptr_t aligned =
                (start + (effectiveAlignment - 1)) & ~(static_cast<uintptr_t>(effectiveAlignment) - 1);
        BlockHeader header{};
        header.magic = kMagic;
        header.ownerInstanceId = m_instanceId;
        header.domain = m_domain;
        header.requestedSize = sizeBytes;
        header.reservedSize = reservedBytes;
        header.requestedAlignment = alignment;
        header.rawBase = rawBase;
        header.deferred = 0;
        memcpy(reinterpret_cast<void*>(aligned - sizeof(BlockHeader)), &header, sizeof(BlockHeader));

        {
            MemoryAccounting::Guard guard(m_accounting);
            if (m_accounting.AllocateLocked(m_domain, sizeBytes, reservedBytes)) {
                ++m_activeBlocks;
                m_activeRequestedBytes += static_cast<uint64_t>(sizeBytes);
                m_activeReservedBytes += static_cast<uint64_t>(reservedBytes);
                // Only allocation can increase residency. OnAllocate already checked
                // the enclosing domain's active + pending total for overflow.
                const uint64_t currentReservedBytes = m_activeReservedBytes + m_pendingFreeBytes;
                if (currentReservedBytes > m_peakReservedBytes) {
                    m_peakReservedBytes = currentReservedBytes;
                }
                ++m_totalAllocations;
                return reinterpret_cast<void*>(aligned);
            }
            RecordFailureLocked(sizeBytes, alignment, ErrorCode::Overflow);
        }
        free(rawBase);
        return nullptr;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        void* raw = nullptr;
        {
            MemoryAccounting::Guard guard(m_accounting);
            if (!DeallocateLocked(ptr, sizeBytes, alignment, raw)) {
                return false;
            }
        }
        free(raw);
        return true;
    }

private:
    [[nodiscard]] bool DeallocateLocked(void* ptr, size_t sizeBytes, size_t alignment, void*& raw) noexcept {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_invalidFreeCount;
            return false;
        }
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        if (addr < sizeof(BlockHeader) || (addr & (effectiveAlignment - 1u)) != 0u) {
            ++m_invalidFreeCount;
            return false;
        }
        BlockHeader header{};
        memcpy(&header, reinterpret_cast<const void*>(addr - sizeof(BlockHeader)), sizeof(BlockHeader));
        if (header.magic != kMagic) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.ownerInstanceId != m_instanceId || header.domain != m_domain) {
            ++m_crossDomainFreeCount;
            return false;
        }
        if (m_instanceId == 0 || header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.deferred != 0 || m_activeBlocks == 0 ||
            m_activeRequestedBytes < static_cast<uint64_t>(header.requestedSize) ||
            m_activeReservedBytes < static_cast<uint64_t>(header.reservedSize)) {
            ++m_invalidFreeCount;
            return false;
        }
        if (!m_accounting.FreeLocked(m_domain, static_cast<uint64_t>(header.requestedSize),
                                     static_cast<uint64_t>(header.reservedSize), false)) {
            ++m_invalidFreeCount;
            return false;
        }
        void* headerPtr = reinterpret_cast<void*>(addr - sizeof(BlockHeader));
        ZeroHeaderMagic(headerPtr);
        --m_activeBlocks;
        m_activeRequestedBytes -= static_cast<uint64_t>(header.requestedSize);
        m_activeReservedBytes -= static_cast<uint64_t>(header.reservedSize);
        ++m_totalDeallocations;
        raw = header.rawBase;
        return true;
    }

public:
    // Marks an owned allocation as retired on CPU and awaiting reader/fence exit.
    // Backing memory remains valid until CompleteDeferredFree is called.
    [[nodiscard]] bool MarkDeferredFree(void* ptr, size_t sizeBytes, size_t alignment) noexcept {
        MemoryAccounting::Guard guard(m_accounting);
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_invalidFreeCount;
            return false;
        }
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        if (addr < sizeof(BlockHeader) || (addr & (effectiveAlignment - 1u)) != 0u) {
            ++m_invalidFreeCount;
            return false;
        }
        BlockHeader header{};
        memcpy(&header, reinterpret_cast<const void*>(addr - sizeof(BlockHeader)), sizeof(BlockHeader));
        if (header.magic != kMagic) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.ownerInstanceId != m_instanceId || header.domain != m_domain) {
            ++m_crossDomainFreeCount;
            return false;
        }
        if (m_instanceId == 0 || header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.deferred != 0 || m_activeBlocks == 0 ||
            m_activeRequestedBytes < static_cast<uint64_t>(header.requestedSize) ||
            m_activeReservedBytes < static_cast<uint64_t>(header.reservedSize)) {
            ++m_invalidFreeCount;
            return false;
        }
        if (!m_accounting.FreeLocked(m_domain, static_cast<uint64_t>(header.requestedSize),
                                     static_cast<uint64_t>(header.reservedSize), true)) {
            ++m_invalidFreeCount;
            return false;
        }
        header.deferred = 1;
        memcpy(reinterpret_cast<void*>(addr - sizeof(BlockHeader)), &header, sizeof(BlockHeader));
        --m_activeBlocks;
        m_activeRequestedBytes -= static_cast<uint64_t>(header.requestedSize);
        m_activeReservedBytes -= static_cast<uint64_t>(header.reservedSize);
        ++m_pendingFreeBlocks;
        m_pendingFreeBytes += static_cast<uint64_t>(header.reservedSize);
        return true;
    }

    // Physically frees a previously deferred allocation after its readers and
    // device fence have completed.
    [[nodiscard]] bool CompleteDeferredFree(void* ptr, size_t sizeBytes, size_t alignment) noexcept {
        void* raw = nullptr;
        {
            MemoryAccounting::Guard guard(m_accounting);
            if (!CompleteDeferredFreeLocked(ptr, sizeBytes, alignment, raw)) {
                return false;
            }
        }
        free(raw);
        return true;
    }

private:
    [[nodiscard]] bool CompleteDeferredFreeLocked(void* ptr, size_t sizeBytes, size_t alignment, void*& raw) noexcept {
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_invalidFreeCount;
            return false;
        }
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        if (addr < sizeof(BlockHeader) || (addr & (effectiveAlignment - 1u)) != 0u) {
            ++m_invalidFreeCount;
            return false;
        }
        BlockHeader header{};
        memcpy(&header, reinterpret_cast<const void*>(addr - sizeof(BlockHeader)), sizeof(BlockHeader));
        if (header.magic != kMagic) {
            ++m_invalidFreeCount;
            return false;
        }
        if (header.ownerInstanceId != m_instanceId || header.domain != m_domain) {
            ++m_crossDomainFreeCount;
            return false;
        }
        if (m_instanceId == 0 || header.requestedSize != sizeBytes || header.requestedAlignment != alignment ||
            header.deferred != 1 || m_pendingFreeBlocks == 0 ||
            m_pendingFreeBytes < static_cast<uint64_t>(header.reservedSize)) {
            ++m_invalidFreeCount;
            return false;
        }
        if (!m_accounting.CompleteLocked(m_domain, static_cast<uint64_t>(header.reservedSize))) {
            ++m_invalidFreeCount;
            return false;
        }
        void* headerPtr = reinterpret_cast<void*>(addr - sizeof(BlockHeader));
        header.deferred = 0;
        memcpy(headerPtr, &header, sizeof(BlockHeader));
        ZeroHeaderMagic(headerPtr);
        --m_pendingFreeBlocks;
        m_pendingFreeBytes -= static_cast<uint64_t>(header.reservedSize);
        ++m_totalDeallocations;
        raw = header.rawBase;
        return true;
    }

public:
    [[nodiscard]] static size_t ReservedSizeFor(size_t sizeBytes, size_t alignment) noexcept {
        const size_t effectiveAlignment = alignment > alignof(BlockHeader) ? alignment : alignof(BlockHeader);
        if (!IsValidAlignment(alignment)) {
            return 0;
        }
        size_t reserved = 0;
        (void)AlignUpChecked(sizeBytes == 0 ? 1u : sizeBytes, effectiveAlignment, reserved);
        return reserved;
    }

    [[nodiscard]] uint64_t Failures() const noexcept { return ReadCounter(m_failures); }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return ReadCounter(m_activeBlocks); }
    [[nodiscard]] uint64_t PendingFreeBlocks() const noexcept { return ReadCounter(m_pendingFreeBlocks); }
    [[nodiscard]] uint64_t ActiveRequestedBytes() const noexcept { return ReadCounter(m_activeRequestedBytes); }
    [[nodiscard]] uint64_t ActiveReservedBytes() const noexcept { return ReadCounter(m_activeReservedBytes); }
    [[nodiscard]] uint64_t PendingFreeBytes() const noexcept { return ReadCounter(m_pendingFreeBytes); }
    // Lifetime high-water mark, including retired blocks awaiting physical release.
    [[nodiscard]] uint64_t PeakReservedBytes() const noexcept { return ReadCounter(m_peakReservedBytes); }
    [[nodiscard]] uint64_t CrossDomainFreeCount() const noexcept { return ReadCounter(m_crossDomainFreeCount); }
    [[nodiscard]] uint64_t InvalidFreeCount() const noexcept { return ReadCounter(m_invalidFreeCount); }
    [[nodiscard]] uint64_t TotalAllocations() const noexcept { return ReadCounter(m_totalAllocations); }
    [[nodiscard]] uint64_t TotalDeallocations() const noexcept { return ReadCounter(m_totalDeallocations); }

    [[nodiscard]] bool IsClean() const noexcept {
        MemoryAccounting::Guard guard(m_accounting);
        return m_activeBlocks == 0 && m_pendingFreeBlocks == 0 && m_activeRequestedBytes == 0 &&
               m_activeReservedBytes == 0 && m_pendingFreeBytes == 0;
    }

private:
    struct BlockHeader {
        uint64_t magic;
        uint64_t ownerInstanceId;
        MemoryDomainId domain;
        uint32_t deferred;
        size_t requestedSize;
        size_t reservedSize;
        size_t requestedAlignment;
        void* rawBase;
    };
    static_assert(sizeof(BlockHeader) % alignof(BlockHeader) == 0);
    static_assert(offsetof(BlockHeader, magic) == 0);
    static constexpr uint64_t kMagic = UINT64_C(0x4E4F5641444F4D31);

    [[nodiscard]] static uint64_t ResolveInstanceId(MemoryAccounting& accounting, MemoryDomainId domain) noexcept {
        MemoryAccounting::Guard guard(accounting);
        return accounting.IsValidDomain(domain) ? NextAllocatorInstanceId() : 0u;
    }

    static void ZeroHeaderMagic(void* headerPtr) noexcept {
        volatile unsigned char* magicBytes = static_cast<volatile unsigned char*>(headerPtr);
        for (size_t i = 0; i < sizeof(uint64_t); ++i) {
            magicBytes[i] = 0;
        }
    }

protected:
    void RecordFailure(size_t sizeBytes, size_t alignment, ErrorCode code) noexcept {
        MemoryAccounting::Guard guard(m_accounting);
        RecordFailureLocked(sizeBytes, alignment, code);
    }

private:
    [[nodiscard]] uint64_t ReadCounter(const uint64_t& counter) const noexcept {
        MemoryAccounting::Guard guard(m_accounting);
        return counter;
    }

    void RecordFailureLocked(size_t sizeBytes, size_t alignment, ErrorCode code) noexcept {
        ++m_failures;
        (void)m_accounting.FailureLocked(m_domain, static_cast<uint64_t>(sizeBytes), alignment, code);
    }

private:
    uint64_t m_instanceId = 0;
    MemoryAccounting& m_accounting;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    uint64_t m_failures = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_pendingFreeBlocks = 0;
    uint64_t m_activeRequestedBytes = 0;
    uint64_t m_activeReservedBytes = 0;
    uint64_t m_pendingFreeBytes = 0;
    uint64_t m_peakReservedBytes = 0;
    uint64_t m_crossDomainFreeCount = 0;
    uint64_t m_invalidFreeCount = 0;
    uint64_t m_totalAllocations = 0;
    uint64_t m_totalDeallocations = 0;
};

#endif // !defined(NOVA_SHIPPING) || !NOVA_SHIPPING

} // namespace nova
