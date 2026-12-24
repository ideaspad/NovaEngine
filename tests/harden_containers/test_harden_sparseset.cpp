#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "components/component_pool.hpp"
#include "foundation.hpp"
#include "test_support.hpp"

namespace nova::harden {

namespace {

struct AllocTotals {
    uint64_t totalAllocs = 0;
    uint64_t totalFrees = 0;
    uint64_t activeCount = 0;
    uint64_t activeBytes = 0;
    uint64_t invalidDeallocs = 0;
    uint64_t crossDeallocs = 0;
    uint64_t alignmentViolations = 0;

    void Record(const FaultAllocator& alloc) noexcept {
        totalAllocs += alloc.TotalAllocs();
        totalFrees += alloc.TotalFrees();
        activeCount += alloc.ActiveCount();
        activeBytes += alloc.ActiveBytes();
        invalidDeallocs += alloc.InvalidDeallocs();
        crossDeallocs += alloc.CrossDeallocs();
        alignmentViolations += alloc.AlignmentViolations();
    }
};

AllocTotals g_allocTotals{};

struct UnbindRecord {
    uint64_t count = 0;
    uint64_t lastEntityRaw = 0;
    int64_t lastValue = 0;
    bool attemptedReentrant = false;
    bool reentrantAddRejected = false;
    bool reentrantRemoveRejected = false;
    ComponentPool<MoveOnlyTracked>* pool = nullptr;
    EntityHandle extraHandle{};
};

void OnUnbindTracked(void* ctxPtr, EntityHandle h, MoveOnlyTracked& comp) {
    UnbindRecord* rec = static_cast<UnbindRecord*>(ctxPtr);
    ++rec->count;
    rec->lastEntityRaw = h.raw;
    rec->lastValue = comp.value;
    if (rec->pool != nullptr && !rec->attemptedReentrant) {
        rec->attemptedReentrant = true;
        const Result<void> addRes = rec->pool->Add(rec->extraHandle, MoveOnlyTracked(999, 9));
        const Result<void> remRes = rec->pool->Remove(h);
        rec->reentrantAddRejected = addRes.IsErr() && addRes.Code() == ErrorCode::InvalidState;
        rec->reentrantRemoveRejected = remRes.IsErr() && remRes.Code() == ErrorCode::InvalidState;
    }
}

Result<MoveOnlyTracked> FailingFactory(void*) {
    return Result<MoveOnlyTracked>::Failure(Error{ErrorCode::InvalidArgument, "Factory", "fail", 0});
}

Result<MoveOnlyTracked> OkFactory(void* state) {
    const int64_t val = *static_cast<const int64_t*>(state);
    return Result<MoveOnlyTracked>::Success(MoveOnlyTracked(val, 77));
}

struct AllocFactoryState {
    FaultAllocator* alloc = nullptr;
    int64_t value = 0;
};

Result<Unique<MoveOnlyTracked>> AllocUniqueFactory(void* state) {
    AllocFactoryState* st = static_cast<AllocFactoryState*>(state);
    Unique<MoveOnlyTracked> u = MakeUnique<MoveOnlyTracked>(st->alloc->Context(), st->value, 88u);
    if (!u) {
        return Result<Unique<MoveOnlyTracked>>::Failure(Error{ErrorCode::OutOfMemory, "Factory", "oom", 0});
    }
    return Result<Unique<MoveOnlyTracked>>::Success(std::move(u));
}

template <typename T>
void SelfMoveAssign(T& dst, T& src) noexcept {
    dst = std::move(src);
}

void TestSparseSetCapacityExactAbaSelfMoveAndOom(HardenContext& ctx) {
    MoveOnlyTracked::ResetCounters();
    FaultAllocator alloc;
    {
        // 1. Capacity-exact minimum pool (capacity == 1): 4-step OOM rollback, exact fill, overflow rejection,
        //    swap-remove single element (no move-assign), and refill.
        EntityRegistry regMin(4, PackWorld(5, 1));
        EntityHandle m0 = regMin.Create(1).Value();
        EntityHandle m1 = regMin.Create(1).Value();
        for (int failStep = 1; failStep <= 4; ++failStep) {
            ComponentPool<MoveOnlyTracked> cap1(regMin, alloc.Context());
            alloc.FailOnAttempt(alloc.Attempts() + static_cast<uint64_t>(failStep));
            const Result<void> r = cap1.Reserve(1u);
            alloc.AllowAll();
            HARDEN_CHECK(ctx, r.IsErr() && r.Code() == ErrorCode::OutOfMemory && cap1.Capacity() == 0u);
            HARDEN_CHECK(ctx, cap1.Reserve(1u).IsOk() && cap1.Capacity() == 1u);
            HARDEN_CHECK(ctx, cap1.Add(m0, MoveOnlyTracked(10 + failStep, 1)).IsOk() && cap1.Size() == 1u);
            HARDEN_CHECK(ctx, cap1.Add(m1, MoveOnlyTracked(99, 2)).Code() == ErrorCode::OutOfCapacity &&
                                  cap1.Size() == 1u && cap1.Get(m0)->value == 10 + failStep);
            const uint64_t moveAssignBefore = MoveOnlyTracked::moveAssigned;
            HARDEN_CHECK(ctx, cap1.Remove(m0).IsOk() && cap1.Size() == 0u &&
                                  MoveOnlyTracked::moveAssigned == moveAssignBefore);
            HARDEN_CHECK(ctx, cap1.Add(m1, MoveOnlyTracked(200 + failStep, 3)).IsOk() &&
                                  cap1.Get(m1)->value == 200 + failStep);
        }
        HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0);

        // 2. Capacity-exact full pool (capacity == 8) + EntityRegistry capacity-exact (8/8) + deterministic reuse.
        EntityRegistry regExact(8, PackWorld(6, 1));
        EntityHandle ents[8] = {};
        for (int i = 0; i < 8; ++i) {
            Result<EntityHandle> created = regExact.Create(1);
            HARDEN_CHECK(ctx, created.IsOk() && created.Value().Index() == static_cast<uint32_t>(i));
            ents[i] = created.Value();
        }
        HARDEN_CHECK(ctx, regExact.AliveCount() == 8u && regExact.AvailableCount() == 0u);
        HARDEN_CHECK(ctx, regExact.Create(1).Code() == ErrorCode::OutOfCapacity);

        ComponentPool<MoveOnlyTracked> fullPool(regExact, alloc.Context());
        HARDEN_CHECK(ctx, fullPool.Reserve(8u).IsOk() && fullPool.Capacity() == 8u);
        for (int i = 0; i < 8; ++i) {
            HARDEN_CHECK(ctx, fullPool.Add(ents[i], MoveOnlyTracked((i + 1) * 10, static_cast<uint64_t>(i))).IsOk());
        }
        HARDEN_CHECK(ctx, fullPool.Size() == 8u);
        // Deferred net-zero edit at exact full capacity (Remove + Add while borrowed).
        {
            ComponentPool<MoveOnlyTracked>::Query q = fullPool.Borrow();
            HARDEN_CHECK(ctx, fullPool.Remove(ents[3]).IsOk());
            HARDEN_CHECK(ctx, fullPool.Add(ents[3], MoveOnlyTracked(333, 33)).IsOk());
            HARDEN_CHECK(ctx, fullPool.Size() == 8u);
        }
        HARDEN_CHECK(ctx, fullPool.Size() == 8u && fullPool.Get(ents[3])->value == 333);

        // Self-move on retrieved owning element in-place inside ComponentPool (SmallVector<MoveOnlyTracked, 2>).
        {
            ComponentPool<SmallVector<MoveOnlyTracked, 2>> svPool(regExact, alloc.Context());
            HARDEN_CHECK(ctx, svPool.Reserve(4u).IsOk());
            SmallVector<MoveOnlyTracked, 2> v0(alloc.Context());
            SmallVector<MoveOnlyTracked, 2> v1(alloc.Context());
            HARDEN_CHECK(ctx, v0.Reserve(4u) && v0.TryEmplaceBack(11, 1) && v0.TryEmplaceBack(22, 2));
            HARDEN_CHECK(ctx, v1.TryEmplaceBack(33, 3));
            HARDEN_CHECK(ctx, svPool.Add(ents[0], std::move(v0)).IsOk());
            HARDEN_CHECK(ctx, svPool.Add(ents[1], std::move(v1)).IsOk());
            SmallVector<MoveOnlyTracked, 2>* got0 = svPool.Get(ents[0]);
            HARDEN_CHECK(ctx, got0 != nullptr && !got0->IsInline() && got0->Size() == 2u);
            SelfMoveAssign(*got0, *got0);
            HARDEN_CHECK(ctx, !got0->IsInline() && got0->Size() == 2u && (*got0)[0].value == 11 &&
                                  (*got0)[1].value == 22);
            SmallVector<MoveOnlyTracked, 2>* got1 = svPool.Get(ents[1]);
            HARDEN_CHECK(ctx, got1 != nullptr && got1->IsInline() && got1->Size() == 1u);
            SelfMoveAssign(*got1, *got1);
            HARDEN_CHECK(ctx, got1->IsInline() && got1->Size() == 1u && (*got1)[0].value == 33);
            HARDEN_CHECK(ctx, svPool.Remove(ents[0]).IsOk() && svPool.Get(ents[1])->Size() == 1u &&
                                  (*svPool.Get(ents[1]))[0].value == 33);
        }

        // 3. Generation wrap, ABA across slot recycle, permanent retirement at kMaxGeneration,
        //    forged type-tag rejection, and destructor unbind on non-empty pool.
        EntityRegistry regWrap(4, PackWorld(7, 1), EntityHandle::kMaxGeneration - 1u);
        UnbindRecord wrapUnbind{};
        {
            ComponentPool<MoveOnlyTracked>::Unbind cb(&OnUnbindTracked, &wrapUnbind, nullptr);
            ComponentPool<MoveOnlyTracked> wrapPool(regWrap, alloc.Context(), std::move(cb));
            HARDEN_CHECK(ctx, wrapPool.Reserve(4u).IsOk());

            EntityHandle hPrev = regWrap.Create(2).Value();
            HARDEN_CHECK(ctx, hPrev.Index() == 0u && hPrev.Generation() == EntityHandle::kMaxGeneration - 1u &&
                                  hPrev.TypeTag() == 2u && !regWrap.WillRetireOnDestroy(hPrev));
            HARDEN_CHECK(ctx, wrapPool.Add(hPrev, MoveOnlyTracked(701, 1)).IsOk());

            // Forged handles with same index/gen but different typeTag or tag==0 must be rejected.
            const EntityHandle wrongTag = EntityHandle::Pack(hPrev.Index(), hPrev.Generation(), 3u);
            const EntityHandle invalidTag = EntityHandle::Pack(hPrev.Index(), hPrev.Generation(), 0u);
            HARDEN_CHECK(ctx, !invalidTag.IsValid());
            HARDEN_CHECK(ctx, wrapPool.Get(wrongTag) == nullptr &&
                                  wrapPool.Find(wrongTag).Code() == ErrorCode::InvalidHandle &&
                                  wrapPool.Remove(wrongTag).Code() == ErrorCode::InvalidHandle);

            // Pending-destroy entity remains readable until CommitDestroyImmediate; cleanly remove before commit.
            HARDEN_CHECK(ctx, regWrap.MarkPendingDestroy(hPrev).IsOk() && regWrap.Pending(hPrev));
            HARDEN_CHECK(ctx, wrapPool.Get(hPrev) != nullptr && wrapPool.Get(hPrev)->value == 701);
            HARDEN_CHECK(ctx, wrapPool.Remove(hPrev).IsOk());
            HARDEN_CHECK(ctx, regWrap.CommitDestroyImmediate(hPrev).IsOk());
            HARDEN_CHECK(ctx, !regWrap.IsAlive(hPrev) && regWrap.RetiredCount() == 0u);

            // Recycle slot 0 at kMaxGeneration -> ABA check against stale hPrev while slot 0 is live!
            EntityHandle hMax = regWrap.Create(2).Value();
            HARDEN_CHECK(ctx, hMax.Index() == 0u && hMax.Generation() == EntityHandle::kMaxGeneration &&
                                  regWrap.WillRetireOnDestroy(hMax));
            HARDEN_CHECK(ctx, wrapPool.Add(hMax, MoveOnlyTracked(702, 2)).IsOk());
            HARDEN_CHECK(ctx, wrapPool.Get(hPrev) == nullptr);
            HARDEN_CHECK(ctx, wrapPool.Find(hPrev).Code() == ErrorCode::InvalidHandle);
            HARDEN_CHECK(ctx, wrapPool.Add(hPrev, MoveOnlyTracked(999, 9)).Code() == ErrorCode::InvalidHandle);
            HARDEN_CHECK(ctx, wrapPool.Remove(hPrev).Code() == ErrorCode::InvalidHandle);
            HARDEN_CHECK(ctx, wrapPool.Get(hMax) != nullptr && wrapPool.Get(hMax)->value == 702);

            // Cleanly retire slot 0 at kMaxGeneration: slot 0 permanently retired, next Create gets index 1!
            HARDEN_CHECK(ctx, wrapPool.Remove(hMax).IsOk());
            HARDEN_CHECK(ctx, regWrap.MarkPendingDestroy(hMax).IsOk() && regWrap.CommitDestroyImmediate(hMax).IsOk());
            HARDEN_CHECK(ctx, regWrap.RetiredCount() == 1u && regWrap.AvailableCount() == 3u);
            EntityHandle hSlot1 = regWrap.Create(2).Value();
            HARDEN_CHECK(ctx, hSlot1.Index() == 1u && hSlot1.Generation() == EntityHandle::kMaxGeneration - 1u);
            const EntityHandle forgedRetired[] = {
                EntityHandle::Pack(0u, 1u, 2u),
                EntityHandle::Pack(0u, EntityHandle::kMaxGeneration - 1u, 2u),
                EntityHandle::Pack(0u, EntityHandle::kMaxGeneration, 2u),
                EntityHandle{},
            };
            for (size_t i = 0; i < sizeof(forgedRetired) / sizeof(forgedRetired[0]); ++i) {
                HARDEN_CHECK(ctx, !regWrap.IsAlive(forgedRetired[i]));
                HARDEN_CHECK(ctx, wrapPool.Get(forgedRetired[i]) == nullptr);
                HARDEN_CHECK(ctx, wrapPool.Find(forgedRetired[i]).Code() == ErrorCode::InvalidHandle);
                HARDEN_CHECK(ctx, wrapPool.Add(forgedRetired[i], MoveOnlyTracked(1, 1)).Code() ==
                                      ErrorCode::InvalidHandle);
            }

            // Leave 2 live components in wrapPool at scope exit to verify destructor unbinds all cleanly.
            EntityHandle hSlot2 = regWrap.Create(2).Value();
            HARDEN_CHECK(ctx, wrapPool.Add(hSlot1, MoveOnlyTracked(801, 1)).IsOk());
            HARDEN_CHECK(ctx, wrapPool.Add(hSlot2, MoveOnlyTracked(802, 2)).IsOk());
        }
        HARDEN_CHECK(ctx, wrapUnbind.count == 4u && MoveOnlyTracked::live == 8); // 8 live in fullPool

        // 4. Construct() factory OOM rollback & clean retry on ComponentPool<Unique<MoveOnlyTracked>>.
        {
            ComponentPool<Unique<MoveOnlyTracked>> uPool(regExact, alloc.Context());
            HARDEN_CHECK(ctx, uPool.Reserve(4u).IsOk());
            AllocFactoryState st{&alloc, 505};
            alloc.FailNext();
            const Result<void> oomRes = uPool.Construct(ents[0], &AllocUniqueFactory, &st);
            alloc.AllowAll();
            HARDEN_CHECK(ctx, oomRes.IsErr() && oomRes.Code() == ErrorCode::OutOfMemory && uPool.Size() == 0u &&
                                  uPool.Get(ents[0]) == nullptr);
            HARDEN_CHECK(ctx, uPool.Construct(ents[0], &AllocUniqueFactory, &st).IsOk() && uPool.Size() == 1u &&
                                  (*uPool.Get(ents[0]))->value == 505);
            ctx.MixU64(static_cast<uint64_t>((*uPool.Get(ents[0]))->value));
        }
        ctx.MixU64(wrapUnbind.count);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);
}

void TestSparseSetReserveOomBoundsAndMoveOnly(HardenContext& ctx) {
    MoveOnlyTracked::ResetCounters();
    AlignedMoveOnly64::Reset();
    FaultAllocator alloc;
    {
        EntityRegistry reg(64, PackWorld(1, 1));
        EntityHandle e0 = reg.Create(1).Value();
        EntityHandle e1 = reg.Create(1).Value();
        EntityHandle e2 = reg.Create(1).Value();
        EntityHandle e3 = reg.Create(1).Value();

        // Unreserved pool rejects all mutations; invalid Reserve capacities rejected.
        ComponentPool<MoveOnlyTracked> unreserved(reg, alloc.Context());
        HARDEN_CHECK(ctx, unreserved.Add(e0, MoveOnlyTracked(1, 1)).Code() == ErrorCode::InvalidState);
        HARDEN_CHECK(ctx, unreserved.Remove(e0).Code() == ErrorCode::InvalidState);
        HARDEN_CHECK(ctx, unreserved.Get(e0) == nullptr);
        HARDEN_CHECK(ctx, unreserved.Reserve(0).Code() == ErrorCode::InvalidArgument);
        HARDEN_CHECK(ctx, unreserved.Reserve(kWorldEntityCapacityLimit + 1u).Code() == ErrorCode::InvalidArgument);

        // Dense storage may exceed the default world size. The sparse column follows the registry.
        // Fail each allocation in order (data, handles, edits, sparse) and retry on the same pool.
        for (unsigned capacity : {8u, 257u}) {
            for (int failStep = 1; failStep <= 4; ++failStep) {
                ComponentPool<MoveOnlyTracked> oomPool(reg, alloc.Context());
                alloc.FailOnAttempt(alloc.Attempts() + static_cast<uint64_t>(failStep));
                const Result<void> r = oomPool.Reserve(capacity);
                alloc.AllowAll();
                HARDEN_CHECK(ctx, r.IsErr() && r.Code() == ErrorCode::OutOfMemory);
                HARDEN_CHECK(ctx, oomPool.Add(e0, MoveOnlyTracked(1, 1)).Code() == ErrorCode::InvalidState);
                HARDEN_CHECK(ctx, oomPool.Reserve(capacity).IsOk());
                HARDEN_CHECK(ctx, oomPool.Reserve(capacity).Code() == ErrorCode::InvalidArgument);
                HARDEN_CHECK(ctx, oomPool.Add(e0, MoveOnlyTracked(100 + failStep, 1)).IsOk());
                HARDEN_CHECK(ctx, oomPool.Get(e0) != nullptr && oomPool.Get(e0)->value == 100 + failStep);
            }
        }
        HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0);

        // Move-only swap-remove back-patching + Construct factory + re-entrant unbind guard.
        UnbindRecord unbindRec{};
        ComponentPool<MoveOnlyTracked>::Unbind unbindCb(&OnUnbindTracked, &unbindRec, nullptr);
        ComponentPool<MoveOnlyTracked> pool(reg, alloc.Context(), std::move(unbindCb));
        unbindRec.pool = &pool;
        unbindRec.extraHandle = e3;
        HARDEN_CHECK(ctx, pool.Reserve(16).IsOk());

        // Construct with null factory and failing factory leave pool untouched.
        HARDEN_CHECK(ctx, pool.Construct(e0, nullptr, nullptr).Code() == ErrorCode::InvalidArgument);
        HARDEN_CHECK(ctx, pool.Construct(e0, &FailingFactory, nullptr).Code() == ErrorCode::InvalidArgument);
        HARDEN_CHECK(ctx, pool.Size() == 0 && pool.Get(e0) == nullptr);

        const int64_t factoryVal = 111;
        HARDEN_CHECK(ctx, pool.Construct(e0, &OkFactory, const_cast<int64_t*>(&factoryVal)).IsOk());
        HARDEN_CHECK(ctx, pool.Add(e1, MoveOnlyTracked(222, 2)).IsOk());
        HARDEN_CHECK(ctx, pool.Add(e2, MoveOnlyTracked(333, 3)).IsOk());
        HARDEN_CHECK(ctx, pool.Size() == 3 && MoveOnlyTracked::live == 3);
        HARDEN_CHECK(ctx, pool.Add(e1, MoveOnlyTracked(999, 9)).Code() == ErrorCode::AlreadyExists);

        // Remove head (e0): e2 must swap into row 0 and sparse[e2.Index()] back-patch to 0!
        HARDEN_CHECK(ctx, pool.Remove(e0).IsOk());
        HARDEN_CHECK(ctx, unbindRec.count == 1 && unbindRec.lastEntityRaw == e0.raw && unbindRec.lastValue == 111);
        HARDEN_CHECK(ctx, unbindRec.attemptedReentrant && unbindRec.reentrantAddRejected &&
                              unbindRec.reentrantRemoveRejected);
        HARDEN_CHECK(ctx, pool.Size() == 2 && MoveOnlyTracked::live == 2);
        HARDEN_CHECK(ctx, pool.Get(e0) == nullptr && pool.Find(e0).Code() == ErrorCode::NotFound);
        HARDEN_CHECK(ctx, pool.Get(e2) != nullptr && pool.Get(e2)->value == 333);
        HARDEN_CHECK(ctx, pool.Get(e1) != nullptr && pool.Get(e1)->value == 222);

        // Verify dense span order matches back-patched sparse index.
        {
            ComponentPool<MoveOnlyTracked>::Query q = pool.Borrow();
            HARDEN_CHECK(ctx, q.Entities().Size() == 2 && q.Data().Size() == 2);
            HARDEN_CHECK(ctx, q.Entities()[0] == e2 && q.Data()[0].value == 333);
            HARDEN_CHECK(ctx, q.Entities()[1] == e1 && q.Data()[1].value == 222);
        }

        // Remove last element (e1) then single remaining element (e2).
        HARDEN_CHECK(ctx, pool.Remove(e1).IsOk() && pool.Size() == 1 && pool.Get(e2)->value == 333);
        HARDEN_CHECK(ctx, pool.Remove(e2).IsOk() && pool.Size() == 0 && MoveOnlyTracked::live == 0);
        HARDEN_CHECK(ctx, pool.Remove(e2).Code() == ErrorCode::NotFound);

        // Stale / recycled handle protection & forgotten-component guard.
        HARDEN_CHECK(ctx, pool.Add(e0, MoveOnlyTracked(555, 5)).IsOk());
        HARDEN_CHECK(ctx, reg.MarkPendingDestroy(e0).IsOk());
        HARDEN_CHECK(ctx, reg.CommitDestroyImmediate(e0).IsOk());
        HARDEN_CHECK(ctx, pool.Get(e0) == nullptr && pool.Find(e0).Code() == ErrorCode::InvalidHandle);
        HARDEN_CHECK(ctx, pool.Remove(e0).Code() == ErrorCode::InvalidHandle);
        // Recreate slot 0 with generation 2: ComponentPool must reject Add with InvalidState because
        // stale component for old generation was never retired!
        EntityHandle e0Gen2 = reg.Create(1).Value();
        HARDEN_CHECK(ctx, e0Gen2.Index() == e0.Index() && e0Gen2.Generation() == 2);
        HARDEN_CHECK(ctx, pool.Get(e0Gen2) == nullptr);
        HARDEN_CHECK(ctx, pool.Add(e0Gen2, MoveOnlyTracked(666, 6)).Code() == ErrorCode::InvalidState);

        // Over-aligned 64B move-only ComponentPool + String ComponentPool!
        ComponentPool<AlignedMoveOnly64> alignedPool(reg, alloc.Context());
        HARDEN_CHECK(ctx, alignedPool.Reserve(8).IsOk());
        HARDEN_CHECK(ctx, alignedPool.Add(e1, AlignedMoveOnly64(42)).IsOk());
        HARDEN_CHECK(ctx, alignedPool.Add(e2, AlignedMoveOnly64(84)).IsOk());
        HARDEN_CHECK(ctx, alignedPool.Remove(e1).IsOk() && alignedPool.Get(e2)->words[0] == 84 &&
                              AlignedMoveOnly64::misaligns == 0);

        ComponentPool<String> strPool(reg, alloc.Context());
        HARDEN_CHECK(ctx, strPool.Reserve(8).IsOk());
        String s1(alloc.Context());
        String s2(alloc.Context());
        HARDEN_CHECK(ctx, s1.TryAssign(StringView("hero_component")) && s2.TryAssign(StringView("boss_component")));
        HARDEN_CHECK(ctx, strPool.Add(e1, std::move(s1)).IsOk() && strPool.Add(e2, std::move(s2)).IsOk());
        HARDEN_CHECK(ctx, strPool.Remove(e1).IsOk() && strPool.Get(e2)->View().Equals(StringView("boss_component")));
        ctx.MixU64(unbindRec.count);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 &&
                          AlignedMoveOnly64::live == 0 && AlignedMoveOnly64::misaligns == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);
}

void TestSparseSetNestedBorrowsAndDeferredEdits(HardenContext& ctx) {
    MoveOnlyTracked::ResetCounters();
    FaultAllocator alloc;
    {
        EntityRegistry reg(16, PackWorld(2, 1));
        EntityHandle e[6];
        for (int i = 0; i < 6; ++i) {
            e[i] = reg.Create(1).Value();
        }
        // Capacity = 4 rows AND 4 edit slots!
        ComponentPool<MoveOnlyTracked> pool(reg, alloc.Context());
        HARDEN_CHECK(ctx, pool.Reserve(4).IsOk());
        HARDEN_CHECK(ctx, pool.Add(e[0], MoveOnlyTracked(10, 0)).IsOk());
        HARDEN_CHECK(ctx, pool.Add(e[1], MoveOnlyTracked(20, 1)).IsOk());

        // Nested borrows (depth 1 -> depth 2 -> depth 1 -> depth 0):
        // Edits MUST NOT flush until outermost Query drops!
        {
            ComponentPool<MoveOnlyTracked>::Query outer = pool.Borrow();
            HARDEN_CHECK(ctx, pool.Borrowed() && outer.Data().Size() == 2);
            {
                ComponentPool<MoveOnlyTracked>::Query inner = pool.Borrow();
                // Queue: Remove e[0], Add e[0] with new value 101, Add e[2], Add e[3] (4 edits = edit cap!).
                HARDEN_CHECK(ctx, pool.Remove(e[0]).IsOk());
                HARDEN_CHECK(ctx, pool.Remove(e[0]).Code() == ErrorCode::NotFound); // projected absent
                HARDEN_CHECK(ctx, pool.Add(e[0], MoveOnlyTracked(101, 10)).IsOk());
                HARDEN_CHECK(ctx, pool.Add(e[0], MoveOnlyTracked(102, 10)).Code() == ErrorCode::AlreadyExists);
                HARDEN_CHECK(ctx, pool.Add(e[2], MoveOnlyTracked(30, 2)).IsOk());
                HARDEN_CHECK(ctx, pool.Add(e[3], MoveOnlyTracked(40, 3)).IsOk());
                // Now projected size == 4 (at row limit) AND edits == 4 (at edit limit):
                HARDEN_CHECK(ctx, pool.Add(e[4], MoveOnlyTracked(50, 4)).Code() == ErrorCode::OutOfCapacity);
                // Even a Remove exceeds edit buffer (4 edits already queued):
                HARDEN_CHECK(ctx, pool.Remove(e[1]).Code() == ErrorCode::OutOfCapacity);
                // Dense span MUST remain untouched while borrowed!
                HARDEN_CHECK(ctx, inner.Data().Size() == 2 && inner.Data()[0].value == 10 &&
                                      inner.Data()[1].value == 20);
            }
            // Inner dropped, outer STILL active -> MUST NOT have flushed yet!
            HARDEN_CHECK(ctx, pool.Borrowed() && outer.Data().Size() == 2 && outer.Data()[0].value == 10);
        }
        // Outermost dropped -> flushed atomically!
        HARDEN_CHECK(ctx, !pool.Borrowed() && pool.Size() == 4 && MoveOnlyTracked::live == 4);
        HARDEN_CHECK(ctx, pool.Get(e[0])->value == 101 && pool.Get(e[1])->value == 20 &&
                              pool.Get(e[2])->value == 30 && pool.Get(e[3])->value == 40);

        // Row limit overflow while edit buffer still has room.
        {
            ComponentPool<MoveOnlyTracked>::Query q = pool.Borrow();
            HARDEN_CHECK(ctx, pool.Add(e[4], MoveOnlyTracked(50, 4)).Code() == ErrorCode::OutOfCapacity);
            HARDEN_CHECK(ctx, pool.Remove(e[1]).IsOk());
            HARDEN_CHECK(ctx, pool.Add(e[4], MoveOnlyTracked(50, 4)).IsOk());
        }
        HARDEN_CHECK(ctx, pool.Size() == 4 && pool.Get(e[1]) == nullptr && pool.Get(e[4])->value == 50);
        ctx.MixU64(static_cast<uint64_t>(pool.Get(e[4])->value));
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);
}

void TestSparseSetDifferentialFuzz(HardenContext& ctx) {
    // 2,000-op randomized differential fuzz on ComponentPool<Unique<MoveOnlyTracked>>
    // checking full dense-sparse bijection on every step!
    MoveOnlyTracked::ResetCounters();
    FaultAllocator alloc;
    {
        static constexpr uint32_t kCap = 64;
        EntityRegistry reg(kCap, PackWorld(3, 1));
        ComponentPool<Unique<MoveOnlyTracked>> pool(reg, alloc.Context());
        HARDEN_CHECK(ctx, pool.Reserve(kCap).IsOk());

        EntityHandle slotHandles[kCap] = {};
        bool slotAlive[kCap] = {};
        bool slotHasComp[kCap] = {};
        int64_t slotValue[kCap] = {};
        size_t oracleCompCount = 0;

        auto verifyBijection = [&]() noexcept -> bool {
            if (pool.Size() != oracleCompCount || MoveOnlyTracked::live != static_cast<int64_t>(oracleCompCount)) {
                return false;
            }
            ComponentPool<Unique<MoveOnlyTracked>>::Query q = pool.Borrow();
            Span<Unique<MoveOnlyTracked>> data = q.Data();
            Span<const EntityHandle> ents = q.Entities();
            if (data.Size() != oracleCompCount || ents.Size() != oracleCompCount) {
                return false;
            }
            for (size_t i = 0; i < oracleCompCount; ++i) {
                const EntityHandle h = ents[i];
                if (!reg.IsAlive(h) || h.Index() >= kCap || !slotAlive[h.Index()] || !slotHasComp[h.Index()]) {
                    return false;
                }
                const Unique<MoveOnlyTracked>* resolved = pool.Get(h);
                if (resolved != data.Data() + i || resolved->Get() == nullptr ||
                    (*resolved)->value != slotValue[h.Index()]) {
                    return false;
                }
            }
            for (uint32_t s = 0; s < kCap; ++s) {
                if (slotAlive[s]) {
                    const Unique<MoveOnlyTracked>* got = pool.Get(slotHandles[s]);
                    if (slotHasComp[s]) {
                        if (got == nullptr || got->Get() == nullptr || (*got)->value != slotValue[s]) {
                            return false;
                        }
                    } else if (got != nullptr) {
                        return false;
                    }
                }
            }
            return true;
        };

        Pcg32 rng(UINT64_C(0x59A5E001), UINT64_C(7));
        int64_t nextVal = 1;
        bool ok = true;

        for (uint32_t step = 0; step < 2000; ++step) {
            const uint32_t op = DrawBound(rng, 100);
            if (op < 25) {
                // Create entity
                Result<EntityHandle> created = reg.Create(1);
                if (created.IsOk()) {
                    const EntityHandle h = created.Value();
                    slotHandles[h.Index()] = h;
                    slotAlive[h.Index()] = true;
                    slotHasComp[h.Index()] = false;
                    slotValue[h.Index()] = 0;
                }
            } else if (op < 55) {
                // Add component to random slot
                const uint32_t s = DrawBound(rng, kCap);
                if (slotAlive[s]) {
                    const int64_t v = nextVal++;
                    Unique<MoveOnlyTracked> comp = MakeUnique<MoveOnlyTracked>(alloc.Context(), v, step);
                    const Result<void> res = pool.Add(slotHandles[s], std::move(comp));
                    if (slotHasComp[s]) {
                        if (res.Code() != ErrorCode::AlreadyExists) {
                            ok = false;
                        }
                    } else {
                        if (!res.IsOk()) {
                            ok = false;
                        } else {
                            slotHasComp[s] = true;
                            slotValue[s] = v;
                            ++oracleCompCount;
                        }
                    }
                }
            } else if (op < 78) {
                // Remove component from random slot
                const uint32_t s = DrawBound(rng, kCap);
                if (slotAlive[s]) {
                    const Result<void> res = pool.Remove(slotHandles[s]);
                    if (slotHasComp[s]) {
                        if (!res.IsOk()) {
                            ok = false;
                        } else {
                            slotHasComp[s] = false;
                            slotValue[s] = 0;
                            --oracleCompCount;
                        }
                    } else if (res.Code() != ErrorCode::NotFound) {
                        ok = false;
                    }
                }
            } else if (op < 90) {
                // Borrowed multi-edit batch (3..5 deferred ops flushed together!)
                const uint32_t batchOps = 3 + DrawBound(rng, 3);
                {
                    ComponentPool<Unique<MoveOnlyTracked>>::Query q = pool.Borrow();
                    for (uint32_t b = 0; b < batchOps; ++b) {
                        const uint32_t s = DrawBound(rng, kCap);
                        if (!slotAlive[s]) {
                            continue;
                        }
                        if (slotHasComp[s]) {
                            if (pool.Remove(slotHandles[s]).IsOk()) {
                                slotHasComp[s] = false;
                                slotValue[s] = 0;
                                --oracleCompCount;
                            } else {
                                ok = false;
                            }
                        } else {
                            const int64_t v = nextVal++;
                            Unique<MoveOnlyTracked> comp = MakeUnique<MoveOnlyTracked>(alloc.Context(), v, step);
                            if (pool.Add(slotHandles[s], std::move(comp)).IsOk()) {
                                slotHasComp[s] = true;
                                slotValue[s] = v;
                                ++oracleCompCount;
                            } else {
                                ok = false;
                            }
                        }
                    }
                }
            } else {
                // Cleanly retire component (if any) + destroy entity so slot can recycle with next generation!
                const uint32_t s = DrawBound(rng, kCap);
                if (slotAlive[s]) {
                    if (slotHasComp[s]) {
                        if (!pool.Remove(slotHandles[s]).IsOk()) {
                            ok = false;
                        }
                        slotHasComp[s] = false;
                        slotValue[s] = 0;
                        --oracleCompCount;
                    }
                    if (!reg.MarkPendingDestroy(slotHandles[s]).IsOk() ||
                        !reg.CommitDestroyImmediate(slotHandles[s]).IsOk()) {
                        ok = false;
                    }
                    slotAlive[s] = false;
                }
            }

            if (!ok || !verifyBijection()) {
                ok = false;
                break;
            }
            if ((step & 63u) == 0) {
                ctx.MixU64(static_cast<uint64_t>(oracleCompCount));
                uint64_t sum = 0;
                for (uint32_t s = 0; s < kCap; ++s) {
                    if (slotAlive[s] && slotHasComp[s]) {
                        sum += static_cast<uint64_t>(slotValue[s]) * (s + 1);
                    }
                }
                ctx.MixU64(sum);
            }
        }
        HARDEN_CHECK(ctx, ok);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);
}

} // namespace

} // namespace nova::harden

int main() {
    using namespace nova::harden;

    const char* tag = nova::FoundationVersionTag();
    if (tag == nullptr || strcmp(tag, "nova-foundation-0.1") != 0) {
        printf("FAIL foundation version tag\n");
        return 1;
    }

    HardenContext ctx;
    ctx.ResetSuiteHash();
    RunCase(ctx, "SPARSESET reserve partial-OOM, move-only, swap-remove back-patch, re-entrancy",
            TestSparseSetReserveOomBoundsAndMoveOnly);
    RunCase(ctx, "SPARSESET nested borrows, deferred edit coalescing, capacity guards",
            TestSparseSetNestedBorrowsAndDeferredEdits);
    RunCase(ctx, "SPARSESET capacity-exact, ABA/retire, self-move, factory OOM",
            TestSparseSetCapacityExactAbaSelfMoveAndOom);
    RunCase(ctx, "SPARSESET 2000-op move-only differential fuzz with full bijection audit",
            TestSparseSetDifferentialFuzz);

    const bool allocBalanced = g_allocTotals.activeCount == 0 && g_allocTotals.activeBytes == 0 &&
                               g_allocTotals.totalAllocs == g_allocTotals.totalFrees &&
                               g_allocTotals.totalAllocs > 0 && g_allocTotals.invalidDeallocs == 0 &&
                               g_allocTotals.crossDeallocs == 0 && g_allocTotals.alignmentViolations == 0;

    printf("SUITE_SPARSESET checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures),
           static_cast<unsigned long long>(ctx.suiteHash));

    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu cross_deallocs=%llu align_violations=%llu\n",
           static_cast<unsigned long long>(g_allocTotals.totalAllocs),
           static_cast<unsigned long long>(g_allocTotals.totalFrees),
           static_cast<unsigned long long>(g_allocTotals.activeCount),
           static_cast<unsigned long long>(g_allocTotals.activeBytes),
           static_cast<unsigned long long>(g_allocTotals.invalidDeallocs),
           static_cast<unsigned long long>(g_allocTotals.crossDeallocs),
           static_cast<unsigned long long>(g_allocTotals.alignmentViolations));

    printf("HARDEN_SPARSESET_PASS cases=%llu checks=%llu failures=%llu alloc_balanced=%d overall_hash=%016llx\n",
           static_cast<unsigned long long>(ctx.cases),
           static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures),
           allocBalanced ? 1 : 0,
           static_cast<unsigned long long>(ctx.suiteHash));

    return (ctx.failures == 0 && allocBalanced) ? 0 : 1;
}
