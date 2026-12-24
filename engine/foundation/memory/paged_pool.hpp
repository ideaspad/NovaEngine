#pragma once

#include <stddef.h>
#include <stdint.h>
#include <atomic>
#include <new>
#include <type_traits>
#include <utility>

#include "allocator.hpp"
#include "capacity.hpp"

namespace nova {

namespace detail {

[[nodiscard]] inline uint16_t NextPagedPoolId16() noexcept {
    static std::atomic<uint32_t> counter{0};
    for (;;) {
        const uint32_t raw = counter.fetch_add(1u, std::memory_order_relaxed) + 1u;
        const uint16_t id = static_cast<uint16_t>(raw & 0xFFFFu);
        if (id != 0u) {
            return id;
        }
    }
}

[[nodiscard]] inline uint32_t NextPagedPoolId32() noexcept {
    static std::atomic<uint32_t> counter{0};
    for (;;) {
        const uint32_t id = counter.fetch_add(1u, std::memory_order_relaxed) + 1u;
        if (id != 0u) {
            return id;
        }
    }
}

} // namespace detail

// Paged object pool with pool-bound generational tickets (MEM-04).
// A released ticket becomes invalid; a slot whose generation would wrap is
// quarantined permanently instead of being reused; a ticket issued by another
// pool instance (including a previously destroyed pool at the same address)
// is rejected in O(1) via its embedded pool identity.
template <typename T, uint32_t MaxGeneration = 0xFFFFu>
class PagedPool {
public:
    static constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;
    static constexpr uint32_t kSlotsPerPage = 64;
    static constexpr bool kCompactTicket = (MaxGeneration <= 0xFFFFu);
    using GenerationType = std::conditional_t<kCompactTicket, uint16_t, uint32_t>;
    using PoolIdType = std::conditional_t<kCompactTicket, uint16_t, uint32_t>;
    static constexpr uint32_t kMaxGenerationField = kCompactTicket ? 0xFFFFu : 0xFFFFFFFFu;
    static_assert(MaxGeneration >= 1, "MaxGeneration must allow at least one live ticket");

    struct Ticket {
        uint32_t index = kInvalidIndex;
        GenerationType generation = 0;
        PoolIdType poolId = 0;

        constexpr Ticket() noexcept = default;
        constexpr Ticket(uint32_t inIndex, uint32_t inGeneration, PoolIdType inPoolId = 0) noexcept
            : index(inIndex),
              generation(inGeneration <= kMaxGenerationField ? static_cast<GenerationType>(inGeneration)
                                                             : GenerationType{0}),
              poolId(inPoolId) {}

        [[nodiscard]] constexpr bool IsValid() const noexcept {
            return index != kInvalidIndex && generation != 0 && poolId != 0;
        }
        constexpr bool operator==(const Ticket& other) const noexcept {
            return index == other.index && generation == other.generation && poolId == other.poolId;
        }
        constexpr bool operator!=(const Ticket& other) const noexcept { return !(*this == other); }
    };
    static_assert(!kCompactTicket || sizeof(Ticket) == 8, "Compact PagedPool::Ticket must remain 8 bytes");
    static_assert(std::is_trivially_copyable_v<Ticket>, "PagedPool::Ticket must be trivially copyable");

    PagedPool() noexcept = default;
    explicit PagedPool(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~PagedPool();

    PagedPool(const PagedPool&) = delete;
    PagedPool& operator=(const PagedPool&) = delete;
    PagedPool(PagedPool&&) = delete;
    PagedPool& operator=(PagedPool&&) = delete;

    [[nodiscard]] T* Acquire(Ticket& outTicket) noexcept {
        return AcquireImpl(outTicket, [](void* destination) { ::new (destination) T(); });
    }

    template <typename... Args>
    [[nodiscard]] T* AcquireWith(Ticket& outTicket, Args&&... args) noexcept {
        return AcquireImpl(outTicket, [&](void* destination) { ::new (destination) T(std::forward<Args>(args)...); });
    }

    [[nodiscard]] T* Resolve(const Ticket& ticket) noexcept;
    [[nodiscard]] const T* Resolve(const Ticket& ticket) const noexcept;
    [[nodiscard]] bool Release(const Ticket& ticket) noexcept;

    [[nodiscard]] size_t LiveCount() const noexcept { return m_liveCount; }
    [[nodiscard]] size_t PageCount() const noexcept { return m_pageCount; }
    [[nodiscard]] size_t QuarantinedSlotCount() const noexcept { return m_quarantinedCount; }
    [[nodiscard]] size_t TotalSlotCount() const noexcept { return m_pageCount * static_cast<size_t>(kSlotsPerPage); }
    [[nodiscard]] PoolIdType PoolId() const noexcept { return m_poolId; }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }

private:
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
    struct Slot {
        alignas(T) unsigned char storage[sizeof(T)];
        uint32_t generation = 0;
        bool occupied = false;
        bool quarantined = false;
    };

    struct Page {
        uint64_t availableMask = ~UINT64_C(0);
        Slot slots[kSlotsPerPage];
    };
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    static_assert(kSlotsPerPage == 64, "Page::availableMask assumes 64 slots per page");

    // During growth there is always a spare entry. Until the table fills,
    // the last entry owns the previous table if the parent refused its free.
    union Entry {
        Page* page;
        Entry* retired;
    };
    static_assert(sizeof(Entry) == sizeof(Page*) && alignof(Entry) == alignof(Page*));

    [[nodiscard]] bool ReleaseRetiredTable() noexcept {
        if (m_pageCount == m_pageCapacity) {
            return true;
        }
        Entry*& retired = m_pages[m_pageCapacity - 1].retired;
        if (retired == nullptr) {
            return true;
        }
        // Every expansion doubles a previously validated table size.
        if (!m_allocator.DeallocateRaw(retired, (m_pageCapacity / 2) * sizeof(Entry), alignof(Entry))) {
            return false;
        }
        retired = nullptr;
        return true;
    }

    [[nodiscard]] static constexpr uint32_t LowestSetBitIndex(uint64_t mask) noexcept {
#if defined(__GNUC__) || defined(__clang__)
        return static_cast<uint32_t>(__builtin_ctzll(mask));
#else
        uint32_t index = 0;
        if ((mask & UINT64_C(0x00000000FFFFFFFF)) == 0) {
            index += 32;
            mask >>= 32;
        }
        if ((mask & UINT64_C(0x000000000000FFFF)) == 0) {
            index += 16;
            mask >>= 16;
        }
        if ((mask & UINT64_C(0x00000000000000FF)) == 0) {
            index += 8;
            mask >>= 8;
        }
        if ((mask & UINT64_C(0x000000000000000F)) == 0) {
            index += 4;
            mask >>= 4;
        }
        if ((mask & UINT64_C(0x0000000000000003)) == 0) {
            index += 2;
            mask >>= 2;
        }
        if ((mask & UINT64_C(0x0000000000000001)) == 0) {
            index += 1;
        }
        return index;
#endif
    }

    template <typename ConstructFn>
    T* AcquireImpl(Ticket& outTicket, ConstructFn&& construct) noexcept;
    [[nodiscard]] bool AppendPage() noexcept;
    [[nodiscard]] Slot* SlotAt(size_t globalIndex) noexcept;
    [[nodiscard]] const Slot* SlotAt(size_t globalIndex) const noexcept;
    static T* ObjectAt(Slot& slot) noexcept {
        return std::launder(reinterpret_cast<T*>(slot.storage));
    }
    static const T* ObjectAt(const Slot& slot) noexcept {
        return std::launder(reinterpret_cast<const T*>(slot.storage));
    }
    void DestroyAll() noexcept;

    [[nodiscard]] static PoolIdType AllocatePoolId() noexcept {
        if constexpr (kCompactTicket) {
            return detail::NextPagedPoolId16();
        } else {
            return detail::NextPagedPoolId32();
        }
    }

    AllocatorContext m_allocator{};
    Entry* m_pages = nullptr;
    size_t m_pageCapacity = 0;
    size_t m_pageCount = 0;
    size_t m_firstAvailablePage = 0;
    size_t m_liveCount = 0;
    size_t m_quarantinedCount = 0;
    PoolIdType m_poolId = AllocatePoolId();
};

template <typename T, uint32_t MaxGeneration>
inline PagedPool<T, MaxGeneration>::~PagedPool() {
    DestroyAll();
}

template <typename T, uint32_t MaxGeneration>
inline void PagedPool<T, MaxGeneration>::DestroyAll() noexcept {
    (void)ReleaseRetiredTable();
    for (size_t pageIndex = 0; pageIndex < m_pageCount; ++pageIndex) {
        Page* page = m_pages[pageIndex].page;
        for (uint32_t slotIndex = 0; slotIndex < kSlotsPerPage; ++slotIndex) {
            Slot& slot = page->slots[slotIndex];
            if (slot.occupied) {
                slot.occupied = false;
                if (m_liveCount != 0) {
                    --m_liveCount;
                }
                ObjectAt(slot)->~T();
            }
        }
        if (m_allocator.IsValid()) {
            page->~Page();
            m_allocator.DeallocateRaw(page, sizeof(Page), alignof(Page));
        }
    }
    if (m_pages != nullptr) {
        if (m_allocator.IsValid()) {
            m_allocator.DeallocateRaw(m_pages, m_pageCapacity * sizeof(Entry), alignof(Entry));
        }
        m_pages = nullptr;
    }
    m_pageCapacity = 0;
    m_pageCount = 0;
    m_firstAvailablePage = 0;
    m_liveCount = 0;
    m_quarantinedCount = 0;
}

template <typename T, uint32_t MaxGeneration>
inline bool PagedPool<T, MaxGeneration>::AppendPage() noexcept {
    // Each page must fit in size_t, and no live slot may use kInvalidIndex.
    if (!m_allocator.IsValid() || m_pageCount >= kInvalidIndex / kSlotsPerPage || !ReleaseRetiredTable()) {
        return false;
    }
    Entry* newPages = nullptr;
    size_t newCapacity = 0;
    size_t bytes = 0;
    if (m_pageCount == m_pageCapacity) {
        size_t desired = 4;
        if (m_pageCapacity != 0 && !CheckAddSize(m_pageCapacity, m_pageCapacity, desired)) {
            return false;
        }
        if (!NextPowerOf2Size(desired, newCapacity)) {
            return false;
        }
        if (!CheckByteSize(newCapacity, sizeof(Entry), bytes)) {
            return false;
        }
        void* newStorage = m_allocator.AllocateRaw(bytes, alignof(Entry));
        if (newStorage == nullptr) {
            return false;
        }
        if ((reinterpret_cast<uintptr_t>(newStorage) & (alignof(Entry) - 1)) != 0) {
            (void)m_allocator.DeallocateRaw(newStorage, bytes, alignof(Entry));
            return false;
        }
        newPages = static_cast<Entry*>(newStorage);
    }
    // Keep the old table live until both candidate allocations have succeeded.
    void* pageStorage = m_allocator.AllocateRaw(sizeof(Page), alignof(Page));
    if (pageStorage != nullptr && (reinterpret_cast<uintptr_t>(pageStorage) & (alignof(Page) - 1)) != 0) {
        (void)m_allocator.DeallocateRaw(pageStorage, sizeof(Page), alignof(Page));
        pageStorage = nullptr;
    }
    if (pageStorage == nullptr &&
        (newPages == nullptr || m_allocator.DeallocateRaw(newPages, bytes, alignof(Entry)))) {
        return false;
    }
    // If undo was refused, keep the candidate as usable capacity without
    // publishing a page or ticket. The previous table remains owned as well
    // until its release succeeds. Never overwrite a retained table pointer.
    if (newPages != nullptr) {
        for (size_t i = 0; i < m_pageCount; ++i) {
            newPages[i].page = m_pages[i].page;
        }
        newPages[newCapacity - 1].retired = m_pages;
        m_pages = newPages;
        m_pageCapacity = newCapacity;
        (void)ReleaseRetiredTable();
    }
    if (pageStorage == nullptr) {
        return false;
    }
    Page* page = ::new (pageStorage) Page();
    m_pages[m_pageCount].page = page;
    ++m_pageCount;
    return true;
}

template <typename T, uint32_t MaxGeneration>
inline typename PagedPool<T, MaxGeneration>::Slot* PagedPool<T, MaxGeneration>::SlotAt(size_t globalIndex) noexcept {
    const size_t pageIndex = globalIndex / kSlotsPerPage;
    const size_t slotIndex = globalIndex % kSlotsPerPage;
    return &m_pages[pageIndex].page->slots[slotIndex];
}

template <typename T, uint32_t MaxGeneration>
inline const typename PagedPool<T, MaxGeneration>::Slot* PagedPool<T, MaxGeneration>::SlotAt(
        size_t globalIndex) const noexcept {
    const size_t pageIndex = globalIndex / kSlotsPerPage;
    const size_t slotIndex = globalIndex % kSlotsPerPage;
    return &m_pages[pageIndex].page->slots[slotIndex];
}

template <typename T, uint32_t MaxGeneration>
template <typename ConstructFn>
inline T* PagedPool<T, MaxGeneration>::AcquireImpl(Ticket& outTicket, ConstructFn&& construct) noexcept {
    if (!m_allocator.IsValid()) {
        outTicket = Ticket{};
        return nullptr;
    }
    for (size_t pageIndex = m_firstAvailablePage; pageIndex < m_pageCount; ++pageIndex) {
        Page* page = m_pages[pageIndex].page;
        const uint64_t mask = page->availableMask;
        if (mask == 0) {
            continue;
        }
        const uint32_t slotIndex = LowestSetBitIndex(mask);
        page->availableMask = mask & (mask - UINT64_C(1));
        m_firstAvailablePage = page->availableMask != 0 ? pageIndex : (pageIndex + 1);
        Slot& slot = page->slots[slotIndex];
        const uint32_t nextGeneration = slot.generation + 1;
        construct(static_cast<void*>(slot.storage));
        slot.generation = nextGeneration;
        slot.occupied = true;
        ++m_liveCount;
        outTicket.index = static_cast<uint32_t>(pageIndex * static_cast<size_t>(kSlotsPerPage) + slotIndex);
        outTicket.generation = static_cast<GenerationType>(nextGeneration);
        outTicket.poolId = m_poolId;
        return ObjectAt(slot);
    }
    const size_t oldPageCount = m_pageCount;
    if (!AppendPage()) {
        outTicket = Ticket{};
        return nullptr;
    }
    Page* page = m_pages[oldPageCount].page;
    page->availableMask &= ~UINT64_C(1);
    m_firstAvailablePage = oldPageCount;
    Slot& slot = page->slots[0];
    construct(static_cast<void*>(slot.storage));
    slot.generation = 1;
    slot.occupied = true;
    ++m_liveCount;
    outTicket.index = static_cast<uint32_t>(oldPageCount * static_cast<size_t>(kSlotsPerPage));
    outTicket.generation = 1;
    outTicket.poolId = m_poolId;
    return ObjectAt(slot);
}

template <typename T, uint32_t MaxGeneration>
inline T* PagedPool<T, MaxGeneration>::Resolve(const Ticket& ticket) noexcept {
    if (!ticket.IsValid() || ticket.poolId != m_poolId) {
        return nullptr;
    }
    const size_t index = ticket.index;
    if (index >= m_pageCount * static_cast<size_t>(kSlotsPerPage)) {
        return nullptr;
    }
    Slot& slot = *SlotAt(index);
    if (!slot.occupied || slot.generation != static_cast<uint32_t>(ticket.generation)) {
        return nullptr;
    }
    return ObjectAt(slot);
}

template <typename T, uint32_t MaxGeneration>
inline const T* PagedPool<T, MaxGeneration>::Resolve(const Ticket& ticket) const noexcept {
    if (!ticket.IsValid() || ticket.poolId != m_poolId) {
        return nullptr;
    }
    const size_t index = ticket.index;
    if (index >= m_pageCount * static_cast<size_t>(kSlotsPerPage)) {
        return nullptr;
    }
    const Slot& slot = *SlotAt(index);
    if (!slot.occupied || slot.generation != static_cast<uint32_t>(ticket.generation)) {
        return nullptr;
    }
    return ObjectAt(slot);
}

template <typename T, uint32_t MaxGeneration>
inline bool PagedPool<T, MaxGeneration>::Release(const Ticket& ticket) noexcept {
    if (!ticket.IsValid() || ticket.poolId != m_poolId) {
        return false;
    }
    const size_t index = ticket.index;
    if (index >= m_pageCount * static_cast<size_t>(kSlotsPerPage)) {
        return false;
    }
    const size_t pageIndex = index / kSlotsPerPage;
    const size_t slotIndex = index % kSlotsPerPage;
    Page* page = m_pages[pageIndex].page;
    Slot& slot = page->slots[slotIndex];
    if (!slot.occupied || slot.generation != static_cast<uint32_t>(ticket.generation)) {
        return false;
    }
    slot.occupied = false;
    --m_liveCount;
    ObjectAt(slot)->~T();
    if (slot.generation >= MaxGeneration) {
        slot.quarantined = true;
        ++m_quarantinedCount;
    } else {
        page->availableMask |= (UINT64_C(1) << slotIndex);
        if (pageIndex < m_firstAvailablePage) {
            m_firstAvailablePage = pageIndex;
        }
    }
    return true;
}

} // namespace nova
