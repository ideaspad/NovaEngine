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
