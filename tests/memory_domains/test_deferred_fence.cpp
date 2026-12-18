#include "test_harness.hpp"

#include "memory/ownership.hpp"
#include "memory_pressure.hpp"
#include "resources/deferred_deletion.hpp"
#include "sequence/snapshot.hpp"

namespace nova::memtest {

namespace {

// Combined reader-ref + device-fence + owner-thread deferred release gate
// modeling docs/memory.md §1 & §3:
//   - Physical reclamation occurs ONLY when cpuReaderCount == 0 AND
//     completedFence >= retireAfter (same device epoch) AND
//     reclaim executes on ownerThreadId.
struct DualGatedResource {
    uint64_t id = 0;
    void* payload = nullptr;
    size_t sizeBytes = 0;
    size_t alignment = 64;
    uint32_t readerCount = 0;
    bool retired = false;
    bool fenceCompleted = false;
    bool physicallyFreed = false;
    uint32_t freeCount = 0;
    uint64_t ownerThreadId = 0;
    uint64_t freedOnThreadId = 0;
    rhi::SubmissionToken retireAfter{};
};

class DualGateReclaimer {
public:
    static constexpr size_t kMaxResources = 16;

    DualGateReclaimer(DomainBoundAllocator& allocator, uint64_t ownerThreadId) noexcept
        : m_allocator(allocator), m_ownerThreadId(ownerThreadId) {}

    [[nodiscard]] bool Initialize(AllocatorContext queueAlloc) noexcept {
        return m_fenceQueue.Initialize(queueAlloc, kMaxResources).IsOk();
    }

    [[nodiscard]] DualGatedResource* AllocateResource(uint64_t id, size_t sizeBytes, size_t alignment,
                                                      uint32_t initialReaders) noexcept {
        if (m_count >= kMaxResources) {
            return nullptr;
        }
        void* mem = m_allocator.Context().AllocateRaw(sizeBytes, alignment);
        if (mem == nullptr) {
            return nullptr;
        }
        memset(mem, static_cast<int>(id & 0xFFu), sizeBytes);
        DualGatedResource& res = m_resources[m_count++];
        res = DualGatedResource{};
        res.id = id;
        res.payload = mem;
        res.sizeBytes = sizeBytes;
        res.alignment = alignment;
        res.readerCount = initialReaders;
        res.ownerThreadId = m_ownerThreadId;
        return &res;
    }

    // Retire from active ownership with a GPU fence token; transitions domain
    // accounting to pendingFreeBytes while backing storage remains valid.
    [[nodiscard]] bool Retire(DualGatedResource& res, rhi::SubmissionToken retireAfter) noexcept {
        if (res.retired || res.physicallyFreed) {
            return false;
        }
        if (!m_allocator.MarkDeferredFree(res.payload, res.sizeBytes, res.alignment)) {
            return false;
        }
        res.retired = true;
        res.retireAfter = retireAfter;
        const Result<void> enq = m_fenceQueue.Enqueue(res.id, rhi::ResourceKind::Buffer, res.id, res.id, retireAfter);
        return enq.IsOk();
    }

    // Release one CPU reader reference; may be called from any thread, but
    // physical free is rejected/deferred if currentThreadId != ownerThreadId.
    [[nodiscard]] bool ReleaseReader(DualGatedResource& res, uint64_t currentThreadId) noexcept {
        if (res.readerCount == 0 || res.physicallyFreed) {
            return false;
        }
        --res.readerCount;
        TryFinalize(res, currentThreadId);
        return true;
    }

    // Advance device fence; marks matching epoch/value entries fence-complete,
    // and finalizes those whose CPU readers have also reached zero (owner thread only).
    [[nodiscard]] size_t AdvanceDeviceFence(rhi::SubmissionToken completed, uint64_t currentThreadId) noexcept {
        struct CallbackCtx {
            DualGateReclaimer* self = nullptr;
            uint64_t threadId = 0;
            size_t freedNow = 0;
        };
        CallbackCtx cbCtx{this, currentThreadId, 0};
        auto onFence = [](void* rawCtx, const rhi::DeletionRecord& record) noexcept {
            CallbackCtx* c = static_cast<CallbackCtx*>(rawCtx);
            DualGatedResource* res = c->self->FindById(record.id);
            if (res != nullptr) {
                res->fenceCompleted = true;
                if (c->self->TryFinalize(*res, c->threadId)) {
                    ++c->freedNow;
                }
            }
        };
        (void)m_fenceQueue.CollectCompleted(completed, onFence, &cbCtx);
        return cbCtx.freedNow;
    }

    // Owner thread drains any resources whose readers AND fence are ready but
    // whose last event occurred on a non-owner thread.
    [[nodiscard]] size_t FlushOwnerThread(uint64_t currentThreadId) noexcept {
        if (currentThreadId != m_ownerThreadId) {
            ++m_wrongThreadRejected;
            return 0;
        }
        size_t freed = 0;
        for (size_t i = 0; i < m_count; ++i) {
            if (TryFinalize(m_resources[i], currentThreadId)) {
                ++freed;
            }
        }
        return freed;
    }

    [[nodiscard]] uint64_t WrongThreadRejectedCount() const noexcept { return m_wrongThreadRejected; }
    [[nodiscard]] size_t PendingFenceQueueCount() const noexcept { return m_fenceQueue.PendingCount(); }

private:
    DualGatedResource* FindById(uint64_t id) noexcept {
        for (size_t i = 0; i < m_count; ++i) {
            if (m_resources[i].id == id) {
                return &m_resources[i];
            }
        }
        return nullptr;
    }

    bool TryFinalize(DualGatedResource& res, uint64_t currentThreadId) noexcept {
        if (!res.retired || res.physicallyFreed || res.readerCount != 0 || !res.fenceCompleted) {
            return false;
        }
        if (currentThreadId != res.ownerThreadId) {
            ++m_wrongThreadRejected;
            return false;
        }
        if (!m_allocator.CompleteDeferredFree(res.payload, res.sizeBytes, res.alignment)) {
            return false;
        }
        res.payload = nullptr;
        res.physicallyFreed = true;
        ++res.freeCount;
        res.freedOnThreadId = currentThreadId;
        return true;
    }

    DomainBoundAllocator& m_allocator;
    uint64_t m_ownerThreadId = 0;
    rhi::DeferredDeletionQueue m_fenceQueue;
    DualGatedResource m_resources[kMaxResources]{};
    size_t m_count = 0;
    uint64_t m_wrongThreadRejected = 0;
};

void SnapshotReaderDeferredReleaseTiming(TestContext& context) noexcept {
    TrackedElement::ResetAll();
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId snapDomain = accounting.CreateDomain("world.snapshots", root);
    DomainBoundAllocator snapAlloc(accounting, snapDomain);

    {
        Array<TrackedElement> writer(snapAlloc.Context());
        NOVA_MCHECK(context, writer.Reserve(8));
        NOVA_MCHECK(context, writer.TryEmplaceBack(101) && writer.TryEmplaceBack(202) &&
                                 writer.TryEmplaceBack(303));

        SnapshotPublisher<TrackedElement> publisher(snapAlloc.Context());
        NOVA_MCHECK(context, publisher.TryPublish(writer));
        NOVA_MCHECK(context, publisher.PublishedGeneration() == 1);

        // Acquire 3 concurrent readers of v1
        Snapshot<TrackedElement> r1 = publisher.Current();
        Snapshot<TrackedElement> r2 = r1;
        Snapshot<TrackedElement> r3 = r2;
        NOVA_MCHECK(context, r1.ReaderCount() == 4); // publisher + 3 readers
        const uint64_t blocksWithV1 = snapAlloc.ActiveBlocks();
        NOVA_MCHECK(context, TrackedElement::live == 6); // 3 in writer + 3 in v1

        // Publish v2 -> publisher drops its ref to v1, but v1 MUST remain alive for r1/r2/r3
        NOVA_MCHECK(context, writer.TryEmplaceBack(404));
        NOVA_MCHECK(context, publisher.TryPublish(writer));
        NOVA_MCHECK(context, publisher.PublishedGeneration() == 2);
        NOVA_MCHECK(context, r1.ReaderCount() == 3);
        NOVA_MCHECK(context, snapAlloc.ActiveBlocks() == blocksWithV1 + 1); // both v1 and v2 live
        NOVA_MCHECK(context, TrackedElement::live == 4 + 3 + 4);            // writer(4) + v1(3) + v2(4)

        // Drop r1 and r2 -> v1 STILL alive, zero v1 elements destroyed yet!
        TrackedElement::ResetFaultLog();
        r1 = Snapshot<TrackedElement>();
        r2 = Snapshot<TrackedElement>();
        NOVA_MCHECK(context, r3.ReaderCount() == 1);
        NOVA_MCHECK(context, TrackedElement::destroyLogCount == 0);
        NOVA_MCHECK(context, r3.Size() == 3 && r3.View()[0].value == 101 && r3.View()[2].value == 303);

        // Drop final reader r3 -> EXACT release point! v1 elements destroyed in reverse order [303, 202, 101]
        r3 = Snapshot<TrackedElement>();
        NOVA_MCHECK(context, TrackedElement::destroyLogCount == 3);
        NOVA_MCHECK(context, TrackedElement::destroyLog[0] == 303 && TrackedElement::destroyLog[1] == 202 &&
                                 TrackedElement::destroyLog[2] == 101);
        NOVA_MCHECK(context, snapAlloc.ActiveBlocks() == blocksWithV1);
        NOVA_MCHECK(context, TrackedElement::live == 4 + 4); // writer(4) + v2(4)

        // Verify SharedCount refuses resurrection from zero, prevents UINT32_MAX overflow, and flags double release
        static_assert(sizeof(SharedCount) == sizeof(std::atomic<uint32_t>));
        SharedCount refCount(2);
        NOVA_MCHECK(context, refCount.TryRelease() == RefReleaseResult::NotLast);
        NOVA_MCHECK(context, refCount.TryRelease() == RefReleaseResult::DroppedToZero);
        NOVA_MCHECK(context, refCount.TryRelease() == RefReleaseResult::DoubleRelease);
        NOVA_MCHECK(context, !refCount.TryRetain());
        NOVA_MCHECK(context, refCount.Count() == 0);
        SharedCount saturated(UINT32_MAX);
        NOVA_MCHECK(context, !saturated.TryRetain() && saturated.Count() == UINT32_MAX);
        NOVA_MCHECK(context, saturated.TryRelease() == RefReleaseResult::NotLast && saturated.Count() == UINT32_MAX - 1u);
    }

    NOVA_MCHECK(context, TrackedElement::live == 0);
    NOVA_MCHECK(context, snapAlloc.IsClean());
    NOVA_MCHECK(context, accounting.Stats(snapDomain).peakActiveBytes > 0);
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);
    context.MixDigest(UINT64_C(0xFE01) ^ static_cast<uint64_t>(TrackedElement::destroyLogCount));
}

void GpuDeviceFenceThreeFrameDeferredDeletion(TestContext& context) noexcept {
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId gpuDomain = accounting.CreateDomain("gpu.upload", root);
    DomainBoundAllocator gpuAlloc(accounting, gpuDomain);
    MemoryAccounting queueLedger;
    DomainBoundAllocator queueAlloc(queueLedger, queueLedger.CreateDomain("queue"));

    diag::MemoryTagRegistry tagRegistry;
    rhi::DeferredDeletionQueue queue;
    NOVA_MCHECK(context, queue.Initialize(queueAlloc.Context(), 16).IsOk());

    struct GpuBuffer {
        uint64_t id = 0;
        void* mem = nullptr;
        size_t size = 0;
        uint64_t destroyedAtFence = 0;
        uint32_t destroyCount = 0;
    };
    GpuBuffer buffers[3]{};
    const size_t sizes[3] = {256, 512, 1024};
    uint64_t totalReserved = 0;

    for (int i = 0; i < 3; ++i) {
        buffers[i].id = static_cast<uint64_t>(i + 1);
        buffers[i].size = sizes[i];
        buffers[i].mem = gpuAlloc.Context().AllocateRaw(sizes[i], 64);
        NOVA_MCHECK(context, buffers[i].mem != nullptr);
        memset(buffers[i].mem, 0x70 + i, sizes[i]);
        const uint64_t res = DomainBoundAllocator::ReservedSizeFor(sizes[i], 64);
        totalReserved += res;
        NOVA_MCHECK(context, tagRegistry.RecordAlloc(diag::MemoryTag::RHI_CPU, res) == ErrorCode::Ok);
    }
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).activeBytes == totalReserved);
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).pendingFreeBytes == 0);

    // CPU retires all 3 buffers across 3 in-flight frames (fence values 10, 11, 12 on epoch 1)
    for (int i = 0; i < 3; ++i) {
        const uint64_t res = DomainBoundAllocator::ReservedSizeFor(sizes[i], 64);
        NOVA_MCHECK(context, gpuAlloc.MarkDeferredFree(buffers[i].mem, sizes[i], 64));
        NOVA_MCHECK(context, tagRegistry.MarkPendingFence(diag::MemoryTag::RHI_CPU, res) == ErrorCode::Ok);
        const rhi::SubmissionToken retireToken{static_cast<uint64_t>(10 + i), 1};
        NOVA_MCHECK(context,
                    queue.Enqueue(buffers[i].id, rhi::ResourceKind::Buffer, buffers[i].id, buffers[i].id, retireToken)
                            .IsOk());
    }

    // CPU active bytes dropped to 0, but reservedBytes STILL holds all 3 buffers as pendingFreeBytes!
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).activeBytes == 0);
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).pendingFreeBytes == totalReserved);
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).reservedBytes == totalReserved);
    NOVA_MCHECK(context, queue.PendingCount() == 3 && queue.DestroyedCount() == 0);

    // MemoryTagRegistry MUST reject premature RecordFree on pinned pending-fence bytes!
    NOVA_MCHECK(context, tagRegistry.RecordFree(diag::MemoryTag::RHI_CPU, 256) == ErrorCode::InvalidState);

    // Hard pressure admission MUST count pending-fence bytes as occupied (never double-count as free)
    diag::MemoryPressureController pressure;
    NOVA_MCHECK(context, pressure.Configure(diag::MemoryBudgetConfig{1024, totalReserved}) == ErrorCode::Ok);
    NOVA_MCHECK(context, !pressure.CanAdmitNonCriticalAllocation(tagRegistry, 64));

    struct CollectState {
        GpuBuffer* buffers = nullptr;
        DomainBoundAllocator* alloc = nullptr;
        diag::MemoryTagRegistry* tags = nullptr;
        uint64_t currentFence = 0;
        bool allOk = true;
    };
    CollectState collect{buffers, &gpuAlloc, &tagRegistry, 0, true};
    auto onDestroy = [](void* ctx, const rhi::DeletionRecord& rec) noexcept {
        CollectState* st = static_cast<CollectState*>(ctx);
        GpuBuffer& b = st->buffers[rec.id - 1];
        const uint64_t res = DomainBoundAllocator::ReservedSizeFor(b.size, 64);
        if (!st->alloc->CompleteDeferredFree(b.mem, b.size, 64)) {
            st->allOk = false;
        }
        if (st->tags->OnFenceCompleted(diag::MemoryTag::RHI_CPU, res) != ErrorCode::Ok) {
            st->allOk = false;
        }
        b.mem = nullptr;
        b.destroyedAtFence = st->currentFence;
        ++b.destroyCount;
    };

    // Wrong device epoch (epoch 2, value 999) MUST destroy 0 buffers from epoch 1!
    collect.currentFence = 999;
    NOVA_MCHECK(context, queue.CollectCompleted(rhi::SubmissionToken{999, 2}, onDestroy, &collect) == 0);
    NOVA_MCHECK(context, queue.PendingCount() == 3 && accounting.Stats(gpuDomain).pendingFreeBytes == totalReserved);

    // Fence 9 (before any retire token) destroys 0
    collect.currentFence = 9;
    NOVA_MCHECK(context, queue.CollectCompleted(rhi::SubmissionToken{9, 1}, onDestroy, &collect) == 0);
    NOVA_MCHECK(context, queue.PendingCount() == 3);

    // Frame +1 -> fence 10 completes: ONLY buffer 0 destroyed
    collect.currentFence = 10;
    NOVA_MCHECK(context, queue.CollectCompleted(rhi::SubmissionToken{10, 1}, onDestroy, &collect) == 1);
    NOVA_MCHECK(context, buffers[0].destroyCount == 1 && buffers[0].destroyedAtFence == 10);
    NOVA_MCHECK(context, buffers[1].destroyCount == 0 && buffers[2].destroyCount == 0);
    NOVA_MCHECK(context, queue.PendingCount() == 2);
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).pendingFreeBytes == 512u + 1024u);

    // Frame +2 -> fence 11 completes: ONLY buffer 1 destroyed
    collect.currentFence = 11;
    NOVA_MCHECK(context, queue.CollectCompleted(rhi::SubmissionToken{11, 1}, onDestroy, &collect) == 1);
    NOVA_MCHECK(context, buffers[1].destroyCount == 1 && buffers[1].destroyedAtFence == 11);
    NOVA_MCHECK(context, buffers[2].destroyCount == 0 && queue.PendingCount() == 1);
    NOVA_MCHECK(context, accounting.Stats(gpuDomain).pendingFreeBytes == 1024u);

    // Frame +3 -> fence 12 completes: buffer 2 destroyed; all pending bytes reclaimed!
    collect.currentFence = 12;
    NOVA_MCHECK(context, queue.CollectCompleted(rhi::SubmissionToken{12, 1}, onDestroy, &collect) == 1);
    NOVA_MCHECK(context, buffers[2].destroyCount == 1 && buffers[2].destroyedAtFence == 12);
    NOVA_MCHECK(context, queue.PendingCount() == 0 && queue.DestroyedCount() == 3);

    // Duplicate fence 12 collection is idempotent (destroys 0, no double free)
    NOVA_MCHECK(context, queue.CollectCompleted(rhi::SubmissionToken{12, 1}, onDestroy, &collect) == 0);
    NOVA_MCHECK(context, collect.allOk);
    NOVA_MCHECK(context, tagRegistry.VerifyAllBalances());
    NOVA_MCHECK(context, tagRegistry.GlobalSummary().cpuLiveBytes == 0 &&
                             tagRegistry.GlobalSummary().cpuPendingFenceBytes == 0);
    NOVA_MCHECK(context, pressure.CanAdmitNonCriticalAllocation(tagRegistry, 256));

    queue.Reset();
    NOVA_MCHECK(context, gpuAlloc.IsClean() && queueAlloc.IsClean());
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0 &&
                             accounting.Global().pendingFreeBytes == 0);
    context.MixDigest(totalReserved);
}

void CombinedReaderAndDeviceFenceDualGate(TestContext& context) noexcept {
    constexpr uint64_t kOwnerThread = 1001;
    constexpr uint64_t kWorkerThread = 2002;

    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId combinedDomain = accounting.CreateDomain("gpu.shared_payload", root);
    DomainBoundAllocator payloadAlloc(accounting, combinedDomain);
    MemoryAccounting queueLedger;
    DomainBoundAllocator queueAlloc(queueLedger, queueLedger.CreateDomain("queue"));

    {
        DualGateReclaimer reclaimer(payloadAlloc, kOwnerThread);
        NOVA_MCHECK(context, reclaimer.Initialize(queueAlloc.Context()));

        // Case A: CPU readers exit BEFORE device fence completes
        DualGatedResource* resA = reclaimer.AllocateResource(1, 384, 64, 2);
        NOVA_MCHECK(context, resA != nullptr);
        NOVA_MCHECK(context, reclaimer.Retire(*resA, rhi::SubmissionToken{20, 1}));

        // Drop reader 1 -> 1 left, fence not done
        NOVA_MCHECK(context, reclaimer.ReleaseReader(*resA, kOwnerThread));
        NOVA_MCHECK(context, !resA->physicallyFreed && resA->readerCount == 1);
        // Drop reader 2 -> 0 readers left, STILL blocked by fence 20!
        NOVA_MCHECK(context, reclaimer.ReleaseReader(*resA, kOwnerThread));
        NOVA_MCHECK(context, !resA->physicallyFreed && resA->readerCount == 0 && !resA->fenceCompleted);
        NOVA_MCHECK(context, payloadAlloc.PendingFreeBlocks() == 1);

        // Fence 19 does not unlock resA
        NOVA_MCHECK(context, reclaimer.AdvanceDeviceFence(rhi::SubmissionToken{19, 1}, kOwnerThread) == 0);
        NOVA_MCHECK(context, !resA->physicallyFreed);

        // Fence 20 arrives on WRONG thread -> fence marked complete, but physical free deferred to owner thread!
        NOVA_MCHECK(context, reclaimer.AdvanceDeviceFence(rhi::SubmissionToken{20, 1}, kWorkerThread) == 0);
        NOVA_MCHECK(context, resA->fenceCompleted && !resA->physicallyFreed);
        NOVA_MCHECK(context, reclaimer.WrongThreadRejectedCount() == 1);

        // Flush on wrong thread rejected; flush on owner thread physically frees resA once!
        NOVA_MCHECK(context, reclaimer.FlushOwnerThread(kWorkerThread) == 0);
        NOVA_MCHECK(context, !resA->physicallyFreed);
        NOVA_MCHECK(context, reclaimer.FlushOwnerThread(kOwnerThread) == 1);
        NOVA_MCHECK(context, resA->physicallyFreed && resA->freeCount == 1 && resA->freedOnThreadId == kOwnerThread);
        NOVA_MCHECK(context, payloadAlloc.PendingFreeBlocks() == 0);

        // Case B: Device fence completes BEFORE last CPU reader exits
        DualGatedResource* resB = reclaimer.AllocateResource(2, 512, 64, 2);
        NOVA_MCHECK(context, resB != nullptr);
        NOVA_MCHECK(context, reclaimer.Retire(*resB, rhi::SubmissionToken{25, 1}));

        // Fence 25 completes while 2 CPU readers still hold references -> MUST NOT free yet!
        NOVA_MCHECK(context, reclaimer.AdvanceDeviceFence(rhi::SubmissionToken{25, 1}, kOwnerThread) == 0);
        NOVA_MCHECK(context, resB->fenceCompleted && !resB->physicallyFreed && resB->readerCount == 2);
        // Payload still readable by remaining readers
        NOVA_MCHECK(context, static_cast<unsigned char*>(resB->payload)[0] == 2u &&
                                 static_cast<unsigned char*>(resB->payload)[511] == 2u);

        // Reader 1 exits on worker thread -> still 1 reader left, still alive
        NOVA_MCHECK(context, reclaimer.ReleaseReader(*resB, kWorkerThread));
        NOVA_MCHECK(context, !resB->physicallyFreed && resB->readerCount == 1);
        NOVA_MCHECK(context, static_cast<unsigned char*>(resB->payload)[255] == 2u);

        // Final reader exits on WRONG worker thread -> NOT freed on worker thread!
        NOVA_MCHECK(context, reclaimer.ReleaseReader(*resB, kWorkerThread));
        NOVA_MCHECK(context, !resB->physicallyFreed && resB->readerCount == 0);
        NOVA_MCHECK(context, payloadAlloc.PendingFreeBlocks() == 1);

        // Owner thread flushes -> exact release point!
        NOVA_MCHECK(context, reclaimer.FlushOwnerThread(kOwnerThread) == 1);
        NOVA_MCHECK(context, resB->physicallyFreed && resB->freeCount == 1 && resB->freedOnThreadId == kOwnerThread);
        NOVA_MCHECK(context, reclaimer.FlushOwnerThread(kOwnerThread) == 0);
    }

    NOVA_MCHECK(context, payloadAlloc.IsClean() && queueAlloc.IsClean());
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0 &&
                             accounting.Global().pendingFreeBytes == 0);
    context.MixDigest(accounting.Stats(combinedDomain).peakActiveBytes);
}

} // namespace

void RunDeferredFenceSuite(TestContext& context) noexcept {
    RunCase(context, "FENCE-01 snapshot reader-ref deferred release and SharedCount guards",
            SnapshotReaderDeferredReleaseTiming);
    RunCase(context, "FENCE-02 GPU device fence 3-frame deferred deletion and epoch rejection",
            GpuDeviceFenceThreeFrameDeferredDeletion);
    RunCase(context, "FENCE-03 combined reader-ref + device-fence + owner-thread dual gate",
            CombinedReaderAndDeviceFenceDualGate);
}

} // namespace nova::memtest
