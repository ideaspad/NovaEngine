#include "test_harness.hpp"

#include "math/pcg32.hpp"
#include "memory/paged_pool.hpp"
#include "memory/slab_allocator.hpp"

namespace nova::memtest {

namespace {

// Independent reference oracle for MemoryAccounting tree invariants & exact
// same-instant peaks.
struct OracleNode {
    MemoryDomainId id = kInvalidMemoryDomain;
    MemoryDomainId parent = kInvalidMemoryDomain;
    uint64_t requested = 0;
    uint64_t reserved = 0;
    uint64_t active = 0;
    uint64_t pending = 0;
    uint64_t peakActive = 0;
    uint64_t failures = 0;
};

struct OracleTree {
    static constexpr size_t kMaxNodes = 16;
    OracleNode nodes[kMaxNodes]{};
    size_t count = 0;
    uint64_t globalRequested = 0;
    uint64_t globalReserved = 0;
    uint64_t globalActive = 0;
    uint64_t globalPending = 0;
    uint64_t globalPeakActive = 0;
    uint64_t globalFailures = 0;

    MemoryDomainId Add(MemoryAccounting& accounting, const char* name,
                       MemoryDomainId parent = kInvalidMemoryDomain) noexcept {
        const MemoryDomainId id = accounting.CreateDomain(name, parent);
        if (id != kInvalidMemoryDomain && count < kMaxNodes) {
            nodes[count].id = id;
            nodes[count].parent = parent;
            ++count;
        }
        return id;
    }

    void OnAlloc(MemoryDomainId leaf, uint64_t req, uint64_t res) noexcept {
        globalRequested += req;
        globalReserved += res;
        globalActive += res;
        if (globalActive > globalPeakActive) {
            globalPeakActive = globalActive;
        }
        for (MemoryDomainId cur = leaf; cur != kInvalidMemoryDomain;) {
            OracleNode* node = Find(cur);
            if (node == nullptr) {
                break;
            }
            node->requested += req;
            node->reserved += res;
            node->active += res;
            if (node->active > node->peakActive) {
                node->peakActive = node->active;
            }
            cur = node->parent;
        }
    }

    void OnFree(MemoryDomainId leaf, uint64_t req, uint64_t res, bool deferred) noexcept {
        globalRequested -= req;
        globalActive -= res;
        if (deferred) {
            globalPending += res;
        } else {
            globalReserved -= res;
        }
        for (MemoryDomainId cur = leaf; cur != kInvalidMemoryDomain;) {
            OracleNode* node = Find(cur);
            if (node == nullptr) {
                break;
            }
            node->requested -= req;
            node->active -= res;
            if (deferred) {
                node->pending += res;
            } else {
                node->reserved -= res;
            }
            cur = node->parent;
        }
    }

    void OnPendingReleased(MemoryDomainId leaf, uint64_t res) noexcept {
        globalPending -= res;
        globalReserved -= res;
        for (MemoryDomainId cur = leaf; cur != kInvalidMemoryDomain;) {
            OracleNode* node = Find(cur);
            if (node == nullptr) {
                break;
            }
            node->pending -= res;
            node->reserved -= res;
            cur = node->parent;
        }
    }

    void OnFail(MemoryDomainId leaf) noexcept {
        ++globalFailures;
        for (MemoryDomainId cur = leaf; cur != kInvalidMemoryDomain;) {
            OracleNode* node = Find(cur);
            if (node == nullptr) {
                break;
            }
            ++node->failures;
            cur = node->parent;
        }
    }

    [[nodiscard]] bool Verify(const MemoryAccounting& accounting) const noexcept {
        const MemoryGlobalStats g = accounting.Global();
        if (g.requestedBytes != globalRequested || g.reservedBytes != globalReserved ||
            g.activeBytes != globalActive || g.pendingFreeBytes != globalPending ||
            g.peakActiveBytes != globalPeakActive || g.failureCount != globalFailures) {
            return false;
        }
        if (g.reservedBytes != g.activeBytes + g.pendingFreeBytes) {
            return false;
        }
        for (size_t i = 0; i < count; ++i) {
            const OracleNode& n = nodes[i];
            const MemoryDomainStats s = accounting.Stats(n.id);
            if (s.requestedBytes != n.requested || s.reservedBytes != n.reserved ||
                s.activeBytes != n.active || s.pendingFreeBytes != n.pending ||
                s.peakActiveBytes != n.peakActive || s.failureCount != n.failures) {
                return false;
            }
            if (s.reservedBytes != s.activeBytes + s.pendingFreeBytes) {
                return false;
            }
        }
        return true;
    }

private:
    OracleNode* Find(MemoryDomainId id) noexcept {
        for (size_t i = 0; i < count; ++i) {
            if (nodes[i].id == id) {
                return &nodes[i];
            }
        }
        return nullptr;
    }
};

void CrossDomainAndCrossAllocatorRejection(TestContext& context) noexcept {
    // 1. Foundation HeapAllocator cross-context rejection
    HeapAllocator heapA;
    HeapAllocator heapB;
    AllocatorContext ctxA = heapA.Context();
    AllocatorContext ctxB = heapB.Context();
    NOVA_MCHECK(context, ctxA.IsValid() && ctxB.IsValid() && ctxA.instanceId != ctxB.instanceId);

    void* blockA = ctxA.AllocateRaw(128, 32);
    NOVA_MCHECK(context, blockA != nullptr && (reinterpret_cast<uintptr_t>(blockA) % 32u) == 0);
    memset(blockA, 0xAB, 128);

    // Reject cross-instance free
    NOVA_MCHECK(context, !ctxB.DeallocateRaw(blockA, 128, 32));
    NOVA_MCHECK(context, heapB.CrossContextDeallocationCount() == 1);
    NOVA_MCHECK(context, heapA.ActiveCount() == 1 && heapA.ActiveBytes() == 128);
    NOVA_MCHECK(context, heapB.ActiveCount() == 0 && heapB.ActiveBytes() == 0);

    // Reject wrong size and wrong alignment on owning allocator
    NOVA_MCHECK(context, !ctxA.DeallocateRaw(blockA, 64, 32));
    NOVA_MCHECK(context, !ctxA.DeallocateRaw(blockA, 128, 16));
    NOVA_MCHECK(context, !ctxA.DeallocateRaw(blockA, 128, 3));
    NOVA_MCHECK(context, heapA.InvalidDeallocationCount() == 3);
    NOVA_MCHECK(context, heapA.ActiveCount() == 1 && heapA.ActiveBytes() == 128);

    // Payload must still be intact after rejected frees
    const unsigned char* bytesA = static_cast<const unsigned char*>(blockA);
    bool intact = true;
    for (size_t i = 0; i < 128; ++i) {
        if (bytesA[i] != 0xAB) {
            intact = false;
        }
    }
    NOVA_MCHECK(context, intact);

    // Proper owner release succeeds
    NOVA_MCHECK(context, ctxA.DeallocateRaw(blockA, 128, 32));
    NOVA_MCHECK(context, heapA.ActiveCount() == 0 && heapA.ActiveBytes() == 0);

    // 2. Domain-bound allocator cross-domain rejection with real-time MemoryAccounting
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId worldLeaf = accounting.CreateDomain("world.entities", root);
    const MemoryDomainId assetLeaf = accounting.CreateDomain("assets.active", root);
    DomainBoundAllocator worldAlloc(accounting, worldLeaf);
    DomainBoundAllocator assetAlloc(accounting, assetLeaf);

    void* worldPtr = worldAlloc.Context().AllocateRaw(200, 64);
    NOVA_MCHECK(context, worldPtr != nullptr && (reinterpret_cast<uintptr_t>(worldPtr) % 64u) == 0);
    memset(worldPtr, 0x5E, 200);
    const uint64_t expectedReserved = DomainBoundAllocator::ReservedSizeFor(200, 64);
    NOVA_MCHECK(context, accounting.Stats(worldLeaf).activeBytes == expectedReserved);
    NOVA_MCHECK(context, accounting.Stats(assetLeaf).activeBytes == 0);
    NOVA_MCHECK(context, accounting.Stats(root).activeBytes == expectedReserved);

    // Attempting to free worldPtr through assetAlloc MUST fail with zero accounting drift
    NOVA_MCHECK(context, !assetAlloc.Context().DeallocateRaw(worldPtr, 200, 64));
    NOVA_MCHECK(context, assetAlloc.CrossDomainFreeCount() == 1);
    NOVA_MCHECK(context, worldAlloc.ActiveBlocks() == 1);
    NOVA_MCHECK(context, accounting.Stats(worldLeaf).activeBytes == expectedReserved);
    NOVA_MCHECK(context, accounting.Stats(assetLeaf).activeBytes == 0);
    NOVA_MCHECK(context, accounting.Stats(root).activeBytes == expectedReserved);
    NOVA_MCHECK(context, static_cast<unsigned char*>(worldPtr)[0] == 0x5E &&
                             static_cast<unsigned char*>(worldPtr)[199] == 0x5E);

    // Owner frees cleanly -> all domains back to zero
    NOVA_MCHECK(context, worldAlloc.Context().DeallocateRaw(worldPtr, 200, 64));
    NOVA_MCHECK(context, worldAlloc.IsClean() && assetAlloc.IsClean());
    NOVA_MCHECK(context, accounting.Stats(worldLeaf).activeBytes == 0 &&
                             accounting.Stats(root).activeBytes == 0 &&
                             accounting.Global().activeBytes == 0);

    // 3. SlabAllocator cross-class, unaligned interior, bogus, and double-free rejection
    {
        SlabAllocator slab(worldAlloc.Context());
        void* s16 = slab.Allocate(12);
        void* s64 = slab.Allocate(48);
        NOVA_MCHECK(context, s16 != nullptr && s64 != nullptr);
        NOVA_MCHECK(context, slab.ActiveCount() == 2 && slab.ActiveBytes() == 16 + 64);
        NOVA_MCHECK(context, !slab.Deallocate(s16, 48));
        NOVA_MCHECK(context, !slab.Deallocate(s64, 12));
        NOVA_MCHECK(context, !slab.Deallocate(static_cast<unsigned char*>(s16) + 1, 12));
        NOVA_MCHECK(context, !slab.Deallocate(reinterpret_cast<void*>(static_cast<uintptr_t>(0x400)), 16));
        NOVA_MCHECK(context, slab.ActiveCount() == 2 && slab.ActiveBytes() == 80);
        NOVA_MCHECK(context, slab.Deallocate(s16, 12));
        NOVA_MCHECK(context, !slab.Deallocate(s16, 12));
        NOVA_MCHECK(context, slab.Deallocate(s64, 48));
        NOVA_MCHECK(context, slab.ActiveCount() == 0 && slab.ActiveBytes() == 0);
    }
    NOVA_MCHECK(context, worldAlloc.IsClean() && accounting.Global().activeBytes == 0);
    context.MixDigest(expectedReserved);
}

void ParentChildLeafAccountingAndSameInstantPeak(TestContext& context) noexcept {
    MemoryAccounting accounting;
    OracleTree oracle;

    const MemoryDomainId root = oracle.Add(accounting, "engine");
    const MemoryDomainId world = oracle.Add(accounting, "world", root);
    const MemoryDomainId worldEntities = oracle.Add(accounting, "world.entities", world);
    const MemoryDomainId worldComponents = oracle.Add(accounting, "world.components", world);
    const MemoryDomainId assets = oracle.Add(accounting, "assets", root);
    const MemoryDomainId assetsActive = oracle.Add(accounting, "assets.active", assets);
    const MemoryDomainId assetsStaging = oracle.Add(accounting, "assets.staging", assets);
    const MemoryDomainId gpu = oracle.Add(accounting, "gpu", root);
    const MemoryDomainId gpuUpload = oracle.Add(accounting, "gpu.upload", gpu);
    const MemoryDomainId gpuDeviceEst = oracle.Add(accounting, "gpu.device_est", gpu);

    NOVA_MCHECK(context, accounting.DomainCount() == 10);
    NOVA_MCHECK(context, accounting.ParentOf(worldEntities) == world);
    NOVA_MCHECK(context, accounting.ParentOf(world) == root);
    NOVA_MCHECK(context, accounting.ParentOf(root) == kInvalidMemoryDomain);

    // Phase A: worldEntities spikes to 4096 B, then frees to 0
    NOVA_MCHECK(context, accounting.OnAllocate(worldEntities, 4000, 4096));
    oracle.OnAlloc(worldEntities, 4000, 4096);
    NOVA_MCHECK(context, oracle.Verify(accounting));
    NOVA_MCHECK(context, accounting.Stats(world).activeBytes == 4096);
    NOVA_MCHECK(context, accounting.Stats(root).activeBytes == 4096);
    NOVA_MCHECK(context, accounting.Global().peakActiveBytes == 4096);

    NOVA_MCHECK(context, accounting.OnFree(worldEntities, 4000, 4096, false));
    oracle.OnFree(worldEntities, 4000, 4096, false);
    NOVA_MCHECK(context, oracle.Verify(accounting));

    // Phase B: assetsActive spikes to 4096 B at a DIFFERENT instant, then frees to 0
    // Independent leaf peaks are 4096 + 4096 = 8192, but same-instant root/global peak MUST stay 4096!
    NOVA_MCHECK(context, accounting.OnAllocate(assetsActive, 4000, 4096));
    oracle.OnAlloc(assetsActive, 4000, 4096);
    NOVA_MCHECK(context, oracle.Verify(accounting));
    NOVA_MCHECK(context, accounting.Stats(worldEntities).peakActiveBytes == 4096);
    NOVA_MCHECK(context, accounting.Stats(assetsActive).peakActiveBytes == 4096);
    NOVA_MCHECK(context, accounting.Stats(root).peakActiveBytes == 4096);
    NOVA_MCHECK(context, accounting.Global().peakActiveBytes == 4096);

    NOVA_MCHECK(context, accounting.OnFree(assetsActive, 4000, 4096, false));
    oracle.OnFree(assetsActive, 4000, 4096, false);
    NOVA_MCHECK(context, oracle.Verify(accounting));

    // Phase C: Overlapping hot-reload double-residency + worldComponents active simultaneously
    // assetsActive (3072) + assetsStaging (3072) + worldComponents (1024) = 7168 simultaneous bytes
    NOVA_MCHECK(context, accounting.OnAllocate(assetsActive, 3000, 3072));
    oracle.OnAlloc(assetsActive, 3000, 3072);
    NOVA_MCHECK(context, accounting.OnAllocate(assetsStaging, 3000, 3072));
    oracle.OnAlloc(assetsStaging, 3000, 3072);
    NOVA_MCHECK(context, accounting.OnAllocate(worldComponents, 1000, 1024));
    oracle.OnAlloc(worldComponents, 1000, 1024);
    NOVA_MCHECK(context, oracle.Verify(accounting));

    const uint64_t sumOfLeafPeaks = accounting.Stats(worldEntities).peakActiveBytes +
                                    accounting.Stats(worldComponents).peakActiveBytes +
                                    accounting.Stats(assetsActive).peakActiveBytes +
                                    accounting.Stats(assetsStaging).peakActiveBytes;
    NOVA_MCHECK(context, sumOfLeafPeaks == 4096u + 1024u + 4096u + 3072u);
    NOVA_MCHECK(context, accounting.Stats(assets).peakActiveBytes == 6144u);
    NOVA_MCHECK(context, accounting.Stats(root).peakActiveBytes == 7168u);
    NOVA_MCHECK(context, accounting.Global().peakActiveBytes == 7168u);
    NOVA_MCHECK(context, accounting.Global().peakActiveBytes < sumOfLeafPeaks);

    // Swap completed: old assetsActive enters deferred free (awaiting old readers)
    NOVA_MCHECK(context, accounting.OnFree(assetsActive, 3000, 3072, true));
    oracle.OnFree(assetsActive, 3000, 3072, true);
    NOVA_MCHECK(context, oracle.Verify(accounting));
    NOVA_MCHECK(context, accounting.Stats(assets).activeBytes == 3072u);
    NOVA_MCHECK(context, accounting.Stats(assets).pendingFreeBytes == 3072u);
    NOVA_MCHECK(context, accounting.Stats(assets).reservedBytes == 6144u);

    // Release pending old assetsActive, free staging and components
    NOVA_MCHECK(context, accounting.OnPendingFreeReleased(assetsActive, 3072));
    oracle.OnPendingReleased(assetsActive, 3072);
    NOVA_MCHECK(context, accounting.OnFree(assetsStaging, 3000, 3072, false));
    oracle.OnFree(assetsStaging, 3000, 3072, false);
    NOVA_MCHECK(context, accounting.OnFree(worldComponents, 1000, 1024, false));
    oracle.OnFree(worldComponents, 1000, 1024, false);
    NOVA_MCHECK(context, oracle.Verify(accounting));
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);

    // Phase D: 500-step deterministic PRNG workload across 6 leaf domains verified
    // step-by-step against the independent OracleTree (including deferred frees + real heap blocks)
    const MemoryDomainId leaves[6] = {
            worldEntities, worldComponents, assetsActive, assetsStaging, gpuUpload, gpuDeviceEst,
    };
    DomainBoundAllocator leafAllocators[6] = {
            DomainBoundAllocator(accounting, worldEntities),
            DomainBoundAllocator(accounting, worldComponents),
            DomainBoundAllocator(accounting, assetsActive),
            DomainBoundAllocator(accounting, assetsStaging),
            DomainBoundAllocator(accounting, gpuUpload),
            DomainBoundAllocator(accounting, gpuDeviceEst),
    };

    struct LiveBlock {
        void* ptr = nullptr;
        size_t reqBytes = 0;
        size_t resBytes = 0;
        size_t alignment = 16;
        uint32_t leafIdx = 0;
        bool deferred = false;
    };
    static constexpr size_t kMaxLive = 64;
    LiveBlock live[kMaxLive]{};
    size_t liveCount = 0;

    Pcg32 rng(UINT64_C(0xD0A10001), UINT64_C(7));
    bool allStepsMatched = true;
    for (uint32_t step = 0; step < 500; ++step) {
        const uint32_t action = rng.NextU32() % 10;
        if ((action < 5 && liveCount < kMaxLive) || liveCount == 0) {
            const uint32_t leafIdx = rng.NextU32() % 6;
            const size_t alignPow = rng.NextU32() % 5; // 1, 2, 4, 8, 16 .. up to 64
            const size_t alignment = static_cast<size_t>(4) << alignPow;
            const size_t reqBytes = 16u + (rng.NextU32() % 512u);
            const size_t resBytes = DomainBoundAllocator::ReservedSizeFor(reqBytes, alignment);
            void* ptr = leafAllocators[leafIdx].Context().AllocateRaw(reqBytes, alignment);
            if (ptr == nullptr) {
                allStepsMatched = false;
                break;
            }
            memset(ptr, static_cast<int>(step & 0xFFu), reqBytes);
            oracle.OnAlloc(leaves[leafIdx], reqBytes, resBytes);
            live[liveCount++] = LiveBlock{ptr, reqBytes, resBytes, alignment, leafIdx, false};
        } else if (action < 8) {
            // Find an active block to free (half immediate, half deferred)
            size_t victim = liveCount;
            for (size_t i = 0; i < liveCount; ++i) {
                const size_t idx = (step + i) % liveCount;
                if (!live[idx].deferred) {
                    victim = idx;
                    break;
                }
            }
            if (victim < liveCount) {
                LiveBlock& b = live[victim];
                const bool defer = (step & 1u) != 0;
                if (defer) {
                    if (!leafAllocators[b.leafIdx].MarkDeferredFree(b.ptr, b.reqBytes, b.alignment)) {
                        allStepsMatched = false;
                        break;
                    }
                    oracle.OnFree(leaves[b.leafIdx], b.reqBytes, b.resBytes, true);
                    b.deferred = true;
                } else {
                    // Negative check every 16th step: wrong domain free MUST be rejected
                    if ((step & 15u) == 0) {
                        const uint32_t wrongLeaf = (b.leafIdx + 1) % 6;
                        if (leafAllocators[wrongLeaf].Context().DeallocateRaw(b.ptr, b.reqBytes, b.alignment)) {
                            allStepsMatched = false;
                            break;
                        }
                    }
                    if (!leafAllocators[b.leafIdx].Context().DeallocateRaw(b.ptr, b.reqBytes, b.alignment)) {
                        allStepsMatched = false;
                        break;
                    }
                    oracle.OnFree(leaves[b.leafIdx], b.reqBytes, b.resBytes, false);
                    live[victim] = live[--liveCount];
                }
            }
        } else {
            // Complete one deferred block if any
            size_t victim = liveCount;
            for (size_t i = 0; i < liveCount; ++i) {
                if (live[i].deferred) {
                    victim = i;
                    break;
                }
            }
            if (victim < liveCount) {
                LiveBlock& b = live[victim];
                if (!leafAllocators[b.leafIdx].CompleteDeferredFree(b.ptr, b.reqBytes, b.alignment)) {
                    allStepsMatched = false;
                    break;
                }
                oracle.OnPendingReleased(leaves[b.leafIdx], b.resBytes);
                live[victim] = live[--liveCount];
            }
        }
        if (!oracle.Verify(accounting)) {
            allStepsMatched = false;
            break;
        }
    }
    NOVA_MCHECK(context, allStepsMatched);

    // Drain remaining active & deferred allocations
    for (size_t i = 0; i < liveCount; ++i) {
        LiveBlock& b = live[i];
        if (b.deferred) {
            NOVA_MCHECK(context, leafAllocators[b.leafIdx].CompleteDeferredFree(b.ptr, b.reqBytes, b.alignment));
            oracle.OnPendingReleased(leaves[b.leafIdx], b.resBytes);
        } else {
            NOVA_MCHECK(context, leafAllocators[b.leafIdx].Context().DeallocateRaw(b.ptr, b.reqBytes, b.alignment));
            oracle.OnFree(leaves[b.leafIdx], b.reqBytes, b.resBytes, false);
        }
    }
    NOVA_MCHECK(context, oracle.Verify(accounting));
    for (size_t i = 0; i < 6; ++i) {
        NOVA_MCHECK(context, leafAllocators[i].IsClean());
    }
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0 &&
                             accounting.Global().pendingFreeBytes == 0);

    // Verify true global peak <= sum of independent leaf peaks
    uint64_t finalLeafPeakSum = 0;
    for (size_t i = 0; i < 6; ++i) {
        finalLeafPeakSum += accounting.Stats(leaves[i]).peakActiveBytes;
    }
    NOVA_MCHECK(context, accounting.Global().peakActiveBytes > 0);
    NOVA_MCHECK(context, accounting.Global().peakActiveBytes <= finalLeafPeakSum);
    NOVA_MCHECK(context, accounting.Stats(root).peakActiveBytes == accounting.Global().peakActiveBytes);
    context.MixDigest(accounting.Global().peakActiveBytes);
    context.MixDigest(finalLeafPeakSum);
}

void PreallocatedFailureDiagnosticsZeroRecursiveAlloc(TestContext& context) noexcept {
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId leaf = accounting.CreateDomain("world.pool", root);
    DomainBoundAllocator invalid(accounting, kInvalidMemoryDomain);
    NOVA_MCHECK(context, !invalid.Context().IsValid() && invalid.Allocate(1, 1) == nullptr);
    FailingAllocator alloc(accounting, leaf);

    // Trigger 20 OOM failures while FailAll() is active — diagnostics must record
    // into fixed preallocated array (16 kept, 4 dropped) with zero recursive allocations.
    alloc.FailAll();
    for (uint32_t i = 1; i <= 20; ++i) {
        const uint64_t attemptsBefore = alloc.Attempts();
        void* p = alloc.Context().AllocateRaw(static_cast<size_t>(i) * 64u, 64);
        NOVA_MCHECK(context, p == nullptr);
        // Exactly 1 attempt — recording the failure inside MemoryAccounting never allocated!
        NOVA_MCHECK(context, alloc.Attempts() == attemptsBefore + 1);
    }
    NOVA_MCHECK(context, accounting.Stats(leaf).failureCount == 20);
    NOVA_MCHECK(context, accounting.Stats(root).failureCount == 20);
    NOVA_MCHECK(context, accounting.Global().failureCount == 20);
    NOVA_MCHECK(context, accounting.FailureRecordCount() == MemoryAccounting::kMaxFailureRecords);
    NOVA_MCHECK(context, accounting.DroppedFailureRecordCount() == 4);
    NOVA_MCHECK(context, accounting.FailureSequence() == 20);

    // Verify first recorded failure preserved verbatim
    const MemoryFailureRecord& first = accounting.FailureRecords()[0];
    NOVA_MCHECK(context, first.domain == leaf && first.requestedBytes == 64 && first.alignment == 64 &&
                             first.error == ErrorCode::OutOfMemory && first.sequence == 1 &&
                             first.kind == static_cast<uint8_t>(MemoryFailureKind::Allocation));
    const MemoryFailureRecord& lastKept = accounting.FailureRecords()[MemoryAccounting::kMaxFailureRecords - 1];
    NOVA_MCHECK(context, lastKept.requestedBytes == 16u * 64u && lastKept.sequence == 16);

    // Byte counters remain zero after 20 failures, and recovery allocation succeeds cleanly
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);
    alloc.AllowAll();
    void* recovered = alloc.Context().AllocateRaw(128, 32);
    NOVA_MCHECK(context, recovered != nullptr);
    NOVA_MCHECK(context, alloc.Context().DeallocateRaw(recovered, 128, 32));
    NOVA_MCHECK(context, alloc.IsClean() && accounting.Global().activeBytes == 0);
    context.MixDigest(accounting.FailureSequence());

    // Fail without injection through the real allocator, then reuse the same context.
    MemoryAccounting realLedger;
    const MemoryDomainId realLeaf = realLedger.CreateDomain("payload");
    DomainBoundAllocator real(realLedger, realLeaf);
    NOVA_MCHECK(context, real.Context().AllocateRaw(7, 3) == nullptr);
    NOVA_MCHECK(context, real.Context().AllocateRaw(SIZE_MAX, 16) == nullptr);
    NOVA_MCHECK(context, realLedger.FailureRecordCount() == 2);
    NOVA_MCHECK(context, realLedger.FailureRecords()[0].error == ErrorCode::InvalidAlignment);
    NOVA_MCHECK(context, realLedger.FailureRecords()[1].error == ErrorCode::SizeOverflow);
    Array<uint32_t> items(real.Context());
    NOVA_MCHECK(context, items.Reserve(9) && items.TryPushBack(42u));
    NOVA_MCHECK(context, realLedger.Global().requestedBytes == 36);
    items.Reset();
    NOVA_MCHECK(context, real.IsClean() && realLedger.Global().reservedBytes == 0);
}

void ReservedPeakWithDeferredBlocks(TestContext& context) noexcept {
    MemoryAccounting ledger;
    const MemoryDomainId leaf = ledger.CreateDomain("payload");
    DomainBoundAllocator allocator(ledger, leaf);
    const AllocatorContext storage = allocator.Context();

    // A retired block is still resident while the next generation is live.
    void* first = storage.AllocateRaw(64, 16);
    NOVA_MCHECK(context, first != nullptr && allocator.PeakReservedBytes() == 64);
    NOVA_MCHECK(context, allocator.MarkDeferredFree(first, 64, 16));
    NOVA_MCHECK(context, allocator.ActiveReservedBytes() == 0 && allocator.PendingFreeBytes() == 64);
    void* second = storage.AllocateRaw(64, 16);
    NOVA_MCHECK(context, second != nullptr && ledger.Stats(leaf).reservedBytes == 128);
    NOVA_MCHECK(context, allocator.PeakReservedBytes() == 128 && ledger.Global().peakActiveBytes == 64);

    // Keep both generations pending. An unsuccessful allocation cannot raise the peak.
    NOVA_MCHECK(context, allocator.MarkDeferredFree(second, 64, 16));
    NOVA_MCHECK(context, storage.AllocateRaw(SIZE_MAX, 16) == nullptr);
    NOVA_MCHECK(context, allocator.PendingFreeBytes() == 128 && allocator.PeakReservedBytes() == 128);
    void* third = storage.AllocateRaw(17, 16);
    NOVA_MCHECK(context, third != nullptr && allocator.ActiveReservedBytes() == 32);
    NOVA_MCHECK(context, ledger.Global().reservedBytes == 160 && allocator.PeakReservedBytes() == 160);

    // Release out of order, fully drain and start another round with no overlap.
    NOVA_MCHECK(context, allocator.CompleteDeferredFree(second, 64, 16));
    NOVA_MCHECK(context, storage.DeallocateRaw(third, 17, 16));
    NOVA_MCHECK(context, allocator.CompleteDeferredFree(first, 64, 16));
    NOVA_MCHECK(context, allocator.IsClean() && ledger.Global().reservedBytes == 0);
    NOVA_MCHECK(context, allocator.PeakReservedBytes() == 160);
    void* next = storage.AllocateRaw(96, 16);
    NOVA_MCHECK(context, next != nullptr && ledger.Global().reservedBytes == 96);
    NOVA_MCHECK(context, allocator.PeakReservedBytes() == 160 && ledger.Global().peakActiveBytes == 96);
    NOVA_MCHECK(context, storage.DeallocateRaw(next, 96, 16) && allocator.IsClean());
    NOVA_MCHECK(context, ledger.Global().reservedBytes == 0 && allocator.PeakReservedBytes() == 160);
}

} // namespace

void RunDomainAccountingSuite(TestContext& context) noexcept {
    RunCase(context, "DOM-01 cross-domain and cross-allocator free rejection", CrossDomainAndCrossAllocatorRejection);
    RunCase(context, "DOM-02 parent-child-leaf real-time accounting and same-instant peak",
            ParentChildLeafAccountingAndSameInstantPeak);
    RunCase(context, "DOM-03 preallocated failure diagnostics zero recursive allocation",
            PreallocatedFailureDiagnosticsZeroRecursiveAlloc);
    RunCase(context, "DOM-04 reserved peak across deferred frees and drained rounds", ReservedPeakWithDeferredBlocks);
}

} // namespace nova::memtest
