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
    }
    NOVA_MCHECK(context, allocator.IsClean() && ledger.Global().reservedBytes == 0);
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
        NOVA_MCHECK(context, pool.Acquire(next) == nullptr && next == saved);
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
        const auto attempts = parent.attempts;
        NOVA_MCHECK(context, !pool.Acquire(ticket) && ticket.index == 319 && parent.attempts == attempts);
        NOVA_MCHECK(context, pool.Acquire(ticket) && ticket.index == 320 && parent.ActiveBlocks() == 7);
    }
    NOVA_MCHECK(context, parent.IsClean() && ledger.Global().reservedBytes == 0);
}

} // namespace

void RunCapacityBoundariesSuite(TestContext& context) noexcept {
    RunCase(context, "MEM-02 target-width rounding, payload, padding and header overflow", CapacityBoundaries);
    RunCase(context, "MEM-04 page rollback, stable addresses and generation quarantine", PagedPoolRollback);
    RunCase(context, "MEM-05 five slab classes, page OOM and cached reuse", SlabPageAccounting);
}

} // namespace nova::memtest
