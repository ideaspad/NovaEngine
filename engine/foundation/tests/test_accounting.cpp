#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "test_harness.hpp"
#include "../foundation.hpp"
#include "../accounting/memory_accounting.hpp"

namespace nova::test {

namespace {

void DomainAccountingParentRollup(TestContext& context) {
    MemoryAccounting accounting;
    const MemoryDomainId engine = accounting.CreateDomain("engine");
    const MemoryDomainId world = accounting.CreateDomain("world", engine);
    const MemoryDomainId gpu = accounting.CreateDomain("gpu", engine);
    NOVA_CHECK(context, engine == 0 && world == 1 && gpu == 2);
    NOVA_CHECK(context, accounting.DomainCount() == 3);
    NOVA_CHECK(context, strcmp(accounting.NameOf(world), "world") == 0);
    NOVA_CHECK(context, accounting.ParentOf(world) == engine);
    NOVA_CHECK(context, accounting.ParentOf(engine) == kInvalidMemoryDomain);
    NOVA_CHECK(context, accounting.CreateDomain("bad", 999) == kInvalidMemoryDomain);

    NOVA_CHECK(context, accounting.OnAllocate(engine, 10, 16));
    NOVA_CHECK(context, accounting.OnAllocate(world, 20, 32));
    NOVA_CHECK(context, accounting.OnAllocate(gpu, 40, 64));
    MemoryDomainStats engineStats = accounting.Stats(engine);
    NOVA_CHECK(context, engineStats.requestedBytes == 70);
    NOVA_CHECK(context, engineStats.reservedBytes == 112);
    NOVA_CHECK(context, engineStats.activeBytes == 112);
    NOVA_CHECK(context, engineStats.peakActiveBytes == 112);
    NOVA_CHECK(context, engineStats.allocationCount == 3);
    NOVA_CHECK(context, engineStats.totalRequestedBytes == 70);
    NOVA_CHECK(context, engineStats.activeBytes == 16 + 32 + 64);
    const MemoryDomainStats worldStats = accounting.Stats(world);
    NOVA_CHECK(context, worldStats.requestedBytes == 20 && worldStats.reservedBytes == 32 &&
                           worldStats.activeBytes == 32 && worldStats.peakActiveBytes == 32);
    const MemoryDomainStats gpuStats = accounting.Stats(gpu);
    NOVA_CHECK(context, gpuStats.activeBytes == 64 && gpuStats.peakActiveBytes == 64);
    MemoryGlobalStats global = accounting.Global();
    NOVA_CHECK(context, global.requestedBytes == 70 && global.reservedBytes == 112 &&
                           global.activeBytes == 112 && global.peakActiveBytes == 112);

    NOVA_CHECK(context, accounting.OnFree(world, 20, 32, false));
    engineStats = accounting.Stats(engine);
    NOVA_CHECK(context, engineStats.activeBytes == 80 && engineStats.reservedBytes == 80 &&
                           engineStats.requestedBytes == 50 && engineStats.peakActiveBytes == 112);
    const MemoryDomainStats worldAfter = accounting.Stats(world);
    NOVA_CHECK(context, worldAfter.activeBytes == 0 && worldAfter.reservedBytes == 0 &&
                           worldAfter.requestedBytes == 0 && worldAfter.peakActiveBytes == 32 &&
                           worldAfter.releaseCount == 1);

    NOVA_CHECK(context, !accounting.OnAllocate(999, 1, 1));
    NOVA_CHECK(context, !accounting.OnFree(999, 1, 1, false));
    NOVA_CHECK(context, !accounting.OnPendingFreeReleased(999, 1));
    NOVA_CHECK(context, accounting.Stats(999).activeBytes == 0 && accounting.Stats(999).peakActiveBytes == 0);
    NOVA_CHECK(context, accounting.ParentOf(999) == kInvalidMemoryDomain);
    NOVA_CHECK(context, strcmp(accounting.NameOf(999), "") == 0);

    NOVA_CHECK(context, accounting.OnAllocate(engine, 100, 100));
    engineStats = accounting.Stats(engine);
    NOVA_CHECK(context, engineStats.activeBytes == 180 && engineStats.requestedBytes == 150);
    NOVA_CHECK(context, accounting.OnFree(engine, 10, 16, false));
    NOVA_CHECK(context, accounting.OnFree(gpu, 40, 64, false));
    NOVA_CHECK(context, accounting.OnFree(engine, 100, 100, false));
    engineStats = accounting.Stats(engine);
    NOVA_CHECK(context, engineStats.activeBytes == 0 && engineStats.reservedBytes == 0 &&
                           engineStats.requestedBytes == 0 && engineStats.peakActiveBytes == 180);
    global = accounting.Global();
    NOVA_CHECK(context, global.activeBytes == 0 && global.reservedBytes == 0 &&
                           global.requestedBytes == 0 && global.peakActiveBytes == 180);

    MemoryAccounting limited;
    bool allValid = true;
    for (size_t i = 0; i < MemoryAccounting::kMaxDomains; ++i) {
        if (limited.CreateDomain("domain") == kInvalidMemoryDomain) {
            allValid = false;
        }
    }
    NOVA_CHECK(context, allValid);
    NOVA_CHECK(context, limited.CreateDomain("overflow") == kInvalidMemoryDomain);
    constexpr MemoryDomainId limit = static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains);
    NOVA_CHECK(context, limited.OnAllocate(limit - 1u, 8u, 8u));
    NOVA_CHECK(context, !limited.OnAllocate(limit, 1u, 1u));
    NOVA_CHECK(context, !limited.OnFree(kInvalidMemoryDomain, 8u, 8u, false));
    NOVA_CHECK(context, limited.ParentOf(limit) == kInvalidMemoryDomain);
    NOVA_CHECK(context, limited.Stats(kInvalidMemoryDomain).activeBytes == 0u);
    NOVA_CHECK(context, limited.Global().activeBytes == 8u);
    NOVA_CHECK(context, limited.OnFree(limit - 1u, 8u, 8u, false));
}

void SameInstantGlobalPeakAndDeferredReload(TestContext& context) {
    MemoryAccounting accounting;
    const MemoryDomainId domainA = accounting.CreateDomain("A");
    const MemoryDomainId domainB = accounting.CreateDomain("B");
    NOVA_CHECK(context, accounting.OnAllocate(domainA, 100, 100));
    NOVA_CHECK(context, accounting.OnFree(domainA, 100, 100, false));
    NOVA_CHECK(context, accounting.OnAllocate(domainB, 100, 100));
    NOVA_CHECK(context, accounting.OnFree(domainB, 100, 100, false));
    NOVA_CHECK(context, accounting.Stats(domainA).peakActiveBytes == 100);
    NOVA_CHECK(context, accounting.Stats(domainB).peakActiveBytes == 100);
    NOVA_CHECK(context, accounting.Global().peakActiveBytes == 100);
    NOVA_CHECK(context, accounting.Global().activeBytes == 0);
    NOVA_CHECK(context, accounting.OnAllocate(domainA, 40, 40));
    NOVA_CHECK(context, accounting.OnAllocate(domainB, 60, 60));
    NOVA_CHECK(context, accounting.Global().activeBytes == 100 && accounting.Global().peakActiveBytes == 100);
    NOVA_CHECK(context, accounting.OnAllocate(domainB, 50, 50));
    NOVA_CHECK(context, accounting.Global().activeBytes == 150 && accounting.Global().peakActiveBytes == 150);
    NOVA_CHECK(context, accounting.Stats(domainA).peakActiveBytes == 100);
    NOVA_CHECK(context, accounting.Stats(domainB).peakActiveBytes == 110);

    const MemoryDomainId asset = accounting.CreateDomain("asset");
    const MemoryDomainId gpuUnknown = accounting.CreateDomain("gpu_unknown");
    NOVA_CHECK(context, accounting.OnAllocate(asset, 1000, 1024));
    NOVA_CHECK(context, accounting.Stats(asset).activeBytes == 1024);
    NOVA_CHECK(context, accounting.Stats(asset).requestedBytes == 1000);
    NOVA_CHECK(context, accounting.OnAllocate(asset, 1000, 1024));
    NOVA_CHECK(context, accounting.Stats(asset).activeBytes == 2048);
    NOVA_CHECK(context, accounting.Stats(asset).peakActiveBytes == 2048);
    NOVA_CHECK(context, accounting.Stats(asset).pendingFreeBytes == 0);
    NOVA_CHECK(context, accounting.Global().activeBytes == 2198 && accounting.Global().peakActiveBytes == 2198);
    NOVA_CHECK(context, accounting.OnFree(asset, 1000, 1024, true));
    NOVA_CHECK(context, accounting.Stats(asset).activeBytes == 1024);
    NOVA_CHECK(context, accounting.Stats(asset).pendingFreeBytes == 1024);
    NOVA_CHECK(context, accounting.Stats(asset).reservedBytes == 2048);
    NOVA_CHECK(context, accounting.Stats(asset).requestedBytes == 1000);
    NOVA_CHECK(context, accounting.Stats(asset).reservedBytes ==
                           accounting.Stats(asset).activeBytes + accounting.Stats(asset).pendingFreeBytes);
    NOVA_CHECK(context, accounting.OnPendingFreeReleased(asset, 1024));
    NOVA_CHECK(context, accounting.Stats(asset).activeBytes == 1024);
    NOVA_CHECK(context, accounting.Stats(asset).pendingFreeBytes == 0);
    NOVA_CHECK(context, accounting.Stats(asset).reservedBytes == 1024);
    uint64_t replayActive = 0;
    uint64_t replayPeak = 0;
    replayActive += 1024;
    replayPeak = replayActive > replayPeak ? replayActive : replayPeak;
    replayActive += 1024;
    replayPeak = replayActive > replayPeak ? replayActive : replayPeak;
    replayActive -= 1024;
    NOVA_CHECK(context, replayPeak == 2048);
    NOVA_CHECK(context, replayPeak == accounting.Stats(asset).peakActiveBytes);
    NOVA_CHECK(context, accounting.OnAllocate(gpuUnknown, 4096, 4096));
    NOVA_CHECK(context, accounting.Stats(gpuUnknown).activeBytes == 4096);
    NOVA_CHECK(context, accounting.Stats(asset).activeBytes == 1024);
    NOVA_CHECK(context, accounting.Stats(asset).reservedBytes == 1024);
    NOVA_CHECK(context, accounting.Global().activeBytes == 5270);
    NOVA_CHECK(context, accounting.Global().peakActiveBytes == 5270);
}

void AccountingOverflowUnderflowNoMutation(TestContext& context) {
    MemoryAccounting accounting;
    const MemoryDomainId domain = accounting.CreateDomain("d");
    NOVA_CHECK(context, accounting.OnAllocate(domain, 100, 128));
    const MemoryDomainStats before = accounting.Stats(domain);
    const MemoryGlobalStats beforeGlobal = accounting.Global();
    NOVA_CHECK(context, !accounting.OnAllocate(domain, UINT64_MAX, 1));
    NOVA_CHECK(context, accounting.Stats(domain).requestedBytes == before.requestedBytes);
    NOVA_CHECK(context, accounting.Stats(domain).activeBytes == before.activeBytes);
    NOVA_CHECK(context, accounting.Stats(domain).reservedBytes == before.reservedBytes);
    NOVA_CHECK(context, accounting.Stats(domain).peakActiveBytes == before.peakActiveBytes);
    NOVA_CHECK(context, accounting.Stats(domain).allocationCount == before.allocationCount);
    NOVA_CHECK(context, !accounting.OnAllocate(domain, 0, UINT64_MAX));
    NOVA_CHECK(context, accounting.Stats(domain).reservedBytes == before.reservedBytes);
    NOVA_CHECK(context, accounting.Stats(domain).activeBytes == before.activeBytes);
    NOVA_CHECK(context, !accounting.OnFree(domain, 101, 0, false));
    NOVA_CHECK(context, !accounting.OnFree(domain, 0, 129, false));
    NOVA_CHECK(context, !accounting.OnPendingFreeReleased(domain, 1));
    NOVA_CHECK(context, accounting.Stats(domain).requestedBytes == before.requestedBytes);
    NOVA_CHECK(context, accounting.Stats(domain).reservedBytes == before.reservedBytes);
    NOVA_CHECK(context, accounting.Stats(domain).activeBytes == before.activeBytes);
    NOVA_CHECK(context, accounting.Stats(domain).pendingFreeBytes == 0);
    NOVA_CHECK(context, accounting.Global().activeBytes == beforeGlobal.activeBytes);
    NOVA_CHECK(context, accounting.Global().reservedBytes == beforeGlobal.reservedBytes);
    NOVA_CHECK(context, accounting.OnFree(domain, 100, 128, true));
    const MemoryDomainStats afterDeferred = accounting.Stats(domain);
    NOVA_CHECK(context, afterDeferred.activeBytes == 0 && afterDeferred.pendingFreeBytes == 128);
    NOVA_CHECK(context, afterDeferred.reservedBytes == 128 && afterDeferred.requestedBytes == 0);
    NOVA_CHECK(context, !accounting.OnPendingFreeReleased(domain, 129));
    NOVA_CHECK(context, accounting.Stats(domain).pendingFreeBytes == 128);
    NOVA_CHECK(context, accounting.Stats(domain).reservedBytes == 128);
    NOVA_CHECK(context, accounting.OnPendingFreeReleased(domain, 128));
    NOVA_CHECK(context, accounting.Stats(domain).pendingFreeBytes == 0);
    NOVA_CHECK(context, accounting.Stats(domain).reservedBytes == 0);
}

void FailureDiagnosticsPreallocated(TestContext& context) {
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("root");
    const MemoryDomainId child = accounting.CreateDomain("child", root);
    NOVA_CHECK(context, accounting.OnAllocateFailed(child, 4096, 64, ErrorCode::OutOfMemory));
    NOVA_CHECK(context, accounting.Stats(child).failureCount == 1);
    NOVA_CHECK(context, accounting.Stats(root).failureCount == 1);
    NOVA_CHECK(context, accounting.Global().failureCount == 1);
    NOVA_CHECK(context, accounting.FailureRecordCount() == 1);
    NOVA_CHECK(context, accounting.DroppedFailureRecordCount() == 0);
    const MemoryFailureRecord& first = accounting.FailureRecords()[0];
    NOVA_CHECK(context, first.domain == child && first.requestedBytes == 4096 && first.alignment == 64);
    NOVA_CHECK(context, first.error == ErrorCode::OutOfMemory && first.sequence == 1);
    NOVA_CHECK(context, first.kind == static_cast<uint8_t>(MemoryFailureKind::Allocation));
    NOVA_CHECK(context, accounting.FailureSequence() == 1);
    for (uint64_t i = 2; i <= MemoryAccounting::kMaxFailureRecords + 5; ++i) {
        const bool recorded = accounting.OnFailure(child, 100 + i, 8, ErrorCode::SizeOverflow,
                                                  MemoryFailureKind::Reservation);
        NOVA_CHECK(context, recorded);
    }
    NOVA_CHECK(context, accounting.FailureRecordCount() == MemoryAccounting::kMaxFailureRecords);
    NOVA_CHECK(context, accounting.DroppedFailureRecordCount() == 5);
    NOVA_CHECK(context, accounting.FailureSequence() == MemoryAccounting::kMaxFailureRecords + 5);
    NOVA_CHECK(context, accounting.Stats(child).failureCount == MemoryAccounting::kMaxFailureRecords + 5);
    const MemoryFailureRecord& stillFirst = accounting.FailureRecords()[0];
    NOVA_CHECK(context, stillFirst.domain == child && stillFirst.requestedBytes == 4096 &&
                           stillFirst.alignment == 64 && stillFirst.error == ErrorCode::OutOfMemory &&
                           stillFirst.sequence == 1);
    const MemoryFailureRecord& last = accounting.FailureRecords()[MemoryAccounting::kMaxFailureRecords - 1];
    NOVA_CHECK(context, last.requestedBytes == 100 + MemoryAccounting::kMaxFailureRecords);
    NOVA_CHECK(context, last.error == ErrorCode::SizeOverflow);
    NOVA_CHECK(context, last.kind == static_cast<uint8_t>(MemoryFailureKind::Reservation));
    NOVA_CHECK(context, !accounting.OnFailure(999, 1, 1));
    NOVA_CHECK(context, accounting.FailureRecordCount() == MemoryAccounting::kMaxFailureRecords);
    NOVA_CHECK(context, accounting.Stats(root).activeBytes == 0 && accounting.Stats(child).requestedBytes == 0);
    NOVA_CHECK(context, accounting.OnAllocate(child, 64, 64));
    NOVA_CHECK(context, accounting.Stats(child).activeBytes == 64);
    NOVA_CHECK(context, accounting.Stats(root).activeBytes == 64);
}

void AccountingLockQuiescentCopyAndSession(TestContext& context) {
    MemoryAccounting original;
    const MemoryDomainId root = original.CreateDomain("root");
    const MemoryDomainId child = original.CreateDomain("child", root);
    NOVA_CHECK(context, original.OnAllocate(child, 128, 128));
    NOVA_CHECK(context, original.OnAllocateFailed(child, 512, 32, ErrorCode::OutOfMemory));

    // Quiescent copy construction & copy assignment must leave the new ledger's
    // atomic Guard lock unlocked and independently usable.
    MemoryAccounting copied(original);
    NOVA_CHECK(context, copied.DomainCount() == 2);
    NOVA_CHECK(context, copied.Stats(child).activeBytes == 128 && copied.Stats(root).activeBytes == 128);
    NOVA_CHECK(context, copied.FailureRecordCount() == 1);
    NOVA_CHECK(context, copied.OnAllocate(child, 64, 64));
    NOVA_CHECK(context, copied.Stats(child).activeBytes == 192 && original.Stats(child).activeBytes == 128);
    NOVA_CHECK(context, copied.OnFree(child, 192, 192, false));
    NOVA_CHECK(context, copied.Global().activeBytes == 0 && copied.Global().peakActiveBytes == 192);

    MemoryAccounting assigned;
    assigned = original;
    NOVA_CHECK(context, assigned.Stats(child).activeBytes == 128);
    NOVA_CHECK(context, assigned.OnFree(child, 128, 128, false));
    NOVA_CHECK(context, assigned.Global().activeBytes == 0);

    // TrackedMemorySession is exposed via foundation.hpp umbrella header.
    HeapAllocator heap;
    MemoryAccounting sessionLedger;
    const MemoryDomainId sRoot = sessionLedger.CreateDomain("s_root");
    const MemoryDomainId sLeaf = sessionLedger.CreateDomain("s_leaf", sRoot);
    TrackedMemorySession session(sessionLedger, heap.Context());
    void* block = session.Allocate(sLeaf, 48, 16, 100);
    NOVA_CHECK(context, block != nullptr);
    TrackedMemorySnapshot snap{};
    session.CopySnapshot(snap);
    NOVA_CHECK(context, snap.global.activeBytes == 48 && snap.domains[sRoot].activeBytes == 48 &&
                            snap.trust.GlobalTrusted() && snap.DomainTrusted(sLeaf));
    TrackedMemorySnapshot oversizedSnap{};
    oversizedSnap.domainCount = MemoryAccounting::kMaxDomains + 8;
    NOVA_CHECK(context, !oversizedSnap.DomainTrusted(static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains)));
    NOVA_CHECK(context, session.Release(sLeaf, block, 48, 16, 200) == TrackedRelease::Released);
    NOVA_CHECK(context, sessionLedger.Global().activeBytes == 0 && heap.ActiveCount() == 0);
}

} // namespace

void RunAccountingTests(TestContext& context) {
    RunCase(context, "STAT-01 per-domain accounting and parent rollup", DomainAccountingParentRollup);
    RunCase(context, "STAT-02 same-instant global peak and deferred reload", SameInstantGlobalPeakAndDeferredReload);
    RunCase(context, "STAT-02 overflow/underflow rejection leaves state intact", AccountingOverflowUnderflowNoMutation);
    RunCase(context, "STAT-03 preallocated failure diagnostics", FailureDiagnosticsPreallocated);
    RunCase(context, "STAT-04 atomic backoff lock quiescent copy and tracked session", AccountingLockQuiescentCopyAndSession);
}

} // namespace nova::test
