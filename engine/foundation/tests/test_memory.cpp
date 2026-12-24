#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "test_harness.hpp"
#include "../memory/lease.hpp"
#include "../memory/linear_arena.hpp"
#include "../memory/ownership.hpp"
#include "../memory/paged_pool.hpp"
#include "../memory/slab_allocator.hpp"

namespace nova::test {

namespace {

struct CustomDeleterState {
    int calls = 0;
};

void CustomIntDeleter(int* ptr, void* context) noexcept {
    CustomDeleterState* state = static_cast<CustomDeleterState*>(context);
    ++state->calls;
    free(ptr);
}

void AllocatorInjectionAndCrossContext(TestContext& context) {
    HeapAllocator allocatorA;
    AllocatorContext ctxA = allocatorA.Context();
    NOVA_CHECK(context, ctxA.IsValid());
    void* block = ctxA.AllocateRaw(64, 16);
    NOVA_CHECK(context, block != nullptr && (reinterpret_cast<uintptr_t>(block) % 16u) == 0);
    NOVA_CHECK(context, allocatorA.ActiveCount() == 1 && allocatorA.ActiveBytes() == 64);
    void* aligned = ctxA.AllocateRaw(32, 64);
    NOVA_CHECK(context, aligned != nullptr && (reinterpret_cast<uintptr_t>(aligned) % 64u) == 0);
    NOVA_CHECK(context, allocatorA.ActiveCount() == 2 && allocatorA.ActiveBytes() == 96);

    HeapAllocator allocatorB;
    AllocatorContext ctxB = allocatorB.Context();
    NOVA_CHECK(context, ctxB.instanceId != ctxA.instanceId);
    NOVA_CHECK(context, !ctxB.DeallocateRaw(block, 64, 16));
    NOVA_CHECK(context, allocatorA.ActiveCount() == 2 && allocatorA.ActiveBytes() == 96);
    NOVA_CHECK(context, allocatorB.ActiveCount() == 0);
    NOVA_CHECK(context, allocatorB.CrossContextDeallocationCount() == 1);
    NOVA_CHECK(context, !ctxA.DeallocateRaw(block, 32, 16));
    NOVA_CHECK(context, allocatorA.ActiveCount() == 2);
    NOVA_CHECK(context, ctxA.DeallocateRaw(block, 64, 16));
    NOVA_CHECK(context, ctxA.DeallocateRaw(aligned, 32, 64));
    NOVA_CHECK(context, allocatorA.ActiveCount() == 0 && allocatorA.ActiveBytes() == 0);
    NOVA_CHECK(context, ctxA.AllocateRaw(16, 3) == nullptr);
    NOVA_CHECK(context, allocatorA.FailureCount() == 1);
    NOVA_CHECK(context, ctxA.AllocateRaw(16, 0) == nullptr);
    NOVA_CHECK(context, allocatorA.FailureCount() == 2);

    TestAllocator custom;
    AllocatorContext ctxC = custom.Context();
    void* customBlock = ctxC.AllocateRaw(48, 8);
    NOVA_CHECK(context, customBlock != nullptr);
    NOVA_CHECK(context, custom.ActiveBlocks() == 1 && custom.ActiveBytes() == 48);
    NOVA_CHECK(context, ctxC.DeallocateRaw(customBlock, 48, 8));
    {
        // Verify HeapAllocator rejects forged/zeroed magic headers without touching live count,
        // and wrong size/alignment rejection leaves header intact for subsequent valid deallocation.
        HeapAllocator magicAlloc;
        AllocatorContext magicCtx = magicAlloc.Context();
        void* liveBlock = magicCtx.AllocateRaw(64, 16);
        NOVA_CHECK(context, liveBlock != nullptr && magicAlloc.ActiveCount() == 1);
        NOVA_CHECK(context, !magicCtx.DeallocateRaw(liveBlock, 32, 16));
        NOVA_CHECK(context, !magicCtx.DeallocateRaw(liveBlock, 64, 32));
        NOVA_CHECK(context, magicAlloc.InvalidDeallocationCount() == 2 && magicAlloc.ActiveCount() == 1);
        NOVA_CHECK(context, magicCtx.DeallocateRaw(liveBlock, 64, 16));
        NOVA_CHECK(context, magicAlloc.ActiveCount() == 0 && magicAlloc.TotalDeallocationCount() == 1);

        alignas(64) unsigned char zeroedBuffer[128]{};
        void* forgedPtr = static_cast<void*>(zeroedBuffer + 64);
        const uint64_t invalidBefore = magicAlloc.InvalidDeallocationCount();
        NOVA_CHECK(context, !magicCtx.DeallocateRaw(forgedPtr, 16, 16));
        NOVA_CHECK(context, !magicCtx.DeallocateRaw(reinterpret_cast<void*>(static_cast<uintptr_t>(1)), 16, 16));
        NOVA_CHECK(context, !magicCtx.DeallocateRaw(static_cast<void*>(zeroedBuffer + 65), 16, 16));
        // Unaligned low address >= sizeof(header) with alignment=1 must be rejected via effective alignment
        // before touching header storage.
        NOVA_CHECK(context, !magicCtx.DeallocateRaw(reinterpret_cast<void*>(static_cast<uintptr_t>(65)), 16, 1));
        NOVA_CHECK(context, magicAlloc.InvalidDeallocationCount() == invalidBefore + 4);
        NOVA_CHECK(context, magicAlloc.ActiveCount() == 0);

        // Over-aligned (> max_align_t), zero-size, overflow, and non-power-of-two checks.
        void* over128 = magicCtx.AllocateRaw(24, 128);
        void* over4096 = magicCtx.AllocateRaw(16, 4096);
        void* zeroBytes = magicCtx.AllocateRaw(0, 16);
        NOVA_CHECK(context, over128 != nullptr && (reinterpret_cast<uintptr_t>(over128) % 128u) == 0);
        NOVA_CHECK(context, over4096 != nullptr && (reinterpret_cast<uintptr_t>(over4096) % 4096u) == 0);
        NOVA_CHECK(context, zeroBytes != nullptr && (reinterpret_cast<uintptr_t>(zeroBytes) % 16u) == 0);
        NOVA_CHECK(context, magicCtx.AllocateRaw(SIZE_MAX, 16) == nullptr);
        NOVA_CHECK(context, magicCtx.AllocateRaw(16, 6) == nullptr);
        NOVA_CHECK(context, magicCtx.DeallocateRaw(over128, 24, 128));
        NOVA_CHECK(context, magicCtx.DeallocateRaw(over4096, 16, 4096));
        NOVA_CHECK(context, magicCtx.DeallocateRaw(zeroBytes, 0, 16));
        NOVA_CHECK(context, magicAlloc.ActiveCount() == 0 && magicAlloc.ActiveBytes() == 0);

        // Partial AllocatorContext missing deallocate must not allocate unleakable blocks.
        AllocatorContext missingDealloc = magicCtx;
        missingDealloc.deallocate = nullptr;
        NOVA_CHECK(context, !missingDealloc.IsValid());
        NOVA_CHECK(context, missingDealloc.AllocateRaw(32, 16) == nullptr);
        NOVA_CHECK(context, magicAlloc.ActiveCount() == 0);
    }
}

void CapacityAndAlignmentChecks(TestContext& context) {
    uint32_t result = 12345;
    NOVA_CHECK(context, NextPowerOf2(0, result) && result == 0);
    NOVA_CHECK(context, NextPowerOf2(1, result) && result == 1);
    NOVA_CHECK(context, NextPowerOf2(2, result) && result == 2);
    NOVA_CHECK(context, NextPowerOf2(5, result) && result == 8);
    NOVA_CHECK(context, NextPowerOf2(8, result) && result == 8);
    NOVA_CHECK(context, NextPowerOf2(9, result) && result == 16);
    NOVA_CHECK(context, NextPowerOf2(UINT32_C(0x80000000), result) && result == UINT32_C(0x80000000));
    result = 777;
    NOVA_CHECK(context, !NextPowerOf2(UINT32_C(0x80000001), result));
    NOVA_CHECK(context, result == 777);
    result = 777;
    NOVA_CHECK(context, !NextPowerOf2(UINT32_MAX, result));
    NOVA_CHECK(context, result == 777);
    NOVA_CHECK(context, IsValidAlignment(1) && IsValidAlignment(64) && !IsValidAlignment(0) &&
                           !IsValidAlignment(3));

    size_t bytes = 999;
    NOVA_CHECK(context, CheckByteSize(0, 4096, bytes) && bytes == 0);
    bytes = 999;
    NOVA_CHECK(context, CheckByteSize(5, sizeof(uint64_t), bytes) && bytes == 40);
    bytes = 999;
    NOVA_CHECK(context, !CheckByteSize(SIZE_MAX, 2, bytes) && bytes == 999);
    size_t overflowOut = 999;
    if constexpr (sizeof(size_t) == 4) {
        NOVA_CHECK(context, !CheckByteSize(static_cast<size_t>(1) << 31, 4, overflowOut));
        NOVA_CHECK(context, overflowOut == 999);
    } else {
        NOVA_CHECK(context, CheckByteSize(static_cast<size_t>(1) << 31, 4, overflowOut));
        NOVA_CHECK(context, overflowOut == (UINT64_C(1) << 33));
    }
    size_t aligned = 0;
    NOVA_CHECK(context, AlignUpChecked(193, 64, aligned) && aligned == 256);
    NOVA_CHECK(context, AlignUpChecked(0, 1, aligned) && aligned == 0);
    NOVA_CHECK(context, !AlignUpChecked(SIZE_MAX, 64, aligned));
    NOVA_CHECK(context, !AlignUpChecked(10, 3, aligned));
    size_t rounded = 0;
    NOVA_CHECK(context, NextPowerOf2Size(5, rounded) && rounded == 8);
    NOVA_CHECK(context, NextPowerOf2Size(0, rounded) && rounded == 0);
    size_t alignedBytes = 0;
    NOVA_CHECK(context, CheckAlignedByteSize(5, 3, 16, alignedBytes) && alignedBytes == 16);
    NOVA_CHECK(context, !CheckAlignedByteSize(5, 3, 7, alignedBytes));
    NOVA_CHECK(context, CheckAddSize(10, 20, rounded) && rounded == 30);
    NOVA_CHECK(context, !CheckAddSize(SIZE_MAX, 1, rounded));
    constexpr size_t kMaxPow2Size = (SIZE_MAX >> 1) + 1;
    rounded = 123;
    NOVA_CHECK(context, NextPowerOf2Size(kMaxPow2Size, rounded) && rounded == kMaxPow2Size);
    rounded = 123;
    NOVA_CHECK(context, !NextPowerOf2Size(kMaxPow2Size + 1, rounded) && rounded == 123);
    NOVA_CHECK(context, !NextPowerOf2Size(SIZE_MAX, rounded) && rounded == 123);
    aligned = 456;
    NOVA_CHECK(context, AlignUpChecked(SIZE_MAX - 63, 64, aligned) && aligned == SIZE_MAX - 63);
    aligned = 456;
    NOVA_CHECK(context, !AlignUpChecked(SIZE_MAX - 62, 64, aligned) && aligned == 456);
    alignedBytes = 789;
    NOVA_CHECK(context, !CheckAlignedByteSize(SIZE_MAX - 15, 1, 64, alignedBytes) && alignedBytes == 789);
}

void LinearArena193ByteExample(TestContext& context) {
    TestAllocator allocator;
    AllocatorContext ctx = allocator.Context();
    LinearArena arena(ctx, 256, 64);
    NOVA_CHECK(context, arena.IsValid());
    NOVA_CHECK(context, arena.CapacityBytes() == 256);
    NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(arena.Base()) % 64u) == 0);
    NOVA_CHECK(context, arena.BaseAlignment() == 64);
    void* first = arena.Allocate(193, 1);
    NOVA_CHECK(context, first == arena.Base());
    NOVA_CHECK(context, arena.UsedBytes() == 193);
    NOVA_CHECK(context, arena.Allocate(1, 64) == nullptr);
    NOVA_CHECK(context, arena.UsedBytes() == 193);
    NOVA_CHECK(context, arena.FailureCount() == 1);
    void* tail = arena.Allocate(63, 1);
    NOVA_CHECK(context, tail != nullptr);
    NOVA_CHECK(context, static_cast<unsigned char*>(tail) ==
                                static_cast<unsigned char*>(arena.Base()) + 193);
    NOVA_CHECK(context, arena.UsedBytes() == 256);
    NOVA_CHECK(context, arena.Allocate(1, 1) == nullptr);
    NOVA_CHECK(context, arena.UsedBytes() == 256);
    arena.Reset();
    NOVA_CHECK(context, arena.UsedBytes() == 0);

    void* a0 = arena.Allocate(1, 1);
    NOVA_CHECK(context, a0 == arena.Base() && arena.UsedBytes() == 1);
    void* a16 = arena.Allocate(1, 16);
    NOVA_CHECK(context, a16 != nullptr && (reinterpret_cast<uintptr_t>(a16) % 16u) == 0);
    NOVA_CHECK(context, static_cast<unsigned char*>(a16) ==
                                static_cast<unsigned char*>(arena.Base()) + 16);
    NOVA_CHECK(context, arena.UsedBytes() == 17);
    const size_t mark = arena.Mark();
    void* temporary = arena.Allocate(10, 1);
    NOVA_CHECK(context, temporary != nullptr && arena.UsedBytes() == 27);
    NOVA_CHECK(context, arena.Rewind(mark) && arena.UsedBytes() == 17);
    NOVA_CHECK(context, !arena.Rewind(9999));
    void* zeroSized = arena.Allocate(0, 8);
    NOVA_CHECK(context, zeroSized == static_cast<unsigned char*>(arena.Base()) + 24);
    NOVA_CHECK(context, arena.UsedBytes() == 17);
    void* overBaseSentinel = reinterpret_cast<void*>(static_cast<uintptr_t>(0xBEEF));
    void* overBaseOut = overBaseSentinel;
    const uint64_t failuresBeforeOverBase = arena.FailureCount();
    NOVA_CHECK(context, !arena.TryAllocate(16, 128, overBaseOut));
    NOVA_CHECK(context, overBaseOut == overBaseSentinel && arena.UsedBytes() == 17);
    NOVA_CHECK(context, arena.FailureCount() == failuresBeforeOverBase + 1);
    NOVA_CHECK(context, arena.Allocate(16, 128) == nullptr);
    NOVA_CHECK(context, arena.FailureCount() == failuresBeforeOverBase + 2);
    {
        LinearArena scoped(allocator.Context(), 256, 64);
        NOVA_CHECK(context, scoped.IsValid());
    }
    allocator.AllowAll();
    TestAllocator failing;
    failing.FailNext();
    {
        LinearArena failedArena(failing.Context(), 256, 64);
        NOVA_CHECK(context, !failedArena.IsValid());
        NOVA_CHECK(context, failedArena.Allocate(1, 1) == nullptr);
        NOVA_CHECK(context, failedArena.CapacityBytes() == 0);
    }
    NOVA_CHECK(context, failing.ActiveBlocks() == 0);
    LinearArena zeroArena(ctx, 0, 64);
    NOVA_CHECK(context, !zeroArena.IsValid());
    LinearArena badAlignment(ctx, 256, 3);
    NOVA_CHECK(context, !badAlignment.IsValid());
    NOVA_CHECK(context, !badAlignment.Rewind(0) && !badAlignment.Rewind(1));
    LinearArena defaultArena;
    NOVA_CHECK(context, !defaultArena.IsValid() && !defaultArena.Rewind(0));
    arena.Reset();

    // Self-move, move-out, moved-from Rewind/Allocate rejection, over-aligned base, and SIZE_MAX overflow.
    {
        LinearArena overAligned(ctx, 512, 256);
        NOVA_CHECK(context, overAligned.IsValid() && (reinterpret_cast<uintptr_t>(overAligned.Base()) % 256u) == 0);
        void* p256 = overAligned.Allocate(32, 256);
        NOVA_CHECK(context, p256 != nullptr && (reinterpret_cast<uintptr_t>(p256) % 256u) == 0);
        void* badOut = reinterpret_cast<void*>(static_cast<uintptr_t>(0xCAFE));
        NOVA_CHECK(context, !overAligned.TryAllocate(SIZE_MAX, 1, badOut) && badOut == reinterpret_cast<void*>(static_cast<uintptr_t>(0xCAFE)));
        NOVA_CHECK(context, !overAligned.TryAllocate(16, 6, badOut) && overAligned.UsedBytes() == 32);
        const size_t savedMark = overAligned.Mark();
        NOVA_CHECK(context, overAligned.Rewind(savedMark) && !overAligned.Rewind(savedMark + 1));
        overAligned.Reset();
        NOVA_CHECK(context, overAligned.UsedBytes() == 0 && !overAligned.Rewind(savedMark));

        LinearArena& selfRef = overAligned;
        void* origBase = overAligned.Base();
        overAligned = std::move(selfRef);
        NOVA_CHECK(context, overAligned.IsValid() && overAligned.Base() == origBase);

        LinearArena moved(std::move(overAligned));
        NOVA_CHECK(context, moved.IsValid() && moved.Base() == origBase);
        NOVA_CHECK(context, !overAligned.IsValid() && overAligned.CapacityBytes() == 0 && overAligned.UsedBytes() == 0);
        NOVA_CHECK(context, !overAligned.Rewind(0) && overAligned.Allocate(1, 1) == nullptr);
    }
}

void PagedPoolGenerationalTickets(TestContext& context) {
    // Footprint checks (RFC-0012 WP-01): Unique<T> = 4 pointers, SharedCount = 4 bytes.
    static_assert(sizeof(Unique<Counted>) == 4 * sizeof(void*), "Unique<T> must stay compact (4 pointers)");
    static_assert(sizeof(SharedCount) == sizeof(std::atomic<uint32_t>), "SharedCount must be a single 32-bit atomic");

    Counted::ResetLive();
    TestAllocator allocator;
    {
        PagedPool<Counted, 2> pool(allocator.Context());
        NOVA_CHECK(context, pool.LiveCount() == 0 && pool.PageCount() == 0);
        PagedPool<Counted, 2>::Ticket t0;
        Counted* p0 = pool.AcquireWith(t0, 100);
        NOVA_CHECK(context, p0 != nullptr && t0.IsValid() && t0.index == 0 && t0.generation == 1);
        NOVA_CHECK(context, p0->value == 100 && Counted::live == 1);
        NOVA_CHECK(context, pool.Resolve(t0) == p0);
        NOVA_CHECK(context, pool.PageCount() == 1);
        PagedPool<Counted, 2>::Ticket t1;
        Counted* p1 = pool.AcquireWith(t1, 200);
        NOVA_CHECK(context, p1 != nullptr && t1.index == 1 && t1.generation == 1 && t1 != t0);
        NOVA_CHECK(context, pool.LiveCount() == 2 && Counted::live == 2);
        NOVA_CHECK(context, pool.Release(t0));
        NOVA_CHECK(context, Counted::live == 1);
        NOVA_CHECK(context, pool.Resolve(t0) == nullptr);
        NOVA_CHECK(context, !pool.Release(t0));
        PagedPool<Counted, 2>::Ticket t0b;
        Counted* p0b = pool.AcquireWith(t0b, 300);
        NOVA_CHECK(context, p0b == p0);
        NOVA_CHECK(context, t0b.index == 0 && t0b.generation == 2);
        NOVA_CHECK(context, pool.Resolve(t0) == nullptr);
        NOVA_CHECK(context, pool.Resolve(t0b) == p0b && p0b != nullptr && p0b->value == 300);
        NOVA_CHECK(context, pool.Release(t0b));
        PagedPool<Counted, 2>::Ticket t2;
        Counted* p2 = pool.AcquireWith(t2, 400);
        NOVA_CHECK(context, p2 != nullptr && t2.index == 2 && t2.generation == 1);
        NOVA_CHECK(context, pool.QuarantinedSlotCount() == 1);
        PagedPool<Counted, 2>::Ticket t3;
        Counted* p3 = pool.AcquireWith(t3, 500);
        NOVA_CHECK(context, p3 != nullptr && t3.index == 3);
        NOVA_CHECK(context, pool.LiveCount() == 3);
        NOVA_CHECK(context, pool.Release(t1));
        PagedPool<Counted, 2>::Ticket t1b;
        Counted* p1b = pool.AcquireWith(t1b, 600);
        NOVA_CHECK(context, p1b != nullptr && t1b.index == 1 && t1b.generation == 2);
        NOVA_CHECK(context, p1b != nullptr && p1b->value == 600);
        NOVA_CHECK(context, !pool.Release(t1));
        NOVA_CHECK(context, pool.Resolve(t1b) == p1b);
        NOVA_CHECK(context, pool.LiveCount() == 3);
    }
    NOVA_CHECK(context, Counted::live == 0);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);

    TestAllocator failing;
    {
        PagedPool<Counted, 2> pool(failing.Context());
        failing.FailOnAttempt(2);
        PagedPool<Counted, 2>::Ticket ticket;
        NOVA_CHECK(context, pool.Acquire(ticket) == nullptr);
        NOVA_CHECK(context, !ticket.IsValid());
        NOVA_CHECK(context, pool.LiveCount() == 0 && pool.PageCount() == 0 && Counted::live == 0);
        failing.AllowAll();
        Counted* object = pool.AcquireWith(ticket, 9);
        NOVA_CHECK(context, object != nullptr && object->value == 9 && ticket.IsValid());
        NOVA_CHECK(context, pool.LiveCount() == 1 && Counted::live == 1);
    }
    NOVA_CHECK(context, Counted::live == 0);
    NOVA_CHECK(context, failing.ActiveBlocks() == 0);

    // Failed Acquire/AcquireWith must clear a previously-valid outTicket (OOM & invalid allocator).
    {
        TestAllocator oomAlloc;
        PagedPool<Counted, 2> pool(oomAlloc.Context());
        PagedPool<Counted, 2>::Ticket reusable{};
        NOVA_CHECK(context, pool.AcquireWith(reusable, 1) != nullptr && reusable.IsValid());
        // Fill page 1 (remaining 63 slots) then fail page 2 expansion.
        PagedPool<Counted, 2>::Ticket fill[63]{};
        for (int i = 0; i < 63; ++i) {
            NOVA_CHECK(context, pool.AcquireWith(fill[i], i + 2) != nullptr);
        }
        PagedPool<Counted, 2>::Ticket staleAttempt = reusable;
        oomAlloc.FailNext();
        NOVA_CHECK(context, pool.AcquireWith(staleAttempt, 999) == nullptr);
        NOVA_CHECK(context, !staleAttempt.IsValid() && pool.LiveCount() == 64 && pool.PageCount() == 1);
        oomAlloc.AllowAll();
        NOVA_CHECK(context, pool.Resolve(reusable) != nullptr && pool.Resolve(reusable)->value == 1);

        PagedPool<Counted, 2> invalidPool;
        PagedPool<Counted, 2>::Ticket invalidAttempt = reusable;
        NOVA_CHECK(context, invalidPool.AcquireWith(invalidAttempt, 7) == nullptr && !invalidAttempt.IsValid());
    }
    NOVA_CHECK(context, Counted::live == 0);

    // OOM at page-table growth (page 4 -> 5) both on table alloc and on page alloc after table alloc.
    {
        TestAllocator growthAlloc;
        {
            PagedPool<int, 2> pool(growthAlloc.Context());
            PagedPool<int, 2>::Ticket first{};
            for (int i = 0; i < 256; ++i) {
                PagedPool<int, 2>::Ticket t{};
                int* v = pool.AcquireWith(t, i + 1);
                NOVA_CHECK(context, v != nullptr);
                if (i == 0) {
                    first = t;
                }
            }
            NOVA_CHECK(context, pool.PageCount() == 4 && pool.LiveCount() == 256);
            const uint64_t blocksBefore = growthAlloc.ActiveBlocks();
            growthAlloc.FailNext(); // Fails new page-table allocation
            PagedPool<int, 2>::Ticket failed{};
            NOVA_CHECK(context, pool.AcquireWith(failed, 500) == nullptr && !failed.IsValid());
            NOVA_CHECK(context, pool.PageCount() == 4 && growthAlloc.ActiveBlocks() == blocksBefore);

            growthAlloc.FailOnAttempt(growthAlloc.Attempts() + 2); // Table succeeds, Page alloc fails -> rollback
            NOVA_CHECK(context, pool.AcquireWith(failed, 501) == nullptr && !failed.IsValid());
            NOVA_CHECK(context, pool.PageCount() == 4 && growthAlloc.ActiveBlocks() == blocksBefore);
            NOVA_CHECK(context, pool.Resolve(first) != nullptr && *pool.Resolve(first) == 1);

            growthAlloc.AllowAll();
            PagedPool<int, 2>::Ticket page5{};
            NOVA_CHECK(context, pool.AcquireWith(page5, 257) != nullptr && pool.PageCount() == 5);
        }
        NOVA_CHECK(context, growthAlloc.ActiveBlocks() == 0);
    }

    // Re-entrant destructor calling Resolve/Release on its own ticket must not double-destroy or corrupt LiveCount.
    {
        struct ReentrantPoolItem;
        using ReentrantPool = PagedPool<ReentrantPoolItem, 2>;
        struct ReentrantPoolItem {
            ReentrantPool* owner = nullptr;
            ReentrantPool::Ticket self{};
            int* dtorCount = nullptr;
            bool* sawResolveNull = nullptr;
            bool* sawReleaseFalse = nullptr;
            ~ReentrantPoolItem() {
                ++(*dtorCount);
                if (owner != nullptr && self.IsValid()) {
                    *sawResolveNull = (owner->Resolve(self) == nullptr);
                    *sawReleaseFalse = !owner->Release(self);
                }
            }
        };
        TestAllocator reAlloc;
        int dtorCount = 0;
        bool sawResolveNull = false;
        bool sawReleaseFalse = false;
        {
            ReentrantPool pool(reAlloc.Context());
            ReentrantPool::Ticket tk{};
            ReentrantPoolItem* item = pool.Acquire(tk);
            NOVA_CHECK(context, item != nullptr && tk.IsValid());
            item->owner = &pool;
            item->self = tk;
            item->dtorCount = &dtorCount;
            item->sawResolveNull = &sawResolveNull;
            item->sawReleaseFalse = &sawReleaseFalse;
            NOVA_CHECK(context, pool.Release(tk));
            NOVA_CHECK(context, dtorCount == 1 && sawResolveNull && sawReleaseFalse && pool.LiveCount() == 0);
        }
        NOVA_CHECK(context, reAlloc.ActiveBlocks() == 0);
    }

    // Over-aligned T (> max_align_t) and misaligned allocator rejection.
    {
        struct alignas(64) OverAligned64 {
            uint64_t tag = 0;
            uint64_t pad[7]{};
        };
        struct MisalignedAllocator final : public IAllocator {
            uint64_t id = NextAllocatorInstanceId();
            HeapAllocator backing;
            uint64_t live = 0;
            uint64_t InstanceId() const noexcept override { return id; }
            void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
                size_t total = 0;
                if (!CheckAddSize(sizeBytes, 16, total)) {
                    return nullptr;
                }
                void* p = backing.Allocate(total, alignment > 16 ? alignment : 16);
                if (p == nullptr) {
                    return nullptr;
                }
                ++live;
                return static_cast<unsigned char*>(p) + 1;
            }
            bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
                if (ptr == nullptr) {
                    return false;
                }
                size_t total = 0;
                if (!CheckAddSize(sizeBytes, 16, total)) {
                    return false;
                }
                void* orig = static_cast<unsigned char*>(ptr) - 1;
                const bool ok = backing.Deallocate(orig, total, alignment > 16 ? alignment : 16);
                if (ok) {
                    --live;
                }
                return ok;
            }
        };
        HeapAllocator heap;
        {
            PagedPool<OverAligned64, 1> alignedPool(heap.Context());
            PagedPool<OverAligned64, 1>::Ticket t{};
            OverAligned64* obj = alignedPool.Acquire(t);
            NOVA_CHECK(context, obj != nullptr && (reinterpret_cast<uintptr_t>(obj) % 64u) == 0);
            NOVA_CHECK(context, alignedPool.Release(t) && alignedPool.QuarantinedSlotCount() == 1);
        }
        NOVA_CHECK(context, heap.ActiveCount() == 0);

        MisalignedAllocator misalign;
        {
            PagedPool<OverAligned64, 2> badPool(MakeAllocatorContext(misalign));
            PagedPool<OverAligned64, 2>::Ticket t{};
            NOVA_CHECK(context, badPool.Acquire(t) == nullptr && !t.IsValid() && badPool.PageCount() == 0);
        }
        NOVA_CHECK(context, misalign.live == 0 && misalign.backing.ActiveCount() == 0);
    }
}

void PagedPoolCrossPoolIsolation(TestContext& context) {
    using DefaultPool = PagedPool<Counted>;
    using DefaultTicket = DefaultPool::Ticket;
    static_assert(sizeof(DefaultTicket) == 8, "Default PagedPool::Ticket must remain 8 bytes");
    static_assert(alignof(DefaultTicket) == 4, "Default PagedPool::Ticket alignment must remain 4");
    static_assert(std::is_trivially_copyable_v<DefaultTicket>, "PagedPool::Ticket must be trivially copyable");

    // Footprint checks (RFC-0012 WP-01): Unique<T> = 4 pointers, SharedCount = 4 bytes.
    static_assert(sizeof(Unique<Counted>) == 4 * sizeof(void*), "Unique<T> must stay compact (4 pointers)");
    static_assert(sizeof(SharedCount) == sizeof(std::atomic<uint32_t>), "SharedCount must be a single 32-bit atomic");

    Counted::ResetLive();
    TestAllocator allocator;
    {
        // Minimal counterexample: Pool A and Pool B allocate slot 0 gen 1 simultaneously.
        DefaultPool poolA(allocator.Context());
        DefaultPool poolB(allocator.Context());
        const DefaultPool& constPoolA = poolA;
        const DefaultPool& constPoolB = poolB;

        NOVA_CHECK(context, poolA.PoolId() != 0 && poolB.PoolId() != 0 && poolA.PoolId() != poolB.PoolId());

        DefaultTicket tA{};
        DefaultTicket tB{};
        Counted* pA = poolA.AcquireWith(tA, 111);
        Counted* pB = poolB.AcquireWith(tB, 222);
        NOVA_CHECK(context, pA != nullptr && pB != nullptr && pA != pB);
        NOVA_CHECK(context, tA.IsValid() && tB.IsValid());
        NOVA_CHECK(context, tA.index == 0u && tB.index == 0u && tA.generation == 1u && tB.generation == 1u);
        NOVA_CHECK(context, tA.poolId == poolA.PoolId() && tB.poolId == poolB.PoolId());
        NOVA_CHECK(context, tA != tB);

        // Cross-pool Resolve & Release MUST be rejected without mutating the victim pool.
        NOVA_CHECK(context, poolB.Resolve(tA) == nullptr);
        NOVA_CHECK(context, constPoolB.Resolve(tA) == nullptr);
        NOVA_CHECK(context, !poolB.Release(tA));
        NOVA_CHECK(context, poolB.LiveCount() == 1 && poolB.Resolve(tB) == pB && pB->value == 222);

        NOVA_CHECK(context, poolA.Resolve(tB) == nullptr);
        NOVA_CHECK(context, constPoolA.Resolve(tB) == nullptr);
        NOVA_CHECK(context, !poolA.Release(tB));
        NOVA_CHECK(context, poolA.LiveCount() == 1 && poolA.Resolve(tA) == pA && pA->value == 111);

        // Forged tickets with zero poolId or overflowing generation must be rejected.
        const DefaultTicket forgedZeroPool{0u, 1u};
        const DefaultTicket forgedOverflowGen{0u, UINT32_MAX};
        NOVA_CHECK(context, !forgedZeroPool.IsValid() && !forgedOverflowGen.IsValid());
        NOVA_CHECK(context, poolA.Resolve(forgedZeroPool) == nullptr && !poolA.Release(forgedZeroPool));
        NOVA_CHECK(context, poolB.Resolve(forgedZeroPool) == nullptr && !poolB.Release(forgedZeroPool));
        NOVA_CHECK(context, poolA.Resolve(forgedOverflowGen) == nullptr && !poolA.Release(forgedOverflowGen));

        // Multi-page cross-pool matrix (192 slots = 3 pages each, mixed gen 1 & gen 2).
        constexpr uint32_t kMatrixCount = 192u;
        DefaultTicket ticketsA[kMatrixCount]{};
        DefaultTicket ticketsB[kMatrixCount]{};
        ticketsA[0] = tA;
        ticketsB[0] = tB;
        for (uint32_t i = 1u; i < kMatrixCount; ++i) {
            NOVA_CHECK(context, poolA.AcquireWith(ticketsA[i], static_cast<int>(1000u + i)) != nullptr);
            NOVA_CHECK(context, poolB.AcquireWith(ticketsB[i], static_cast<int>(2000u + i)) != nullptr);
            NOVA_CHECK(context, ticketsA[i].index == ticketsB[i].index &&
                                    ticketsA[i].generation == ticketsB[i].generation && ticketsA[i] != ticketsB[i]);
        }
        for (uint32_t i = 0u; i < kMatrixCount; i += 2u) {
            NOVA_CHECK(context, poolA.Release(ticketsA[i]) && poolB.Release(ticketsB[i]));
            NOVA_CHECK(context, poolA.AcquireWith(ticketsA[i], static_cast<int>(3000u + i)) != nullptr);
            NOVA_CHECK(context, poolB.AcquireWith(ticketsB[i], static_cast<int>(4000u + i)) != nullptr);
            NOVA_CHECK(context, ticketsA[i].generation == 2u && ticketsB[i].generation == 2u);
        }
        for (uint32_t i = 0u; i < kMatrixCount; ++i) {
            NOVA_CHECK(context, poolB.Resolve(ticketsA[i]) == nullptr && !poolB.Release(ticketsA[i]));
            NOVA_CHECK(context, poolA.Resolve(ticketsB[i]) == nullptr && !poolA.Release(ticketsB[i]));
            const int expectedB = (i % 2u == 0u) ? static_cast<int>(4000u + i)
                                                 : (i == 0u ? 222 : static_cast<int>(2000u + i));
            Counted* resolvedB = poolB.Resolve(ticketsB[i]);
            NOVA_CHECK(context, resolvedB != nullptr && resolvedB->value == expectedB);
        }
        for (uint32_t i = 0u; i < kMatrixCount; ++i) {
            NOVA_CHECK(context, poolA.Release(ticketsA[i]));
        }
        NOVA_CHECK(context, poolA.LiveCount() == 0 && poolB.LiveCount() == kMatrixCount);
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);

    // Sequential lifetime ABA at the EXACT same storage address via placement new.
    {
        alignas(DefaultPool) unsigned char poolStorage[sizeof(DefaultPool)]{};
        DefaultTicket oldTicket{};
        DefaultPool* oldPool = ::new (static_cast<void*>(poolStorage)) DefaultPool(allocator.Context());
        Counted* oldObj = oldPool->AcquireWith(oldTicket, 555);
        NOVA_CHECK(context, oldObj != nullptr && oldTicket.IsValid() && oldTicket.index == 0u &&
                                oldTicket.generation == 1u);
        oldPool->~DefaultPool();

        DefaultPool* newPool = ::new (static_cast<void*>(poolStorage)) DefaultPool(allocator.Context());
        DefaultTicket newTicket{};
        Counted* newObj = newPool->AcquireWith(newTicket, 777);
        NOVA_CHECK(context, newObj != nullptr && newTicket.IsValid() && newTicket.index == 0u &&
                                newTicket.generation == 1u);
        NOVA_CHECK(context, newPool->PoolId() != oldTicket.poolId && oldTicket != newTicket);
        NOVA_CHECK(context, newPool->Resolve(oldTicket) == nullptr && !newPool->Release(oldTicket));
        NOVA_CHECK(context, newPool->Resolve(newTicket) == newObj && newObj->value == 777 && newPool->LiveCount() == 1);
        newPool->~DefaultPool();
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);

    // Wide 32-bit MaxGeneration cross-pool isolation check.
    {
        using WidePool = PagedPool<Counted, 0xFFFFFFFFu>;
        WidePool wideA(allocator.Context());
        WidePool wideB(allocator.Context());
        WidePool::Ticket wtA{};
        WidePool::Ticket wtB{};
        Counted* wpA = wideA.AcquireWith(wtA, 888);
        Counted* wpB = wideB.AcquireWith(wtB, 999);
        NOVA_CHECK(context, wpA != nullptr && wpB != nullptr && wtA != wtB);
        NOVA_CHECK(context, wideB.Resolve(wtA) == nullptr && !wideB.Release(wtA));
        NOVA_CHECK(context, wideA.Resolve(wtB) == nullptr && !wideA.Release(wtB));
        NOVA_CHECK(context, wideB.Resolve(wtB) == wpB && wpB->value == 999);
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);
}

void SlabSizeClassesAndWrongFree(TestContext& context) {
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(0) == -1);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(1) == 0);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(16) == 0);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(17) == 1);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(32) == 1);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(33) == 2);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(64) == 2);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(65) == 3);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(128) == 3);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(129) == 4);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(256) == 4);
    NOVA_CHECK(context, SlabAllocator::ClassIndexOf(257) == -1);

    TestAllocator allocator;
    {
        SlabAllocator slab(allocator.Context());
        void* p8 = slab.Allocate(8);
        void* p17 = slab.Allocate(17);
        void* p100 = slab.Allocate(100);
        void* p256 = slab.Allocate(256);
        NOVA_CHECK(context, p8 != nullptr && p17 != nullptr && p100 != nullptr && p256 != nullptr);
        NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(p8) % 16u) == 0);
        NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(p17) % 32u) == 0);
        NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(p100) % 128u) == 0);
        NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(p256) % 256u) == 0);
        NOVA_CHECK(context, slab.ActiveCount() == 4);
        NOVA_CHECK(context, slab.ActiveBytes() == 16 + 32 + 128 + 256);
        NOVA_CHECK(context, slab.PageCount() == 4);
        NOVA_CHECK(context, slab.Allocate(0) == nullptr);
        NOVA_CHECK(context, slab.Allocate(257) == nullptr);
        NOVA_CHECK(context, slab.FailureCount() == 2);
        NOVA_CHECK(context, !slab.Deallocate(p8, 17));
        NOVA_CHECK(context, slab.ActiveCount() == 4 && slab.ActiveBytes() == 432);
        NOVA_CHECK(context, !slab.Deallocate(p8, 0));
        NOVA_CHECK(context, slab.ActiveCount() == 4);
        NOVA_CHECK(context, slab.Deallocate(p8, 8));
        NOVA_CHECK(context, slab.ActiveCount() == 3 && slab.ActiveBytes() == 416);
        NOVA_CHECK(context, !slab.Deallocate(p8, 8));
        NOVA_CHECK(context, slab.ActiveCount() == 3);
        void* p8b = slab.Allocate(8);
        NOVA_CHECK(context, p8b == p8);
        NOVA_CHECK(context, slab.ActiveCount() == 4);
        NOVA_CHECK(context, slab.Deallocate(p17, 17));
        NOVA_CHECK(context, slab.Deallocate(p100, 100));
        NOVA_CHECK(context, slab.Deallocate(p256, 256));
        NOVA_CHECK(context, slab.Deallocate(p8b, 8));
        NOVA_CHECK(context, slab.ActiveCount() == 0 && slab.ActiveBytes() == 0);
        NOVA_CHECK(context, slab.Deallocate(reinterpret_cast<void*>(0x1234), 16) == false);

        void* small[33] = {};
        int acquired = 0;
        for (int i = 0; i < 33; ++i) {
            small[i] = slab.Allocate(16);
            if (small[i] != nullptr) {
                ++acquired;
            }
        }
        NOVA_CHECK(context, acquired == 33);
        NOVA_CHECK(context, slab.ClassPageCount(0) == 2);
        for (int i = 0; i < 33; ++i) {
            NOVA_CHECK(context, slab.Deallocate(small[i], 16));
        }
        NOVA_CHECK(context, slab.ActiveCount() == 0);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);

    {
        TestAllocator failing;
        {
            SlabAllocator slab(failing.Context());
            failing.FailNext();
            NOVA_CHECK(context, slab.Allocate(100) == nullptr);
            NOVA_CHECK(context, slab.ActiveCount() == 0 && slab.PageCount() == 0);
            failing.AllowAll();
            void* ok = slab.Allocate(100);
            NOVA_CHECK(context, ok != nullptr && slab.ActiveCount() == 1 && slab.PageCount() == 1);
        }
        NOVA_CHECK(context, failing.ActiveBlocks() == 0);
    }

    // Cross-slab foreign pointer, interior unaligned, metadata-area, one-past-end, and multi-page OOM checks.
    {
        TestAllocator allocA;
        TestAllocator allocB;
        {
            SlabAllocator slabA(allocA.Context());
            SlabAllocator slabB(allocB.Context());
            void* a = slabA.Allocate(32);
            void* b = slabB.Allocate(32);
            NOVA_CHECK(context, a != nullptr && b != nullptr);
            // Foreign pointer from another slab must be rejected without touching either slab.
            NOVA_CHECK(context, !slabA.Deallocate(b, 32));
            NOVA_CHECK(context, !slabB.Deallocate(a, 32));
            NOVA_CHECK(context, slabA.ActiveCount() == 1 && slabB.ActiveCount() == 1);
            // Interior unaligned pointer, metadata pointer before payload, and one-past-end rejected.
            unsigned char* bytesA = static_cast<unsigned char*>(a);
            NOVA_CHECK(context, !slabA.Deallocate(bytesA + 1, 32));
            NOVA_CHECK(context, !slabA.Deallocate(bytesA + 16, 32));
            NOVA_CHECK(context, !slabA.Deallocate(bytesA - 16, 32));
            NOVA_CHECK(context, !slabA.Deallocate(bytesA + 32u * SlabAllocator::kChunksPerPage, 32));
            NOVA_CHECK(context, slabA.ActiveCount() == 1);
            NOVA_CHECK(context, slabA.Deallocate(a, 32) && !slabA.Deallocate(a, 32));
            NOVA_CHECK(context, slabB.Deallocate(b, 32) && !slabB.Deallocate(b, 32));

            // Fill 1 page (32 chunks) then inject OOM on 2nd page expansion.
            void* page1[32]{};
            for (int i = 0; i < 32; ++i) {
                page1[i] = slabA.Allocate(32);
                NOVA_CHECK(context, page1[i] != nullptr);
            }
            allocA.FailNext();
            NOVA_CHECK(context, slabA.Allocate(32) == nullptr);
            NOVA_CHECK(context, slabA.ActiveCount() == 32 && slabA.ClassPageCount(1) == 1);
            allocA.AllowAll();
            void* p33 = slabA.Allocate(32);
            NOVA_CHECK(context, p33 != nullptr && slabA.ClassPageCount(1) == 2 && slabA.ActiveCount() == 33);
            for (int i = 0; i < 32; ++i) {
                NOVA_CHECK(context, slabA.Deallocate(page1[i], 32));
            }
            NOVA_CHECK(context, slabA.Deallocate(p33, 32) && slabA.ActiveCount() == 0);
        }
        NOVA_CHECK(context, allocA.ActiveBlocks() == 0 && allocB.ActiveBlocks() == 0);
    }
}

void UniqueOwnership(TestContext& context) {
    // Footprint checks (RFC-0012 WP-01): Unique<T> = 4 pointers, SharedCount = 4 bytes.
    static_assert(sizeof(Unique<Counted>) == 4 * sizeof(void*), "Unique<T> must stay compact (4 pointers)");
    static_assert(sizeof(SharedCount) == sizeof(std::atomic<uint32_t>), "SharedCount must be a single 32-bit atomic");

    Counted::ResetLive();
    TestAllocator allocator;
    {
        Unique<Counted> empty;
        NOVA_CHECK(context, !empty && empty.Get() == nullptr);
        Unique<Counted> unique = MakeUnique<Counted>(allocator.Context(), 42);
        NOVA_CHECK(context, static_cast<bool>(unique) && unique->value == 42);
        NOVA_CHECK(context, Counted::live == 1 && allocator.ActiveBlocks() == 1);
        Counted* raw = unique.Get();
        Unique<Counted> moved = std::move(unique);
        NOVA_CHECK(context, !unique && moved.Get() == raw && moved->value == 42);
        NOVA_CHECK(context, Counted::live == 1);
        Unique<Counted> other = MakeUnique<Counted>(allocator.Context(), 7);
        NOVA_CHECK(context, Counted::live == 2);
        moved = std::move(other);
        NOVA_CHECK(context, Counted::live == 1 && moved->value == 7 && !other);
        moved.Reset();
        NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);

        allocator.FailNext();
        Unique<Counted> failed = MakeUnique<Counted>(allocator.Context(), 9);
        NOVA_CHECK(context, !failed && Counted::live == 0 && allocator.ActiveBlocks() == 0);
        allocator.AllowAll();

        int* rawInt = static_cast<int*>(malloc(sizeof(int)));
        *rawInt = 5;
        CustomDeleterState state;
        {
            Unique<int> custom(rawInt, &CustomIntDeleter, &state);
            NOVA_CHECK(context, custom.Get() == rawInt && *custom == 5);
            Unique<int> movedCustom(std::move(custom));
            NOVA_CHECK(context, !custom && movedCustom.Get() == rawInt && state.calls == 0);
            movedCustom.Reset();
            NOVA_CHECK(context, state.calls == 1);
            movedCustom.Reset();
            NOVA_CHECK(context, state.calls == 1);
        }
    }
    NOVA_CHECK(context, Counted::live == 0);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    // Over-aligned MakeUnique (> max_align_t) and misaligned allocator rejection.
    {
        struct alignas(64) OverAlignedUnique {
            uint64_t v = 0;
            uint64_t pad[7]{};
            explicit OverAlignedUnique(uint64_t in) noexcept : v(in) {}
        };
        struct MisalignedAlloc final : public IAllocator {
            uint64_t id = NextAllocatorInstanceId();
            HeapAllocator backing;
            uint64_t InstanceId() const noexcept override { return id; }
            void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
                void* p = backing.Allocate(sizeBytes + 16, alignment > 16 ? alignment : 16);
                return p != nullptr ? static_cast<unsigned char*>(p) + 1 : nullptr;
            }
            bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
                return ptr != nullptr &&
                       backing.Deallocate(static_cast<unsigned char*>(ptr) - 1, sizeBytes + 16,
                                          alignment > 16 ? alignment : 16);
            }
        };
        HeapAllocator heap;
        {
            Unique<OverAlignedUnique> ok = MakeUnique<OverAlignedUnique>(heap.Context(), UINT64_C(0x1234));
            NOVA_CHECK(context, static_cast<bool>(ok) && (reinterpret_cast<uintptr_t>(ok.Get()) % 64u) == 0 &&
                                    ok->v == UINT64_C(0x1234));
        }
        NOVA_CHECK(context, heap.ActiveCount() == 0);

        MisalignedAlloc misalign;
        {
            Unique<OverAlignedUnique> badU = MakeUnique<OverAlignedUnique>(MakeAllocatorContext(misalign), UINT64_C(1));
            Shared<OverAlignedUnique> badS = MakeShared<OverAlignedUnique>(MakeAllocatorContext(misalign), UINT64_C(2));
            NOVA_CHECK(context, !badU && !badS);
        }
        NOVA_CHECK(context, misalign.backing.ActiveCount() == 0);
    }
}

void SharedFinalReaderAndDoubleRelease(TestContext& context) {
    // Footprint checks (RFC-0012 WP-01): Unique<T> = 4 pointers, SharedCount = 4 bytes.
    static_assert(sizeof(Unique<Counted>) == 4 * sizeof(void*), "Unique<T> must stay compact (4 pointers)");
    static_assert(sizeof(SharedCount) == sizeof(std::atomic<uint32_t>), "SharedCount must be a single 32-bit atomic");

    Counted::ResetLive();
    TestAllocator allocator;
    {
        Shared<Counted> empty;
        NOVA_CHECK(context, !empty.IsValid() && empty.UseCount() == 0);
        Shared<Counted> first = MakeShared<Counted>(allocator.Context(), 7);
        NOVA_CHECK(context, first.IsValid() && first->value == 7);
        NOVA_CHECK(context, first.UseCount() == 1 && Counted::live == 1);
        Shared<Counted> second = first;
        NOVA_CHECK(context, first.UseCount() == 2 && second.UseCount() == 2);
        NOVA_CHECK(context, second.Get() == first.Get());
        first = Shared<Counted>();
        NOVA_CHECK(context, Counted::live == 1 && second.UseCount() == 1);
        Shared<Counted> third = std::move(second);
        NOVA_CHECK(context, !second.IsValid() && third.UseCount() == 1 && Counted::live == 1);
        third = Shared<Counted>();
        NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);

        Shared<Counted> s1 = MakeShared<Counted>(allocator.Context(), 9);
        Shared<Counted> s2 = s1;
        Shared<Counted> s3 = s2;
        NOVA_CHECK(context, s1.UseCount() == 3 && Counted::live == 1);
        s1 = Shared<Counted>();
        NOVA_CHECK(context, Counted::live == 1 && s2.UseCount() == 2);
        s2 = Shared<Counted>();
        NOVA_CHECK(context, Counted::live == 1 && s3.UseCount() == 1);
        s3 = Shared<Counted>();
        NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);

        allocator.FailNext();
        Shared<Counted> failed = MakeShared<Counted>(allocator.Context(), 1);
        NOVA_CHECK(context, !failed.IsValid() && Counted::live == 0);
        allocator.AllowAll();
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);
    {
        SharedCount count(1);
        NOVA_CHECK(context, count.Count() == 1);
        NOVA_CHECK(context, count.TryRelease() == RefReleaseResult::DroppedToZero);
        NOVA_CHECK(context, count.Count() == 0);
        NOVA_CHECK(context, count.TryRelease() == RefReleaseResult::DoubleRelease);
        NOVA_CHECK(context, !count.TryRetain());
        NOVA_CHECK(context, count.Count() == 0);
    }
    {
        SharedCount maxCount(UINT32_MAX);
        NOVA_CHECK(context, maxCount.Count() == UINT32_MAX);
        NOVA_CHECK(context, !maxCount.TryRetain());
        NOVA_CHECK(context, maxCount.Count() == UINT32_MAX);
        NOVA_CHECK(context, maxCount.TryRelease() == RefReleaseResult::NotLast);
        NOVA_CHECK(context, maxCount.Count() == UINT32_MAX - 1u);
    }
    {
        SharedCount count(2);
        NOVA_CHECK(context, count.TryRetain() && count.Count() == 3);
        NOVA_CHECK(context, count.TryRelease() == RefReleaseResult::NotLast && count.Count() == 2);
        NOVA_CHECK(context, count.TryRelease() == RefReleaseResult::NotLast && count.Count() == 1);
        NOVA_CHECK(context, count.TryRelease() == RefReleaseResult::DroppedToZero && count.Count() == 0);
    }
    // Same-control move assignment s1 = std::move(s2) drops refcount 2->1 and empties s2.
    {
        Shared<Counted> s1 = MakeShared<Counted>(allocator.Context(), 55);
        Shared<Counted> s2 = s1;
        NOVA_CHECK(context, s1.UseCount() == 2 && s2.UseCount() == 2 && Counted::live == 1);
        s1 = std::move(s2);
        NOVA_CHECK(context, s1.IsValid() && s1->value == 55 && s1.UseCount() == 1 && !s2.IsValid() &&
                                Counted::live == 1);
        s2 = s1;
        NOVA_CHECK(context, s2.IsValid() && s2.UseCount() == 2);
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);
}

void LeaseFrameAndCrossFrame(TestContext& context) {
    TestAllocator allocator;
    {
        LeaseSpace space(allocator.Context(), 512, 512);
        NOVA_CHECK(context, space.IsValid());
        NOVA_CHECK(context, space.BeginFrame());
        NOVA_CHECK(context, space.FrameEpoch() == 1);
        LeaseSpace::Lease frameLease;
        NOVA_CHECK(context, space.AllocateFrame(100, 16, frameLease));
        NOVA_CHECK(context, frameLease.IsValid() && frameLease.token != 0 &&
                               frameLease.kind == LeaseSpace::LeaseKind::Frame);
        unsigned char* frameBytes = static_cast<unsigned char*>(space.Resolve(frameLease));
        NOVA_CHECK(context, frameBytes != nullptr);
        NOVA_CHECK(context, (reinterpret_cast<uintptr_t>(frameBytes) % 16u) == 0);
        if (frameBytes != nullptr) {
            memset(frameBytes, 0xA5, 100);
        }
        NOVA_CHECK(context, space.FrameLeaseCount() == 1 && space.FrameUsedBytes() > 0);
        LeaseSpace::Lease crossLease;
        NOVA_CHECK(context, space.AllocateCrossFrame(64, 32, crossLease));
        NOVA_CHECK(context, crossLease.IsValid() && crossLease.kind == LeaseSpace::LeaseKind::CrossFrame);
        unsigned char* crossBytes = static_cast<unsigned char*>(space.Resolve(crossLease));
        NOVA_CHECK(context, crossBytes != nullptr && (reinterpret_cast<uintptr_t>(crossBytes) % 32u) == 0);
        if (crossBytes != nullptr) {
            memset(crossBytes, 0x5A, 64);
        }
        const size_t crossUsed = space.CrossFrameUsedBytes();
        NOVA_CHECK(context, crossUsed > 0);
        NOVA_CHECK(context, space.BeginFrame());
        NOVA_CHECK(context, space.FrameEpoch() == 2);
        NOVA_CHECK(context, space.FrameUsedBytes() == 0);
        NOVA_CHECK(context, space.CrossFrameUsedBytes() == crossUsed);
        NOVA_CHECK(context, space.FrameLeaseCount() == 0 && space.CrossFrameLeaseCount() == 1);
        NOVA_CHECK(context, space.Resolve(frameLease) == nullptr);
        NOVA_CHECK(context, space.Resolve(crossLease) == crossBytes && crossBytes != nullptr &&
                               crossBytes[0] == 0x5A && crossBytes[63] == 0x5A);
        LeaseSpace::Lease frameLease2;
        NOVA_CHECK(context, space.AllocateFrame(100, 8, frameLease2));
        NOVA_CHECK(context, space.Resolve(frameLease) == nullptr);
        NOVA_CHECK(context, space.Resolve(frameLease2) != nullptr);
        NOVA_CHECK(context, space.Release(frameLease2));
        NOVA_CHECK(context, space.Resolve(frameLease2) == nullptr);
        NOVA_CHECK(context, !space.Release(frameLease2));
        NOVA_CHECK(context, space.Release(crossLease));
        NOVA_CHECK(context, space.Resolve(crossLease) == nullptr);
        NOVA_CHECK(context, !space.Release(crossLease));
        NOVA_CHECK(context, space.CrossFrameLeaseCount() == 0);
        NOVA_CHECK(context, space.ResetCrossFrameIfIdle());
        NOVA_CHECK(context, space.CrossFrameUsedBytes() == 0);
        const size_t before = space.FrameUsedBytes();
        LeaseSpace::Lease tooBig;
        NOVA_CHECK(context, !space.AllocateFrame(4096, 8, tooBig));
        NOVA_CHECK(context, !tooBig.IsValid() && space.FrameUsedBytes() == before);
        LeaseSpace::Lease badAlignment;
        NOVA_CHECK(context, !space.AllocateFrame(16, 128, badAlignment));
        NOVA_CHECK(context, !space.AllocateFrame(16, 3, badAlignment));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    {
        LeaseSpace notStarted(allocator.Context(), 128, 128);
        LeaseSpace::Lease lease;
        NOVA_CHECK(context, !notStarted.AllocateFrame(8, 8, lease));
        NOVA_CHECK(context, !lease.IsValid());
        LeaseSpace::Lease crossLease;
        NOVA_CHECK(context, notStarted.AllocateCrossFrame(8, 8, crossLease));
        NOVA_CHECK(context, notStarted.Resolve(crossLease) != nullptr);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    {
        // Zero-length leases at exact arenaEnd must resolve and release without leaking counts.
        LeaseSpace exactSpace(allocator.Context(), 64, 64);
        NOVA_CHECK(context, exactSpace.IsValid() && exactSpace.BeginFrame());
        LeaseSpace::Lease zeroCross;
        NOVA_CHECK(context, exactSpace.AllocateCrossFrame(0, 64, zeroCross));
        NOVA_CHECK(context, zeroCross.IsValid() && exactSpace.CrossFrameLeaseCount() == 1);
        NOVA_CHECK(context, exactSpace.Resolve(zeroCross) != nullptr);
        NOVA_CHECK(context, !exactSpace.ResetCrossFrameIfIdle());
        NOVA_CHECK(context, exactSpace.Release(zeroCross));
        NOVA_CHECK(context, exactSpace.CrossFrameLeaseCount() == 0);
        NOVA_CHECK(context, exactSpace.Resolve(zeroCross) == nullptr);
        NOVA_CHECK(context, exactSpace.ResetCrossFrameIfIdle());
        NOVA_CHECK(context, exactSpace.CrossFrameUsedBytes() == 0);

        LeaseSpace::Lease zeroFrame;
        NOVA_CHECK(context, exactSpace.AllocateFrame(0, 64, zeroFrame));
        NOVA_CHECK(context, zeroFrame.IsValid() && exactSpace.FrameLeaseCount() == 1);
        NOVA_CHECK(context, exactSpace.Resolve(zeroFrame) != nullptr);
        NOVA_CHECK(context, exactSpace.Release(zeroFrame));
        NOVA_CHECK(context, exactSpace.FrameLeaseCount() == 0);
        NOVA_CHECK(context, exactSpace.Resolve(zeroFrame) == nullptr);

        // Stale frame epoch, invalid LeaseKind, and oversized tail bounds must be rejected before reading storage.
        NOVA_CHECK(context, exactSpace.BeginFrame());
        LeaseSpace::Lease activeFrame;
        NOVA_CHECK(context, exactSpace.AllocateFrame(0, 16, activeFrame));
        LeaseSpace::Lease badKind = activeFrame;
        badKind.kind = static_cast<LeaseSpace::LeaseKind>(99);
        NOVA_CHECK(context, exactSpace.Resolve(badKind) == nullptr && !exactSpace.Release(badKind));
        LeaseSpace::Lease badTail = activeFrame;
        badTail.sizeBytes = 64;
        NOVA_CHECK(context, exactSpace.Resolve(badTail) == nullptr && !exactSpace.Release(badTail));
        LeaseSpace::Lease staleEpoch = activeFrame;
        staleEpoch.epoch = exactSpace.FrameEpoch() - 1;
        NOVA_CHECK(context, exactSpace.Resolve(staleEpoch) == nullptr && !exactSpace.Release(staleEpoch));
        NOVA_CHECK(context, exactSpace.Release(activeFrame));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

struct UniqueChainNode {
    inline static int live = 0;
    inline static int destroyOrder[8]{};
    inline static int destroyCount = 0;

    int id = 0;
    Unique<UniqueChainNode> child;

    explicit UniqueChainNode(int value) noexcept : id(value) { ++live; }
    ~UniqueChainNode() {
        if (destroyCount < 8) {
            destroyOrder[destroyCount++] = id;
        }
        --live;
    }
};

struct SharedChainNode {
    inline static int live = 0;
    inline static int destroyOrder[8]{};
    inline static int destroyCount = 0;

    int id = 0;
    Shared<SharedChainNode> child;

    explicit SharedChainNode(int value) noexcept : id(value) { ++live; }
    ~SharedChainNode() {
        if (destroyCount < 8) {
            destroyOrder[destroyCount++] = id;
        }
        --live;
    }
};

struct ConstPayload {
    const int id;
    int mutableTag;
    ConstPayload(int inId, int inTag) noexcept : id(inId), mutableTag(inTag) {}
};

void OwnershipSelfNestedAssignmentAndLaunder(TestContext& context) {
    TestAllocator allocator;
    // 1. Unique<T> self-nested move assignment: root = std::move(root->child)
    UniqueChainNode::live = 0;
    UniqueChainNode::destroyCount = 0;
    {
        Unique<UniqueChainNode> root = MakeUnique<UniqueChainNode>(allocator.Context(), 1);
        NOVA_CHECK(context, static_cast<bool>(root));
        root->child = MakeUnique<UniqueChainNode>(allocator.Context(), 2);
        root->child->child = MakeUnique<UniqueChainNode>(allocator.Context(), 3);
        NOVA_CHECK(context, UniqueChainNode::live == 3);

        // Assign direct child into root; old root(1) must be destroyed AFTER moving child(2) out.
        root = std::move(root->child);
        NOVA_CHECK(context, static_cast<bool>(root) && root->id == 2);
        NOVA_CHECK(context, UniqueChainNode::live == 2);
        NOVA_CHECK(context, UniqueChainNode::destroyCount == 1 && UniqueChainNode::destroyOrder[0] == 1);

        // Assign nested grandchild into root.
        root = std::move(root->child);
        NOVA_CHECK(context, static_cast<bool>(root) && root->id == 3 && !root->child);
        NOVA_CHECK(context, UniqueChainNode::live == 1);
        NOVA_CHECK(context, UniqueChainNode::destroyCount == 2 && UniqueChainNode::destroyOrder[1] == 2);

        // Direct self-move must remain a safe no-op.
        Unique<UniqueChainNode>& alias = root;
        root = std::move(alias);
        NOVA_CHECK(context, static_cast<bool>(root) && root->id == 3 && UniqueChainNode::live == 1);
    }
    NOVA_CHECK(context, UniqueChainNode::live == 0 && UniqueChainNode::destroyCount == 3 &&
                            UniqueChainNode::destroyOrder[2] == 3);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    // 2. Shared<T> self-nested copy assignment: root = root->child
    SharedChainNode::live = 0;
    SharedChainNode::destroyCount = 0;
    {
        Shared<SharedChainNode> root = MakeShared<SharedChainNode>(allocator.Context(), 10);
        NOVA_CHECK(context, root.IsValid());
        root->child = MakeShared<SharedChainNode>(allocator.Context(), 20);
        root->child->child = MakeShared<SharedChainNode>(allocator.Context(), 30);
        NOVA_CHECK(context, SharedChainNode::live == 3 && root.UseCount() == 1);

        root = root->child;
        NOVA_CHECK(context, root.IsValid() && root->id == 20 && root.UseCount() == 1);
        NOVA_CHECK(context, SharedChainNode::live == 2);
        NOVA_CHECK(context, SharedChainNode::destroyCount == 1 && SharedChainNode::destroyOrder[0] == 10);

        // 3. Shared<T> self-nested move assignment: root = std::move(root->child)
        root = std::move(root->child);
        NOVA_CHECK(context, root.IsValid() && root->id == 30 && root.UseCount() == 1 && !root->child.IsValid());
        NOVA_CHECK(context, SharedChainNode::live == 1);
        NOVA_CHECK(context, SharedChainNode::destroyCount == 2 && SharedChainNode::destroyOrder[1] == 20);

        // Self copy/move assignments must be safe no-ops.
        Shared<SharedChainNode>& alias = root;
        root = alias;
        NOVA_CHECK(context, root.IsValid() && root->id == 30 && root.UseCount() == 1);
        root = std::move(alias);
        NOVA_CHECK(context, root.IsValid() && root->id == 30 && root.UseCount() == 1);
    }
    NOVA_CHECK(context, SharedChainNode::live == 0 && SharedChainNode::destroyCount == 3 &&
                            SharedChainNode::destroyOrder[2] == 30);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    // 4. std::launder storage reuse with const members in PagedPool and Shared<T>
    {
        PagedPool<ConstPayload> pool(allocator.Context());
        PagedPool<ConstPayload>::Ticket t1{};
        ConstPayload* p1 = pool.AcquireWith(t1, 101, 1);
        NOVA_CHECK(context, p1 != nullptr && p1->id == 101 && p1->mutableTag == 1);
        NOVA_CHECK(context, pool.Resolve(t1) == p1 && pool.Resolve(t1)->id == 101);
        NOVA_CHECK(context, pool.Release(t1));

        PagedPool<ConstPayload>::Ticket t2{};
        ConstPayload* p2 = pool.AcquireWith(t2, 202, 2);
        NOVA_CHECK(context, p2 != nullptr && t2.index == t1.index && t2.generation == 2);
        NOVA_CHECK(context, p2->id == 202 && p2->mutableTag == 2);
        const PagedPool<ConstPayload>& constPool = pool;
        const ConstPayload* resolved = constPool.Resolve(t2);
        NOVA_CHECK(context, resolved != nullptr && resolved->id == 202 && resolved->mutableTag == 2);
        NOVA_CHECK(context, pool.Release(t2));

        Shared<ConstPayload> sharedConst = MakeShared<ConstPayload>(allocator.Context(), 303, 3);
        NOVA_CHECK(context, sharedConst.IsValid() && sharedConst->id == 303 && sharedConst->mutableTag == 3);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunMemoryTests(TestContext& context) {
    RunCase(context, "MEM-01 allocator injection and cross-context rejection", AllocatorInjectionAndCrossContext);
    RunCase(context, "MEM-02 capacity and byte overflow checks", CapacityAndAlignmentChecks);
    RunCase(context, "MEM-03 linear arena 193B example", LinearArena193ByteExample);
    RunCase(context, "MEM-04 paged pool generational tickets", PagedPoolGenerationalTickets);
    RunCase(context, "MEM-04b paged pool cross-pool handle isolation", PagedPoolCrossPoolIsolation);
    RunCase(context, "MEM-05 slab classes and wrong-size free rejection", SlabSizeClassesAndWrongFree);
    RunCase(context, "MEM-06 unique/shared release and double-release detection", SharedFinalReaderAndDoubleRelease);
    RunCase(context, "MEM-06 unique move-only ownership", UniqueOwnership);
    RunCase(context, "MEM-06b self-nested assignment UAF and launder reuse", OwnershipSelfNestedAssignmentAndLaunder);
    RunCase(context, "MEM-07 frame and cross-frame lease tokens", LeaseFrameAndCrossFrame);
}

} // namespace nova::test
