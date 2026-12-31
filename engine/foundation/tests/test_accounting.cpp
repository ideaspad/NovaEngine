#include <atomic>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
#include <thread>
#endif

#include "test_harness.hpp"
#include "../foundation.hpp"
#include "../accounting/host_memory_trim.hpp"
#include "../accounting/host_owned_allocator.hpp"
#include "../accounting/memory_accounting.hpp"
#include "../accounting/memory_residency.hpp"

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

void SizeClassHistogramBoundariesAndPeakPersistence(TestContext& context) {
    AllocationSizeHistogram hist;
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo64B), "<=64B") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo256B), "<=256B") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo1KB), "<=1KB") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo4KB), "<=4KB") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo16KB), "<=16KB") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo64KB), "<=64KB") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::UpTo256KB), "<=256KB") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(AllocationSizeBucket::Over256KB), ">256KB") == 0);
    NOVA_CHECK(context, strcmp(AllocationSizeHistogram::BucketLabel(99u), "") == 0);

    // One representative allocation at each exact upper boundary and lower boundary.
    const uint64_t samples[] = {
        0u, 64u,               // <=64B (bucket 0)
        65u, 256u,             // <=256B (bucket 1)
        257u, 1024u,           // <=1KB (bucket 2)
        1025u, 4096u,          // <=4KB (bucket 3)
        4097u, 16384u,         // <=16KB (bucket 4)
        16385u, 65536u,        // <=64KB (bucket 5)
        65537u, 262144u,       // <=256KB (bucket 6)
        262145u, 1048576u,     // >256KB (bucket 7)
    };
    uint64_t expectedTotal = 0u;
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        NOVA_CHECK(context, hist.RecordAllocate(samples[i]));
        expectedTotal += samples[i];
    }

    NOVA_CHECK(context, hist.TotalActiveBytes() == expectedTotal);
    NOVA_CHECK(context, hist.TotalLiveAllocations() == 16u);
    NOVA_CHECK(context, hist.TotalAllocOps() == 16u);
    NOVA_CHECK(context, hist.TotalFreeOps() == 0u);
    for (size_t b = 0; b < AllocationSizeHistogram::kBucketCount; ++b) {
        const AllocationSizeBucketStats& st = hist.Bucket(b);
        const uint64_t expectedBucketBytes = samples[b * 2] + samples[b * 2 + 1];
        NOVA_CHECK(context, st.activeBytes == expectedBucketBytes);
        NOVA_CHECK(context, st.peakActiveBytes == expectedBucketBytes);
        NOVA_CHECK(context, st.liveAllocations == 2u);
        NOVA_CHECK(context, st.peakLiveAllocations == 2u);
        NOVA_CHECK(context, st.totalAllocOps == 2u);
        NOVA_CHECK(context, st.totalFreeOps == 0u);
    }

    // Overflow & underflow rejection leaves state completely intact.
    NOVA_CHECK(context, !hist.RecordAllocate(UINT64_MAX));
    NOVA_CHECK(context, !hist.RecordFree(5000000u));
    NOVA_CHECK(context, hist.Bucket(7u).activeBytes == 262145u + 1048576u);
    NOVA_CHECK(context, hist.Bucket(99u).activeBytes == 0u && hist.Bucket(99u).peakActiveBytes == 0u);

    // Free everything and verify high-watermarks persist after frees.
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i) {
        NOVA_CHECK(context, hist.RecordFree(samples[i]));
        if (i == 1u) {
            // Bucket 0 now has 0 active bytes and 0 live allocations; freeing 1B must fail cleanly.
            NOVA_CHECK(context, !hist.RecordFree(1u));
            NOVA_CHECK(context, hist.Bucket(0u).activeBytes == 0u && hist.Bucket(0u).liveAllocations == 0u);
        }
    }
    NOVA_CHECK(context, hist.TotalActiveBytes() == 0u);
    NOVA_CHECK(context, hist.TotalLiveAllocations() == 0u);
    NOVA_CHECK(context, hist.TotalAllocOps() == 16u);
    NOVA_CHECK(context, hist.TotalFreeOps() == 16u);
    NOVA_CHECK(context, !hist.RecordFree(16u)); // Empty bucket underflow rejected.
    for (size_t b = 0; b < AllocationSizeHistogram::kBucketCount; ++b) {
        const AllocationSizeBucketStats& st = hist.Bucket(b);
        const uint64_t expectedPeak = samples[b * 2] + samples[b * 2 + 1];
        NOVA_CHECK(context, st.activeBytes == 0u);
        NOVA_CHECK(context, st.liveAllocations == 0u);
        NOVA_CHECK(context, st.peakActiveBytes == expectedPeak);
        NOVA_CHECK(context, st.peakLiveAllocations == 2u);
        NOVA_CHECK(context, st.totalAllocOps == 2u && st.totalFreeOps == 2u);
    }
}

void DomainResidencyAttributionAndSameInstantPeak(TestContext& context) {
    HeapAllocator heap;
    auto report = MakeUnique<MemoryDomainResidencyReport>(heap.Context());
    NOVA_CHECK(context, static_cast<bool>(report));
    if (!report) {
        return;
    }

    const MemoryDomainId root = report->RegisterDomain("runtime2d_root");
    const MemoryDomainId render = report->RegisterDomain("render2d", root);
    const MemoryDomainId world = report->RegisterDomain("world", root);
    const MemoryDomainId audio = report->RegisterDomain("audio");
    NOVA_CHECK(context, root == 0u && render == 1u && world == 2u && audio == 3u);
    NOVA_CHECK(context, report->DomainCount() == 4u);
    NOVA_CHECK(context, report->RegisterDomain("bad_parent", 99u) == kInvalidMemoryDomain);

    // Disjoint peaks in render and world: global peak must be same-instant (4096), not 8192.
    NOVA_CHECK(context, report->RecordAllocate(render, 4096u));
    NOVA_CHECK(context, report->RecordFree(render, 4096u));
    NOVA_CHECK(context, report->RecordAllocate(world, 4096u));
    NOVA_CHECK(context, report->RecordFree(world, 4096u));
    NOVA_CHECK(context, report->DomainEntry(render).peakHighWatermarkBytes == 4096u);
    NOVA_CHECK(context, report->DomainEntry(world).peakHighWatermarkBytes == 4096u);
    NOVA_CHECK(context, report->DomainEntry(root).peakHighWatermarkBytes == 4096u);
    NOVA_CHECK(context, report->GlobalPeakHighWatermarkBytes() == 4096u);
    NOVA_CHECK(context, report->GlobalActiveBytes() == 0u);

    // Simultaneous allocations across render, world, and audio push same-instant global peak.
    NOVA_CHECK(context, report->RecordAllocate(render, 512u));     // <=1KB
    NOVA_CHECK(context, report->RecordAllocate(world, 2048u));     // <=4KB
    NOVA_CHECK(context, report->RecordAllocate(audio, 65536u));    // <=64KB
    NOVA_CHECK(context, report->RecordAllocate(render, 300000u));  // >256KB
    const uint64_t expectedPeak = 512u + 2048u + 65536u + 300000u;
    NOVA_CHECK(context, report->GlobalActiveBytes() == expectedPeak);
    NOVA_CHECK(context, report->GlobalPeakHighWatermarkBytes() == expectedPeak);
    NOVA_CHECK(context, report->GlobalLiveAllocationCount() == 4u);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 4u);

    const MemoryDomainResidencyEntry* rootEntry = report->FindDomain(root);
    const MemoryDomainResidencyEntry* renderEntry = report->FindDomain(render);
    NOVA_CHECK(context, rootEntry != nullptr && renderEntry != nullptr);
    if (rootEntry != nullptr && renderEntry != nullptr) {
        NOVA_CHECK(context, rootEntry->activeBytes == 512u + 2048u + 300000u);
        NOVA_CHECK(context, rootEntry->liveAllocationCount == 3u);
        NOVA_CHECK(context, renderEntry->activeBytes == 512u + 300000u);
        NOVA_CHECK(context, renderEntry->histogram.Bucket(AllocationSizeBucket::UpTo1KB).activeBytes == 512u);
        NOVA_CHECK(context, renderEntry->histogram.Bucket(AllocationSizeBucket::Over256KB).activeBytes == 300000u);
        NOVA_CHECK(context, rootEntry->histogram.Bucket(AllocationSizeBucket::UpTo4KB).activeBytes == 2048u);
    }

    // Deferred free and refused-free retry attribution roll up to parent and global.
    NOVA_CHECK(context, report->RecordDeferredFree(render, 300000u));
    NOVA_CHECK(context, report->DomainEntry(render).activeBytes == 512u);
    NOVA_CHECK(context, report->DomainEntry(render).pendingFreeBytes == 300000u);
    NOVA_CHECK(context, report->DomainEntry(root).pendingFreeBytes == 300000u);
    NOVA_CHECK(context, report->GlobalPendingFreeBytes() == 300000u);
    NOVA_CHECK(context, !report->IsAllClean());
    NOVA_CHECK(context, !report->RecordDeferredFreeCompleted(render, 300001u));
    NOVA_CHECK(context, report->RecordDeferredFreeCompleted(render, 300000u));
    NOVA_CHECK(context, report->GlobalPendingFreeBytes() == 0u);

    NOVA_CHECK(context, report->RecordRefusedFreeRetry(render, 2u));
    NOVA_CHECK(context, report->RecordRefusedFreeRetry(audio, 1u));
    NOVA_CHECK(context, report->RecordAllocationFailure(world, 3u));
    NOVA_CHECK(context, report->DomainEntry(render).refusedFreeRetryCount == 2u);
    NOVA_CHECK(context, report->DomainEntry(root).refusedFreeRetryCount == 2u);
    NOVA_CHECK(context, report->DomainEntry(audio).refusedFreeRetryCount == 1u);
    NOVA_CHECK(context, report->GlobalRefusedFreeRetryCount() == 3u);
    NOVA_CHECK(context, report->DomainEntry(world).allocationFailureCount == 3u);
    NOVA_CHECK(context, report->DomainEntry(root).allocationFailureCount == 3u);
    NOVA_CHECK(context, report->GlobalAllocationFailureCount() == 3u);

    // Overflow/underflow rejection must not mutate any domain or global counter.
    NOVA_CHECK(context, !report->RecordAllocate(render, UINT64_MAX));
    NOVA_CHECK(context, !report->RecordFree(render, 1024u));
    NOVA_CHECK(context, !report->RecordRefusedFreeRetry(kInvalidMemoryDomain, 1u));
    NOVA_CHECK(context, report->DomainEntry(render).activeBytes == 512u);

    // Free all remaining allocations: active drops to 0, high-watermarks persist!
    NOVA_CHECK(context, report->RecordFree(render, 512u));
    NOVA_CHECK(context, report->RecordFree(world, 2048u));
    NOVA_CHECK(context, report->RecordFree(audio, 65536u));
    NOVA_CHECK(context, report->IsAllClean());
    NOVA_CHECK(context, report->GlobalPeakHighWatermarkBytes() == expectedPeak);
    NOVA_CHECK(context, report->DomainEntry(render).peakHighWatermarkBytes == 512u + 300000u);
    NOVA_CHECK(context, report->DomainEntry(render).totalAllocOps == 3u);
    NOVA_CHECK(context, report->DomainEntry(render).totalFreeOps == 3u);
    NOVA_CHECK(context, report->GlobalTotalAllocOps() == 6u && report->GlobalTotalFreeOps() == 6u);
    NOVA_CHECK(context, report->GlobalHistogram().TotalActiveBytes() == 0u);
    NOVA_CHECK(context, report->GlobalHistogram().Bucket(AllocationSizeBucket::Over256KB).peakActiveBytes == 300000u);

    // Domain capacity boundary (kMaxDomains = 32).
    report->Reset();
    bool registeredAll = true;
    for (size_t i = 0; i < MemoryDomainResidencyReport::kMaxDomains; ++i) {
        if (report->RegisterDomain("d") == kInvalidMemoryDomain) {
            registeredAll = false;
        }
    }
    NOVA_CHECK(context, registeredAll);
    NOVA_CHECK(context, report->RegisterDomain("overflow") == kInvalidMemoryDomain);

    report.Reset();
    NOVA_CHECK(context, heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}

struct RefusingParentAllocator final : public IAllocator {
    HeapAllocator heap;
    bool refuseRelease = false;
    uint64_t refusedReleaseAttempts = 0u;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return heap.InstanceId(); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        return heap.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (refuseRelease) {
            ++refusedReleaseAttempts;
            return false;
        }
        return heap.Deallocate(ptr, sizeBytes, alignment);
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
};

void ResidencySyncFromTrackedSessionAndHostOwnedAllocator(TestContext& context) {
    HeapAllocator storage;
    RefusingParentAllocator parent;

    auto histograms = MakeUnique<MemoryAccounting::HistogramStorage>(storage.Context());
    NOVA_CHECK(context, static_cast<bool>(histograms));
    if (!histograms) {
        return;
    }
    auto ledger = MakeUnique<MemoryAccounting>(storage.Context(), *histograms);
    auto report = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    auto snap = MakeUnique<TrackedMemorySnapshot>(storage.Context());
    NOVA_CHECK(context, ledger && report && snap);
    if (!ledger || !report || !snap) {
        return;
    }

    const MemoryDomainId root = ledger->CreateDomain("root");
    const MemoryDomainId leaf = ledger->CreateDomain("leaf", root);
    auto session = MakeUnique<TrackedMemorySession>(storage.Context(), *ledger, parent.Context());
    NOVA_CHECK(context, static_cast<bool>(session));
    if (!session) {
        return;
    }

    void* bareBlock = session->Allocate(leaf, 128u, 16u, 10u);
    void* ownedBlock = session->AllocateOwned(leaf, 64u, 16u, 20u);
    NOVA_CHECK(context, bareBlock != nullptr && ownedBlock != nullptr);

    // Refuse both raw Release and ReleaseOwned, plus a refused DrainRetained retry.
    parent.refuseRelease = true;
    NOVA_CHECK(context, session->Release(leaf, bareBlock, 128u, 16u, 30u) == TrackedRelease::Rejected);
    NOVA_CHECK(context, session->ReleaseOwned(leaf, ownedBlock, 64u, 16u, 40u));
    NOVA_CHECK(context, !session->DrainRetained(50u));
    NOVA_CHECK(context, session->RefusedFreeRetryCount() == 3u);
    NOVA_CHECK(context, session->RefusedFreeRetryCount(leaf) == 3u);
    NOVA_CHECK(context, session->RefusedFreeRetryCount(root) == 3u);
    NOVA_CHECK(context, session->RefusedFreeRetryCount(kInvalidMemoryDomain) == 0u);

    report->SyncFromSession(*ledger, *session, *snap);
    NOVA_CHECK(context, report->DomainCount() == 2u);
    NOVA_CHECK(context, snap->refusedFreeRetryCount == 3u && snap->domainRefusedFreeRetries[leaf] == 3u);
    NOVA_CHECK(context, snap->retained == 1u && snap->stopped);
    NOVA_CHECK(context, report->GlobalHistogram().TotalActiveBytes() == 192u);
    NOVA_CHECK(context, report->DomainEntry(leaf).histogram.TotalLiveAllocations() == 2u);
    NOVA_CHECK(context, report->GlobalTrusted());
    NOVA_CHECK(context, report->GlobalRefusedFreeRetryCount() == 3u);
    NOVA_CHECK(context, report->DomainEntry(leaf).refusedFreeRetryCount == 3u);
    NOVA_CHECK(context, report->DomainEntry(root).refusedFreeRetryCount == 3u);
    NOVA_CHECK(context, report->GlobalActiveBytes() == 128u + 64u);
    NOVA_CHECK(context, report->GlobalPeakHighWatermarkBytes() == 128u + 64u);

    // Recover parent and drain completely -> active drops to 0, high-watermark & retries persist.
    parent.refuseRelease = false;
    NOVA_CHECK(context, session->DrainRetained(60u));
    NOVA_CHECK(context, session->DrainRetained(61u));
    report->SyncFromSession(*ledger, *session, *snap);
    NOVA_CHECK(context, !snap->stopped && snap->retained == 0u);
    NOVA_CHECK(context, report->GlobalHistogram().TotalActiveBytes() == 128u);
    NOVA_CHECK(context, report->GlobalHistogram().TotalFreeOps() == 1u);
    NOVA_CHECK(context, report->DomainEntry(root).histogram.TotalLiveAllocations() == 1u);
    NOVA_CHECK(context, session->Release(leaf, bareBlock, 128u, 16u, 70u) == TrackedRelease::Released);
    report->SyncFromSession(*ledger, *session, *snap);
    NOVA_CHECK(context, report->GlobalActiveBytes() == 0u);
    NOVA_CHECK(context, report->GlobalPeakHighWatermarkBytes() == 128u + 64u);
    NOVA_CHECK(context, report->GlobalRefusedFreeRetryCount() == 3u);
    NOVA_CHECK(context, parent.heap.ActiveCount() == 0u);

    // Owned blocks reserve link storage even for a zero-byte request. Bucket
    // and release the actual reservation, not the zero requested size.
    void* tiny = session->AllocateOwned(leaf, 0u, 1u, 80u);
    NOVA_CHECK(context, tiny != nullptr);
    report->SyncFromSession(*ledger, *session, *snap);
    NOVA_CHECK(context, snap->global.requestedBytes == 0u && snap->global.activeBytes > 0u);
    NOVA_CHECK(context, report->GlobalHistogram().TotalActiveBytes() == snap->global.activeBytes);
    NOVA_CHECK(context, session->ReleaseOwned(leaf, tiny, 0u, 1u, 90u));
    report->SyncFromLedger(*ledger);
    NOVA_CHECK(context, report->IsAllClean() && report->GlobalHistogram().TotalFreeOps() == 3u);
    auto unrelated = MakeUnique<MemoryAccounting>(storage.Context());
    NOVA_CHECK(context, static_cast<bool>(unrelated));
    if (unrelated) {
        report->SyncFromSession(*unrelated, *session, *snap);
        NOVA_CHECK(context, !report->GlobalTrusted() && report->DomainCount() == 0u && snap->domainCount == 0u);
        unrelated.Reset();
    }

    // Verify HostOwnedAllocator::RefusedFreeRetryCount() without regressing lifecycle.
    auto hostOwned = MakeUnique<HostOwnedAllocator<4>>(storage.Context(), parent.Context());
    NOVA_CHECK(context, static_cast<bool>(hostOwned));
    if (hostOwned) {
        const AllocatorContext ctx = hostOwned->Context();
        void* p = ctx.AllocateRaw(256u, 16u);
        NOVA_CHECK(context, p != nullptr);
        parent.refuseRelease = true;
        NOVA_CHECK(context, ctx.DeallocateRaw(p, 256u, 16u));
        NOVA_CHECK(context, !hostOwned->DrainRetained());
        NOVA_CHECK(context, hostOwned->RefusedFreeRetryCount() == 2u);
        parent.refuseRelease = false;
        NOVA_CHECK(context, hostOwned->Close());
        NOVA_CHECK(context, hostOwned->RefusedFreeRetryCount() == 2u);
        NOVA_CHECK(context, parent.heap.ActiveCount() == 0u);
    }

    hostOwned.Reset();
    session.Reset();
    snap.Reset();
    report.Reset();
    ledger.Reset();
    histograms.Reset();
    NOVA_CHECK(context, storage.ActiveCount() == 0u && parent.heap.ActiveCount() == 0u);
}

// Concrete heap-backed reclaimable page pool for testing HostMemoryTrimCoordinator.
class TestReclaimablePagePool final : public IReclaimableMemoryPool {
public:
    static constexpr size_t kMaxPages = 16;

    TestReclaimablePagePool(const char* name, MemoryDomainId domain, AllocatorContext alloc, size_t pageBytes) noexcept
        : m_name(name), m_domain(domain), m_alloc(alloc), m_pageBytes(pageBytes) {}

    ~TestReclaimablePagePool() override { ForceReleaseAll(); }

    [[nodiscard]] bool AddPage(bool reclaimable) noexcept {
        if (m_pageCount >= kMaxPages) {
            return false;
        }
        void* mem = m_alloc.AllocateRaw(m_pageBytes, 16u);
        if (mem == nullptr) {
            return false;
        }
        m_pages[m_pageCount++] = Page{mem, reclaimable};
        return true;
    }

    void SetIntrinsicPinned(bool pinned) noexcept { m_intrinsicPinned = pinned; }
    void SetDynamicPinnedOnTrim(bool value) noexcept { m_dynamicPinnedOnTrim = value; }
    void SetFailOnTrim(bool value) noexcept { m_failOnTrim = value; }
    void SetRecordOrderLog(uint32_t* log, size_t* count, uint32_t tag) noexcept {
        m_orderLog = log;
        m_orderCount = count;
        m_orderTag = tag;
    }
    void SetReentrantCoordinator(HostMemoryTrimCoordinator* coord, TrimPoolHandle selfHandle) noexcept {
        m_reentrantCoord = coord;
        m_selfHandle = selfHandle;
    }

    [[nodiscard]] uint32_t TrimCallCount() const noexcept { return m_trimCalls; }
    [[nodiscard]] bool SawReentrantTrimRejected() const noexcept { return m_reentrantTrimRejected; }
    [[nodiscard]] bool SawReentrantUnregisterRejected() const noexcept { return m_reentrantUnregisterRejected; }

    [[nodiscard]] const char* PoolName() const noexcept override { return m_name; }
    [[nodiscard]] MemoryDomainId Domain() const noexcept override { return m_domain; }

    [[nodiscard]] uint64_t ResidentBytes() const noexcept override {
        return static_cast<uint64_t>(m_pageCount) * static_cast<uint64_t>(m_pageBytes);
    }

    [[nodiscard]] uint64_t ReclaimableBytes() const noexcept override {
        uint64_t total = 0u;
        for (size_t i = 0; i < m_pageCount; ++i) {
            if (m_pages[i].reclaimable) {
                total += static_cast<uint64_t>(m_pageBytes);
            }
        }
        return total;
    }

    [[nodiscard]] bool IsPinnedOrInFlight() const noexcept override { return m_intrinsicPinned; }

    [[nodiscard]] MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept override {
        ++m_trimCalls;
        if (m_orderLog != nullptr && m_orderCount != nullptr && *m_orderCount < 16u) {
            m_orderLog[(*m_orderCount)++] = m_orderTag;
        }
        if (m_reentrantCoord != nullptr) {
            const MemoryTrimResult nested = m_reentrantCoord->TrimReclaimableMemory(4096u);
            m_reentrantTrimRejected = (nested.reclaimedBytes == 0u && nested.failedPools == 1u);
            m_reentrantUnregisterRejected = !m_reentrantCoord->UnregisterPool(m_selfHandle);
        }

        MemoryPoolTrimOutcome out{};
        if (m_intrinsicPinned || m_dynamicPinnedOnTrim) {
            out.status = MemoryPoolTrimStatus::PinnedOrInFlight;
            out.residentBytesAfter = ResidentBytes();
            return out;
        }
        if (m_failOnTrim) {
            out.status = MemoryPoolTrimStatus::Failed;
            out.residentBytesAfter = ResidentBytes();
            return out;
        }

        size_t i = 0u;
        while (i < m_pageCount && out.reclaimedBytes < targetBytes) {
            if (!m_pages[i].reclaimable) {
                ++i;
                continue;
            }
            if (!m_alloc.DeallocateRaw(m_pages[i].ptr, m_pageBytes, 16u)) {
                out.status = MemoryPoolTrimStatus::RefusedHostReturn;
                ++out.refusedHostReturnRetries;
                out.residentBytesAfter = ResidentBytes();
                return out;
            }
            m_pages[i] = m_pages[m_pageCount - 1u];
            m_pages[--m_pageCount] = Page{};
            out.reclaimedBytes += static_cast<uint64_t>(m_pageBytes);
        }
        out.status = MemoryPoolTrimStatus::Trimmed;
        out.residentBytesAfter = ResidentBytes();
        return out;
    }

    void ForceReleaseAll() noexcept {
        for (size_t i = 0; i < m_pageCount; ++i) {
            (void)m_alloc.DeallocateRaw(m_pages[i].ptr, m_pageBytes, 16u);
        }
        m_pageCount = 0u;
    }

private:
    struct Page {
        void* ptr = nullptr;
        bool reclaimable = false;
    };

    const char* m_name = "";
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    AllocatorContext m_alloc{};
    size_t m_pageBytes = 0u;
    Page m_pages[kMaxPages]{};
    size_t m_pageCount = 0u;
    bool m_intrinsicPinned = false;
    bool m_dynamicPinnedOnTrim = false;
    bool m_failOnTrim = false;
    uint32_t m_trimCalls = 0u;
    uint32_t* m_orderLog = nullptr;
    size_t* m_orderCount = nullptr;
    uint32_t m_orderTag = 0u;
    HostMemoryTrimCoordinator* m_reentrantCoord = nullptr;
    TrimPoolHandle m_selfHandle{};
    bool m_reentrantTrimRejected = false;
    bool m_reentrantUnregisterRejected = false;
};

void HostMemoryTrimPriorityPinnedAndPartialReclaim(TestContext& context) {
    HeapAllocator heap;
    HostMemoryTrimCoordinator coord;

    // 4 pools with distinct priorities & FIFO tie-breaking.
    TestReclaimablePagePool pinnedIntrinsic("pinned_critical", 0u, heap.Context(), 4096u);
    TestReclaimablePagePool pinnedCoord("pinned_high", 1u, heap.Context(), 4096u);
    TestReclaimablePagePool partialPool("partial_normal_first", 2u, heap.Context(), 4096u);
    TestReclaimablePagePool spillPool("spill_normal_second", 3u, heap.Context(), 4096u);
    TestReclaimablePagePool lowPool("low_untouched", 4u, heap.Context(), 4096u);

    NOVA_CHECK(context, pinnedIntrinsic.AddPage(true) && pinnedIntrinsic.AddPage(true)); // 8 KB
    NOVA_CHECK(context, pinnedCoord.AddPage(true));                                       // 4 KB
    NOVA_CHECK(context, partialPool.AddPage(false) && partialPool.AddPage(true));         // 8 KB (4 KB reclaimable)
    NOVA_CHECK(context, spillPool.AddPage(true) && spillPool.AddPage(true));              // 8 KB (8 KB reclaimable)
    NOVA_CHECK(context, lowPool.AddPage(true));                                           // 4 KB

    pinnedIntrinsic.SetIntrinsicPinned(true);

    uint32_t orderLog[16]{};
    size_t orderCount = 0u;
    pinnedIntrinsic.SetRecordOrderLog(orderLog, &orderCount, 1u);
    pinnedCoord.SetRecordOrderLog(orderLog, &orderCount, 2u);
    partialPool.SetRecordOrderLog(orderLog, &orderCount, 3u);
    spillPool.SetRecordOrderLog(orderLog, &orderCount, 4u);
    lowPool.SetRecordOrderLog(orderLog, &orderCount, 5u);

    const TrimPoolHandle hIntrinsic = coord.RegisterPool(&pinnedIntrinsic, kTrimPriorityCritical);
    const TrimPoolHandle hCoord = coord.RegisterPool(&pinnedCoord, kTrimPriorityHigh, true);
    const TrimPoolHandle hPartial = coord.RegisterPool(&partialPool, kTrimPriorityNormal);
    const TrimPoolHandle hSpill = coord.RegisterPool(&spillPool, kTrimPriorityNormal);
    const TrimPoolHandle hLow = coord.RegisterPool(&lowPool, kTrimPriorityLow);
    NOVA_CHECK(context, hIntrinsic.IsValid() && hCoord.IsValid() && hPartial.IsValid() &&
                            hSpill.IsValid() && hLow.IsValid());
    NOVA_CHECK(context, coord.RegisteredPoolCount() == 5u);
    NOVA_CHECK(context, coord.TotalResidentBytes() == 32768u);
    NOVA_CHECK(context, coord.TotalReclaimableBytes() == 16384u); // excludes pinned pools + non-reclaimable page

    // Zero-target trim is a safe no-op that still reports exact remainingResidentBytes.
    const MemoryTrimResult zeroRes = coord.TrimReclaimableMemory(0u);
    NOVA_CHECK(context, zeroRes.reclaimedBytes == 0u && zeroRes.remainingResidentBytes == 32768u &&
                            zeroRes.skippedPinnedPools == 0u && zeroRes.failedPools == 0u && orderCount == 0u);

    // Request 10 KB trim:
    // - pinnedIntrinsic (critical) skipped (intrinsic pinned)
    // - pinnedCoord (high) skipped (coordinator pinned)
    // - partialPool (normal #1) reclaims 4 KB (keeps 4 KB active non-reclaimable)
    // - spillPool (normal #2, FIFO tie-break) reclaims 8 KB (2 pages >= remaining 6 KB target)
    // - lowPool (low) is NOT touched because target is already satisfied!
    const MemoryTrimResult trimRes = coord.TrimReclaimableMemory(10000u);
    NOVA_CHECK(context, trimRes.reclaimedBytes == 12288u);
    NOVA_CHECK(context, trimRes.remainingResidentBytes == 32768u - 12288u);
    NOVA_CHECK(context, trimRes.skippedPinnedPools == 2u);
    NOVA_CHECK(context, trimRes.failedPools == 0u);
    NOVA_CHECK(context, trimRes.trimmedPools == 2u);
    NOVA_CHECK(context, pinnedIntrinsic.TrimCallCount() == 0u && pinnedCoord.TrimCallCount() == 0u);
    NOVA_CHECK(context, lowPool.TrimCallCount() == 0u);
    NOVA_CHECK(context, orderCount == 2u && orderLog[0] == 3u && orderLog[1] == 4u);

    // Protect pinnedCoord via in-flight refcount even after unpinning.
    NOVA_CHECK(context, coord.SetPoolPinned(hCoord, false));
    NOVA_CHECK(context, coord.BeginPoolInFlight(hCoord));
    NOVA_CHECK(context, coord.IsPoolPinnedOrInFlight(hCoord));
    pinnedIntrinsic.SetIntrinsicPinned(false);

    const MemoryTrimResult secondRes = coord.TrimAllReclaimableMemory();
    // Reclaims pinnedIntrinsic (8 KB) and lowPool (4 KB); skips in-flight pinnedCoord (4 KB).
    NOVA_CHECK(context, secondRes.reclaimedBytes == 12288u);
    NOVA_CHECK(context, secondRes.skippedPinnedPools == 1u);
    NOVA_CHECK(context, secondRes.remainingResidentBytes == 8192u); // 4 KB non-reclaimable + 4 KB in-flight

    // End in-flight protection and reclaim final pool.
    NOVA_CHECK(context, coord.EndPoolInFlight(hCoord));
    NOVA_CHECK(context, !coord.EndPoolInFlight(hCoord)); // Underflow rejected.
    const MemoryTrimResult thirdRes = coord.TrimAllReclaimableMemory();
    NOVA_CHECK(context, thirdRes.reclaimedBytes == 4096u);
    NOVA_CHECK(context, thirdRes.skippedPinnedPools == 0u);
    NOVA_CHECK(context, thirdRes.remainingResidentBytes == 4096u); // Only non-reclaimable page remains.

    NOVA_CHECK(context, coord.UnregisterPool(hIntrinsic));
    NOVA_CHECK(context, coord.UnregisterPool(hCoord));
    NOVA_CHECK(context, coord.UnregisterPool(hPartial));
    NOVA_CHECK(context, coord.UnregisterPool(hSpill));
    NOVA_CHECK(context, coord.UnregisterPool(hLow));
    NOVA_CHECK(context, coord.RegisteredPoolCount() == 0u);

    partialPool.ForceReleaseAll();
    NOVA_CHECK(context, heap.ActiveCount() == 0u && heap.InvalidDeallocationCount() == 0u);
}

void HostMemoryTrimRefusedHostReturnHonestyAndRecovery(TestContext& context) {
    HeapAllocator storage;
    RefusingParentAllocator refusingParent;

    auto report = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    NOVA_CHECK(context, static_cast<bool>(report));
    if (!report) {
        return;
    }
    const MemoryDomainId root = report->RegisterDomain("root");
    const MemoryDomainId poolDomain = report->RegisterDomain("slab_cache", root);
    const MemoryDomainId fallbackDomain = report->RegisterDomain("fallback_cache", root);

    // Custom allocator that permits the first Deallocate then refuses subsequent ones.
    struct PartialRefusingAllocator final : public IAllocator {
        RefusingParentAllocator& inner;
        uint32_t allowedDeallocs = 0u;

        explicit PartialRefusingAllocator(RefusingParentAllocator& parent) noexcept : inner(parent) {}
        [[nodiscard]] uint64_t InstanceId() const noexcept override { return inner.InstanceId(); }
        [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
            return inner.Allocate(sizeBytes, alignment);
        }
        [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
            if (allowedDeallocs == 0u) {
                ++inner.refusedReleaseAttempts;
                return false;
            }
            --allowedDeallocs;
            return inner.Deallocate(ptr, sizeBytes, alignment);
        }
        [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    };

    PartialRefusingAllocator partialHost(refusingParent);
    TestReclaimablePagePool primaryPool("primary_refusing", poolDomain, partialHost.Context(), 4096u);
    TestReclaimablePagePool secondaryPool("secondary_ok", fallbackDomain, storage.Context(), 4096u);
    TestReclaimablePagePool dynamicPinnedPool("dynamic_pin", fallbackDomain, storage.Context(), 4096u);
    TestReclaimablePagePool failingPool("failing_pool", fallbackDomain, storage.Context(), 4096u);

    NOVA_CHECK(context, primaryPool.AddPage(true) && primaryPool.AddPage(true)); // 8 KB
    NOVA_CHECK(context, secondaryPool.AddPage(true));                             // 4 KB
    NOVA_CHECK(context, dynamicPinnedPool.AddPage(true));                         // 4 KB
    NOVA_CHECK(context, failingPool.AddPage(true));                               // 4 KB
    dynamicPinnedPool.SetDynamicPinnedOnTrim(true);
    failingPool.SetFailOnTrim(true);

    HostMemoryTrimCoordinator coord;
    coord.AttachResidencyReport(report.Get());
    const TrimPoolHandle hPrimary = coord.RegisterPool(&primaryPool, kTrimPriorityCritical);
    const TrimPoolHandle hDynPin = coord.RegisterPool(&dynamicPinnedPool, kTrimPriorityHigh);
    const TrimPoolHandle hFail = coord.RegisterPool(&failingPool, kTrimPriorityNormal);
    const TrimPoolHandle hSecondary = coord.RegisterPool(&secondaryPool, kTrimPriorityLow);
    NOVA_CHECK(context, hPrimary.IsValid() && hDynPin.IsValid() && hFail.IsValid() && hSecondary.IsValid());

    // Allow exactly 1 page dealloc on primaryPool, then host refuses the 2nd page!
    partialHost.allowedDeallocs = 1u;
    const MemoryTrimResult pass1 = coord.TrimAllReclaimableMemory();
    // primaryPool partially reclaims 4 KB then refuses 2nd page -> failedPools += 1, retries += 1.
    // dynamicPinnedPool returns PinnedOrInFlight -> skippedPinnedPools += 1.
    // failingPool returns Failed -> failedPools += 1.
    // secondaryPool reclaims 4 KB -> trimmedPools += 1.
    NOVA_CHECK(context, pass1.reclaimedBytes == 8192u);
    NOVA_CHECK(context, pass1.remainingResidentBytes == 12288u); // 4 KB primary + 4 KB dynPin + 4 KB failing
    NOVA_CHECK(context, pass1.skippedPinnedPools == 1u);
    NOVA_CHECK(context, pass1.failedPools == 2u);
    NOVA_CHECK(context, pass1.refusedHostReturnRetries == 1u);
    NOVA_CHECK(context, coord.PoolRefusedHostReturnRetries(hPrimary) == 1u);
    NOVA_CHECK(context, coord.TotalRefusedHostReturnRetries() == 1u);
    NOVA_CHECK(context, report->DomainEntry(poolDomain).refusedFreeRetryCount == 1u);
    NOVA_CHECK(context, report->DomainEntry(root).refusedFreeRetryCount == 1u);
    NOVA_CHECK(context, report->GlobalRefusedFreeRetryCount() == 1u);

    // Retry while host still refuses -> honestly records a second refused retry, no false reclaim.
    dynamicPinnedPool.SetDynamicPinnedOnTrim(false);
    failingPool.SetFailOnTrim(false);
    const MemoryTrimResult pass2 = coord.TrimAllReclaimableMemory();
    NOVA_CHECK(context, pass2.reclaimedBytes == 8192u); // dynPin (4 KB) + failingPool (4 KB)
    NOVA_CHECK(context, pass2.remainingResidentBytes == 4096u); // primary still stuck!
    NOVA_CHECK(context, pass2.failedPools == 1u);
    NOVA_CHECK(context, pass2.refusedHostReturnRetries == 1u);
    NOVA_CHECK(context, coord.PoolRefusedHostReturnRetries(hPrimary) == 2u);
    NOVA_CHECK(context, report->DomainEntry(poolDomain).refusedFreeRetryCount == 2u);

    // Host recovers -> final trim succeeds with 0 remaining resident bytes and 0 leaks.
    partialHost.allowedDeallocs = 4u;
    const MemoryTrimResult pass3 = coord.TrimAllReclaimableMemory();
    NOVA_CHECK(context, pass3.reclaimedBytes == 4096u);
    NOVA_CHECK(context, pass3.remainingResidentBytes == 0u);
    NOVA_CHECK(context, pass3.failedPools == 0u);
    NOVA_CHECK(context, pass3.refusedHostReturnRetries == 0u);
    NOVA_CHECK(context, coord.TotalRefusedHostReturnRetries() == 2u);
    NOVA_CHECK(context, coord.TotalReclaimedBytes() == 20480u);

    NOVA_CHECK(context, coord.UnregisterPool(hPrimary) && coord.UnregisterPool(hDynPin) &&
                            coord.UnregisterPool(hFail) && coord.UnregisterPool(hSecondary));
    report.Reset();
    NOVA_CHECK(context, refusingParent.heap.ActiveCount() == 0u && storage.ActiveCount() == 0u);
}

void HostMemoryTrimLifecycleCapacityAndReentrancy(TestContext& context) {
    HeapAllocator heap;
    HostMemoryTrimCoordinator coord;

    // Invalid / duplicate registration checks.
    NOVA_CHECK(context, !coord.RegisterPool(nullptr).IsValid());
    TestReclaimablePagePool reentrantPool("reentrant", 0u, heap.Context(), 1024u);
    NOVA_CHECK(context, reentrantPool.AddPage(true));
    const TrimPoolHandle h0 = coord.RegisterPool(&reentrantPool, kTrimPriorityHigh);
    NOVA_CHECK(context, h0.IsValid());
    NOVA_CHECK(context, !coord.RegisterPool(&reentrantPool, kTrimPriorityLow).IsValid()); // Duplicate rejected.

    // Reentrancy guard: nested TrimReclaimableMemory and UnregisterPool are safely rejected.
    reentrantPool.SetReentrantCoordinator(&coord, h0);
    const MemoryTrimResult rRes = coord.TrimAllReclaimableMemory();
    NOVA_CHECK(context, rRes.reclaimedBytes == 1024u && rRes.failedPools == 0u);
    NOVA_CHECK(context, reentrantPool.SawReentrantTrimRejected());
    NOVA_CHECK(context, reentrantPool.SawReentrantUnregisterRejected());
    reentrantPool.SetReentrantCoordinator(nullptr, TrimPoolHandle{});

    // In-flight protection prevents premature UnregisterPool; generational handle blocks stale reuse.
    NOVA_CHECK(context, coord.BeginPoolInFlight(h0));
    NOVA_CHECK(context, !coord.UnregisterPool(h0));
    NOVA_CHECK(context, coord.EndPoolInFlight(h0));
    NOVA_CHECK(context, coord.UnregisterPool(h0));
    NOVA_CHECK(context, !coord.IsPoolRegistered(h0));
    NOVA_CHECK(context, !coord.UnregisterPool(h0)); // Stale handle rejected.
    NOVA_CHECK(context, !coord.SetPoolPinned(h0, true));

    const TrimPoolHandle h0Reused = coord.RegisterPool(&reentrantPool, kTrimPriorityNormal);
    NOVA_CHECK(context, h0Reused.IsValid() && h0Reused.index == h0.index && h0Reused.generation != h0.generation);
    NOVA_CHECK(context, !coord.UnregisterPool(h0)); // Old generation rejected even though slot is active!
    NOVA_CHECK(context, coord.UnregisterPool(h0Reused));

    // Fixed capacity kMaxPools (32) boundary.
    alignas(TestReclaimablePagePool) unsigned char poolStorage[HostMemoryTrimCoordinator::kMaxPools + 1]
                                                              [sizeof(TestReclaimablePagePool)]{};
    TestReclaimablePagePool* pools[HostMemoryTrimCoordinator::kMaxPools + 1]{};
    TrimPoolHandle handles[HostMemoryTrimCoordinator::kMaxPools]{};
    bool allRegistered = true;
    for (size_t i = 0; i < HostMemoryTrimCoordinator::kMaxPools + 1; ++i) {
        pools[i] = ::new (static_cast<void*>(poolStorage[i]))
            TestReclaimablePagePool("cap", 0u, heap.Context(), 64u);
    }
    for (size_t i = 0; i < HostMemoryTrimCoordinator::kMaxPools; ++i) {
        handles[i] = coord.RegisterPool(pools[i], static_cast<uint32_t>(i));
        if (!handles[i].IsValid()) {
            allRegistered = false;
        }
    }
    NOVA_CHECK(context, allRegistered && coord.RegisteredPoolCount() == HostMemoryTrimCoordinator::kMaxPools);
    NOVA_CHECK(context, !coord.RegisterPool(pools[HostMemoryTrimCoordinator::kMaxPools]).IsValid());

    for (size_t i = 0; i < HostMemoryTrimCoordinator::kMaxPools; ++i) {
        NOVA_CHECK(context, coord.UnregisterPool(handles[i]));
    }
    for (size_t i = 0; i < HostMemoryTrimCoordinator::kMaxPools + 1; ++i) {
        pools[i]->~TestReclaimablePagePool();
    }
    NOVA_CHECK(context, coord.RegisteredPoolCount() == 0u && heap.ActiveCount() == 0u);
}

void ResidencyInvalidDomainUntrustedD01(TestContext& context) {
    // D-01: default and invalid/unregistered MemoryDomainResidencyEntry must be untrusted.
    const MemoryDomainResidencyEntry defaultEntry{};
    NOVA_CHECK(context, !defaultEntry.valid && !defaultEntry.trusted && defaultEntry.activeBytes == 0u);

    HeapAllocator storage;
    auto report = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    NOVA_CHECK(context, static_cast<bool>(report));
    if (!report) {
        return;
    }

    const MemoryDomainResidencyEntry emptyInvalid = report->DomainEntry(kInvalidMemoryDomain);
    NOVA_CHECK(context, !emptyInvalid.valid && !emptyInvalid.trusted && emptyInvalid.activeBytes == 0u);
    NOVA_CHECK(context, report->FindDomain(kInvalidMemoryDomain) == nullptr);
    const MemoryDomainResidencyEntry emptyZero = report->DomainEntry(0u);
    NOVA_CHECK(context, !emptyZero.valid && !emptyZero.trusted && emptyZero.activeBytes == 0u);

    const MemoryDomainId root = report->RegisterDomain("root");
    const MemoryDomainId leaf = report->RegisterDomain("leaf", root);
    NOVA_CHECK(context, root == 0u && leaf == 1u);
    NOVA_CHECK(context, report->DomainEntry(root).valid && report->DomainEntry(root).trusted);
    NOVA_CHECK(context, report->DomainEntry(leaf).valid && report->DomainEntry(leaf).trusted);

    const MemoryDomainResidencyEntry outOfRange = report->DomainEntry(2u);
    const MemoryDomainResidencyEntry atMax =
        report->DomainEntry(static_cast<MemoryDomainId>(MemoryDomainResidencyReport::kMaxDomains));
    const MemoryDomainResidencyEntry sentinel = report->DomainEntry(kInvalidMemoryDomain);
    NOVA_CHECK(context, !outOfRange.valid && !outOfRange.trusted && outOfRange.activeBytes == 0u);
    NOVA_CHECK(context, !atMax.valid && !atMax.trusted && atMax.activeBytes == 0u);
    NOVA_CHECK(context, !sentinel.valid && !sentinel.trusted && sentinel.activeBytes == 0u);

    // After Reset(), previously valid domain slots return valid=false, trusted=false.
    report->Reset();
    const MemoryDomainResidencyEntry afterReset = report->DomainEntry(root);
    NOVA_CHECK(context, !afterReset.valid && !afterReset.trusted && afterReset.activeBytes == 0u);

    report.Reset();
    NOVA_CHECK(context, storage.ActiveCount() == 0u);
}

void ResidencySyncTrustFrozenAndCleanlinessD02(TestContext& context) {
    HeapAllocator storage;
    auto report = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    auto snap = MakeUnique<TrackedMemorySnapshot>(storage.Context());
    NOVA_CHECK(context, report && snap);
    if (!report || !snap) {
        return;
    }

    // D-02A: RollbackRejected leaves a retained block and permanently untrusted global/subtree.
    // SyncFromSession must propagate untrusted + retained status and IsAllClean() MUST be false.
    {
        RefusingParentAllocator parent;
        auto ledger = MakeUnique<MemoryAccounting>(storage.Context());
        NOVA_CHECK(context, static_cast<bool>(ledger));
        if (!ledger) {
            return;
        }
        const MemoryDomainId root = ledger->CreateDomain("root");
        const MemoryDomainId leaf = ledger->CreateDomain("leaf", root);
        const MemoryDomainId sibling = ledger->CreateDomain("sibling", root);
        auto session = MakeUnique<TrackedMemorySession>(storage.Context(), *ledger, parent.Context());
        NOVA_CHECK(context, static_cast<bool>(session));
        if (!session) {
            return;
        }

        NOVA_CHECK(context, ledger->OnAllocate(sibling, UINT64_MAX, UINT64_MAX));
        NOVA_CHECK(context, ledger->OnFree(sibling, UINT64_MAX, UINT64_MAX));
        parent.refuseRelease = true;

        NOVA_CHECK(context, session->Allocate(leaf, 64u, 16u, 1000u) == nullptr);
        NOVA_CHECK(context, parent.heap.ActiveCount() == 1u && parent.heap.ActiveBytes() == 64u);

        report->SyncFromSession(*ledger, *session, *snap);
        NOVA_CHECK(context, !report->GlobalTrusted());
        NOVA_CHECK(context, !report->DomainEntry(root).trusted && !report->DomainEntry(leaf).trusted);
        NOVA_CHECK(context, report->DomainEntry(sibling).trusted);
        NOVA_CHECK(context, report->GlobalRetainedBlockCount() == 1u);
        NOVA_CHECK(context, report->GlobalRefusedFreeRetryCount() == 1u);
        NOVA_CHECK(context, report->DomainEntry(leaf).refusedFreeRetryCount == 1u);
        NOVA_CHECK(context, report->DomainEntry(root).refusedFreeRetryCount == 1u);
        NOVA_CHECK(context, report->DomainEntry(sibling).refusedFreeRetryCount == 0u);
        NOVA_CHECK(context, !report->IsAllClean());

        // Even after recovering parent and draining the retained block, trust stays permanently lost.
        parent.refuseRelease = false;
        NOVA_CHECK(context, session->DrainRetained(1200u));
        NOVA_CHECK(context, parent.heap.ActiveCount() == 0u);
        report->SyncFromSession(*ledger, *session, *snap);
        NOVA_CHECK(context, report->GlobalRetainedBlockCount() == 0u);
        NOVA_CHECK(context, !report->GlobalTrusted());
        NOVA_CHECK(context, !report->IsAllClean());

        session.Reset();
        ledger.Reset();
    }

    // D-02B: DebitRejected freezes ReportGlobal()/ReportDomain() last trusted samples (95 / 63).
    // Even after raw ledger drops to 0, SyncFromSession must expose frozen samples, NOT 0,
    // and IsAllClean() MUST be false.
    {
        HeapAllocator parent;
        auto ledger = MakeUnique<MemoryAccounting>(storage.Context());
        NOVA_CHECK(context, static_cast<bool>(ledger));
        if (!ledger) {
            return;
        }
        const MemoryDomainId root = ledger->CreateDomain("root");
        const MemoryDomainId leaf = ledger->CreateDomain("leaf", root);
        const MemoryDomainId sibling = ledger->CreateDomain("sibling", root);
        auto session = MakeUnique<TrackedMemorySession>(storage.Context(), *ledger, parent.Context());
        NOVA_CHECK(context, static_cast<bool>(session));
        if (!session) {
            return;
        }

        void* p1 = session->Allocate(leaf, 64u, 16u, 10u);
        void* p2 = session->Allocate(sibling, 32u, 16u, 20u);
        NOVA_CHECK(context, p1 != nullptr && p2 != nullptr);
        NOVA_CHECK(context, ledger->OnFree(leaf, 1u, 1u)); // Corrupt balance by 1B -> leaf=63, global=95
        NOVA_CHECK(context, session->Release(leaf, p1, 64u, 16u, 333u) == TrackedRelease::ReleasedUnaccounted);

        // Drain raw ledger to 0.
        NOVA_CHECK(context, ledger->OnFree(leaf, 63u, 63u));
        NOVA_CHECK(context, session->Release(sibling, p2, 32u, 16u, 444u) == TrackedRelease::Released);
        NOVA_CHECK(context, ledger->Global().activeBytes == 0u);

        report->Reset();
        report->SyncFromSession(*ledger, *session, *snap);
        NOVA_CHECK(context, !report->GlobalTrusted());
        NOVA_CHECK(context, !report->DomainEntry(root).trusted && !report->DomainEntry(leaf).trusted);
        NOVA_CHECK(context, report->DomainEntry(sibling).trusted);
        NOVA_CHECK(context, report->GlobalActiveBytes() == 95u);
        NOVA_CHECK(context, report->DomainEntry(root).activeBytes == 95u);
        NOVA_CHECK(context, report->DomainEntry(leaf).activeBytes == 63u);
        NOVA_CHECK(context, report->DomainEntry(sibling).activeBytes == 0u);
        NOVA_CHECK(context, !report->IsAllClean());

        session.Reset();
        ledger.Reset();
        NOVA_CHECK(context, parent.ActiveCount() == 0u);
    }

    // D-02C: Trusted ReleaseOwned refusal sets retained > 0 -> IsAllClean() false until drained;
    // direct MarkDomainUntrusted() also forces IsAllClean() false.
    {
        RefusingParentAllocator parent;
        auto ledger = MakeUnique<MemoryAccounting>(storage.Context());
        NOVA_CHECK(context, static_cast<bool>(ledger));
        if (!ledger) {
            return;
        }
        const MemoryDomainId root = ledger->CreateDomain("root");
        const MemoryDomainId leaf = ledger->CreateDomain("leaf", root);
        auto session = MakeUnique<TrackedMemorySession>(storage.Context(), *ledger, parent.Context());
        NOVA_CHECK(context, static_cast<bool>(session));
        if (!session) {
            return;
        }

        void* owned = session->AllocateOwned(leaf, 64u, 16u, 10u);
        NOVA_CHECK(context, owned != nullptr);
        parent.refuseRelease = true;
        NOVA_CHECK(context, session->ReleaseOwned(leaf, owned, 64u, 16u, 20u));
        report->Reset();
        report->SyncFromSession(*ledger, *session, *snap);
        NOVA_CHECK(context, report->GlobalTrusted() && report->GlobalRetainedBlockCount() == 1u);
        NOVA_CHECK(context, report->GlobalRefusedFreeRetryCount() == 1u);
        NOVA_CHECK(context, !report->IsAllClean());

        parent.refuseRelease = false;
        NOVA_CHECK(context, session->DrainRetained(30u));
        report->SyncFromSession(*ledger, *session, *snap);
        NOVA_CHECK(context, report->GlobalTrusted() && report->GlobalRetainedBlockCount() == 0u);
        NOVA_CHECK(context, report->GlobalActiveBytes() == 0u && report->IsAllClean());

        NOVA_CHECK(context, report->MarkDomainUntrusted(leaf));
        NOVA_CHECK(context, !report->GlobalTrusted() && !report->DomainEntry(leaf).trusted);
        NOVA_CHECK(context, !report->IsAllClean());

        session.Reset();
        ledger.Reset();
        NOVA_CHECK(context, parent.heap.ActiveCount() == 0u);
    }

    snap.Reset();
    report.Reset();
    NOVA_CHECK(context, storage.ActiveCount() == 0u);
}

struct ConcurrentSyncSharedState {
    MemoryAccounting::HistogramStorage histograms{};
    MemoryAccounting ledger{histograms};
    HeapAllocator parent{};
    TrackedMemorySession* session = nullptr;
    MemoryDomainId root = kInvalidMemoryDomain;
    MemoryDomainId left = kInvalidMemoryDomain;
    MemoryDomainId right = kInvalidMemoryDomain;
    std::atomic<uint32_t> started{0};
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> workerOps{0};
};

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
void ConcurrentSyncWorkerProc(ConcurrentSyncSharedState* state) noexcept {
    state->started.fetch_add(1u, std::memory_order_acq_rel);
    while (!state->stop.load(std::memory_order_acquire)) {
        void* a = state->session->Allocate(state->left, 64u, 16u, 1u);
        void* b = state->session->Allocate(state->right, 128u, 16u, 2u);
        if (a != nullptr) {
            if (state->session->Release(state->left, a, 64u, 16u, 3u) == TrackedRelease::Rejected) {
                (void)state->session->Release(state->left, a, 64u, 16u, 3u);
            }
        }
        if (b != nullptr) {
            if (state->session->Release(state->right, b, 128u, 16u, 4u) == TrackedRelease::Rejected) {
                (void)state->session->Release(state->right, b, 128u, 16u, 4u);
            }
        }
        state->workerOps.fetch_add(1u, std::memory_order_relaxed);
    }
}
#endif

void ResidencyConcurrentSyncZeroTearsD03(TestContext& context) {
    // D-03: SyncFromSession must derive all counters from one atomic CopySnapshot()
    // so concurrent readers observe 0/20,000 tears across global/root/children.
    HeapAllocator storage;
    auto shared = MakeUnique<ConcurrentSyncSharedState>(storage.Context());
    auto report = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    auto snap = MakeUnique<TrackedMemorySnapshot>(storage.Context());
    NOVA_CHECK(context, shared && report && snap);
    if (!shared || !report || !snap) {
        return;
    }

    shared->root = shared->ledger.CreateDomain("root");
    shared->left = shared->ledger.CreateDomain("left", shared->root);
    shared->right = shared->ledger.CreateDomain("right", shared->root);
    AllocatorContext parent = shared->parent.Context();
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    // Each worker owns its block. Refuse its first release once, independent
    // of scheduling, without a shared retry table.
    parent.state = &shared->parent;
    parent.allocate = [](void* state, size_t bytes, size_t alignment) noexcept -> void* {
        void* ptr = static_cast<HeapAllocator*>(state)->Allocate(bytes, alignment);
        if (ptr) {
            *static_cast<uint8_t*>(ptr) = 0u;
        }
        return ptr;
    };
    parent.deallocate = [](void* state, void* ptr, size_t bytes, size_t alignment) noexcept {
        if (*static_cast<uint8_t*>(ptr) == 0u) {
            *static_cast<uint8_t*>(ptr) = 1u;
            return false;
        }
        return static_cast<HeapAllocator*>(state)->Deallocate(ptr, bytes, alignment);
    };
#endif
    auto session = MakeUnique<TrackedMemorySession>(storage.Context(), shared->ledger, parent);
    NOVA_CHECK(context, static_cast<bool>(session));
    if (!session) {
        return;
    }
    shared->session = session.Get();

    uint64_t tears = 0u;

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    constexpr uint32_t kSyncIterations = 20000u;
    std::thread workers[4]{};
    bool allStarted = true;
    for (size_t i = 0; i < 4u; ++i) {
        workers[i] = std::thread(ConcurrentSyncWorkerProc, shared.Get());
        if (!workers[i].joinable()) {
            allStarted = false;
        }
    }
    NOVA_CHECK(context, allStarted);
    if (allStarted) {
        while (shared->started.load(std::memory_order_acquire) < 4u) {
            std::this_thread::yield();
        }
    }
    for (uint32_t i = 0; i < kSyncIterations; ++i) {
        report->SyncFromSession(shared->ledger, *session, *snap);
        const uint64_t ga = report->GlobalActiveBytes();
        const MemoryDomainResidencyEntry rEntry = report->DomainEntry(shared->root);
        const MemoryDomainResidencyEntry lEntry = report->DomainEntry(shared->left);
        const MemoryDomainResidencyEntry riEntry = report->DomainEntry(shared->right);
        if (ga != rEntry.activeBytes || rEntry.activeBytes != lEntry.activeBytes + riEntry.activeBytes ||
            report->GlobalLiveAllocationCount() != rEntry.liveAllocationCount ||
            rEntry.liveAllocationCount != lEntry.liveAllocationCount + riEntry.liveAllocationCount ||
            report->GlobalHistogram().TotalActiveBytes() != ga ||
            snap->refusedFreeRetryCount != report->GlobalRefusedFreeRetryCount() ||
            snap->refusedFreeRetryCount != rEntry.refusedFreeRetryCount ||
            rEntry.refusedFreeRetryCount != lEntry.refusedFreeRetryCount + riEntry.refusedFreeRetryCount ||
            report->GlobalPeakHighWatermarkBytes() < ga) {
            ++tears;
        }
        report->SyncFromLedger(shared->ledger);
        if (report->GlobalActiveBytes() != report->DomainEntry(shared->root).activeBytes ||
            report->GlobalHistogram().TotalActiveBytes() != report->GlobalActiveBytes()) {
            ++tears;
        }
    }
    if (allStarted) {
        while (shared->workerOps.load(std::memory_order_acquire) == 0u) {
            std::this_thread::yield();
        }
    }
    shared->stop.store(true, std::memory_order_release);
    for (size_t i = 0; i < 4u; ++i) {
        if (workers[i].joinable()) {
            workers[i].join();
        }
    }
    NOVA_CHECK(context, shared->workerOps.load(std::memory_order_acquire) > 0u);
    NOVA_CHECK(context, session->RefusedFreeRetryCount() == 2u * shared->workerOps.load());
#else
    for (uint32_t i = 0; i < 256u; ++i) {
        void* a = session->Allocate(shared->left, 64u, 16u, 1u);
        void* b = session->Allocate(shared->right, 128u, 16u, 2u);
        report->SyncFromSession(shared->ledger, *session, *snap);
        const uint64_t ga = report->GlobalActiveBytes();
        const MemoryDomainResidencyEntry rEntry = report->DomainEntry(shared->root);
        const MemoryDomainResidencyEntry lEntry = report->DomainEntry(shared->left);
        const MemoryDomainResidencyEntry riEntry = report->DomainEntry(shared->right);
        if (ga != rEntry.activeBytes || rEntry.activeBytes != lEntry.activeBytes + riEntry.activeBytes ||
            report->GlobalLiveAllocationCount() != rEntry.liveAllocationCount ||
            rEntry.liveAllocationCount != lEntry.liveAllocationCount + riEntry.liveAllocationCount) {
            ++tears;
        }
        if (a != nullptr) {
            (void)session->Release(shared->left, a, 64u, 16u, 3u);
        }
        if (b != nullptr) {
            (void)session->Release(shared->right, b, 128u, 16u, 4u);
        }
    }
#endif

    NOVA_CHECK(context, tears == 0u);
    report->SyncFromSession(shared->ledger, *session, *snap);
    NOVA_CHECK(context, report->GlobalActiveBytes() == 0u && report->IsAllClean());
    NOVA_CHECK(context, shared->parent.ActiveCount() == 0u && shared->parent.InvalidDeallocationCount() == 0u);

    session.Reset();
    snap.Reset();
    report.Reset();
    shared.Reset();
    NOVA_CHECK(context, storage.ActiveCount() == 0u);
}

void ResidencySyncPeakLiveHighWatermarkD04(TestContext& context) {
    // D-04: SyncFromLedger() and SyncFromSession() must track/preserve monotonic
    // peakLiveAllocationCount high-watermarks and never report 0 after frees when allocs occurred.
    HeapAllocator storage;
    auto ledger = MakeUnique<MemoryAccounting>(storage.Context());
    auto report = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    auto freshReport = MakeUnique<MemoryDomainResidencyReport>(storage.Context());
    auto snap = MakeUnique<TrackedMemorySnapshot>(storage.Context());
    NOVA_CHECK(context, ledger && report && freshReport && snap);
    if (!ledger || !report || !freshReport || !snap) {
        return;
    }

    const MemoryDomainId root = ledger->CreateDomain("root");
    const MemoryDomainId leaf = ledger->CreateDomain("leaf", root);
    const MemoryDomainId audio = ledger->CreateDomain("audio");

    // Empty ledger: peakLiveAllocationCount is 0.
    report->SyncFromLedger(*ledger);
    NOVA_CHECK(context, report->GlobalTotalAllocOps() == 0u);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 0u);
    NOVA_CHECK(context, report->DomainEntry(leaf).peakLiveAllocationCount == 0u);

    // Allocate 3 in leaf + 2 in audio (5 simultaneous live allocations).
    NOVA_CHECK(context, ledger->OnAllocate(leaf, 64u, 64u));
    NOVA_CHECK(context, ledger->OnAllocate(leaf, 64u, 64u));
    NOVA_CHECK(context, ledger->OnAllocate(leaf, 32u, 32u));
    NOVA_CHECK(context, ledger->OnAllocate(audio, 128u, 128u));
    NOVA_CHECK(context, ledger->OnAllocate(audio, 128u, 128u));
    report->SyncFromLedger(*ledger);
    NOVA_CHECK(context, report->GlobalLiveAllocationCount() == 5u);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 5u);
    NOVA_CHECK(context, report->DomainEntry(leaf).peakLiveAllocationCount == 3u);
    NOVA_CHECK(context, report->DomainEntry(root).peakLiveAllocationCount == 3u);
    NOVA_CHECK(context, report->DomainEntry(audio).peakLiveAllocationCount == 2u);

    // Free all 5 allocations -> live drops to 0, monotonic peak high-watermarks MUST persist!
    NOVA_CHECK(context, ledger->OnFree(leaf, 64u, 64u));
    NOVA_CHECK(context, ledger->OnFree(leaf, 64u, 64u));
    NOVA_CHECK(context, ledger->OnFree(leaf, 32u, 32u));
    NOVA_CHECK(context, ledger->OnFree(audio, 128u, 128u));
    NOVA_CHECK(context, ledger->OnFree(audio, 128u, 128u));
    report->SyncFromLedger(*ledger);
    NOVA_CHECK(context, report->GlobalActiveBytes() == 0u && report->GlobalLiveAllocationCount() == 0u);
    NOVA_CHECK(context, report->GlobalTotalAllocOps() == 5u);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 5u);
    NOVA_CHECK(context, report->DomainEntry(leaf).peakLiveAllocationCount == 3u);
    NOVA_CHECK(context, report->DomainEntry(root).peakLiveAllocationCount == 3u);
    NOVA_CHECK(context, report->DomainEntry(audio).peakLiveAllocationCount == 2u);

    // A brand-new report syncing AFTER all allocations are freed must never report peakLive == 0
    // when totalAllocOps > 0 (enforces exact mathematical lower bound >= 1).
    freshReport->SyncFromLedger(*ledger);
    NOVA_CHECK(context, freshReport->GlobalTotalAllocOps() == 5u);
    NOVA_CHECK(context, freshReport->GlobalPeakHighWatermarkBytes() == 416u);
    NOVA_CHECK(context, freshReport->GlobalLiveAllocationCount() == 0u);
    NOVA_CHECK(context, freshReport->GlobalPeakLiveAllocationCount() >= 1u);
    NOVA_CHECK(context, freshReport->DomainEntry(leaf).peakLiveAllocationCount >= 1u);
    NOVA_CHECK(context, freshReport->DomainEntry(audio).peakLiveAllocationCount >= 1u);

    // Verify SyncFromSession preserves monotonic peakLiveAllocationCount across live -> drained.
    HeapAllocator parent;
    auto sessionLedger = MakeUnique<MemoryAccounting>(storage.Context());
    NOVA_CHECK(context, static_cast<bool>(sessionLedger));
    if (!sessionLedger) {
        return;
    }
    const MemoryDomainId sRoot = sessionLedger->CreateDomain("s_root");
    const MemoryDomainId sLeaf = sessionLedger->CreateDomain("s_leaf", sRoot);
    auto session = MakeUnique<TrackedMemorySession>(storage.Context(), *sessionLedger, parent.Context());
    NOVA_CHECK(context, static_cast<bool>(session));
    if (!session) {
        return;
    }

    // Switching report to a different empty ledger resets stale peak cleanly.
    report->SyncFromSession(*sessionLedger, *session, *snap);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 0u);

    void* b1 = session->Allocate(sLeaf, 64u, 16u, 1u);
    void* b2 = session->Allocate(sLeaf, 32u, 16u, 2u);
    void* b3 = session->Allocate(sLeaf, 16u, 16u, 3u);
    NOVA_CHECK(context, b1 != nullptr && b2 != nullptr && b3 != nullptr);
    report->SyncFromSession(*sessionLedger, *session, *snap);
    NOVA_CHECK(context, report->GlobalLiveAllocationCount() == 3u);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 3u);

    NOVA_CHECK(context, session->Release(sLeaf, b1, 64u, 16u, 4u) == TrackedRelease::Released);
    NOVA_CHECK(context, session->Release(sLeaf, b2, 32u, 16u, 5u) == TrackedRelease::Released);
    NOVA_CHECK(context, session->Release(sLeaf, b3, 16u, 16u, 6u) == TrackedRelease::Released);
    report->SyncFromSession(*sessionLedger, *session, *snap);
    NOVA_CHECK(context, report->GlobalLiveAllocationCount() == 0u);
    NOVA_CHECK(context, report->GlobalPeakLiveAllocationCount() == 3u);
    NOVA_CHECK(context, report->DomainEntry(sLeaf).peakLiveAllocationCount == 3u);
    NOVA_CHECK(context, report->IsAllClean());

    // Fresh report syncing after session drain also never reports peakLive == 0.
    freshReport->Reset();
    freshReport->SyncFromSession(*sessionLedger, *session, *snap);
    NOVA_CHECK(context, freshReport->GlobalTotalAllocOps() == 3u);
    NOVA_CHECK(context, freshReport->GlobalPeakHighWatermarkBytes() == 112u);
    NOVA_CHECK(context, freshReport->GlobalPeakLiveAllocationCount() >= 1u);

    session.Reset();
    sessionLedger.Reset();
    snap.Reset();
    freshReport.Reset();
    report.Reset();
    ledger.Reset();
    NOVA_CHECK(context, parent.ActiveCount() == 0u && storage.ActiveCount() == 0u);
}

struct LedgerStressState {
    MemoryAccounting ledger{};
    MemoryDomainId root = kInvalidMemoryDomain;
    MemoryDomainId left = kInvalidMemoryDomain;
    MemoryDomainId right = kInvalidMemoryDomain;
    std::atomic<uint32_t> started{0u};
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> leftOps{0u};
    std::atomic<uint64_t> rightOps{0u};
    std::atomic<uint64_t> failures{0u};
};

#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
void LedgerStressWorkerProc(LedgerStressState* statePtr, uint32_t workerIndex) noexcept {
    LedgerStressState& state = *statePtr;
    const bool isLeft = (workerIndex & 1u) == 0u;
    const MemoryDomainId domain = isLeft ? state.left : state.right;
    state.started.fetch_add(1u, std::memory_order_acq_rel);
    uint32_t iter = 0u;
    while (!state.stop.load(std::memory_order_acquire)) {
        const uint64_t req = 16u + ((iter + workerIndex * 7u) & 63u);
        const uint64_t res = (req + 15u) & ~UINT64_C(15);
        if (!state.ledger.OnAllocate(domain, req, res)) {
            state.failures.fetch_add(1u, std::memory_order_relaxed);
            break;
        }
        if ((iter & 3u) == 0u) {
            if (!state.ledger.OnFree(domain, req, res, true) ||
                !state.ledger.OnPendingFreeReleased(domain, res)) {
                state.failures.fetch_add(1u, std::memory_order_relaxed);
                break;
            }
        } else {
            if (!state.ledger.OnFree(domain, req, res, false)) {
                state.failures.fetch_add(1u, std::memory_order_relaxed);
                break;
            }
        }
        if (isLeft) {
            state.leftOps.fetch_add(1u, std::memory_order_relaxed);
        } else {
            state.rightOps.fetch_add(1u, std::memory_order_relaxed);
        }
        ++iter;
    }
}
#endif

void AccountingZeroByteUnderflowAndConcurrentCopy(TestContext& context) {
    // 1. Out-of-range domain IDs and zero-byte mismatched/double free rejection.
    MemoryAccounting ledger;
    const MemoryDomainId root = ledger.CreateDomain("root");
    const MemoryDomainId child = ledger.CreateDomain("child", root);
    NOVA_CHECK(context, root == 0u && child == 1u);

    const MemoryDomainId invalidIds[] = {
        2u,
        static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains),
        static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains + 7u),
        UINT32_C(0x80000000),
        kInvalidMemoryDomain,
    };
    for (size_t i = 0; i < sizeof(invalidIds) / sizeof(invalidIds[0]); ++i) {
        const MemoryDomainId bad = invalidIds[i];
        NOVA_CHECK(context, !ledger.OnAllocate(bad, 16u, 16u));
        NOVA_CHECK(context, !ledger.OnFree(bad, 0u, 0u, false));
        NOVA_CHECK(context, !ledger.OnPendingFreeReleased(bad, 0u));
        NOVA_CHECK(context, !ledger.OnFailure(bad, 16u, 16u));
        NOVA_CHECK(context, ledger.ParentOf(bad) == kInvalidMemoryDomain);
        NOVA_CHECK(context, strcmp(ledger.NameOf(bad), "") == 0);
        NOVA_CHECK(context, ledger.Stats(bad).allocationCount == 0u);
    }

    // Fresh domain: zero-byte free must be rejected and must not inflate releaseCount.
    NOVA_CHECK(context, !ledger.OnFree(child, 0u, 0u, false));
    NOVA_CHECK(context, !ledger.OnFree(child, 0u, 0u, true));
    NOVA_CHECK(context, ledger.Stats(child).releaseCount == 0u && ledger.Stats(root).releaseCount == 0u);

    // Legitimate 0-byte allocate/free pair succeeds once; second free is rejected.
    NOVA_CHECK(context, ledger.OnAllocate(child, 0u, 0u));
    NOVA_CHECK(context, ledger.OnFree(child, 0u, 0u, false));
    NOVA_CHECK(context, !ledger.OnFree(child, 0u, 0u, false));
    NOVA_CHECK(context, ledger.Stats(child).allocationCount == 1u && ledger.Stats(child).releaseCount == 1u);
    NOVA_CHECK(context, ledger.Stats(root).allocationCount == 1u && ledger.Stats(root).releaseCount == 1u);

    // Split non-zero byte frees remain compatible with existing debit-fault tests.
    NOVA_CHECK(context, ledger.OnAllocate(child, 64u, 64u));
    NOVA_CHECK(context, ledger.OnFree(child, 1u, 1u, false));
    NOVA_CHECK(context, ledger.OnFree(child, 63u, 63u, false));
    NOVA_CHECK(context, ledger.Global().activeBytes == 0u && ledger.Global().reservedBytes == 0u);

    // 2. Multi-threaded stress: concurrent alloc/free vs copy-construction & copy-assignment.
    HeapAllocator storage;
    auto state = MakeUnique<LedgerStressState>(storage.Context());
    auto assigned = MakeUnique<MemoryAccounting>(storage.Context());
    NOVA_CHECK(context, state && assigned);
    if (!state || !assigned) {
        return;
    }
    state->root = state->ledger.CreateDomain("stress_root");
    state->left = state->ledger.CreateDomain("stress_left", state->root);
    state->right = state->ledger.CreateDomain("stress_right", state->root);

    auto checkSnapshotConsistent = [&](const MemoryAccounting& snap) noexcept -> bool {
        const MemoryGlobalStats g = snap.Global();
        const MemoryDomainStats r = snap.Stats(state->root);
        const MemoryDomainStats l = snap.Stats(state->left);
        const MemoryDomainStats ri = snap.Stats(state->right);
        return g.activeBytes == r.activeBytes && g.reservedBytes == r.reservedBytes &&
               g.requestedBytes == r.requestedBytes && g.pendingFreeBytes == r.pendingFreeBytes &&
               g.reservedBytes == g.activeBytes + g.pendingFreeBytes &&
               r.activeBytes == l.activeBytes + ri.activeBytes &&
               r.reservedBytes == l.reservedBytes + ri.reservedBytes &&
               r.pendingFreeBytes == l.pendingFreeBytes + ri.pendingFreeBytes &&
               r.allocationCount == l.allocationCount + ri.allocationCount &&
               r.releaseCount == l.releaseCount + ri.releaseCount &&
               g.peakActiveBytes >= g.activeBytes && r.peakActiveBytes >= r.activeBytes &&
               l.peakActiveBytes >= l.activeBytes && ri.peakActiveBytes >= ri.activeBytes &&
               g.peakActiveBytes <= l.peakActiveBytes + ri.peakActiveBytes;
    };

    uint64_t tears = 0u;
#if !defined(__EMSCRIPTEN__) || defined(__EMSCRIPTEN_PTHREADS__)
    std::thread workers[4]{};
    bool allStarted = true;
    for (size_t i = 0; i < 4u; ++i) {
        workers[i] = std::thread(LedgerStressWorkerProc, state.Get(), static_cast<uint32_t>(i));
        if (!workers[i].joinable()) {
            allStarted = false;
        }
    }
    NOVA_CHECK(context, allStarted);
    if (allStarted) {
        while (state->started.load(std::memory_order_acquire) < 4u) {
            std::this_thread::yield();
        }
    }
    for (uint32_t i = 0; i < 8000u; ++i) {
        MemoryAccounting copy(state->ledger);
        if (!checkSnapshotConsistent(copy)) {
            ++tears;
        }
        *assigned = state->ledger;
        if (!checkSnapshotConsistent(*assigned)) {
            ++tears;
        }
    }
    if (allStarted) {
        while ((state->leftOps.load(std::memory_order_acquire) == 0u ||
                state->rightOps.load(std::memory_order_acquire) == 0u) &&
               state->failures.load(std::memory_order_acquire) == 0u) {
            std::this_thread::yield();
        }
    }
    state->stop.store(true, std::memory_order_release);
    for (size_t i = 0; i < 4u; ++i) {
        if (workers[i].joinable()) {
            workers[i].join();
        }
    }
#else
    for (uint32_t i = 0; i < 256u; ++i) {
        NOVA_CHECK(context, state->ledger.OnAllocate(state->left, 32u, 32u));
        NOVA_CHECK(context, state->ledger.OnAllocate(state->right, 48u, 48u));
        MemoryAccounting copy(state->ledger);
        if (!checkSnapshotConsistent(copy)) {
            ++tears;
        }
        *assigned = state->ledger;
        if (!checkSnapshotConsistent(*assigned)) {
            ++tears;
        }
        NOVA_CHECK(context, state->ledger.OnFree(state->left, 32u, 32u, false));
        NOVA_CHECK(context, state->ledger.OnFree(state->right, 48u, 48u, false));
        state->leftOps.fetch_add(1u, std::memory_order_relaxed);
        state->rightOps.fetch_add(1u, std::memory_order_relaxed);
    }
#endif

    NOVA_CHECK(context, tears == 0u);
    NOVA_CHECK(context, state->failures.load(std::memory_order_acquire) == 0u);
    const uint64_t lOps = state->leftOps.load(std::memory_order_acquire);
    const uint64_t rOps = state->rightOps.load(std::memory_order_acquire);
    NOVA_CHECK(context, lOps > 0u && rOps > 0u);
    const MemoryGlobalStats finalGlobal = state->ledger.Global();
    const MemoryDomainStats finalRoot = state->ledger.Stats(state->root);
    const MemoryDomainStats finalLeft = state->ledger.Stats(state->left);
    const MemoryDomainStats finalRight = state->ledger.Stats(state->right);
    NOVA_CHECK(context, finalGlobal.activeBytes == 0u && finalGlobal.reservedBytes == 0u &&
                            finalGlobal.pendingFreeBytes == 0u && finalGlobal.peakActiveBytes > 0u);
    NOVA_CHECK(context, finalLeft.allocationCount == lOps && finalLeft.releaseCount == lOps);
    NOVA_CHECK(context, finalRight.allocationCount == rOps && finalRight.releaseCount == rOps);
    NOVA_CHECK(context, finalRoot.allocationCount == lOps + rOps && finalRoot.releaseCount == lOps + rOps);

    assigned.Reset();
    state.Reset();
    NOVA_CHECK(context, storage.ActiveCount() == 0u);
}

void DomainBoundAllocatorHardeningEdgeCases(TestContext& context) {
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    MemoryAccounting ledger;
    const MemoryDomainId root = ledger.CreateDomain("dba_root");
    const MemoryDomainId domA = ledger.CreateDomain("dba_a", root);
    const MemoryDomainId domB = ledger.CreateDomain("dba_b", root);

    // Out-of-range domain allocators yield invalid contexts and reject operations cleanly.
    DomainBoundAllocator badMax(ledger, static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains));
    DomainBoundAllocator badUnreg(ledger, 3u);
    DomainBoundAllocator badInvalid(ledger, kInvalidMemoryDomain);
    NOVA_CHECK(context, !badMax.Context().IsValid() && !badUnreg.Context().IsValid() && !badInvalid.Context().IsValid());
    NOVA_CHECK(context, badMax.Allocate(32u, 16u) == nullptr && badUnreg.Allocate(32u, 16u) == nullptr &&
                            badInvalid.Allocate(32u, 16u) == nullptr);

    DomainBoundAllocator allocA(ledger, domA);
    DomainBoundAllocator allocB(ledger, domB);
    NOVA_CHECK(context, allocA.Context().IsValid() && allocB.Context().IsValid());

    // Size-0 allocations, alignment guarantees, overflow/invalid-alignment OOM paths.
    NOVA_CHECK(context, allocA.Allocate(16u, 0u) == nullptr);
    NOVA_CHECK(context, allocA.Allocate(16u, 3u) == nullptr);
    NOVA_CHECK(context, allocA.Allocate(SIZE_MAX, 16u) == nullptr);
    NOVA_CHECK(context, allocA.Allocate(SIZE_MAX - 7u, 16u) == nullptr);
    NOVA_CHECK(context, allocA.Failures() == 4u && allocA.ActiveBlocks() == 0u);

    const size_t alignments[] = {1u, 2u, 4u, 8u, 16u, 64u, 256u};
    for (size_t i = 0; i < sizeof(alignments) / sizeof(alignments[0]); ++i) {
        const size_t align = alignments[i];
        void* p0 = allocA.Allocate(0u, align);
        NOVA_CHECK(context, p0 != nullptr);
        if (p0 != nullptr) {
            const uintptr_t addr = reinterpret_cast<uintptr_t>(p0);
            NOVA_CHECK(context, (addr & (align - 1u)) == 0u);
            NOVA_CHECK(context, allocA.ActiveRequestedBytes() == 0u &&
                                    allocA.ActiveReservedBytes() == DomainBoundAllocator::ReservedSizeFor(0u, align));
            NOVA_CHECK(context, !allocA.Deallocate(p0, 1u, align));
            NOVA_CHECK(context, !allocA.Deallocate(p0, 0u, align * 2u));
            NOVA_CHECK(context, allocA.Deallocate(p0, 0u, align));
        }
    }
    NOVA_CHECK(context, allocA.IsClean());

    // Misaligned pointer with alignment=1 must be rejected without touching out-of-bounds memory.
    void* byteAligned = allocA.Allocate(32u, 1u);
    NOVA_CHECK(context, byteAligned != nullptr);
    if (byteAligned != nullptr) {
        void* shifted = static_cast<unsigned char*>(byteAligned) + 1u;
        const uint64_t invalidBefore = allocA.InvalidFreeCount();
        NOVA_CHECK(context, !allocA.Deallocate(shifted, 32u, 1u));
        NOVA_CHECK(context, !allocA.MarkDeferredFree(shifted, 32u, 1u));
        NOVA_CHECK(context, !allocA.CompleteDeferredFree(shifted, 32u, 1u));
        NOVA_CHECK(context, allocA.InvalidFreeCount() == invalidBefore + 3u);
        NOVA_CHECK(context, allocA.Deallocate(byteAligned, 32u, 1u));
    }

    // Realloc pattern: grow from 32B to 128B preserving payload, and failed grow keeps old block intact.
    void* oldBuf = allocA.Allocate(32u, 16u);
    NOVA_CHECK(context, oldBuf != nullptr);
    if (oldBuf != nullptr) {
        memset(oldBuf, 0x5A, 32u);
        NOVA_CHECK(context, allocA.Allocate(SIZE_MAX, 16u) == nullptr);
        NOVA_CHECK(context, allocA.ActiveBlocks() == 1u && allocA.ActiveRequestedBytes() == 32u);
        void* newBuf = allocA.Allocate(128u, 32u);
        NOVA_CHECK(context, newBuf != nullptr);
        if (newBuf != nullptr) {
            memcpy(newBuf, oldBuf, 32u);
            NOVA_CHECK(context, allocA.Deallocate(oldBuf, 32u, 16u));
            const unsigned char* bytes = static_cast<const unsigned char*>(newBuf);
            bool preserved = true;
            for (size_t i = 0; i < 32u; ++i) {
                if (bytes[i] != 0x5Au) {
                    preserved = false;
                }
            }
            NOVA_CHECK(context, preserved);
            NOVA_CHECK(context, allocA.Deallocate(newBuf, 128u, 32u));
        } else {
            NOVA_CHECK(context, allocA.Deallocate(oldBuf, 32u, 16u));
        }
    }
    NOVA_CHECK(context, allocA.IsClean());

    // Cross-domain MarkDeferredFree and CompleteDeferredFree must increment CrossDomainFreeCount.
    void* blk = allocA.Allocate(64u, 16u);
    NOVA_CHECK(context, blk != nullptr);
    if (blk != nullptr) {
        const uint64_t bCross0 = allocB.CrossDomainFreeCount();
        const uint64_t bInvalid0 = allocB.InvalidFreeCount();
        NOVA_CHECK(context, !allocB.MarkDeferredFree(blk, 64u, 16u));
        NOVA_CHECK(context, allocB.CrossDomainFreeCount() == bCross0 + 1u);
        NOVA_CHECK(context, allocB.InvalidFreeCount() == bInvalid0);
        NOVA_CHECK(context, allocA.ActiveBlocks() == 1u && allocA.PendingFreeBlocks() == 0u);

        NOVA_CHECK(context, allocA.MarkDeferredFree(blk, 64u, 16u));
        NOVA_CHECK(context, !allocB.CompleteDeferredFree(blk, 64u, 16u));
        NOVA_CHECK(context, allocB.CrossDomainFreeCount() == bCross0 + 2u);
        NOVA_CHECK(context, allocB.InvalidFreeCount() == bInvalid0);
        NOVA_CHECK(context, allocA.PendingFreeBlocks() == 1u);

        NOVA_CHECK(context, allocA.CompleteDeferredFree(blk, 64u, 16u));
    }

    // Ledger-rejected MarkDeferredFree and CompleteDeferredFree must increment InvalidFreeCount.
    void* blk2 = allocA.Allocate(64u, 16u);
    NOVA_CHECK(context, blk2 != nullptr);
    if (blk2 != nullptr) {
        const uint64_t aInvalid0 = allocA.InvalidFreeCount();
        NOVA_CHECK(context, ledger.OnFree(root, 64u, 64u, false));
        NOVA_CHECK(context, !allocA.MarkDeferredFree(blk2, 64u, 16u));
        NOVA_CHECK(context, allocA.InvalidFreeCount() == aInvalid0 + 1u);
        NOVA_CHECK(context, ledger.OnAllocate(root, 64u, 64u));
        NOVA_CHECK(context, allocA.MarkDeferredFree(blk2, 64u, 16u));

        NOVA_CHECK(context, ledger.OnPendingFreeReleased(root, 64u));
        NOVA_CHECK(context, !allocA.CompleteDeferredFree(blk2, 64u, 16u));
        NOVA_CHECK(context, allocA.InvalidFreeCount() == aInvalid0 + 2u);
        NOVA_CHECK(context, ledger.OnAllocate(root, 64u, 64u));
        NOVA_CHECK(context, ledger.OnFree(root, 64u, 64u, true));
        NOVA_CHECK(context, allocA.CompleteDeferredFree(blk2, 64u, 16u));
    }
    NOVA_CHECK(context, allocA.IsClean() && allocB.IsClean() && ledger.Global().reservedBytes == 0u);
#else
    (void)context;
#endif
}

class HostTrimHardeningPool final : public IReclaimableMemoryPool {
public:
    HostTrimHardeningPool(const char* name, MemoryDomainId domain, uint64_t resident) noexcept
        : m_name(name), m_domain(domain), m_resident(resident) {}

    void SetInvalidStatusMode(bool enable) noexcept { m_returnInvalidStatus = enable; }
    void SetReenterActions(HostMemoryTrimCoordinator* coord, IReclaimableMemoryPool* extraPool,
                           TrimPoolHandle protectHandle) noexcept {
        m_coord = coord;
        m_extraPool = extraPool;
        m_protectHandle = protectHandle;
    }

    [[nodiscard]] uint32_t TrimCalls() const noexcept { return m_trimCalls; }
    [[nodiscard]] bool SawRegisterRejected() const noexcept { return m_registerRejected; }
    [[nodiscard]] bool SawTrimAllRejected() const noexcept { return m_trimAllRejected; }

    [[nodiscard]] const char* PoolName() const noexcept override { return m_name; }
    [[nodiscard]] MemoryDomainId Domain() const noexcept override { return m_domain; }
    [[nodiscard]] uint64_t ResidentBytes() const noexcept override { return m_resident; }
    [[nodiscard]] uint64_t ReclaimableBytes() const noexcept override { return m_resident; }
    [[nodiscard]] bool IsPinnedOrInFlight() const noexcept override { return false; }

    [[nodiscard]] MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept override {
        ++m_trimCalls;
        if (m_coord != nullptr) {
            if (m_extraPool != nullptr) {
                m_registerRejected = !m_coord->RegisterPool(m_extraPool, kTrimPriorityLow).IsValid();
            }
            const MemoryTrimResult nestedAll = m_coord->TrimAllReclaimableMemory();
            m_trimAllRejected = (nestedAll.reclaimedBytes == 0u && nestedAll.failedPools == 1u);
            if (m_protectHandle.IsValid()) {
                (void)m_coord->BeginPoolInFlight(m_protectHandle);
            }
        }
        MemoryPoolTrimOutcome out{};
        if (m_returnInvalidStatus) {
            out.status = static_cast<MemoryPoolTrimStatus>(99u);
            out.residentBytesAfter = m_resident;
            return out;
        }
        const uint64_t reclaimed = targetBytes < m_resident ? targetBytes : m_resident;
        m_resident -= reclaimed;
        out.status = MemoryPoolTrimStatus::Trimmed;
        out.reclaimedBytes = reclaimed;
        out.residentBytesAfter = m_resident;
        return out;
    }

private:
    const char* m_name = "";
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    uint64_t m_resident = 0u;
    uint32_t m_trimCalls = 0u;
    bool m_returnInvalidStatus = false;
    HostMemoryTrimCoordinator* m_coord = nullptr;
    IReclaimableMemoryPool* m_extraPool = nullptr;
    TrimPoolHandle m_protectHandle{};
    bool m_registerRejected = false;
    bool m_trimAllRejected = false;
};

void HostMemoryTrimLeasesReentrancyAndUnknownStatus(TestContext& context) {
    HostMemoryTrimCoordinator coord;
    HostTrimHardeningPool highPool("high", 0u, 4096u);
    HostTrimHardeningPool midPool("mid", 1u, 4096u);
    HostTrimHardeningPool badStatusPool("bad_status", 2u, 4096u);
    HostTrimHardeningPool extraPool("extra", 3u, 4096u);
    badStatusPool.SetInvalidStatusMode(true);

    const TrimPoolHandle hHigh = coord.RegisterPool(&highPool, kTrimPriorityHigh);
    const TrimPoolHandle hMid = coord.RegisterPool(&midPool, kTrimPriorityNormal);
    const TrimPoolHandle hBad = coord.RegisterPool(&badStatusPool, kTrimPriorityLow);
    NOVA_CHECK(context, hHigh.IsValid() && hMid.IsValid() && hBad.IsValid());

    // Nested active leases protect midPool until every lease ends.
    NOVA_CHECK(context, coord.BeginPoolInFlight(hMid));
    NOVA_CHECK(context, coord.BeginPoolInFlight(hMid));
    NOVA_CHECK(context, coord.EndPoolInFlight(hMid));
    NOVA_CHECK(context, coord.IsPoolPinnedOrInFlight(hMid));
    NOVA_CHECK(context, !coord.UnregisterPool(hMid));
    NOVA_CHECK(context, coord.EndPoolInFlight(hMid));
    NOVA_CHECK(context, !coord.IsPoolPinnedOrInFlight(hMid));

    // Mid-trim callback: reentrant RegisterPool & TrimAllReclaimableMemory rejected,
    // acquiring a lease on midPool skips midPool within the same pass, and unknown
    // MemoryPoolTrimStatus from badStatusPool is counted as a failure.
    highPool.SetReenterActions(&coord, &extraPool, hMid);
    const MemoryTrimResult res = coord.TrimAllReclaimableMemory();
    NOVA_CHECK(context, highPool.SawRegisterRejected());
    NOVA_CHECK(context, highPool.SawTrimAllRejected());
    NOVA_CHECK(context, res.reclaimedBytes == 4096u);
    NOVA_CHECK(context, res.trimmedPools == 1u);
    NOVA_CHECK(context, res.skippedPinnedPools == 1u && midPool.TrimCalls() == 0u);
    NOVA_CHECK(context, res.failedPools == 1u && coord.TotalFailedPools() == 1u);
    NOVA_CHECK(context, res.remainingResidentBytes == 8192u);

    // Release lease acquired during trim and reclaim midPool.
    NOVA_CHECK(context, coord.EndPoolInFlight(hMid));
    badStatusPool.SetInvalidStatusMode(false);
    const MemoryTrimResult res2 = coord.TrimAllReclaimableMemory();
    NOVA_CHECK(context, res2.reclaimedBytes == 8192u && res2.failedPools == 0u && res2.remainingResidentBytes == 0u);
    NOVA_CHECK(context, coord.UnregisterPool(hHigh) && coord.UnregisterPool(hMid) && coord.UnregisterPool(hBad));
}

void HashDeterminismSeedsNullAndRotateEdgeCases(TestContext& context) {
    // RotateLeft64 must handle 0 and >= 64 shift counts without UB (including constexpr).
    constexpr uint64_t kPattern = UINT64_C(0x0123456789ABCDEF);
    static_assert(RotateLeft64(kPattern, 0u) == kPattern);
    static_assert(RotateLeft64(kPattern, 64u) == kPattern);
    static_assert(RotateLeft64(kPattern, 65u) == RotateLeft64(kPattern, 1u));
    static_assert(RotateLeft64(kPattern, 128u) == kPattern);
    NOVA_CHECK(context, RotateLeft64(kPattern, 0u) == kPattern);
    NOVA_CHECK(context, RotateLeft64(kPattern, 64u) == kPattern);
    NOVA_CHECK(context, RotateLeft64(kPattern, 65u) == RotateLeft64(kPattern, 1u));

    // Null pointer with non-zero length must behave consistently as empty (0 bytes)
    // across both Fnv1a64 and Hash64, matching length-0 non-null pointers for all seeds.
    NOVA_CHECK(context, Fnv1a64(nullptr, 0u) == kFnvOffsetBasis64);
    NOVA_CHECK(context, Fnv1a64(nullptr, 16u) == kFnvOffsetBasis64);
    const uint64_t seeds[] = {0u, 1u, 42u, UINT64_C(0xDEADBEEFCAFEBABE), UINT64_MAX};
    for (size_t i = 0; i < sizeof(seeds) / sizeof(seeds[0]); ++i) {
        const uint64_t seed = seeds[i];
        const uint64_t emptyPtr = Hash64("", 0u, seed);
        NOVA_CHECK(context, Hash64(nullptr, 0u, seed) == emptyPtr);
        NOVA_CHECK(context, Hash64(nullptr, 16u, seed) == emptyPtr);
        NOVA_CHECK(context, Hash64(StringView(), seed) == emptyPtr);
    }
    NOVA_CHECK(context, Hash64("", 0u, 0u) == UINT64_C(18245329596460922824));
    NOVA_CHECK(context, Hash64(nullptr, 16u, 0u) == UINT64_C(18245329596460922824));
    NOVA_CHECK(context, Hash64("hello", 5u, 0u) == UINT64_C(8598028013266430258));
    NOVA_CHECK(context, Hash64("hello", 5u, 42u) == UINT64_C(2054570879657029220));
    NOVA_CHECK(context, Hash64("", 0u, 0u) != Hash64("", 0u, 1u));
    NOVA_CHECK(context, Hash64("", 0u, 1u) != Hash64("", 0u, UINT64_MAX));

    // Unaligned input invariance across all stripe/tail boundaries (0..72 bytes) and seeds.
    alignas(16) unsigned char baseBuf[80]{};
    for (size_t i = 0; i < 72u; ++i) {
        baseBuf[i] = static_cast<unsigned char>((i * 53u + 17u) & 0xFFu);
    }
    const size_t lengths[] = {0u, 1u, 3u, 4u, 5u, 7u, 8u, 9u, 15u, 16u, 31u, 32u, 33u, 63u, 64u, 72u};
    for (size_t shift = 1u; shift <= 7u; ++shift) {
        unsigned char shifted[80]{};
        memcpy(shifted + shift, baseBuf, 72u);
        for (size_t li = 0; li < sizeof(lengths) / sizeof(lengths[0]); ++li) {
            const size_t len = lengths[li];
            NOVA_CHECK(context, Hash64(baseBuf, len, 0u) == Hash64(shifted + shift, len, 0u));
            NOVA_CHECK(context, Hash64(baseBuf, len, UINT64_C(0x123456789ABCDEF0)) ==
                                    Hash64(shifted + shift, len, UINT64_C(0x123456789ABCDEF0)));
            NOVA_CHECK(context, Fnv1a64(baseBuf, len) == Fnv1a64(shifted + shift, len));
        }
    }
}

} // namespace

void RunAccountingTests(TestContext& context) {
    RunCase(context, "STAT-01 per-domain accounting and parent rollup", DomainAccountingParentRollup);
    RunCase(context, "STAT-02 same-instant global peak and deferred reload", SameInstantGlobalPeakAndDeferredReload);
    RunCase(context, "STAT-02 overflow/underflow rejection leaves state intact", AccountingOverflowUnderflowNoMutation);
    RunCase(context, "STAT-03 preallocated failure diagnostics", FailureDiagnosticsPreallocated);
    RunCase(context, "STAT-04 atomic backoff lock quiescent copy and tracked session", AccountingLockQuiescentCopyAndSession);
    RunCase(context, "C02-HIST-01 size-class histogram boundaries and high-watermark persistence",
            SizeClassHistogramBoundariesAndPeakPersistence);
    RunCase(context, "C02-RES-02 per-domain residency attribution and same-instant peak",
            DomainResidencyAttributionAndSameInstantPeak);
    RunCase(context, "C02-RES-03 tracked session and host-owned refused-free retry sync",
            ResidencySyncFromTrackedSessionAndHostOwnedAllocator);
    RunCase(context, "C02-TRIM-01 multi-pool priority trim, pinned skip and partial reclaim",
            HostMemoryTrimPriorityPinnedAndPartialReclaim);
    RunCase(context, "C02-TRIM-02 refused host-return retry honesty and recovery",
            HostMemoryTrimRefusedHostReturnHonestyAndRecovery);
    RunCase(context, "C02-TRIM-03 coordinator capacity, generational handles and reentrancy",
            HostMemoryTrimLifecycleCapacityAndReentrancy);
    RunCase(context, "CORE13-D01 invalid and unregistered domain residency entry is untrusted",
            ResidencyInvalidDomainUntrustedD01);
    RunCase(context, "CORE13-D02 SyncFromSession respects frozen trust samples and IsAllClean",
            ResidencySyncTrustFrozenAndCleanlinessD02);
    RunCase(context, "CORE13-D03 concurrent multi-thread SyncFromSession zero-tear consistency",
            ResidencyConcurrentSyncZeroTearsD03);
    RunCase(context, "CORE13-D04 SyncFromLedger and SyncFromSession monotonic peakLiveAllocationCount",
            ResidencySyncPeakLiveHighWatermarkD04);
    RunCase(context, "R7-ACCT-01 zero-byte underflow, out-of-range domain and concurrent copy stress",
            AccountingZeroByteUnderflowAndConcurrentCopy);
    RunCase(context, "R7-DBA-01 DomainBoundAllocator alignment, size-0, realloc and cross-domain deferred",
            DomainBoundAllocatorHardeningEdgeCases);
    RunCase(context, "R7-TRIM-01 HostMemoryTrimCoordinator nested leases, reentrancy and unknown status",
            HostMemoryTrimLeasesReentrancyAndUnknownStatus);
    RunCase(context, "R7-HASH-01 RotateLeft64, null/empty seeds and unaligned determinism",
            HashDeterminismSeedsNullAndRotateEdgeCases);
}

} // namespace nova::test
