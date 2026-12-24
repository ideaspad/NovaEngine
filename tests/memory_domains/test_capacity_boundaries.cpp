#include "test_harness.hpp"

#include "memory/capacity.hpp"
#include "memory/paged_pool.hpp"
#include "memory/slab_allocator.hpp"

namespace nova::memtest {
namespace {

void CapacityBoundaries(TestContext& context) noexcept {
    constexpr size_t kLargestPower = (SIZE_MAX >> 1) + 1;
    constexpr size_t kSentinel = 37;
    size_t rounded = kSentinel;
    NOVA_MCHECK(context, !NextPowerOf2Size(kLargestPower + 1, rounded) && rounded == kSentinel);
    NOVA_MCHECK(context, NextPowerOf2Size(kLargestPower - 1, rounded) && rounded == kLargestPower);
    size_t bytes = kSentinel;
    NOVA_MCHECK(context, !CheckAlignedByteSize(rounded, 4, 64, bytes) && bytes == kSentinel);
    NOVA_MCHECK(context, !CheckAlignedByteSize(SIZE_MAX - 62, 1, 64, bytes) && bytes == kSentinel);
    NOVA_MCHECK(context, !CheckAlignedByteSize(0, 4, 3, bytes) && bytes == kSentinel);
    NOVA_MCHECK(context, CheckAlignedByteSize(SIZE_MAX - 63, 1, 64, bytes) && bytes == SIZE_MAX - 63);
    NOVA_MCHECK(context, !CheckAddSize(bytes, 64, bytes) && bytes == SIZE_MAX - 63);
    NOVA_MCHECK(context, CheckAddSize(bytes, 63, bytes) && bytes == SIZE_MAX);

    MemoryAccounting ledger;
    DomainBoundAllocator allocator(ledger, ledger.CreateDomain("capacity"));
    // The aligned payload fits. Adding the header and worst-case padding must fail before malloc.
    NOVA_MCHECK(context, allocator.Allocate(SIZE_MAX - 63, 64) == nullptr);
    NOVA_MCHECK(context, ledger.FailureRecordCount() == 1 &&
                         ledger.FailureRecords()[0].error == ErrorCode::SizeOverflow && allocator.IsClean());
    void* block = allocator.Allocate(0, 64);
    NOVA_MCHECK(context, block != nullptr && allocator.ActiveRequestedBytes() == 0 &&
                         allocator.ActiveReservedBytes() == 64);
    NOVA_MCHECK(context, allocator.Deallocate(block, 0, 64) && allocator.IsClean());

    // R7 DomainBoundAllocator alignment sweep (size=0 across 1..256B), invalid alignments,
    // SIZE_MAX-7 overflow, and misaligned interior pointer rejection with alignment=1.
    {
        const uint64_t failuresBefore = allocator.Failures();
        NOVA_MCHECK(context, allocator.Allocate(16u, 0u) == nullptr);
        NOVA_MCHECK(context, allocator.Allocate(16u, 3u) == nullptr);
        NOVA_MCHECK(context, allocator.Allocate(16u, 6u) == nullptr);
        NOVA_MCHECK(context, allocator.Allocate(SIZE_MAX - 7u, 16u) == nullptr);
        NOVA_MCHECK(context, allocator.Failures() == failuresBefore + 4u && allocator.ActiveBlocks() == 0u);
        NOVA_MCHECK(context, DomainBoundAllocator::ReservedSizeFor(16u, 0u) == 0u);
        NOVA_MCHECK(context, DomainBoundAllocator::ReservedSizeFor(16u, 3u) == 0u);

        const size_t alignments[] = {1u, 2u, 4u, 8u, 16u, 64u, 256u};
        for (size_t i = 0; i < sizeof(alignments) / sizeof(alignments[0]); ++i) {
            const size_t align = alignments[i];
            void* p0 = allocator.Allocate(0u, align);
            NOVA_MCHECK(context, p0 != nullptr);
            if (p0 != nullptr) {
                const uintptr_t addr = reinterpret_cast<uintptr_t>(p0);
                NOVA_MCHECK(context, (addr & (align - 1u)) == 0u);
                NOVA_MCHECK(context, allocator.ActiveRequestedBytes() == 0u &&
                                         allocator.ActiveReservedBytes() == DomainBoundAllocator::ReservedSizeFor(0u, align));
                NOVA_MCHECK(context, !allocator.Deallocate(p0, 1u, align));
                NOVA_MCHECK(context, !allocator.Deallocate(p0, 0u, align * 2u));
                NOVA_MCHECK(context, allocator.Deallocate(p0, 0u, align));
            }
        }
        NOVA_MCHECK(context, allocator.IsClean());

        // Misaligned pointer with alignment=1 must be rejected via effectiveAlignment before reading header.
        void* byteAligned = allocator.Allocate(32u, 1u);
        NOVA_MCHECK(context, byteAligned != nullptr);
        if (byteAligned != nullptr) {
            memset(byteAligned, 0x6B, 32u);
            void* shifted = static_cast<unsigned char*>(byteAligned) + 1u;
            const uint64_t invalidBefore = allocator.InvalidFreeCount();
            NOVA_MCHECK(context, !allocator.Deallocate(shifted, 32u, 1u));
            NOVA_MCHECK(context, !allocator.MarkDeferredFree(shifted, 32u, 1u));
            NOVA_MCHECK(context, !allocator.CompleteDeferredFree(shifted, 32u, 1u));
            NOVA_MCHECK(context, !allocator.Deallocate(reinterpret_cast<void*>(static_cast<uintptr_t>(65u)), 32u, 1u));
            NOVA_MCHECK(context, allocator.InvalidFreeCount() == invalidBefore + 4u);
            NOVA_MCHECK(context, static_cast<unsigned char*>(byteAligned)[0] == 0x6Bu &&
                                     static_cast<unsigned char*>(byteAligned)[31] == 0x6Bu);
            NOVA_MCHECK(context, allocator.Deallocate(byteAligned, 32u, 1u));
        }
        NOVA_MCHECK(context, allocator.IsClean());
    }

    // R7 HeapAllocator effective-alignment guard on low unaligned address & partial AllocatorContext guard.
    {
        HeapAllocator heap;
        AllocatorContext ctx = heap.Context();
        const uint64_t invalidBefore = heap.InvalidDeallocationCount();
        NOVA_MCHECK(context, !ctx.DeallocateRaw(reinterpret_cast<void*>(static_cast<uintptr_t>(65u)), 16u, 1u));
        NOVA_MCHECK(context, heap.InvalidDeallocationCount() == invalidBefore + 1u);
        AllocatorContext missingDealloc = ctx;
        missingDealloc.deallocate = nullptr;
        NOVA_MCHECK(context, !missingDealloc.IsValid() && missingDealloc.AllocateRaw(32u, 16u) == nullptr);
        NOVA_MCHECK(context, heap.ActiveCount() == 0u);
    }
    context.MixDigest(UINT64_C(0xC020002));
}

void SlabPageAccounting(TestContext& context) noexcept {
    MemoryAccounting ledger;
    FailingAllocator allocator(ledger, ledger.CreateDomain("slab"));
    {
        SlabAllocator slab(allocator.Context());
        NOVA_MCHECK(context, slab.Allocate(0) == nullptr && slab.Allocate(257) == nullptr);
        NOVA_MCHECK(context, allocator.Attempts() == 0 && slab.PageCount() == 0 && slab.FailureCount() == 2);
        NOVA_MCHECK(context, SlabAllocator::ChunkSizeOf(SIZE_MAX) == 0);
        constexpr size_t kRequests[] = {1, 17, 33, 65, 129};
        static_assert(SlabAllocator::kClassCount == 5 && SlabAllocator::kChunksPerPage == 32);
        for (size_t i = 0; i < SlabAllocator::kClassCount; ++i) {
            const size_t chunk = size_t{16} << i;
            void* slots[SlabAllocator::kChunksPerPage]{};
            for (void*& slot : slots) {
                slot = slab.Allocate(kRequests[i]);
                NOVA_MCHECK(context, slot != nullptr && reinterpret_cast<uintptr_t>(slot) % chunk == 0);
            }
            NOVA_MCHECK(context, slab.ClassPageCount(i) == 1 && slab.ActiveBytes() == chunk * 32);
            NOVA_MCHECK(context, allocator.ActiveBlocks() == i + 1 && allocator.Attempts() == 2 * i + 1);
            allocator.FailNext();
            NOVA_MCHECK(context, slab.Allocate(chunk) == nullptr && slab.ActiveCount() == 32);
            NOVA_MCHECK(context, slab.Deallocate(slots[0], kRequests[i]));
            void* reused = slab.Allocate(chunk);
            NOVA_MCHECK(context, reused == slots[0] && allocator.Attempts() == 2 * i + 2);
            NOVA_MCHECK(context, slab.Deallocate(reused, chunk));
            for (size_t j = 1; j < SlabAllocator::kChunksPerPage; ++j) {
                NOVA_MCHECK(context, slab.Deallocate(slots[j], kRequests[i]));
            }
            NOVA_MCHECK(context, slab.ActiveCount() == 0 && slab.ActiveBytes() == 0);
            NOVA_MCHECK(context, slab.PageCount() == i + 1 && allocator.ActiveBlocks() == i + 1);
        }

        // R7 SlabAllocator hardening: out-of-range ChunkSizeOf, cross-slab foreign pointer,
        // interior/metadata/one-past-end pointer rejection, and multi-page OOM expansion recovery.
        NOVA_MCHECK(context, SlabAllocator::ChunkSizeOf(SlabAllocator::kClassCount) == 0u);
        MemoryAccounting foreignLedger;
        DomainBoundAllocator foreignAlloc(foreignLedger, foreignLedger.CreateDomain("slab.foreign"));
        {
            SlabAllocator foreignSlab(foreignAlloc.Context());
            void* localPtr = slab.Allocate(32);
            void* foreignPtr = foreignSlab.Allocate(32);
            NOVA_MCHECK(context, localPtr != nullptr && foreignPtr != nullptr);
            NOVA_MCHECK(context, !slab.Deallocate(foreignPtr, 32) && !foreignSlab.Deallocate(localPtr, 32));
            unsigned char* base = static_cast<unsigned char*>(localPtr);
            NOVA_MCHECK(context, !slab.Deallocate(base + 1, 32));
            NOVA_MCHECK(context, !slab.Deallocate(base + 16, 32));
            NOVA_MCHECK(context, !slab.Deallocate(base - 16, 32));
            NOVA_MCHECK(context, !slab.Deallocate(base + 32u * SlabAllocator::kChunksPerPage, 32));
            NOVA_MCHECK(context, slab.ActiveCount() == 1 && foreignSlab.ActiveCount() == 1);
            NOVA_MCHECK(context, slab.Deallocate(localPtr, 32) && !slab.Deallocate(localPtr, 32));
            NOVA_MCHECK(context, foreignSlab.Deallocate(foreignPtr, 32) && !foreignSlab.Deallocate(foreignPtr, 32));
        }
        NOVA_MCHECK(context, foreignAlloc.IsClean());

        // Fill 1st page of class 1 (32B), fail 2nd page OOM, recover and allocate 33rd chunk.
        void* page1[SlabAllocator::kChunksPerPage]{};
        for (size_t k = 0; k < SlabAllocator::kChunksPerPage; ++k) {
            page1[k] = slab.Allocate(32);
            NOVA_MCHECK(context, page1[k] != nullptr);
        }
        allocator.FailNext();
        NOVA_MCHECK(context, slab.Allocate(32) == nullptr && slab.ClassPageCount(1) == 1 && slab.ActiveCount() == 32);
        allocator.AllowAll();
        void* p33 = slab.Allocate(32);
        NOVA_MCHECK(context, p33 != nullptr && slab.ClassPageCount(1) == 2 && slab.ActiveCount() == 33);
        for (size_t k = 0; k < SlabAllocator::kChunksPerPage; ++k) {
            NOVA_MCHECK(context, slab.Deallocate(page1[k], 32));
        }
        NOVA_MCHECK(context, slab.Deallocate(p33, 32) && slab.ActiveCount() == 0);
    }
    NOVA_MCHECK(context, allocator.IsClean() && ledger.Global().reservedBytes == 0);
    context.MixDigest(UINT64_C(0xC020005));
}

class RefusingParent final : public DomainBoundAllocator {
public:
    using DomainBoundAllocator::DomainBoundAllocator;
    unsigned attempts = 0;
    unsigned refuseFrees = 0;

    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        return ++attempts == 2 ? nullptr : DomainBoundAllocator::Allocate(bytes, alignment);
    }

    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        if (refuseFrees != 0) {
            --refuseFrees;
            return false;
        }
        return DomainBoundAllocator::Deallocate(ptr, bytes, alignment);
    }
};

void PagedPoolRollback(TestContext& context) noexcept {
    using Pool = PagedPool<uint32_t, 2>;
    MemoryAccounting ledger;
    FailingAllocator allocator(ledger, ledger.CreateDomain("pool"));
    {
        Pool pool(allocator.Context());
        Pool::Ticket first;
        allocator.FailOnAttempt(2);
        NOVA_MCHECK(context, pool.Acquire(first) == nullptr && !first.IsValid());
        NOVA_MCHECK(context, allocator.IsClean() && pool.PageCount() == 0);
        uint32_t* original = pool.AcquireWith(first, 42u);
        NOVA_MCHECK(context, original != nullptr && first.index == 0 && first.generation == 1);
        Pool::Ticket next;
        for (uint32_t i = 1; i < 4 * Pool::kSlotsPerPage; ++i) {
            NOVA_MCHECK(context, pool.Acquire(next) != nullptr && next.index == i);
        }
        const uint64_t oldBytes = allocator.ActiveRequestedBytes();
        const Pool::Ticket saved = next;
        allocator.FailOnAttempt(allocator.Attempts() + 2);
        // R7 7060e30 authoritative contract: failed Acquire clears outTicket fail-closed while
        // preserving previously issued tickets (saved remains valid and resolvable).
        NOVA_MCHECK(context, pool.Acquire(next) == nullptr && !next.IsValid());
        NOVA_MCHECK(context, saved.IsValid() && pool.Resolve(saved) != nullptr);
        NOVA_MCHECK(context, pool.PageCount() == 4 && pool.LiveCount() == 256);
        NOVA_MCHECK(context, allocator.ActiveRequestedBytes() == oldBytes && allocator.ActiveBlocks() == 5);
        NOVA_MCHECK(context, pool.Acquire(next) != nullptr && next.index == 256);
        NOVA_MCHECK(context, original != nullptr && pool.Resolve(first) == original && *original == 42);
        NOVA_MCHECK(context, pool.Release(first));
        Pool::Ticket last;
        NOVA_MCHECK(context, pool.Acquire(last) == original && last.index == first.index && last.generation == 2);
        NOVA_MCHECK(context, !pool.Release(first) && pool.Resolve(first) == nullptr);
        NOVA_MCHECK(context, pool.Release(last) && pool.QuarantinedSlotCount() == 1);
        NOVA_MCHECK(context, pool.Acquire(next) != nullptr && next.index == 257 && next.generation == 1);
        NOVA_MCHECK(context, !pool.Release(last) && pool.Resolve(last) == nullptr && pool.Resolve(first) == nullptr);
    }
    NOVA_MCHECK(context, allocator.IsClean() && ledger.Global().reservedBytes == 0);
    RefusingParent parent(ledger, ledger.CreateDomain("refusing"));
    {
        Pool pool(parent.Context());
        Pool::Ticket ticket;
        parent.refuseFrees = 1;
        NOVA_MCHECK(context, !pool.Acquire(ticket) && !ticket.IsValid() && pool.PageCount() == 0);
        NOVA_MCHECK(context, parent.ActiveBlocks() == 1 && parent.attempts == 2);
        NOVA_MCHECK(context, pool.Acquire(ticket) && ticket.index == 0 && parent.attempts == 3);
        for (unsigned i = 1; i < 256; ++i) {
            NOVA_MCHECK(context, pool.Acquire(ticket) && ticket.index == i);
        }
        parent.refuseFrees = 2;
        NOVA_MCHECK(context, pool.Acquire(ticket) && ticket.index == 256 && parent.ActiveBlocks() == 7);
        for (unsigned i = 257; i < 320; ++i) {
            NOVA_MCHECK(context, pool.Acquire(ticket) && ticket.index == i);
        }
        const Pool::Ticket savedLast = ticket;
        const auto attempts = parent.attempts;
        // R7 7060e30 authoritative contract: failed Acquire clears outTicket fail-closed; savedLast stays valid.
        NOVA_MCHECK(context, !pool.Acquire(ticket) && !ticket.IsValid() && parent.attempts == attempts);
        NOVA_MCHECK(context, savedLast.index == 319 && pool.Resolve(savedLast) != nullptr);
        NOVA_MCHECK(context, pool.Acquire(ticket) && ticket.index == 320 && parent.ActiveBlocks() == 7);
    }
    NOVA_MCHECK(context, parent.IsClean() && ledger.Global().reservedBytes == 0);

    // R7 PagedPool hardening: default invalid pool clears outTicket, cross-pool rejection,
    // re-entrant destructor safety, over-aligned T, and misaligned allocator rejection.
    {
        Pool poolA(allocator.Context());
        Pool poolB(allocator.Context());
        Pool invalidPool;
        Pool::Ticket tA{};
        NOVA_MCHECK(context, poolA.AcquireWith(tA, 77u) != nullptr && tA.IsValid());
        NOVA_MCHECK(context, poolB.Resolve(tA) == nullptr && !poolB.Release(tA));
        Pool::Ticket stale = tA;
        NOVA_MCHECK(context, invalidPool.Acquire(stale) == nullptr && !stale.IsValid());
        NOVA_MCHECK(context, poolA.Resolve(tA) != nullptr && *poolA.Resolve(tA) == 77u);
        NOVA_MCHECK(context, poolA.Release(tA));
    }
    {
        struct ReentrantItem;
        using ReentrantPool = PagedPool<ReentrantItem, 2>;
        struct ReentrantItem {
            ReentrantPool* owner = nullptr;
            ReentrantPool::Ticket self{};
            int* dtorCount = nullptr;
            bool* sawResolveNull = nullptr;
            bool* sawReleaseFalse = nullptr;
            ~ReentrantItem() {
                ++(*dtorCount);
                if (owner != nullptr && self.IsValid()) {
                    *sawResolveNull = (owner->Resolve(self) == nullptr);
                    *sawReleaseFalse = !owner->Release(self);
                }
            }
        };
        int dtorCount = 0;
        bool sawResolveNull = false;
        bool sawReleaseFalse = false;
        {
            ReentrantPool pool(allocator.Context());
            ReentrantPool::Ticket tk{};
            ReentrantItem* item = pool.Acquire(tk);
            NOVA_MCHECK(context, item != nullptr && tk.IsValid());
            item->owner = &pool;
            item->self = tk;
            item->dtorCount = &dtorCount;
            item->sawResolveNull = &sawResolveNull;
            item->sawReleaseFalse = &sawReleaseFalse;
            NOVA_MCHECK(context, pool.Release(tk));
            NOVA_MCHECK(context, dtorCount == 1 && sawResolveNull && sawReleaseFalse && pool.LiveCount() == 0);
        }
    }
    {
        struct alignas(64) OverAlignedSlot {
            uint64_t tag = 0;
            uint64_t pad[7]{};
        };
        struct MisalignedPoolParent final : public IAllocator {
            uint64_t id = NextAllocatorInstanceId();
            HeapAllocator backing;
            uint64_t live = 0;
            uint64_t InstanceId() const noexcept override { return id; }
            void* Allocate(size_t bytes, size_t alignment) noexcept override {
                size_t total = 0;
                if (!CheckAddSize(bytes, 16u, total)) {
                    return nullptr;
                }
                const size_t align = alignment > 16u ? alignment : 16u;
                void* p = backing.Allocate(total, align);
                if (p == nullptr) {
                    return nullptr;
                }
                ++live;
                return static_cast<unsigned char*>(p) + 1u;
            }
            bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
                size_t total = 0;
                if (ptr == nullptr || !CheckAddSize(bytes, 16u, total)) {
                    return false;
                }
                const size_t align = alignment > 16u ? alignment : 16u;
                const bool ok = backing.Deallocate(static_cast<unsigned char*>(ptr) - 1u, total, align);
                if (ok) {
                    --live;
                }
                return ok;
            }
        };
        {
            PagedPool<OverAlignedSlot, 1> alignedPool(allocator.Context());
            PagedPool<OverAlignedSlot, 1>::Ticket t{};
            OverAlignedSlot* obj = alignedPool.Acquire(t);
            NOVA_MCHECK(context, obj != nullptr && (reinterpret_cast<uintptr_t>(obj) % 64u) == 0u);
            NOVA_MCHECK(context, alignedPool.Release(t) && alignedPool.QuarantinedSlotCount() == 1u);
        }
        MisalignedPoolParent misalign;
        {
            PagedPool<OverAlignedSlot, 2> badPool(MakeAllocatorContext(misalign));
            PagedPool<OverAlignedSlot, 2>::Ticket t{};
            NOVA_MCHECK(context, badPool.Acquire(t) == nullptr && !t.IsValid() && badPool.PageCount() == 0u);
        }
        NOVA_MCHECK(context, misalign.live == 0u && misalign.backing.ActiveCount() == 0u);
    }
    NOVA_MCHECK(context, allocator.IsClean() && ledger.Global().reservedBytes == 0);
    context.MixDigest(UINT64_C(0xC020004));
}

} // namespace

void RunCapacityBoundariesSuite(TestContext& context) noexcept {
    RunCase(context, "MEM-02 target-width rounding, payload, padding and header overflow", CapacityBoundaries);
    RunCase(context, "MEM-04 page rollback, stable addresses and generation quarantine", PagedPoolRollback);
    RunCase(context, "MEM-05 five slab classes, page OOM and cached reuse", SlabPageAccounting);
}

} // namespace nova::memtest
