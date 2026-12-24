#pragma once

#include <stddef.h>
#include <stdint.h>
#include <new>

#include "allocator.hpp"
#include "capacity.hpp"

namespace nova {

// Size-classed slab allocator (MEM-05). Small allocations are rounded up to a
// power-of-two class; slabs are cached per class and released to the injected
// allocation context on destruction. Wrong-size or duplicate frees are rejected
// without touching the free list.
class SlabAllocator {
public:
    static constexpr size_t kMinClassBytes = 16;
    static constexpr size_t kMaxClassBytes = 256;
    static constexpr size_t kClassCount = 5;
    static constexpr uint32_t kChunksPerPage = 32;

    SlabAllocator() noexcept = default;
    explicit SlabAllocator(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~SlabAllocator();

    SlabAllocator(const SlabAllocator&) = delete;
    SlabAllocator& operator=(const SlabAllocator&) = delete;
    SlabAllocator(SlabAllocator&&) = delete;
    SlabAllocator& operator=(SlabAllocator&&) = delete;

    [[nodiscard]] static constexpr int ClassIndexOf(size_t sizeBytes) noexcept {
        if (sizeBytes == 0 || sizeBytes > kMaxClassBytes) {
            return -1;
        }
        size_t classSize = kMinClassBytes;
        int index = 0;
        while (classSize < sizeBytes) {
            classSize <<= 1;
            ++index;
        }
        return index;
    }

    [[nodiscard]] static constexpr size_t ChunkSizeOf(size_t classIndex) noexcept {
        return classIndex < kClassCount ? kMinClassBytes << classIndex : 0;
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes) noexcept;
    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes) noexcept;

    [[nodiscard]] size_t ActiveCount() const noexcept { return m_activeCount; }
    [[nodiscard]] size_t ActiveBytes() const noexcept { return m_activeBytes; }
    [[nodiscard]] size_t PageCount() const noexcept { return m_pageCount; }
    [[nodiscard]] uint64_t FailureCount() const noexcept { return m_failureCount; }
    [[nodiscard]] size_t ClassPageCount(size_t classIndex) const noexcept;

private:
    struct Page {
        Page* next = nullptr;
        unsigned char* memory = nullptr;
        void* block = nullptr;
        size_t blockBytes = 0;
        uint64_t allocatedMask = 0;
        uint32_t classIndex = 0;
        int32_t freeHead = -1;
        int32_t nextFree[kChunksPerPage]{};
    };
    static_assert(alignof(Page) <= kMinClassBytes, "slab chunk alignment must cover page metadata");

    [[nodiscard]] Page* CreatePage(size_t classIndex) noexcept;
    void DestroyAll() noexcept;

    AllocatorContext m_allocator{};
    Page* m_pages[kClassCount]{};
    size_t m_activeCount = 0;
    size_t m_activeBytes = 0;
    size_t m_pageCount = 0;
    uint64_t m_failureCount = 0;
};

inline SlabAllocator::~SlabAllocator() { DestroyAll(); }

inline void SlabAllocator::DestroyAll() noexcept {
    for (size_t classIndex = 0; classIndex < kClassCount; ++classIndex) {
        Page* page = m_pages[classIndex];
        while (page != nullptr) {
            Page* next = page->next;
            if (m_allocator.IsValid()) {
                void* block = page->block;
                const size_t blockBytes = page->blockBytes;
                const size_t chunkSize = ChunkSizeOf(page->classIndex);
                page->~Page();
                m_allocator.DeallocateRaw(block, blockBytes, chunkSize);
            }
            page = next;
        }
        m_pages[classIndex] = nullptr;
    }
    m_activeCount = 0;
    m_activeBytes = 0;
    m_pageCount = 0;
}

inline typename SlabAllocator::Page* SlabAllocator::CreatePage(size_t classIndex) noexcept {
    if (!m_allocator.IsValid()) {
        return nullptr;
    }
    const size_t chunkSize = ChunkSizeOf(classIndex);
    if (chunkSize == 0) {
        return nullptr;
    }
    size_t metadataBytes = 0;
    if (!AlignUpChecked(sizeof(Page), chunkSize, metadataBytes)) {
        return nullptr;
    }
    size_t payloadBytes = 0;
    size_t totalBytes = 0;
    if (!CheckByteSize(kChunksPerPage, chunkSize, payloadBytes) ||
        !CheckAddSize(metadataBytes, payloadBytes, totalBytes)) {
        return nullptr;
    }
    void* block = m_allocator.AllocateRaw(totalBytes, chunkSize);
    if (block == nullptr) {
        return nullptr;
    }
    if ((reinterpret_cast<uintptr_t>(block) & (chunkSize - 1)) != 0) {
        m_allocator.DeallocateRaw(block, totalBytes, chunkSize);
        return nullptr;
    }
    Page* page = ::new (block) Page();
    page->memory = static_cast<unsigned char*>(block) + metadataBytes;
    page->block = block;
    page->blockBytes = totalBytes;
    page->classIndex = static_cast<uint32_t>(classIndex);
    page->allocatedMask = 0;
    page->freeHead = 0;
    for (uint32_t i = 0; i < kChunksPerPage; ++i) {
        page->nextFree[i] = static_cast<int32_t>(i + 1);
    }
    page->nextFree[kChunksPerPage - 1] = -1;
    page->next = m_pages[classIndex];
    m_pages[classIndex] = page;
    ++m_pageCount;
    return page;
}

inline void* SlabAllocator::Allocate(size_t sizeBytes) noexcept {
    const int classIndex = ClassIndexOf(sizeBytes);
    if (classIndex < 0) {
        ++m_failureCount;
        return nullptr;
    }
    Page* page = m_pages[classIndex];
    while (page != nullptr && page->freeHead < 0) {
        page = page->next;
    }
    if (page == nullptr) {
        page = CreatePage(static_cast<size_t>(classIndex));
        if (page == nullptr) {
            ++m_failureCount;
            return nullptr;
        }
    }
    const int32_t chunkIndex = page->freeHead;
    page->freeHead = page->nextFree[chunkIndex];
    page->allocatedMask |= (UINT64_C(1) << static_cast<uint32_t>(chunkIndex));
    const size_t chunkSize = ChunkSizeOf(static_cast<size_t>(classIndex));
    ++m_activeCount;
    m_activeBytes += chunkSize;
    return static_cast<void*>(page->memory + static_cast<size_t>(chunkIndex) * chunkSize);
}

inline bool SlabAllocator::Deallocate(void* ptr, size_t sizeBytes) noexcept {
    if (ptr == nullptr) {
        return false;
    }
    const int classIndex = ClassIndexOf(sizeBytes);
    if (classIndex < 0) {
        return false;
    }
    const uintptr_t pointerValue = reinterpret_cast<uintptr_t>(ptr);
    Page* owner = nullptr;
    for (size_t candidateClass = 0; candidateClass < kClassCount && owner == nullptr; ++candidateClass) {
        for (Page* page = m_pages[candidateClass]; page != nullptr; page = page->next) {
            const uintptr_t begin = reinterpret_cast<uintptr_t>(page->memory);
            const size_t length = ChunkSizeOf(page->classIndex) * static_cast<size_t>(kChunksPerPage);
            if (pointerValue >= begin && pointerValue - begin < length) {
                owner = page;
                break;
            }
        }
    }
    if (owner == nullptr) {
        return false;
    }
    if (owner->classIndex != static_cast<uint32_t>(classIndex)) {
        return false;
    }
    const size_t chunkSize = ChunkSizeOf(owner->classIndex);
    const uintptr_t begin = reinterpret_cast<uintptr_t>(owner->memory);
    const size_t offset = static_cast<size_t>(pointerValue - begin);
    if (offset % chunkSize != 0) {
        return false;
    }
    const size_t chunkIndex = offset / chunkSize;
    if (chunkIndex >= kChunksPerPage) {
        return false;
    }
    const uint64_t bit = UINT64_C(1) << static_cast<uint32_t>(chunkIndex);
    if ((owner->allocatedMask & bit) == 0) {
        return false;
    }
    owner->allocatedMask &= ~bit;
    owner->nextFree[chunkIndex] = owner->freeHead;
    owner->freeHead = static_cast<int32_t>(chunkIndex);
    --m_activeCount;
    m_activeBytes -= chunkSize;
    return true;
}

inline size_t SlabAllocator::ClassPageCount(size_t classIndex) const noexcept {
    if (classIndex >= kClassCount) {
        return 0;
    }
    size_t count = 0;
    for (const Page* page = m_pages[classIndex]; page != nullptr; page = page->next) {
        ++count;
    }
    return count;
}

} // namespace nova
