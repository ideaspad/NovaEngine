#include "test_harness.hpp"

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
    NOVA_MCHECK(context, RejectsWithoutCommit(ledger, [&]() { return allocator.MarkDeferredFree(first, 64, 16); }));
    NOVA_MCHECK(context, allocator.ActiveBlocks() == 1 && allocator.ActiveRequestedBytes() == 64 &&
                             allocator.ActiveReservedBytes() == 64 && allocator.PendingFreeBlocks() == 0);
    NOVA_MCHECK(context, ledger.OnAllocate(root, 64, 64));
    NOVA_MCHECK(context, allocator.MarkDeferredFree(first, 64, 16));
    NOVA_MCHECK(context, ledger.OnFree(other, 64, 64, true));
    NOVA_MCHECK(context, ledger.OnPendingFreeReleased(root, 64));
    const bool rejected = RejectsWithoutCommit(ledger, [&]() { return allocator.CompleteDeferredFree(first, 64, 16); });
    NOVA_MCHECK(context, rejected);
    if (!rejected) {
        return; // An unexpected success could already have freed the block.
    }
    NOVA_MCHECK(context, allocator.PendingFreeBytes() == 64 && allocator.PendingFreeBlocks() == 1 &&
                             allocator.ActiveBlocks() == 0 && allocator.TotalDeallocations() == 0);
    NOVA_MCHECK(context, ledger.OnAllocate(root, 64, 64));
    NOVA_MCHECK(context, ledger.OnFree(root, 64, 64, true));
    NOVA_MCHECK(context, ledger.OnPendingFreeReleased(other, 64));
    void* second = allocator.Allocate(64, 16);
    NOVA_MCHECK(context, second != nullptr && allocator.ActiveReservedBytes() == 64 &&
                             allocator.PendingFreeBytes() == 64 && allocator.PeakReservedBytes() == 128);
    NOVA_MCHECK(context, ledger.Global().activeBytes == 64 && ledger.Global().reservedBytes == 128);
    NOVA_MCHECK(context, allocator.CompleteDeferredFree(first, 64, 16));
    NOVA_MCHECK(context, allocator.Deallocate(second, 64, 16));
    NOVA_MCHECK(context, allocator.IsClean() && allocator.PeakReservedBytes() == 128 &&
                             allocator.TotalDeallocations() == 2);
    NOVA_MCHECK(context, ledger.Global().reservedBytes == 0 && ledger.Stats(root).reservedBytes == 0);
}

} // namespace

void RunLedgerOrderSuite(TestContext& context) noexcept {
    RunCase(context, "C02-LEDGER-01 32 domains and retry after failure 17", FullTreeDiagnostics);
    RunCase(context, "C02-LEDGER-02 ancestor and global overflow with exact retries", AncestorOverflow);
    RunCase(context, "C02-LEDGER-03 root underflow and deferred block retries", DeferredLedgerRejection);
}

} // namespace nova::memtest
