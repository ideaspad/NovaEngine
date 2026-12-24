#include "test_harness.hpp"

#include "memory/ownership.hpp"

namespace nova::memtest {
namespace {

// Compare the complete numeric state, including peaks and event counts, without
// relying on object padding or on the implementation's snapshot machinery.
template <typename T>
bool SameBalances(const T& a, const T& b) noexcept {
    return a.requestedBytes == b.requestedBytes && a.reservedBytes == b.reservedBytes &&
           a.activeBytes == b.activeBytes && a.peakActiveBytes == b.peakActiveBytes &&
           a.pendingFreeBytes == b.pendingFreeBytes && a.failureCount == b.failureCount;
}

template <typename Operation>
bool RejectsWithoutCommit(const MemoryAccounting& ledger, Operation operation) noexcept {
    const MemoryGlobalStats global = ledger.Global();
    MemoryDomainStats before[MemoryAccounting::kMaxDomains]{};
    const size_t count = ledger.DomainCount();
    for (MemoryDomainId id = 0; id < count; ++id) {
        before[id] = ledger.Stats(id);
    }
    if (operation() || count != ledger.DomainCount() || !SameBalances(global, ledger.Global())) {
        return false;
    }
    for (MemoryDomainId id = 0; id < count; ++id) {
        const MemoryDomainStats after = ledger.Stats(id);
        if (!SameBalances(before[id], after) || before[id].allocationCount != after.allocationCount ||
            before[id].releaseCount != after.releaseCount ||
            before[id].totalRequestedBytes != after.totalRequestedBytes) {
            return false;
        }
    }
    return true;
}

void FullTreeDiagnostics(TestContext& context) noexcept {
    static_assert(MemoryAccounting::kMaxDomains == 32 && MemoryAccounting::kMaxFailureRecords == 16);
    MemoryAccounting ledger;
    NOVA_MCHECK(context, ledger.CreateDomain("orphan", 0) == kInvalidMemoryDomain);
    MemoryDomainId leaf = kInvalidMemoryDomain;
    for (MemoryDomainId id = 0; id < 32; ++id) {
        leaf = ledger.CreateDomain("chain", leaf);
        NOVA_MCHECK(context, leaf == id);
    }
    NOVA_MCHECK(context, ledger.CreateDomain("excess", leaf) == kInvalidMemoryDomain);
    NOVA_MCHECK(context, ledger.DomainCount() == 32);

    FailingAllocator allocator(ledger, leaf);
    allocator.FailAll();
    for (size_t size = 1; size <= 16; ++size) {
        NOVA_MCHECK(context, allocator.Allocate(size, 16) == nullptr);
    }
    NOVA_MCHECK(context, ledger.FailureRecordCount() == 16 && ledger.DroppedFailureRecordCount() == 0);
    NOVA_MCHECK(context, allocator.Allocate(17, 32) == nullptr);
    NOVA_MCHECK(context, allocator.Attempts() == 17 && ledger.FailureSequence() == 17);
    NOVA_MCHECK(context, ledger.FailureRecordCount() == 16 && ledger.DroppedFailureRecordCount() == 1);
    for (size_t i = 0; i < 16; ++i) {
        const MemoryFailureRecord& record = ledger.FailureRecords()[i];
        NOVA_MCHECK(context, record.sequence == i + 1 && record.requestedBytes == i + 1 &&
                                 record.alignment == 16 && record.domain == leaf &&
                                 record.error == ErrorCode::OutOfMemory);
    }

    allocator.AllowAll();
    void* ptr = allocator.Allocate(17, 32);
    NOVA_MCHECK(context, ptr != nullptr && allocator.Attempts() == 18);
    NOVA_MCHECK(context, ledger.Global().failureCount == 17 && ledger.Global().reservedBytes == 32);
    NOVA_MCHECK(context, allocator.Deallocate(ptr, 17, 32) && allocator.IsClean());
    for (MemoryDomainId id = 0; id < 32; ++id) {
        const MemoryDomainStats stats = ledger.Stats(id);
        NOVA_MCHECK(context, stats.failureCount == 17 && stats.totalRequestedBytes == 17 &&
                                 stats.allocationCount == 1 && stats.releaseCount == 1 &&
                                 stats.peakActiveBytes == 32 && stats.reservedBytes == 0);
    }
    NOVA_MCHECK(context, ledger.Global().reservedBytes == 0 && ledger.DroppedFailureRecordCount() == 1);

    // R7 out-of-range domain ID rejection without ledger mutation
    const MemoryDomainId badIds[] = {
            static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains),
            static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains + 7u),
            UINT32_C(0x80000000),
            kInvalidMemoryDomain,
    };
    for (size_t i = 0; i < sizeof(badIds) / sizeof(badIds[0]); ++i) {
        const MemoryDomainId bad = badIds[i];
        NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return ledger.OnAllocate(bad, 16u, 16u); }));
        NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return ledger.OnFree(bad, 0u, 0u, false); }));
        NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return ledger.OnPendingFreeReleased(bad, 0u); }));
        NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return ledger.OnFailure(bad, 16u, 16u); }));
        NOVA_MCHECK(context, ledger.ParentOf(bad) == kInvalidMemoryDomain && strcmp(ledger.NameOf(bad), "") == 0);
    }

    // R7 locked copy-construction and dual-lock copy-assignment on a full 32-domain ledger with 16 records + 1 drop
    {
        HeapAllocator copyHeap;
        auto cloned = MakeUnique<MemoryAccounting>(copyHeap.Context(), ledger);
        auto assigned = MakeUnique<MemoryAccounting>(copyHeap.Context());
        NOVA_MCHECK(context, cloned && assigned);
        if (cloned && assigned) {
            *assigned = *cloned;
            NOVA_MCHECK(context, cloned->DomainCount() == 32u && assigned->DomainCount() == 32u);
            NOVA_MCHECK(context, cloned->FailureRecordCount() == 16u && assigned->FailureRecordCount() == 16u);
            NOVA_MCHECK(context, cloned->DroppedFailureRecordCount() == 1u &&
                                     assigned->DroppedFailureRecordCount() == 1u);
            NOVA_MCHECK(context, cloned->FailureSequence() == 17u && assigned->FailureSequence() == 17u);
            bool allDomainsCopied = true;
            for (MemoryDomainId id = 0; id < 32u; ++id) {
                if (!SameBalances(ledger.Stats(id), cloned->Stats(id)) ||
                    !SameBalances(ledger.Stats(id), assigned->Stats(id)) ||
                    cloned->ParentOf(id) != ledger.ParentOf(id) ||
                    strcmp(assigned->NameOf(id), ledger.NameOf(id)) != 0) {
                    allDomainsCopied = false;
                }
            }
            NOVA_MCHECK(context, allDomainsCopied);
            bool allRecordsCopied = true;
            for (size_t i = 0; i < 16u; ++i) {
                const MemoryFailureRecord& orig = ledger.FailureRecords()[i];
                const MemoryFailureRecord& cpy = assigned->FailureRecords()[i];
                if (orig.sequence != cpy.sequence || orig.requestedBytes != cpy.requestedBytes ||
                    orig.alignment != cpy.alignment || orig.domain != cpy.domain || orig.error != cpy.error) {
                    allRecordsCopied = false;
                }
            }
            NOVA_MCHECK(context, allRecordsCopied);
            // Reverse direction assignment exercises opposite pointer-order lock acquisition.
            NOVA_MCHECK(context, assigned->OnAllocate(leaf, 64u, 64u));
            *cloned = *assigned;
            NOVA_MCHECK(context, cloned->Global().activeBytes == 64u && ledger.Global().activeBytes == 0u);
            NOVA_MCHECK(context, cloned->OnFree(leaf, 64u, 64u, false) && assigned->OnFree(leaf, 64u, 64u, false));
            cloned.Reset();
            assigned.Reset();
        }
        NOVA_MCHECK(context, copyHeap.ActiveCount() == 0u);
    }
    context.MixDigest(UINT64_C(0xC021001));
}

void AncestorOverflow(TestContext& context) noexcept {
    MemoryAccounting ledger;
    const MemoryDomainId root = ledger.CreateDomain("root");
    const MemoryDomainId branch = ledger.CreateDomain("branch", root);
    const MemoryDomainId leaf = ledger.CreateDomain("leaf", branch);
    const MemoryDomainId sibling = ledger.CreateDomain("sibling", root);
    const MemoryDomainId other = ledger.CreateDomain("other");
    constexpr uint64_t history = UINT64_MAX - 64;
    NOVA_MCHECK(context, ledger.OnAllocate(sibling, history, history));
    NOVA_MCHECK(context, ledger.OnFree(sibling, history, history));
    NOVA_MCHECK(context, ledger.Global().requestedBytes == 0 && ledger.Stats(root).totalRequestedBytes == history);

    // Only the final ancestor rejects the request. The smaller retry fits exactly.
    NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return ledger.OnAllocate(leaf, 65, 65); }));
    NOVA_MCHECK(context, ledger.OnAllocate(leaf, 64, 64));
    NOVA_MCHECK(context, ledger.Stats(root).totalRequestedBytes == UINT64_MAX);
    NOVA_MCHECK(context, ledger.Stats(branch).totalRequestedBytes == 64 && ledger.Global().activeBytes == 64);
    NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() {
        return ledger.OnAllocate(other, history + 1, history + 1);
    }));
    NOVA_MCHECK(context, ledger.OnAllocate(other, history, history));
    NOVA_MCHECK(context, ledger.Global().activeBytes == UINT64_MAX);
    NOVA_MCHECK(context, ledger.OnFree(other, history, history));
    NOVA_MCHECK(context, ledger.OnFree(leaf, 64, 64));
    NOVA_MCHECK(context, ledger.Global().reservedBytes == 0 && ledger.Global().peakActiveBytes == UINT64_MAX);

    // R7 zero-byte underflow rejection (fresh domain, matched 0-byte pair + double-free rejection,
    // deferred 0-byte pair, split non-zero frees, and ancestor/leaf releaseCount >= allocationCount guard).
    {
        MemoryAccounting zeroLedger;
        const MemoryDomainId zRoot = zeroLedger.CreateDomain("z_root");
        const MemoryDomainId zBranch = zeroLedger.CreateDomain("z_branch", zRoot);
        const MemoryDomainId zLeaf = zeroLedger.CreateDomain("z_leaf", zBranch);
        const MemoryDomainId zSibling = zeroLedger.CreateDomain("z_sibling", zRoot);

        // Fresh domain: immediate and deferred 0-byte frees rejected without mutating releaseCount.
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, false); }));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, true); }));
        NOVA_MCHECK(context, zeroLedger.Stats(zLeaf).releaseCount == 0u && zeroLedger.Stats(zRoot).releaseCount == 0u);

        // Matched 0-byte immediate pair succeeds once; second 0-byte free rejected.
        NOVA_MCHECK(context, zeroLedger.OnAllocate(zLeaf, 0u, 0u));
        NOVA_MCHECK(context, zeroLedger.OnFree(zLeaf, 0u, 0u, false));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, false); }));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, true); }));
        NOVA_MCHECK(context, zeroLedger.Stats(zLeaf).allocationCount == 1u && zeroLedger.Stats(zLeaf).releaseCount == 1u);

        // Matched 0-byte deferred pair + completion succeeds once; subsequent 0-byte free rejected.
        NOVA_MCHECK(context, zeroLedger.OnAllocate(zLeaf, 0u, 0u));
        NOVA_MCHECK(context, zeroLedger.OnFree(zLeaf, 0u, 0u, true));
        NOVA_MCHECK(context, zeroLedger.OnPendingFreeReleased(zLeaf, 0u));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, true); }));
        NOVA_MCHECK(context, zeroLedger.Stats(zLeaf).allocationCount == 2u && zeroLedger.Stats(zLeaf).releaseCount == 2u);

        // Sibling 0-byte balance on zRoot must NOT let zLeaf pass a 0-byte free when zLeaf has none.
        NOVA_MCHECK(context, zeroLedger.OnAllocate(zSibling, 0u, 0u));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, false); }));
        NOVA_MCHECK(context, zeroLedger.OnFree(zSibling, 0u, 0u, false));

        // Ancestor zRoot at releaseCount >= allocationCount must reject zSibling 0-byte free even if zSibling has alloc>rel.
        NOVA_MCHECK(context, zeroLedger.OnAllocate(zSibling, 0u, 0u));
        NOVA_MCHECK(context, zeroLedger.OnFree(zRoot, 0u, 0u, false));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zSibling, 0u, 0u, false); }));
        NOVA_MCHECK(context, zeroLedger.OnAllocate(zRoot, 0u, 0u));
        NOVA_MCHECK(context, zeroLedger.OnFree(zSibling, 0u, 0u, false));

        // Split non-zero byte frees remain allowed (1 alloc of 64B -> free 1B + free 63B),
        // after which releaseCount > allocationCount STILL rejects 0-byte frees and 1-byte underflows.
        NOVA_MCHECK(context, zeroLedger.OnAllocate(zLeaf, 64u, 64u));
        NOVA_MCHECK(context, zeroLedger.OnFree(zLeaf, 1u, 1u, false));
        NOVA_MCHECK(context, zeroLedger.OnFree(zLeaf, 63u, 63u, false));
        NOVA_MCHECK(context, zeroLedger.Stats(zLeaf).allocationCount == 3u && zeroLedger.Stats(zLeaf).releaseCount == 4u);
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 0u, 0u, false); }));
        NOVA_MCHECK(context, RejectsWithoutCommit(zeroLedger, [&]() { return zeroLedger.OnFree(zLeaf, 1u, 1u, false); }));
        NOVA_MCHECK(context, zeroLedger.Global().activeBytes == 0u && zeroLedger.Global().reservedBytes == 0u);
    }
    context.MixDigest(UINT64_C(0xC021002));
}

void DeferredLedgerRejection(TestContext& context) noexcept {
    MemoryAccounting ledger;
    const MemoryDomainId root = ledger.CreateDomain("root");
    const MemoryDomainId branch = ledger.CreateDomain("branch", root);
    const MemoryDomainId leaf = ledger.CreateDomain("leaf", branch);
    const MemoryDomainId other = ledger.CreateDomain("other");
    DomainBoundAllocator allocator(ledger, leaf);
    void* first = allocator.Allocate(64, 16);
    NOVA_MCHECK(context, first != nullptr);

    // Inject a missing root balance through the raw counter API. A separate
    // tree keeps the global balance sufficient, so only the last preflight fails.
    NOVA_MCHECK(context, ledger.OnAllocate(other, 64, 64));
    NOVA_MCHECK(context, ledger.OnFree(root, 64, 64));
    NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return ledger.OnFree(leaf, 64, 64); }));
    const uint64_t invalidBeforeMark = allocator.InvalidFreeCount();
    NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return allocator.MarkDeferredFree(first, 64, 16); }));
    NOVA_MCHECK(context, allocator.InvalidFreeCount() == invalidBeforeMark + 1u &&
                             allocator.CrossDomainFreeCount() == 0u);
    NOVA_MCHECK(context, allocator.ActiveBlocks() == 1 && allocator.ActiveRequestedBytes() == 64 &&
                             allocator.ActiveReservedBytes() == 64 && allocator.PendingFreeBlocks() == 0);
    NOVA_MCHECK(context, ledger.OnAllocate(root, 64, 64));
    NOVA_MCHECK(context, allocator.MarkDeferredFree(first, 64, 16));
    NOVA_MCHECK(context, ledger.OnFree(other, 64, 64, true));
    NOVA_MCHECK(context, ledger.OnPendingFreeReleased(root, 64));
    const uint64_t invalidBeforeComplete = allocator.InvalidFreeCount();
    const bool rejected = RejectsWithoutCommit(ledger, [&]() { return allocator.CompleteDeferredFree(first, 64, 16); });
    NOVA_MCHECK(context, rejected);
    if (!rejected) {
        return; // An unexpected success could already have freed the block.
    }
    NOVA_MCHECK(context, allocator.InvalidFreeCount() == invalidBeforeComplete + 1u &&
                             allocator.CrossDomainFreeCount() == 0u);
    NOVA_MCHECK(context, allocator.PendingFreeBytes() == 64 && allocator.PendingFreeBlocks() == 1 &&
                             allocator.ActiveBlocks() == 0 && allocator.TotalDeallocations() == 0);
    NOVA_MCHECK(context, ledger.OnAllocate(root, 64, 64));
    NOVA_MCHECK(context, ledger.OnFree(root, 64, 64, true));
    NOVA_MCHECK(context, ledger.OnPendingFreeReleased(other, 64));
    void* second = allocator.Allocate(64, 16);
    NOVA_MCHECK(context, second != nullptr && allocator.ActiveReservedBytes() == 64 &&
                             allocator.PendingFreeBytes() == 64 && allocator.PeakReservedBytes() == 128);
    NOVA_MCHECK(context, ledger.Global().activeBytes == 64 && ledger.Global().reservedBytes == 128);

    // Snapshot ledger via locked copy while deferred & active blocks coexist; independent drain on copy
    {
        HeapAllocator snapHeap;
        auto snapCopy = MakeUnique<MemoryAccounting>(snapHeap.Context(), ledger);
        NOVA_MCHECK(context, static_cast<bool>(snapCopy));
        if (snapCopy) {
            NOVA_MCHECK(context, snapCopy->Global().activeBytes == 64u &&
                                     snapCopy->Global().pendingFreeBytes == 64u &&
                                     snapCopy->Global().reservedBytes == 128u);
            NOVA_MCHECK(context, snapCopy->OnPendingFreeReleased(leaf, 64u) &&
                                     snapCopy->OnFree(leaf, 64u, 64u, false));
            NOVA_MCHECK(context, snapCopy->Global().reservedBytes == 0u &&
                                     ledger.Global().reservedBytes == 128u);
            snapCopy.Reset();
        }
        NOVA_MCHECK(context, snapHeap.ActiveCount() == 0u);
    }

    NOVA_MCHECK(context, allocator.CompleteDeferredFree(first, 64, 16));
    NOVA_MCHECK(context, allocator.Deallocate(second, 64, 16));
    NOVA_MCHECK(context, allocator.IsClean() && allocator.PeakReservedBytes() == 128 &&
                             allocator.TotalDeallocations() == 2);
    NOVA_MCHECK(context, ledger.Global().reservedBytes == 0 && ledger.Stats(root).reservedBytes == 0);
    context.MixDigest(UINT64_C(0xC021003));
}

} // namespace

void RunLedgerOrderSuite(TestContext& context) noexcept {
    RunCase(context, "C02-LEDGER-01 32 domains and retry after failure 17", FullTreeDiagnostics);
    RunCase(context, "C02-LEDGER-02 ancestor and global overflow with exact retries", AncestorOverflow);
    RunCase(context, "C02-LEDGER-03 root underflow and deferred block retries", DeferredLedgerRejection);
}

} // namespace nova::memtest
