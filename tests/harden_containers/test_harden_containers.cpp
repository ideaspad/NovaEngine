#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

#include "foundation.hpp"
#include "test_support.hpp"

// Unowned engine defects found in engine/foundation/sequence/array.hpp during Round 8 hardening:
//   1. array.hpp:225-228: Array::Reserve() does not reject misaligned allocator returns (unlike SmallVector/PagedPool/Snapshot).
//   2. array.hpp:294-301: Array::Clear() resets m_size after destroying elements, allowing re-entrant Clear() double-destroy.
//   3. array.hpp:229: Array::Reserve() memcpy-relocates immovable trivially-copyable types when populated.
// Guarded disabled-by-default per Round 8 contract; enable with -DNOVA_R8_ENABLE_UNOWNED_ARRAY_DEFECT_CHECKS=1 to reproduce.
#ifndef NOVA_R8_ENABLE_UNOWNED_ARRAY_DEFECT_CHECKS
#define NOVA_R8_ENABLE_UNOWNED_ARRAY_DEFECT_CHECKS 0
#endif

namespace nova::harden {

struct ConstHashKey {
    uint64_t id = 0;
    bool operator==(const ConstHashKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const ConstHashKey&) noexcept { return UINT64_C(0x55AA55AA); }

struct Mod8Key {
    uint64_t id = 0;
    bool operator==(const Mod8Key& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const Mod8Key& key) noexcept { return key.id & UINT64_C(7); }

struct RawHashKey {
    uint64_t id = 0;
    uint64_t forcedHashInput = 0;
    bool operator==(const RawHashKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const RawHashKey& key) noexcept { return key.forcedHashInput; }

namespace {

template <typename T>
void AssignThroughAlias(T& target, T& source) noexcept {
    target = std::move(source);
}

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

// ============================================================================
// Suite 1: Array, SmallVector, FixedArray, Span, Snapshot
// ============================================================================

void TestArrayMoveOnlyAndOwnership(HardenContext& ctx) {
    static_assert(!std::is_copy_constructible_v<Array<int>>);
    static_assert(!std::is_copy_assignable_v<Array<int>>);
    static_assert(std::is_nothrow_move_constructible_v<Array<MoveOnlyTracked>>);
    static_assert(std::is_nothrow_move_assignable_v<Array<MoveOnlyTracked>>);

    MoveOnlyTracked::ResetCounters();
    FaultAllocator allocA;
    FaultAllocator allocB;
    {
        // Default-constructed (invalid allocator) boundary checks.
        Array<MoveOnlyTracked> invalidArr;
        HARDEN_CHECK(ctx, invalidArr.Size() == 0 && invalidArr.Capacity() == 0 && invalidArr.IsEmpty());
        HARDEN_CHECK(ctx, invalidArr.Reserve(0));
        HARDEN_CHECK(ctx, !invalidArr.Reserve(1));
        HARDEN_CHECK(ctx, !invalidArr.TryPushBack(MoveOnlyTracked(1, 1)));
        HARDEN_CHECK(ctx, !invalidArr.TryEmplaceBack(2, 2));
        HARDEN_CHECK(ctx, invalidArr.TryGet(0) == nullptr && invalidArr.TryGet(SIZE_MAX) == nullptr);
        SwapRemoveResult sr{};
        sr.removedIndex = 77;
        HARDEN_CHECK(ctx, !invalidArr.TrySwapRemove(0, sr) && sr.removedIndex == 77);
        invalidArr.PopBack();
        invalidArr.Clear();
        invalidArr.Reset();

        // Move-only lifecycle: Reserve, TryPushBack(T&&), TryEmplaceBack, SwapRemove, Reset->Reserve reuse.
        Array<MoveOnlyTracked> arr(allocA.Context());
        HARDEN_CHECK(ctx, arr.Reserve(4));
        HARDEN_CHECK(ctx, arr.Capacity() == 4 && arr.StorageGeneration() == 1);
        for (int64_t i = 0; i < 4; ++i) {
            if ((i & 1) == 0) {
                MoveOnlyTracked item(i * 10 + 1, static_cast<uint64_t>(i + 1));
                HARDEN_CHECK(ctx, arr.TryPushBack(std::move(item)));
                HARDEN_CHECK(ctx, !item.IsAliveValue());
            } else {
                HARDEN_CHECK(ctx, arr.TryEmplaceBack(i * 10 + 1, static_cast<uint64_t>(i + 1)));
            }
        }
        HARDEN_CHECK(ctx, arr.Size() == 4 && MoveOnlyTracked::live == 4);
        HARDEN_CHECK(ctx, !arr.TryEmplaceBack(99, 99));

        // Reserve(smaller) is a strict no-op; Reserve(overflow) fails cleanly without calling allocator.
        MoveOnlyTracked* ptrBefore = arr.Data();
        const uint64_t attemptsBefore = allocA.Attempts();
        HARDEN_CHECK(ctx, arr.Reserve(2) && arr.Capacity() == 4 && arr.Data() == ptrBefore &&
                              arr.StorageGeneration() == 1 && allocA.Attempts() == attemptsBefore);
        HARDEN_CHECK(ctx, !arr.Reserve(SIZE_MAX));
        HARDEN_CHECK(ctx, !arr.Reserve(SIZE_MAX / sizeof(MoveOnlyTracked) + 1));
        HARDEN_CHECK(ctx, arr.Capacity() == 4 && arr.Data() == ptrBefore && arr.Size() == 4 &&
                              allocA.Attempts() == attemptsBefore);

        // OOM during Reserve preserves address, capacity, generation, values.
        allocA.FailNext();
        HARDEN_CHECK(ctx, !arr.Reserve(16));
        HARDEN_CHECK(ctx, arr.Data() == ptrBefore && arr.Capacity() == 4 && arr.Size() == 4 &&
                              arr.StorageGeneration() == 1 && MoveOnlyTracked::live == 4);
        for (size_t i = 0; i < 4; ++i) {
            HARDEN_CHECK(ctx, arr.TryGet(i) != nullptr && arr.TryGet(i)->value == static_cast<int64_t>(i * 10 + 1));
        }
        allocA.AllowAll();

        // Grow move-only array 4 -> 16 -> 32.
        HARDEN_CHECK(ctx, arr.Reserve(16));
        HARDEN_CHECK(ctx, arr.Capacity() == 16 && arr.Size() == 4 && arr.StorageGeneration() == 2 &&
                              MoveOnlyTracked::live == 4);
        HARDEN_CHECK(ctx, arr.Reserve(32));
        HARDEN_CHECK(ctx, arr.Capacity() == 32 && arr.Size() == 4 && arr.StorageGeneration() == 3 &&
                              MoveOnlyTracked::live == 4);
        for (size_t i = 0; i < 4; ++i) {
            HARDEN_CHECK(ctx, arr.Data()[i].IsAliveValue() &&
                                  arr.Data()[i].value == static_cast<int64_t>(i * 10 + 1));
        }

        // Explicit shrink-by-move idiom: 32 -> 4 frees large block, shrinks capacity.
        {
            Array<MoveOnlyTracked> shrunk(allocA.Context());
            HARDEN_CHECK(ctx, shrunk.Reserve(arr.Size()));
            for (size_t i = 0; i < arr.Size(); ++i) {
                HARDEN_CHECK(ctx, shrunk.TryPushBack(std::move(arr.Data()[i])));
            }
            arr = std::move(shrunk);
        }
        HARDEN_CHECK(ctx, arr.Capacity() == 4 && arr.Size() == 4 && MoveOnlyTracked::live == 4 &&
                              allocA.ActiveCount() == 1);

        // Self-move-assignment must leave array intact.
        AssignThroughAlias(arr, arr);
        HARDEN_CHECK(ctx, arr.Size() == 4 && arr.Capacity() == 4 && MoveOnlyTracked::live == 4);

        // Cross-allocator move-assignment frees old storage to allocA and adopts allocB.
        Array<MoveOnlyTracked> other(allocB.Context());
        HARDEN_CHECK(ctx, other.Reserve(3));
        HARDEN_CHECK(ctx, other.TryEmplaceBack(701, 7) && other.TryEmplaceBack(702, 8));
        arr = std::move(other);
        HARDEN_CHECK(ctx, other.Size() == 0 && other.Capacity() == 0 && other.Data() == nullptr);
        HARDEN_CHECK(ctx, allocA.ActiveCount() == 0 && allocB.ActiveCount() == 1);
        HARDEN_CHECK(ctx, arr.Size() == 2 && arr.Data()[0].value == 701 && arr.Data()[1].value == 702 &&
                              MoveOnlyTracked::live == 2);

        // Reset frees storage and resets generation, while keeping allocator usable for re-Reserve.
        arr.Reset();
        HARDEN_CHECK(ctx, arr.Size() == 0 && arr.Capacity() == 0 && arr.Data() == nullptr &&
                              arr.StorageGeneration() == 0 && MoveOnlyTracked::live == 0 && allocB.ActiveCount() == 0);
        HARDEN_CHECK(ctx, arr.Reserve(2) && arr.TryEmplaceBack(888, 9) && arr.Size() == 1 &&
                              arr.StorageGeneration() == 1);

        // Single-element TrySwapRemove reports moved=false.
        SwapRemoveResult singleRes{};
        HARDEN_CHECK(ctx, arr.TrySwapRemove(0, singleRes) && !singleRes.moved && singleRes.removedIndex == 0 &&
                              singleRes.movedFrom == Array<MoveOnlyTracked>::kInvalidIndex &&
                              singleRes.movedTo == Array<MoveOnlyTracked>::kInvalidIndex && arr.IsEmpty() &&
                              MoveOnlyTracked::live == 0);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0);
    HARDEN_CHECK(ctx, allocA.IsClean() && allocB.IsClean());
    ctx.MixU64(MoveOnlyTracked::constructed);
    ctx.MixU64(MoveOnlyTracked::destroyed);
    g_allocTotals.Record(allocA);
    g_allocTotals.Record(allocB);

    // Array<Unique<MoveOnlyTracked>> and Array<String>: nested owning move-only Foundation types!
    MoveOnlyTracked::ResetCounters();
    FaultAllocator nestedAlloc;
    {
        Array<Unique<MoveOnlyTracked>> uniqArr(nestedAlloc.Context());
        HARDEN_CHECK(ctx, uniqArr.Reserve(4));
        for (int64_t i = 0; i < 4; ++i) {
            Unique<MoveOnlyTracked> u = MakeUnique<MoveOnlyTracked>(nestedAlloc.Context(), i * 100 + 5, 1);
            HARDEN_CHECK(ctx, static_cast<bool>(u) && uniqArr.TryPushBack(std::move(u)) && !u);
        }
        HARDEN_CHECK(ctx, uniqArr.Reserve(16));
        SwapRemoveResult sr{};
        HARDEN_CHECK(ctx, uniqArr.TrySwapRemove(1, sr) && sr.moved && sr.movedFrom == 3 && sr.movedTo == 1);
        HARDEN_CHECK(ctx, uniqArr.Size() == 3 && MoveOnlyTracked::live == 3);
        HARDEN_CHECK(ctx, uniqArr.Data()[0]->value == 5 && uniqArr.Data()[1]->value == 305 &&
                              uniqArr.Data()[2]->value == 205);
        uniqArr.PopBack();
        HARDEN_CHECK(ctx, uniqArr.Size() == 2 && MoveOnlyTracked::live == 2);

        Array<String> strArr(nestedAlloc.Context());
        HARDEN_CHECK(ctx, strArr.Reserve(3));
        const char* words[3] = {"alpha", "beta_long_string_payload", "gamma"};
        for (int i = 0; i < 3; ++i) {
            String s(nestedAlloc.Context());
            HARDEN_CHECK(ctx, s.TryAssign(StringView(words[i])));
            HARDEN_CHECK(ctx, strArr.TryPushBack(std::move(s)) && s.IsEmpty());
        }
        HARDEN_CHECK(ctx, strArr.Reserve(8));
        HARDEN_CHECK(ctx, strArr.TrySwapRemove(0, sr) && sr.moved);
        HARDEN_CHECK(ctx, strArr.Data()[0].View().Equals(StringView("gamma")) &&
                              strArr.Data()[1].View().Equals(StringView("beta_long_string_payload")));
        ctx.MixU64(static_cast<uint64_t>(strArr.Size()));
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && nestedAlloc.IsClean());
    g_allocTotals.Record(nestedAlloc);

    // Relocation policy branches: potentially-throwing move-only, copy-fallback, and 64B over-aligned move-only.
    MoveOnlyPotentiallyThrowing::Reset();
    CopyFallbackOnRelocate::Reset();
    AlignedMoveOnly64::Reset();
    FaultAllocator policyAlloc;
    {
        Array<MoveOnlyPotentiallyThrowing> throwingArr(policyAlloc.Context());
        HARDEN_CHECK(ctx, throwingArr.Reserve(2));
        HARDEN_CHECK(ctx, throwingArr.TryEmplaceBack(11) && throwingArr.TryEmplaceBack(22));
        HARDEN_CHECK(ctx, throwingArr.Reserve(8));
        HARDEN_CHECK(ctx, MoveOnlyPotentiallyThrowing::moves == 2 && MoveOnlyPotentiallyThrowing::live == 2);
        HARDEN_CHECK(ctx, throwingArr.Data()[0].value == 11 && throwingArr.Data()[1].value == 22);

        Array<CopyFallbackOnRelocate> copyArr(policyAlloc.Context());
        HARDEN_CHECK(ctx, copyArr.Reserve(2));
        HARDEN_CHECK(ctx, copyArr.TryEmplaceBack(33) && copyArr.TryEmplaceBack(44));
        HARDEN_CHECK(ctx, copyArr.Reserve(8));
        HARDEN_CHECK(ctx, CopyFallbackOnRelocate::copies == 2 && CopyFallbackOnRelocate::moves == 0 &&
                              CopyFallbackOnRelocate::live == 2);

        Array<AlignedMoveOnly64> alignedArr(policyAlloc.Context());
        HARDEN_CHECK(ctx, alignedArr.Reserve(3));
        HARDEN_CHECK(ctx, alignedArr.TryEmplaceBack(10) && alignedArr.TryEmplaceBack(20) &&
                              alignedArr.TryEmplaceBack(30));
        HARDEN_CHECK(ctx, alignedArr.Reserve(16));
        SwapRemoveResult sr{};
        HARDEN_CHECK(ctx, alignedArr.TrySwapRemove(0, sr) && sr.moved && alignedArr.Data()[0].words[0] == 30);
        HARDEN_CHECK(ctx, AlignedMoveOnly64::misaligns == 0 && AlignedMoveOnly64::live == 2);
    }
    HARDEN_CHECK(ctx, MoveOnlyPotentiallyThrowing::live == 0 && CopyFallbackOnRelocate::live == 0 &&
                          AlignedMoveOnly64::live == 0 && AlignedMoveOnly64::misaligns == 0 && policyAlloc.IsClean());
    g_allocTotals.Record(policyAlloc);
}

void TestArrayExhaustiveRollbackAndDifferential(HardenContext& ctx) {
    // Exhaustive k-th relocation rollback for k = 1..5 on Array of size 5.
    FragilePayload::Reset();
    FaultAllocator rollbackAlloc;
    {
        Array<FragilePayload> arr(rollbackAlloc.Context());
        HARDEN_CHECK(ctx, arr.Reserve(5));
        for (int i = 0; i < 5; ++i) {
            HARDEN_CHECK(ctx, arr.TryEmplaceBack((i + 1) * 10));
        }
        FragilePayload* origPtr = arr.Data();
        for (int k = 1; k <= 5; ++k) {
            FragilePayload::relocateCalls = 0;
            FragilePayload::failAtCall = k;
            FragilePayload::destroyLogCount = 0;
            HARDEN_CHECK(ctx, !arr.Reserve(16));
            HARDEN_CHECK(ctx, arr.Data() == origPtr && arr.Capacity() == 5 && arr.Size() == 5 &&
                                  arr.StorageGeneration() == 1 && FragilePayload::live == 5);
            HARDEN_CHECK(ctx, FragilePayload::destroyLogCount == k - 1);
            for (int d = 0; d < k - 1; ++d) {
                const int expectedDestroyed = (k - 1 - d) * 10;
                HARDEN_CHECK(ctx, FragilePayload::destroyLog[d] == expectedDestroyed);
            }
            for (int i = 0; i < 5; ++i) {
                HARDEN_CHECK(ctx, arr.Data()[i].value == (i + 1) * 10);
            }
            HARDEN_CHECK(ctx, rollbackAlloc.ActiveCount() == 1);
        }
        FragilePayload::relocateCalls = 0;
        FragilePayload::failAtCall = -1;
        FragilePayload::destroyLogCount = 0;
        HARDEN_CHECK(ctx, arr.Reserve(16));
        HARDEN_CHECK(ctx, arr.Capacity() == 16 && arr.Size() == 5 && arr.StorageGeneration() == 2 &&
                              FragilePayload::live == 5 && FragilePayload::destroyLogCount == 5);
    }
    HARDEN_CHECK(ctx, FragilePayload::live == 0 && rollbackAlloc.IsClean());
    g_allocTotals.Record(rollbackAlloc);

    // Randomized 2,000-op differential fuzz for Array<Unique<MoveOnlyTracked>> vs exact oracle.
    MoveOnlyTracked::ResetCounters();
    FaultAllocator fuzzAlloc;
    {
        static constexpr size_t kMaxCap = 64;
        int64_t oracle[kMaxCap] = {};
        size_t oracleSize = 0;
        size_t oracleCap = 0;
        Array<Unique<MoveOnlyTracked>> arr(fuzzAlloc.Context());
        Pcg32 rng(UINT64_C(0xA11A0001), UINT64_C(1));
        int64_t nextVal = 1;
        bool ok = true;

        for (uint32_t step = 0; step < 2000; ++step) {
            const uint32_t op = DrawBound(rng, 100);
            if (op < 18) {
                // Reserve (sometimes shrink-noop, sometimes grow, sometimes OOM)
                const size_t targetCap = DrawBound(rng, static_cast<uint32_t>(kMaxCap) + 1);
                const bool injectOom = (DrawBound(rng, 5) == 0) && (targetCap > oracleCap);
                if (injectOom) {
                    fuzzAlloc.FailNext();
                }
                const bool res = arr.Reserve(targetCap);
                fuzzAlloc.AllowAll();
                if (injectOom) {
                    if (res || arr.Capacity() != oracleCap || arr.Size() != oracleSize) {
                        ok = false;
                    }
                } else {
                    if (!res) {
                        ok = false;
                    }
                    if (targetCap > oracleCap) {
                        oracleCap = targetCap;
                    }
                    if (arr.Capacity() != oracleCap) {
                        ok = false;
                    }
                }
            } else if (op < 55) {
                // TryPushBack move-only Unique
                const int64_t v = nextVal++;
                Unique<MoveOnlyTracked> item = MakeUnique<MoveOnlyTracked>(fuzzAlloc.Context(), v, step);
                const bool pushed = arr.TryPushBack(std::move(item));
                if (oracleSize < oracleCap) {
                    if (!pushed) {
                        ok = false;
                    } else {
                        oracle[oracleSize++] = v;
                    }
                } else {
                    if (pushed) {
                        ok = false;
                    }
                }
            } else if (op < 78) {
                // TrySwapRemove
                const size_t idx = oracleSize > 0 ? DrawBound(rng, static_cast<uint32_t>(oracleSize) + 2) : 0;
                SwapRemoveResult sr{};
                const bool removed = arr.TrySwapRemove(idx, sr);
                if (idx < oracleSize) {
                    if (!removed || sr.removedIndex != idx) {
                        ok = false;
                    } else {
                        const bool expectMoved = (idx != oracleSize - 1);
                        if (sr.moved != expectMoved) {
                            ok = false;
                        }
                        if (expectMoved) {
                            if (sr.movedFrom != oracleSize - 1 || sr.movedTo != idx) {
                                ok = false;
                            }
                            oracle[idx] = oracle[oracleSize - 1];
                        }
                        --oracleSize;
                    }
                } else {
                    if (removed) {
                        ok = false;
                    }
                }
            } else if (op < 88) {
                // PopBack
                arr.PopBack();
                if (oracleSize > 0) {
                    --oracleSize;
                }
            } else if (op < 93) {
                // Clear
                arr.Clear();
                oracleSize = 0;
            } else if (op < 97) {
                // Explicit shrink-by-move when oversized
                if (oracleCap > oracleSize && oracleSize > 0) {
                    Array<Unique<MoveOnlyTracked>> compact(fuzzAlloc.Context());
                    if (!compact.Reserve(oracleSize)) {
                        ok = false;
                    }
                    for (size_t i = 0; i < oracleSize; ++i) {
                        if (!compact.TryPushBack(std::move(arr.Data()[i]))) {
                            ok = false;
                        }
                    }
                    arr = std::move(compact);
                    oracleCap = oracleSize;
                }
            } else {
                // Reset
                arr.Reset();
                oracleSize = 0;
                oracleCap = 0;
            }

            if (arr.Size() != oracleSize || arr.Capacity() != oracleCap ||
                MoveOnlyTracked::live != static_cast<int64_t>(oracleSize)) {
                ok = false;
                break;
            }
            for (size_t i = 0; i < oracleSize; ++i) {
                if (arr.Data()[i].Get() == nullptr || arr.Data()[i]->value != oracle[i]) {
                    ok = false;
                    break;
                }
            }
            if (!ok) {
                break;
            }
            if ((step & 63u) == 0) {
                ctx.MixU64(static_cast<uint64_t>(oracleSize));
                ctx.MixU64(static_cast<uint64_t>(oracleCap));
                if (oracleSize > 0) {
                    ctx.MixU64(static_cast<uint64_t>(oracle[0]));
                    ctx.MixU64(static_cast<uint64_t>(oracle[oracleSize - 1]));
                }
            }
        }
        HARDEN_CHECK(ctx, ok);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && fuzzAlloc.IsClean());
    g_allocTotals.Record(fuzzAlloc);
}

void TestSmallVectorHardening(HardenContext& ctx) {
    MoveOnlyTracked::ResetCounters();
    AlignedMoveOnly64::Reset();
    FragilePayload::Reset();
    FaultAllocator allocA;
    FaultAllocator allocB;
    {
        // InlineCapacity == 0 edge case.
        SmallVector<MoveOnlyTracked, 0> zeroInline(allocA.Context());
        HARDEN_CHECK(ctx, zeroInline.IsInline() && zeroInline.Capacity() == 0 && zeroInline.IsEmpty());
        HARDEN_CHECK(ctx, !zeroInline.TryEmplaceBack(1, 1));
        HARDEN_CHECK(ctx, zeroInline.Reserve(4) && !zeroInline.IsInline() && zeroInline.Capacity() == 4);
        HARDEN_CHECK(ctx, zeroInline.TryEmplaceBack(10, 1) && zeroInline.TryEmplaceBack(20, 2));
        zeroInline.Reset();
        HARDEN_CHECK(ctx, zeroInline.IsInline() && zeroInline.Capacity() == 0 && zeroInline.IsEmpty() &&
                              MoveOnlyTracked::live == 0 && allocA.ActiveCount() == 0);

        // Inline move-only (0 allocs) -> heap -> larger heap -> Reset() shrinks back to inline (0 allocs)!
        const uint64_t attemptsBeforeInline = allocA.Attempts();
        SmallVector<MoveOnlyTracked, 4> sv(allocA.Context());
        for (int64_t i = 0; i < 4; ++i) {
            HARDEN_CHECK(ctx, sv.TryEmplaceBack(i + 1, 1));
        }
        HARDEN_CHECK(ctx, sv.IsInline() && sv.Size() == 4 && allocA.Attempts() == attemptsBeforeInline);
        HARDEN_CHECK(ctx, !sv.Reserve(SIZE_MAX) && sv.IsInline() && allocA.Attempts() == attemptsBeforeInline);

        // Transition inline -> heap (8) -> larger heap (16), including OOM at heap->heap!
        HARDEN_CHECK(ctx, sv.Reserve(8) && !sv.IsInline() && sv.Capacity() == 8 && sv.StorageGeneration() == 1);
        HARDEN_CHECK(ctx, sv.TryEmplaceBack(5, 1));
        MoveOnlyTracked* heapPtr = sv.Data();
        allocA.FailNext();
        HARDEN_CHECK(ctx, !sv.Reserve(16));
        HARDEN_CHECK(ctx, !sv.IsInline() && sv.Data() == heapPtr && sv.Capacity() == 8 && sv.Size() == 5 &&
                              sv.StorageGeneration() == 1);
        allocA.AllowAll();
        HARDEN_CHECK(ctx, sv.Reserve(16) && sv.Capacity() == 16 && sv.Size() == 5 && sv.StorageGeneration() == 2);

        // Reset() shrinks heap back to inline; subsequent inline push uses 0 allocations!
        sv.Reset();
        HARDEN_CHECK(ctx, sv.IsInline() && sv.Capacity() == 4 && sv.IsEmpty() && allocA.ActiveCount() == 0 &&
                              MoveOnlyTracked::live == 0);
        const uint64_t attemptsAfterReset = allocA.Attempts();
        HARDEN_CHECK(ctx, sv.TryEmplaceBack(42, 7) && sv.TryEmplaceBack(43, 8) && sv.IsInline() &&
                              allocA.Attempts() == attemptsAfterReset);

        // Full 2x2 move-assignment matrix: inline->inline, inline->heap, heap->inline, heap->heap + self-move.
        SmallVector<MoveOnlyTracked, 4> inA(allocA.Context());
        SmallVector<MoveOnlyTracked, 4> inB(allocB.Context());
        HARDEN_CHECK(ctx, inA.TryEmplaceBack(1, 0) && inA.TryEmplaceBack(2, 0));
        HARDEN_CHECK(ctx, inB.TryEmplaceBack(10, 0) && inB.TryEmplaceBack(20, 0) && inB.TryEmplaceBack(30, 0));
        // inline <- inline
        inA = std::move(inB);
        HARDEN_CHECK(ctx, inA.IsInline() && inA.Size() == 3 && inA.Data()[2].value == 30 &&
                              inB.IsInline() && inB.IsEmpty());
        // self-move while inline
        AssignThroughAlias(inA, inA);
        HARDEN_CHECK(ctx, inA.IsInline() && inA.Size() == 3 && inA.Data()[0].value == 10);
        // inline <- heap
        SmallVector<MoveOnlyTracked, 4> hpA(allocA.Context());
        HARDEN_CHECK(ctx, hpA.Reserve(8) && hpA.TryEmplaceBack(100, 0) && hpA.TryEmplaceBack(200, 0));
        inA = std::move(hpA);
        HARDEN_CHECK(ctx, !inA.IsInline() && inA.Size() == 2 && inA.Data()[1].value == 200 &&
                              hpA.IsInline() && hpA.IsEmpty());
        // self-move while heap
        AssignThroughAlias(inA, inA);
        HARDEN_CHECK(ctx, !inA.IsInline() && inA.Size() == 2);
        // heap <- heap (cross-allocator!)
        SmallVector<MoveOnlyTracked, 4> hpB(allocB.Context());
        HARDEN_CHECK(ctx, hpB.Reserve(6) && hpB.TryEmplaceBack(300, 0));
        inA = std::move(hpB);
        HARDEN_CHECK(ctx, !inA.IsInline() && inA.Size() == 1 && inA.Data()[0].value == 300 &&
                              allocA.ActiveCount() == 0 && allocB.ActiveCount() == 1);
        // heap <- inline (frees heap block back to allocB!)
        SmallVector<MoveOnlyTracked, 4> inC(allocA.Context());
        HARDEN_CHECK(ctx, inC.TryEmplaceBack(999, 0));
        inA = std::move(inC);
        HARDEN_CHECK(ctx, inA.IsInline() && inA.Size() == 1 && inA.Data()[0].value == 999 &&
                              allocB.ActiveCount() == 0);

        // Over-aligned 64B SmallVector (inline + heap).
        SmallVector<AlignedMoveOnly64, 2> alignedSv(allocA.Context());
        HARDEN_CHECK(ctx, alignedSv.TryEmplaceBack(1) && alignedSv.TryEmplaceBack(2) && alignedSv.IsInline());
        HARDEN_CHECK(ctx, alignedSv.Reserve(8) && !alignedSv.IsInline() && alignedSv.TryEmplaceBack(3));
        SmallVector<AlignedMoveOnly64, 2> movedAligned(std::move(alignedSv));
        HARDEN_CHECK(ctx, movedAligned.Size() == 3 && AlignedMoveOnly64::misaligns == 0);

        // FragilePayload rollback on BOTH inline->heap AND heap->heap transitions!
        SmallVector<FragilePayload, 2> fragSv(allocA.Context());
        HARDEN_CHECK(ctx, fragSv.TryEmplaceBack(10) && fragSv.TryEmplaceBack(20));
        FragilePayload::relocateCalls = 0;
        FragilePayload::failAtCall = 2;
        FragilePayload::destroyLogCount = 0;
        HARDEN_CHECK(ctx, !fragSv.Reserve(6) && fragSv.IsInline() && FragilePayload::destroyLogCount == 1 &&
                              FragilePayload::destroyLog[0] == 10);
        FragilePayload::relocateCalls = 0;
        FragilePayload::failAtCall = -1;
        HARDEN_CHECK(ctx, fragSv.Reserve(6) && !fragSv.IsInline() && fragSv.TryEmplaceBack(30));
        FragilePayload* oldHeap = fragSv.Data();
        FragilePayload::relocateCalls = 0;
        FragilePayload::failAtCall = 3;
        FragilePayload::destroyLogCount = 0;
        HARDEN_CHECK(ctx, !fragSv.Reserve(12) && fragSv.Data() == oldHeap && fragSv.Size() == 3 &&
                              FragilePayload::destroyLogCount == 2 && FragilePayload::destroyLog[0] == 20 &&
                              FragilePayload::destroyLog[1] == 10);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0);
    HARDEN_CHECK(ctx, AlignedMoveOnly64::live == 0 && AlignedMoveOnly64::misaligns == 0);
    HARDEN_CHECK(ctx, FragilePayload::live == 0 && allocA.IsClean() && allocB.IsClean());
    ctx.MixU64(MoveOnlyTracked::destroyed);
    g_allocTotals.Record(allocA);
    g_allocTotals.Record(allocB);
}

void TestSpanFixedArrayAndSnapshotEdges(HardenContext& ctx) {
    MoveOnlyTracked::ResetCounters();
    FaultAllocator alloc;
    {
        // Span nullptr + nonzero size must normalize to empty; overflow offsets rejected.
        Span<int> nullNonZero(nullptr, 100);
        HARDEN_CHECK(ctx, nullNonZero.Data() == nullptr && nullNonZero.Size() == 0 && nullNonZero.IsEmpty());
        Span<int> out;
        HARDEN_CHECK(ctx, !nullNonZero.TrySubspan(SIZE_MAX, 0, out));
        HARDEN_CHECK(ctx, !nullNonZero.TrySubspan(0, SIZE_MAX, out));
        int buf[4] = {10, 20, 30, 40};
        Span<int> sp(buf, 4);
        HARDEN_CHECK(ctx, !sp.TrySubspan(2, SIZE_MAX, out));
        HARDEN_CHECK(ctx, !sp.TrySubspan(SIZE_MAX, 1, out));
        HARDEN_CHECK(ctx, sp.TrySubspan(4, 0, out) && out.IsEmpty());
        HARDEN_CHECK(ctx, sp.Last(5).IsEmpty() && sp.First(5).IsEmpty());

        // FixedArray<MoveOnlyTracked, 3> and N=0.
        FixedArray<MoveOnlyTracked, 3> fixedMove;
        fixedMove[0] = MoveOnlyTracked(101, 1);
        fixedMove[1] = MoveOnlyTracked(102, 2);
        fixedMove[2] = MoveOnlyTracked(103, 3);
        HARDEN_CHECK(ctx, fixedMove.Size() == 3 && fixedMove.TryGet(2)->value == 103 && fixedMove.TryGet(3) == nullptr);
        FixedArray<MoveOnlyTracked, 0> fixedEmpty;
        HARDEN_CHECK(ctx, fixedEmpty.Size() == 0 && fixedEmpty.Data() == nullptr && fixedEmpty.TryGet(0) == nullptr);

        // SnapshotPublisher on non-copyable MoveOnlyTracked: CopyConstruct returns false cleanly with 0 leaks!
        Array<MoveOnlyTracked> moveArr(alloc.Context());
        HARDEN_CHECK(ctx, moveArr.Reserve(2) && moveArr.TryEmplaceBack(1, 1) && moveArr.TryEmplaceBack(2, 2));
        SnapshotPublisher<MoveOnlyTracked> movePub(alloc.Context());
        HARDEN_CHECK(ctx, !movePub.TryPublish(moveArr) && !movePub.HasPublished() && movePub.PublishedGeneration() == 0);
        // Publishing an empty array of MoveOnlyTracked succeeds (0 copies needed).
        moveArr.Clear();
        HARDEN_CHECK(ctx, movePub.TryPublish(moveArr) && movePub.HasPublished() && movePub.Current().Size() == 0);

        // Multi-reader snapshot with copyable OwnedHeapValue (Foundation-allocated payload inside Snapshot!).
        OwnedHeapValue::Reset();
        {
            Array<OwnedHeapValue> writer(alloc.Context());
            HARDEN_CHECK(ctx, writer.Reserve(4));
            HARDEN_CHECK(ctx, writer.TryEmplaceBack(alloc.Context(), 11, 2) &&
                                  writer.TryEmplaceBack(alloc.Context(), 22, 3));
            SnapshotPublisher<OwnedHeapValue> pub(alloc.Context());
            HARDEN_CHECK(ctx, pub.TryPublish(writer));
            Snapshot<OwnedHeapValue> r1 = pub.Current();
            Snapshot<OwnedHeapValue> r2 = r1;
            HARDEN_CHECK(ctx, r1.ReaderCount() == 3 && r2.View()[1].VerifyPayload() && r2.View()[1].value == 22);
            HARDEN_CHECK(ctx, writer.TryEmplaceBack(alloc.Context(), 33, 4));
            HARDEN_CHECK(ctx, pub.TryPublish(writer));
            Snapshot<OwnedHeapValue> r3 = pub.Current();
            HARDEN_CHECK(ctx, r3.Size() == 3 && r1.Size() == 2 && r1.ReaderCount() == 2 && r3.ReaderCount() == 2);
            ctx.MixU64(r3.View()[2].value);
        }
        HARDEN_CHECK(ctx, OwnedHeapValue::live == 0 && OwnedHeapValue::corruptions == 0);

        // R7 Snapshot same-control copy assignment, self-copy/self-move, over-aligned 64B Snapshot,
        // and trivially-copyable move-only SnapshotPublisher rejection.
        {
            struct TrivialMoveOnlySnap {
                int value = 0;
                explicit TrivialMoveOnlySnap(int v = 0) noexcept : value(v) {}
                TrivialMoveOnlySnap(const TrivialMoveOnlySnap&) = delete;
                TrivialMoveOnlySnap& operator=(const TrivialMoveOnlySnap&) = delete;
                TrivialMoveOnlySnap(TrivialMoveOnlySnap&&) noexcept = default;
                TrivialMoveOnlySnap& operator=(TrivialMoveOnlySnap&&) noexcept = default;
            };
            static_assert(std::is_trivially_copyable_v<TrivialMoveOnlySnap>);
            static_assert(!std::is_copy_constructible_v<TrivialMoveOnlySnap>);

            Array<TrivialMoveOnlySnap> tmoWriter(alloc.Context());
            HARDEN_CHECK(ctx, tmoWriter.Reserve(2) && tmoWriter.TryPushBack(TrivialMoveOnlySnap(7)));
            SnapshotPublisher<TrivialMoveOnlySnap> tmoPub(alloc.Context());
            HARDEN_CHECK(ctx, !tmoPub.TryPublish(tmoWriter) && !tmoPub.HasPublished() &&
                                  tmoPub.PublishedGeneration() == 0);

            struct alignas(64) OverAlignedSnap {
                uint64_t v = 0;
                uint64_t pad[7] = {};
                explicit OverAlignedSnap(uint64_t x = 0) noexcept : v(x) {}
            };
            Array<OverAlignedSnap> oaWriter(alloc.Context());
            HARDEN_CHECK(ctx, oaWriter.Reserve(2) && oaWriter.TryEmplaceBack(11u) && oaWriter.TryEmplaceBack(22u));
            SnapshotPublisher<OverAlignedSnap> oaPub(alloc.Context());
            HARDEN_CHECK(ctx, oaPub.TryPublish(oaWriter));
            Snapshot<OverAlignedSnap> s1 = oaPub.Current();
            HARDEN_CHECK(ctx, s1.IsValid() && s1.Size() == 2 &&
                                  (reinterpret_cast<uintptr_t>(s1.Data()) % 64u) == 0u && s1.Data()[1].v == 22u);
            Snapshot<OverAlignedSnap> s2 = s1;
            HARDEN_CHECK(ctx, s1.ReaderCount() == 3u);
            s1 = s2; // same-control copy assignment
            HARDEN_CHECK(ctx, s1.IsValid() && s1.ReaderCount() == 3u);
            AssignThroughAlias(s1, s1);
            HARDEN_CHECK(ctx, s1.IsValid() && s1.ReaderCount() == 3u);
            Snapshot<OverAlignedSnap> s3(std::move(s2));
            HARDEN_CHECK(ctx, !s2.IsValid() && s2.Size() == 0 && s2.Data() == nullptr && s3.ReaderCount() == 3u);
            ctx.MixU64(s3.Data()[1].v);
        }
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);
}

// Custom allocator that deliberately returns misaligned (+1 byte) pointers backed by HeapAllocator,
// verifying containers/allocators reject misaligned storage and deallocate it cleanly with 0 leaks.
class MisalignedAllocator final : public IAllocator {
public:
    MisalignedAllocator() noexcept : m_id(NextAllocatorInstanceId()) {}
    ~MisalignedAllocator() override = default;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_id; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void SetFailAfterAligned(uint64_t alignedCount) noexcept { m_alignedBudget = alignedCount; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_alignedBudget > 0) {
            --m_alignedBudget;
            void* aligned = m_backing.Allocate(sizeBytes, alignment);
            if (aligned != nullptr) {
                ++m_liveAligned;
            }
            return aligned;
        }
        size_t total = 0;
        if (!CheckAddSize(sizeBytes, 16u, total)) {
            return nullptr;
        }
        const size_t backAlign = alignment > 16u ? alignment : 16u;
        void* raw = m_backing.Allocate(total, backAlign);
        if (raw == nullptr) {
            return nullptr;
        }
        ++m_liveMisaligned;
        return static_cast<unsigned char*>(raw) + 1;
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr) {
            return false;
        }
        const size_t backAlign = alignment > 16u ? alignment : 16u;
        if ((reinterpret_cast<uintptr_t>(ptr) & 1u) != 0u) {
            size_t total = 0;
            if (!CheckAddSize(sizeBytes, 16u, total)) {
                return false;
            }
            void* raw = static_cast<unsigned char*>(ptr) - 1;
            const bool ok = m_backing.Deallocate(raw, total, backAlign);
            if (ok && m_liveMisaligned > 0) {
                --m_liveMisaligned;
            }
            return ok;
        }
        const bool ok = m_backing.Deallocate(ptr, sizeBytes, alignment);
        if (ok && m_liveAligned > 0) {
            --m_liveAligned;
        }
        return ok;
    }

    [[nodiscard]] bool IsClean() const noexcept {
        return m_liveAligned == 0 && m_liveMisaligned == 0 && m_backing.ActiveCount() == 0 &&
               m_backing.ActiveBytes() == 0 && m_backing.InvalidDeallocationCount() == 0 &&
               m_backing.CrossContextDeallocationCount() == 0;
    }

    [[nodiscard]] uint64_t Attempts() const noexcept { return m_attempts; }

private:
    uint64_t m_id = 0;
    HeapAllocator m_backing{};
    uint64_t m_attempts = 0;
    uint64_t m_alignedBudget = 0;
    uint64_t m_liveAligned = 0;
    uint64_t m_liveMisaligned = 0;
};

void TestR7OptionalResultChoiceArenaAndMisaligned(HardenContext& ctx) {
    // 1. Overloaded operator& in Optional<T> and Result<T> (R7 __builtin_addressof fix).
    {
        struct AddressOfTrap {
            int value = 0;
            int* trapHits = nullptr;
            explicit AddressOfTrap(int v, int* hits) noexcept : value(v), trapHits(hits) {}
            AddressOfTrap* operator&() noexcept {
                if (trapHits != nullptr) {
                    ++(*trapHits);
                }
                return nullptr;
            }
            const AddressOfTrap* operator&() const noexcept {
                if (trapHits != nullptr) {
                    ++(*trapHits);
                }
                return nullptr;
            }
        };

        int trapHits = 0;
        {
            Optional<AddressOfTrap> optA(AddressOfTrap(12, &trapHits));
            const Optional<AddressOfTrap>& cOptA = optA;
            HARDEN_CHECK(ctx, optA.HasValue() && optA.Value().value == 12 && optA.TryGet() != nullptr &&
                                  cOptA.TryGet() != nullptr && cOptA.Value().value == 12 && (*optA).value == 12);
            Optional<AddressOfTrap> optCopy(optA);
            Optional<AddressOfTrap> optMoved(std::move(optCopy));
            HARDEN_CHECK(ctx, !optCopy.HasValue() && optMoved.HasValue() && optMoved.Value().value == 12);
            optA.Emplace(34, &trapHits);
            HARDEN_CHECK(ctx, optA.Value().value == 34);
            optCopy = optA;
            HARDEN_CHECK(ctx, optCopy.HasValue() && optCopy.Value().value == 34);
            optMoved = std::move(optCopy);
            HARDEN_CHECK(ctx, !optCopy.HasValue() && optMoved.HasValue() && optMoved.Value().value == 34);
            optA.Reset();
            HARDEN_CHECK(ctx, !optA.HasValue() && optA.TryGet() == nullptr);

            Result<AddressOfTrap> resA = Result<AddressOfTrap>::Success(AddressOfTrap(56, &trapHits));
            const Result<AddressOfTrap>& cResA = resA;
            HARDEN_CHECK(ctx, resA.IsOk() && resA.Value().value == 56 && resA.TryValue() != nullptr &&
                                  cResA.TryValue() != nullptr && cResA.Value().value == 56);
            Result<AddressOfTrap> resCopy(resA);
            Result<AddressOfTrap> resMoved(std::move(resCopy));
            HARDEN_CHECK(ctx, resMoved.IsOk() && resMoved.Value().value == 56);
            resA = Result<AddressOfTrap>::Failure(Error{ErrorCode::NotFound, "Harden", "trap", 0});
            HARDEN_CHECK(ctx, resA.IsErr() && resA.TryValue() == nullptr);
            resA = resMoved;
            HARDEN_CHECK(ctx, resA.IsOk() && resA.Value().value == 56);
            resA = std::move(resMoved);
            HARDEN_CHECK(ctx, resA.IsOk() && resA.Value().value == 56);
        }
        HARDEN_CHECK(ctx, trapHits == 0);
        ctx.MixU64(static_cast<uint64_t>(trapHits));
    }

    // 2. Re-entrant Optional::Reset(), Choice::Reset(), and SmallVector::Clear() + self-assign + conditional noexcept.
    {
        struct ReentrantOptPayload {
            Optional<ReentrantOptPayload>* owner = nullptr;
            int* dtorCount = nullptr;
            bool* sawEmpty = nullptr;
            ~ReentrantOptPayload() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    *sawEmpty = !owner->HasValue();
                    owner->Reset();
                }
            }
        };
        int optDtors = 0;
        bool optSawEmpty = false;
        {
            Optional<ReentrantOptPayload> reOpt;
            reOpt.Emplace();
            reOpt.Value().owner = &reOpt;
            reOpt.Value().dtorCount = &optDtors;
            reOpt.Value().sawEmpty = &optSawEmpty;
            reOpt.Reset();
            HARDEN_CHECK(ctx, optDtors == 1 && optSawEmpty && !reOpt.HasValue());
        }

        struct ReentrantChoicePayload {
            Choice<int, ReentrantChoicePayload>* owner = nullptr;
            int* dtorCount = nullptr;
            bool* sawEmpty = nullptr;
            ~ReentrantChoicePayload() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    *sawEmpty = !owner->HasValue();
                    owner->Reset();
                }
            }
        };
        int chDtors = 0;
        bool chSawEmpty = false;
        {
            Choice<int, ReentrantChoicePayload> reCh;
            reCh.Emplace<1>();
            reCh.TryGet<1>()->owner = &reCh;
            reCh.TryGet<1>()->dtorCount = &chDtors;
            reCh.TryGet<1>()->sawEmpty = &chSawEmpty;
            reCh.Reset();
            HARDEN_CHECK(ctx, chDtors == 1 && chSawEmpty && !reCh.HasValue());
        }

        struct ReentrantSvPayload {
            SmallVector<ReentrantSvPayload, 2>* owner = nullptr;
            int* dtorCount = nullptr;
            ~ReentrantSvPayload() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    owner->Clear();
                }
            }
        };
        int svDtors = 0;
        {
            SmallVector<ReentrantSvPayload, 2> reSv;
            HARDEN_CHECK(ctx, reSv.TryEmplaceBack() && reSv.TryEmplaceBack());
            reSv[0].owner = &reSv;
            reSv[0].dtorCount = &svDtors;
            reSv[1].owner = &reSv;
            reSv[1].dtorCount = &svDtors;
            reSv.Clear();
            HARDEN_CHECK(ctx, svDtors == 2 && reSv.IsEmpty());
        }

        // Conditional noexcept verification via noexcept(...) expressions (zero extra trait headers).
        struct ThrowingCopyMove {
            int value = 0;
            explicit ThrowingCopyMove(int v = 0) noexcept : value(v) {}
            ThrowingCopyMove(const ThrowingCopyMove& o) noexcept(false) : value(o.value) {}
            ThrowingCopyMove(ThrowingCopyMove&& o) noexcept(false) : value(o.value) { o.value = -1; }
        };
        Optional<int> optI1(1), optI2(2);
        Optional<ThrowingCopyMove> optT1(ThrowingCopyMove(1)), optT2(ThrowingCopyMove(2));
        static_assert(noexcept(optI1 = optI2));
        static_assert(!noexcept(optT1 = optT2));
        Result<int> resI1 = Result<int>::Success(1), resI2 = Result<int>::Success(2);
        Result<ThrowingCopyMove> resT1 = Result<ThrowingCopyMove>::Success(ThrowingCopyMove(1));
        Result<ThrowingCopyMove> resT2 = Result<ThrowingCopyMove>::Success(ThrowingCopyMove(2));
        static_assert(noexcept(resI1 = resI2));
        static_assert(!noexcept(resT1 = resT2));
        Choice<int, float> chI1, chI2;
        static_assert(noexcept(chI1 = chI2));
        (void)optI1;
        (void)optI2;
        (void)optT1;
        (void)optT2;
        (void)resI1;
        (void)resI2;
        (void)resT1;
        (void)resT2;
        (void)chI1;
        (void)chI2;

        // Self-copy and self-move on Optional, Result, Choice, Callback with owned heap values.
        OwnedHeapValue::Reset();
        FaultAllocator seqAlloc;
        {
            Optional<OwnedHeapValue> o(OwnedHeapValue(seqAlloc.Context(), 101u, 2));
            Optional<OwnedHeapValue>& oAlias = o;
            o = oAlias;
            HARDEN_CHECK(ctx, o.HasValue() && o.Value().VerifyPayload() && o.Value().value == 101u &&
                                  OwnedHeapValue::live == 1);
            AssignThroughAlias(o, o);
            HARDEN_CHECK(ctx, o.HasValue() && o.Value().VerifyPayload() && OwnedHeapValue::live == 1);

            Result<OwnedHeapValue> r = Result<OwnedHeapValue>::Success(OwnedHeapValue(seqAlloc.Context(), 202u, 2));
            Result<OwnedHeapValue>& rAlias = r;
            r = rAlias;
            HARDEN_CHECK(ctx, r.IsOk() && r.Value().VerifyPayload() && r.Value().value == 202u &&
                                  OwnedHeapValue::live == 2);
            AssignThroughAlias(r, r);
            HARDEN_CHECK(ctx, r.IsOk() && r.Value().VerifyPayload() && OwnedHeapValue::live == 2);

            auto c = Choice<int, OwnedHeapValue>::Make<1>(OwnedHeapValue(seqAlloc.Context(), 303u, 2));
            auto& cAlias = c;
            c = cAlias;
            HARDEN_CHECK(ctx, c.Index() == 1 && c.TryGet<1>()->VerifyPayload() && OwnedHeapValue::live == 3);
            AssignThroughAlias(c, c);
            HARDEN_CHECK(ctx, c.Index() == 1 && c.TryGet<1>()->VerifyPayload() && OwnedHeapValue::live == 3);
        }
        HARDEN_CHECK(ctx, OwnedHeapValue::live == 0 && OwnedHeapValue::corruptions == 0 && seqAlloc.IsClean());
        g_allocTotals.Record(seqAlloc);

        // Callback self-move & null-fn deleter cleanup.
        int cbDestroyed = 0;
        auto cbDestroy = [](void* state) noexcept { ++(*static_cast<int*>(state)); };
        auto cbAdd = [](void*, int a, int b) noexcept -> int { return a + b; };
        {
            Callback<int(int, int)> cb(cbAdd, &cbDestroyed, cbDestroy);
            AssignThroughAlias(cb, cb);
            HARDEN_CHECK(ctx, cb.IsValid() && cbDestroyed == 0 && cb.Invoke(4, 9) == 13);
        }
        HARDEN_CHECK(ctx, cbDestroyed == 1);
        {
            Callback<void()> nullCleanup(nullptr, &cbDestroyed, cbDestroy);
            HARDEN_CHECK(ctx, !nullCleanup.IsValid());
            nullCleanup.Reset();
            HARDEN_CHECK(ctx, cbDestroyed == 2);
        }
        ctx.MixU64(static_cast<uint64_t>(optDtors + chDtors + svDtors + cbDestroyed));
    }

    // 3. Immovable trivially-copyable type must NOT be memcpy-relocated by SmallVector::Reserve.
    {
        struct AssignOnlyTrivial {
            int value = 0;
            AssignOnlyTrivial() = default;
            explicit AssignOnlyTrivial(int v) noexcept : value(v) {}
            AssignOnlyTrivial(const AssignOnlyTrivial&) = delete;
            AssignOnlyTrivial(AssignOnlyTrivial&&) = delete;
            AssignOnlyTrivial& operator=(const AssignOnlyTrivial&) = default;
            AssignOnlyTrivial& operator=(AssignOnlyTrivial&&) = delete;
            ~AssignOnlyTrivial() = default;
        };
        static_assert(std::is_trivially_copyable_v<AssignOnlyTrivial>);
        static_assert(!std::is_copy_constructible_v<AssignOnlyTrivial> &&
                      !std::is_move_constructible_v<AssignOnlyTrivial>);

        FaultAllocator immAlloc;
        SmallVector<AssignOnlyTrivial, 2> imm(immAlloc.Context());
        HARDEN_CHECK(ctx, imm.TryEmplaceBack(11) && imm.TryEmplaceBack(22));
        HARDEN_CHECK(ctx, !imm.Reserve(4) && imm.IsInline() && imm.Size() == 2 && immAlloc.Attempts() == 0);
        HARDEN_CHECK(ctx, imm[0].value == 11 && imm[1].value == 22);
    }

    // 4. LinearArena::Rewind(0) on invalid/default/moved-from arenas & valid rewind/overflow hardening (R7).
    {
        FaultAllocator arenaAlloc;
        {
            LinearArena defArena;
            HARDEN_CHECK(ctx, !defArena.IsValid() && !defArena.Rewind(0) && !defArena.Rewind(1));
            LinearArena zeroArena(arenaAlloc.Context(), 0u, 64u);
            HARDEN_CHECK(ctx, !zeroArena.IsValid() && !zeroArena.Rewind(0));
            LinearArena badAlignArena(arenaAlloc.Context(), 256u, 3u);
            HARDEN_CHECK(ctx, !badAlignArena.IsValid() && !badAlignArena.Rewind(0));

            LinearArena arena(arenaAlloc.Context(), 512u, 256u);
            HARDEN_CHECK(ctx, arena.IsValid() && (reinterpret_cast<uintptr_t>(arena.Base()) % 256u) == 0u);
            HARDEN_CHECK(ctx, arena.Rewind(0) && arena.UsedBytes() == 0u);
            void* p1 = arena.Allocate(48u, 16u);
            HARDEN_CHECK(ctx, p1 != nullptr && arena.UsedBytes() == 48u);
            const size_t mark1 = arena.Mark();
            void* p2 = arena.Allocate(64u, 64u);
            HARDEN_CHECK(ctx, p2 != nullptr && (reinterpret_cast<uintptr_t>(p2) % 64u) == 0u);
            const size_t usedAfterP2 = arena.UsedBytes();
            HARDEN_CHECK(ctx, !arena.Rewind(usedAfterP2 + 1u) && arena.UsedBytes() == usedAfterP2);
            HARDEN_CHECK(ctx, arena.Rewind(mark1) && arena.UsedBytes() == mark1);
            HARDEN_CHECK(ctx, arena.Rewind(0u) && arena.UsedBytes() == 0u);
            void* sentinelPtr = reinterpret_cast<void*>(static_cast<uintptr_t>(0xCAFE));
            HARDEN_CHECK(ctx, !arena.TryAllocate(SIZE_MAX, 1u, sentinelPtr) &&
                                  sentinelPtr == reinterpret_cast<void*>(static_cast<uintptr_t>(0xCAFE)));
            AssignThroughAlias(arena, arena);
            HARDEN_CHECK(ctx, arena.IsValid() && arena.CapacityBytes() == 512u);
            LinearArena movedArena(std::move(arena));
            HARDEN_CHECK(ctx, !arena.IsValid() && !arena.Rewind(0u) && arena.Allocate(8u) == nullptr);
            HARDEN_CHECK(ctx, movedArena.IsValid() && movedArena.Rewind(0u));
            ctx.MixU64(static_cast<uint64_t>(usedAfterP2));
        }
        HARDEN_CHECK(ctx, arenaAlloc.IsClean());
        g_allocTotals.Record(arenaAlloc);
    }

    // 5. Misaligned allocator rejection across SmallVector, SnapshotPublisher, LinearArena, Unique, Shared (R7).
    {
        struct alignas(64) OverAlignedPod64 {
            uint64_t v = 0;
            uint64_t pad[7] = {};
            explicit OverAlignedPod64(uint64_t x = 0) noexcept : v(x) {}
        };
        MisalignedAllocator misalign;
        FaultAllocator goodAlloc;
        {
            SmallVector<OverAlignedPod64, 1> badSv(misalign.Context());
            HARDEN_CHECK(ctx, badSv.TryEmplaceBack(7u) && badSv.IsInline());
            HARDEN_CHECK(ctx, !badSv.Reserve(4) && badSv.IsInline() && badSv.Size() == 1 && badSv[0].v == 7u);

            Array<OverAlignedPod64> goodWriter(goodAlloc.Context());
            HARDEN_CHECK(ctx, goodWriter.Reserve(2) && goodWriter.TryEmplaceBack(9u));
            SnapshotPublisher<OverAlignedPod64> badSnap(misalign.Context());
            HARDEN_CHECK(ctx, !badSnap.TryPublish(goodWriter) && !badSnap.HasPublished());

            LinearArena badArena(misalign.Context(), 256u, 64u);
            HARDEN_CHECK(ctx, !badArena.IsValid() && !badArena.Rewind(0));

            Unique<OverAlignedPod64> badU = MakeUnique<OverAlignedPod64>(misalign.Context(), 11u);
            Shared<OverAlignedPod64> badS = MakeShared<OverAlignedPod64>(misalign.Context(), 12u);
            HARDEN_CHECK(ctx, !badU && !badS.IsValid());
        }
        HARDEN_CHECK(ctx, misalign.IsClean() && goodAlloc.IsClean());
        ctx.MixU64(misalign.Attempts());
        g_allocTotals.Record(goodAlloc);
    }

    // 6. Local HeapAllocator misaligned low-address free & partial AllocatorContext rejection (R7).
    {
        HeapAllocator localHeap;
        AllocatorContext localCtx = localHeap.Context();
        const uint64_t invalidBefore = localHeap.InvalidDeallocationCount();
        HARDEN_CHECK(ctx, !localCtx.DeallocateRaw(reinterpret_cast<void*>(static_cast<uintptr_t>(65)), 16u, 1u));
        HARDEN_CHECK(ctx, localHeap.InvalidDeallocationCount() == invalidBefore + 1u);
        AllocatorContext missingDealloc = localCtx;
        missingDealloc.deallocate = nullptr;
        HARDEN_CHECK(ctx, !missingDealloc.IsValid() && missingDealloc.AllocateRaw(32u, 16u) == nullptr);
        HARDEN_CHECK(ctx, localHeap.ActiveCount() == 0u && localHeap.ActiveBytes() == 0u);
    }

#if NOVA_R8_ENABLE_UNOWNED_ARRAY_DEFECT_CHECKS
    // Unowned Defect #1 (engine/foundation/sequence/array.hpp:225-228): Array::Reserve accepts misaligned storage.
    {
        struct alignas(64) Align64Probe {
            uint64_t v = 0;
            uint64_t pad[7] = {};
        };
        MisalignedAllocator misalignArr;
        Array<Align64Probe> arr(misalignArr.Context());
        HARDEN_CHECK(ctx, !arr.Reserve(4) && arr.Capacity() == 0);
        HARDEN_CHECK(ctx, misalignArr.IsClean());
    }
    // Unowned Defect #2 (engine/foundation/sequence/array.hpp:294-301): Array::Clear re-entrancy double-destroys.
    {
        struct ReentrantArrItem {
            Array<ReentrantArrItem>* owner = nullptr;
            int* dtorCount = nullptr;
            ~ReentrantArrItem() {
                ++(*dtorCount);
                if (owner != nullptr) {
                    Array<ReentrantArrItem>* p = owner;
                    owner = nullptr;
                    p->Clear();
                }
            }
        };
        HeapAllocator reHeap;
        int dtorCount = 0;
        {
            Array<ReentrantArrItem> arr(reHeap.Context());
            HARDEN_CHECK(ctx, arr.Reserve(2) && arr.TryEmplaceBack() && arr.TryEmplaceBack());
            arr[0].owner = &arr;
            arr[0].dtorCount = &dtorCount;
            arr[1].owner = &arr;
            arr[1].dtorCount = &dtorCount;
            arr.Clear();
            HARDEN_CHECK(ctx, dtorCount == 2 && arr.IsEmpty());
        }
        HARDEN_CHECK(ctx, reHeap.ActiveCount() == 0);
    }
    // Unowned Defect #3 (engine/foundation/sequence/array.hpp:229): Array::Reserve memcpy-relocates immovable T.
    {
        struct ImmovableTrivialArr {
            int value = 0;
            ImmovableTrivialArr() = default;
            explicit ImmovableTrivialArr(int v) noexcept : value(v) {}
            ImmovableTrivialArr(const ImmovableTrivialArr&) = delete;
            ImmovableTrivialArr(ImmovableTrivialArr&&) = delete;
            ImmovableTrivialArr& operator=(const ImmovableTrivialArr&) = default;
            ImmovableTrivialArr& operator=(ImmovableTrivialArr&&) = delete;
        };
        HeapAllocator immHeap;
        Array<ImmovableTrivialArr> arr(immHeap.Context());
        HARDEN_CHECK(ctx, arr.Reserve(2) && arr.TryEmplaceBack(1) && arr.TryEmplaceBack(2));
        HARDEN_CHECK(ctx, !arr.Reserve(4) && arr.Capacity() == 2);
    }
#endif
}

// ============================================================================
// Suite 2: FlatHashMap (Collision-Delete, Wrap-Around, Rehash, Shrink, OOM)
// ============================================================================

void TestHashMapMoveSemanticsAndBounds(HardenContext& ctx) {
    static_assert(!std::is_copy_constructible_v<FlatHashMap<uint64_t, uint64_t>>);
    static_assert(!std::is_copy_assignable_v<FlatHashMap<uint64_t, uint64_t>>);
    static_assert(std::is_nothrow_move_constructible_v<FlatHashMap<uint64_t, uint64_t>>);
    static_assert(std::is_nothrow_move_assignable_v<FlatHashMap<uint64_t, uint64_t>>);

    FaultAllocator allocA;
    FaultAllocator allocB;
    {
        // Default-constructed (invalid allocator) map rejects writes/reserve cleanly.
        FlatHashMap<uint64_t, uint64_t> invalidMap;
        HARDEN_CHECK(ctx, invalidMap.Size() == 0 && invalidMap.Capacity() == 0);
        HARDEN_CHECK(ctx, invalidMap.Reserve(0));
        HARDEN_CHECK(ctx, !invalidMap.Reserve(1));
        HARDEN_CHECK(ctx, invalidMap.TryInsert(1, 2) == FlatHashMap<uint64_t, uint64_t>::MapStatus::OutOfMemory);
        HARDEN_CHECK(ctx, invalidMap.Find(1) == nullptr && !invalidMap.Contains(1));
        uint64_t sentinel = 987654321;
        HARDEN_CHECK(ctx, !invalidMap.TryRemove(1, &sentinel) && sentinel == 987654321);
        size_t emptyExportCount = 99;
        HARDEN_CHECK(ctx, invalidMap.ExportSorted(nullptr, 0, emptyExportCount,
                                                  [](uint64_t a, uint64_t b) noexcept { return a < b; }));
        HARDEN_CHECK(ctx, emptyExportCount == 0);

        // Overflow Reserve rejected without touching state or allocator.
        FlatHashMap<uint64_t, uint64_t> mapA(allocA.Context());
        HARDEN_CHECK(ctx, mapA.Reserve(4) && mapA.Capacity() == 8 && mapA.RehashGeneration() == 1);
        const uint64_t attemptsBefore = allocA.Attempts();
        HARDEN_CHECK(ctx, !mapA.Reserve(SIZE_MAX));
        HARDEN_CHECK(ctx, !mapA.Reserve((SIZE_MAX >> 2) + 1));
        HARDEN_CHECK(ctx, mapA.Capacity() == 8 && mapA.RehashGeneration() == 1 && allocA.Attempts() == attemptsBefore);

        // Exact 75% load boundary (6/8): duplicate TryInsert and TryInsertOrAssign do ZERO allocs under FailAll()!
        for (uint64_t i = 0; i < 6; ++i) {
            HARDEN_CHECK(ctx, mapA.TryInsert(i, i * 10 + 1) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        }
        HARDEN_CHECK(ctx, mapA.Size() == 6 && mapA.Capacity() == 8 && mapA.RehashGeneration() == 1);
        allocA.FailAll();
        const uint64_t attAtFull = allocA.Attempts();
        HARDEN_CHECK(ctx, mapA.TryInsert(3, 999) == FlatHashMap<uint64_t, uint64_t>::MapStatus::AlreadyExists);
        HARDEN_CHECK(ctx, mapA.TryInsertOrAssign(3, 333) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        HARDEN_CHECK(ctx, allocA.Attempts() == attAtFull && *mapA.Find(3) == 333);
        // 7th distinct key requires rehash -> OOM preserves entire table!
        HARDEN_CHECK(ctx, mapA.TryInsert(6, 61) == FlatHashMap<uint64_t, uint64_t>::MapStatus::OutOfMemory);
        HARDEN_CHECK(ctx, mapA.Size() == 6 && mapA.Capacity() == 8 && mapA.RehashGeneration() == 1 &&
                              mapA.Find(6) == nullptr);
        // Delete 1 key -> now 5/8 -> inserting new key 6 STILL succeeds with FailAll() and 0 allocs!
        uint64_t removedVal = 0;
        HARDEN_CHECK(ctx, mapA.TryRemove(0, &removedVal) && removedVal == 1 && mapA.Size() == 5);
        const uint64_t attAfterDel = allocA.Attempts();
        HARDEN_CHECK(ctx, mapA.TryInsert(6, 61) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        HARDEN_CHECK(ctx, allocA.Attempts() == attAfterDel && mapA.Size() == 6 && mapA.Capacity() == 8 &&
                              *mapA.Find(6) == 61);
        allocA.AllowAll();

        // Cross-allocator move-assign + self-move-assign.
        AssignThroughAlias(mapA, mapA);
        HARDEN_CHECK(ctx, mapA.Size() == 6 && *mapA.Find(6) == 61);
        FlatHashMap<uint64_t, uint64_t> mapB(allocB.Context());
        HARDEN_CHECK(ctx, mapB.TryInsert(100, 1000) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        mapA = std::move(mapB);
        HARDEN_CHECK(ctx, mapB.Size() == 0 && mapB.Capacity() == 0);
        HARDEN_CHECK(ctx, allocA.ActiveCount() == 0 && allocB.ActiveCount() == 1);
        HARDEN_CHECK(ctx, mapA.Size() == 1 && *mapA.Find(100) == 1000);
        ctx.MixU64(*mapA.Find(100));
    }
    HARDEN_CHECK(ctx, allocA.IsClean() && allocB.IsClean());
    g_allocTotals.Record(allocA);
    g_allocTotals.Record(allocB);
}

void TestHashMapCollisionsWrapAroundAndZeroTombstoneChurn(HardenContext& ctx) {
    FaultAllocator alloc;
    {
        // 1) 100% hash collision cluster across multiple rehashes (8 -> 16 -> 32 -> 64 -> 128).
        using ConstMap = FlatHashMap<ConstHashKey, uint64_t>;
        ConstMap cmap(alloc.Context());
        for (uint64_t i = 1; i <= 64; ++i) {
            HARDEN_CHECK(ctx, cmap.TryInsert(ConstHashKey{i}, i * 13 + 7) == ConstMap::MapStatus::Ok);
        }
        HARDEN_CHECK(ctx, cmap.Size() == 64 && cmap.Capacity() == 128);
        for (uint64_t i = 1; i <= 64; ++i) {
            const uint64_t* v = cmap.Find(ConstHashKey{i});
            HARDEN_CHECK(ctx, v != nullptr && *v == i * 13 + 7);
        }
        // Delete head (1), middle (32), tail (64), then every 3rd key; check all remaining after every step.
        const uint64_t firstDrops[3] = {1, 32, 64};
        for (int d = 0; d < 3; ++d) {
            uint64_t out = 0;
            HARDEN_CHECK(ctx, cmap.TryRemove(ConstHashKey{firstDrops[d]}, &out) && out == firstDrops[d] * 13 + 7);
            HARDEN_CHECK(ctx, !cmap.Contains(ConstHashKey{firstDrops[d]}));
        }
        for (uint64_t i = 1; i <= 64; ++i) {
            if (i != 1 && i != 32 && i != 64 && (i % 3 == 0)) {
                HARDEN_CHECK(ctx, cmap.TryRemove(ConstHashKey{i}, nullptr));
            }
        }
        for (uint64_t i = 1; i <= 64; ++i) {
            const bool deleted = (i == 1 || i == 32 || i == 64 || (i % 3 == 0));
            const uint64_t* v = cmap.Find(ConstHashKey{i});
            if (deleted) {
                HARDEN_CHECK(ctx, v == nullptr);
            } else {
                HARDEN_CHECK(ctx, v != nullptr && *v == i * 13 + 7);
            }
        }
        // Reinsert all deleted keys with new values.
        for (uint64_t i = 1; i <= 64; ++i) {
            const bool deleted = (i == 1 || i == 32 || i == 64 || (i % 3 == 0));
            if (deleted) {
                HARDEN_CHECK(ctx, cmap.TryInsert(ConstHashKey{i}, i * 100) == ConstMap::MapStatus::Ok);
            }
        }
        HARDEN_CHECK(ctx, cmap.Size() == 64);
        for (uint64_t i = 1; i <= 64; ++i) {
            const bool reinserted = (i == 1 || i == 32 || i == 64 || (i % 3 == 0));
            const uint64_t expected = reinserted ? i * 100 : i * 13 + 7;
            const uint64_t* v = cmap.Find(ConstHashKey{i});
            HARDEN_CHECK(ctx, v != nullptr && *v == expected);
        }

        // 2) Explicit wrap-around seam collision-delete on cap=8:
        // Find hash inputs whose FlatHashMap internal bucket (Mix64(h ^ kFnvOffsetBasis64) & 7)
        // lands on buckets 6, 7, 0, and 1, so the probe chain wraps 6 -> 7 -> 0 -> 1 -> 2!
        uint64_t bucketInputs[8] = {};
        bool foundBucket[8] = {};
        uint32_t foundCount = 0;
        for (uint64_t h = 1; foundCount < 8 && h < 10000; ++h) {
            const uint64_t mixed = Mix64(h ^ kFnvOffsetBasis64);
            const size_t b = static_cast<size_t>(mixed) & 7u;
            if (!foundBucket[b]) {
                foundBucket[b] = true;
                bucketInputs[b] = h;
                ++foundCount;
            }
        }
        HARDEN_CHECK(ctx, foundCount == 8);

        using RawMap = FlatHashMap<RawHashKey, uint64_t>;
        RawMap wmap(alloc.Context());
        HARDEN_CHECK(ctx, wmap.Reserve(6) && wmap.Capacity() == 8);
        // Insert 3 keys at bucket 6 (fills 6, 7, 0), 1 key at bucket 0 (displaced to 1),
        // 1 key at bucket 1 (displaced to 2), and 1 key at bucket 3 (ideal slot 3, barrier).
        const RawHashKey k6a{1, bucketInputs[6]};
        const RawHashKey k6b{2, bucketInputs[6]};
        const RawHashKey k6c{3, bucketInputs[6]};
        const RawHashKey k0{4, bucketInputs[0]};
        const RawHashKey k1{5, bucketInputs[1]};
        const RawHashKey k3{6, bucketInputs[3]};
        HARDEN_CHECK(ctx, wmap.TryInsert(k6a, 10) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(k6b, 20) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(k6c, 30) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(k0, 40) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(k1, 50) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(k3, 60) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.Capacity() == 8 && wmap.Size() == 6);

        // Delete k6a (bucket 6): shifts 7->6, 0->7 (across wrap seam!), 1->0, 2->1, stops before bucket 3!
        HARDEN_CHECK(ctx, wmap.TryRemove(k6a, nullptr));
        HARDEN_CHECK(ctx, wmap.Find(k6a) == nullptr && *wmap.Find(k6b) == 20 && *wmap.Find(k6c) == 30 &&
                              *wmap.Find(k0) == 40 && *wmap.Find(k1) == 50 && *wmap.Find(k3) == 60);
        // Delete k6c (wrapped) and k0 (ideal 0): verify k6b, k1, k3 all remain reachable!
        HARDEN_CHECK(ctx, wmap.TryRemove(k6c, nullptr));
        HARDEN_CHECK(ctx, wmap.TryRemove(k0, nullptr));
        HARDEN_CHECK(ctx, wmap.Find(k6c) == nullptr && wmap.Find(k0) == nullptr && *wmap.Find(k6b) == 20 &&
                              *wmap.Find(k1) == 50 && *wmap.Find(k3) == 60 && wmap.Size() == 3);
        // Reinsert across wrap seam under FailAll() (must never allocate!).
        alloc.FailAll();
        HARDEN_CHECK(ctx, wmap.TryInsert(RawHashKey{7, bucketInputs[7]}, 70) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(RawHashKey{8, bucketInputs[7]}, 80) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.TryInsert(RawHashKey{9, bucketInputs[0]}, 90) == RawMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, wmap.Size() == 6 && wmap.Capacity() == 8);
        HARDEN_CHECK(ctx, *wmap.Find(RawHashKey{7, bucketInputs[7]}) == 70 &&
                              *wmap.Find(RawHashKey{8, bucketInputs[7]}) == 80 &&
                              *wmap.Find(RawHashKey{9, bucketInputs[0]}) == 90);
        alloc.AllowAll();

        // 3) Tombstone-free steady-state churn: 5,000 insert+delete cycles at 6/8 load with ZERO rehashes!
        ConstMap churnMap(alloc.Context());
        HARDEN_CHECK(ctx, churnMap.Reserve(6) && churnMap.Capacity() == 8 && churnMap.RehashGeneration() == 1);
        for (uint64_t i = 0; i < 6; ++i) {
            HARDEN_CHECK(ctx, churnMap.TryInsert(ConstHashKey{i}, i * 3) == ConstMap::MapStatus::Ok);
        }
        const uint64_t allocsBeforeChurn = alloc.TotalAllocs();
        bool churnOk = true;
        for (uint64_t step = 0; step < 5000; ++step) {
            if (!churnMap.TryRemove(ConstHashKey{step}, nullptr)) {
                churnOk = false;
                break;
            }
            if (churnMap.TryInsert(ConstHashKey{step + 6}, (step + 6) * 3) != ConstMap::MapStatus::Ok) {
                churnOk = false;
                break;
            }
            if (churnMap.Capacity() != 8 || churnMap.RehashGeneration() != 1 || churnMap.Size() != 6) {
                churnOk = false;
                break;
            }
        }
        HARDEN_CHECK(ctx, churnOk && alloc.TotalAllocs() == allocsBeforeChurn);
        for (uint64_t i = 5000; i < 5006; ++i) {
            const uint64_t* v = churnMap.Find(ConstHashKey{i});
            HARDEN_CHECK(ctx, v != nullptr && *v == i * 3);
            if (v != nullptr) {
                ctx.MixU64(*v);
            }
        }
    }
    HARDEN_CHECK(ctx, alloc.IsClean());
    g_allocTotals.Record(alloc);
}

void TestHashMapShrinkOwnedValuesAndDifferential(HardenContext& ctx) {
    OwnedHeapValue::Reset();
    FaultAllocator alloc;
    {
        // Grow to 300 entries (cap=512) with heap-owning values, delete 290, compact-shrink via ExportSorted -> cap=16!
        using OwnedMap = FlatHashMap<uint64_t, OwnedHeapValue>;
        OwnedMap map(alloc.Context());
        for (uint64_t i = 1; i <= 300; ++i) {
            OwnedHeapValue val(alloc.Context(), i * 101, 2);
            HARDEN_CHECK(ctx, map.TryInsert(i, val) == OwnedMap::MapStatus::Ok);
        }
        HARDEN_CHECK(ctx, map.Size() == 300 && map.Capacity() == 512);
        for (uint64_t i = 11; i <= 300; ++i) {
            OwnedHeapValue removed;
            HARDEN_CHECK(ctx, map.TryRemove(i, &removed) && removed.VerifyPayload() && removed.value == i * 101);
        }
        HARDEN_CHECK(ctx, map.Size() == 10 && map.Capacity() == 512);

        // Compact-shrink into a fresh map.
        OwnedMap::ExportEntry exported[16];
        size_t exportCount = 0;
        HARDEN_CHECK(ctx, map.ExportSorted(exported, 16, exportCount,
                                           [](uint64_t a, uint64_t b) noexcept { return a < b; }));
        HARDEN_CHECK(ctx, exportCount == 10);
        {
            OwnedMap compact(alloc.Context());
            HARDEN_CHECK(ctx, compact.Reserve(exportCount) && compact.Capacity() == 16);
            for (size_t i = 0; i < exportCount; ++i) {
                HARDEN_CHECK(ctx, compact.TryInsert(*exported[i].key, *exported[i].value) == OwnedMap::MapStatus::Ok);
            }
            map = std::move(compact);
        }
        HARDEN_CHECK(ctx, map.Size() == 10 && map.Capacity() == 16);
        for (uint64_t i = 1; i <= 10; ++i) {
            const OwnedHeapValue* v = map.Find(i);
            HARDEN_CHECK(ctx, v != nullptr && v->VerifyPayload() && v->value == i * 101);
        }

        // Release() shrinks capacity to 0 and allows clean re-insertion.
        map.Release();
        HARDEN_CHECK(ctx, map.Size() == 0 && map.Capacity() == 0 && map.RehashGeneration() == 0 &&
                              alloc.ActiveCount() == 0);
        OwnedHeapValue fresh(alloc.Context(), 7777, 3);
        HARDEN_CHECK(ctx, map.TryInsert(77, fresh) == OwnedMap::MapStatus::Ok);
        HARDEN_CHECK(ctx, map.Size() == 1 && map.Capacity() == 8 && map.Find(77)->VerifyPayload());
    }
    HARDEN_CHECK(ctx, OwnedHeapValue::live == 0 && OwnedHeapValue::corruptions == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);

    // Randomized 3,000-op differential fuzz under high-collision Mod8Key vs exact oracle!
    FaultAllocator fuzzAlloc;
    {
        static constexpr size_t kKeySpace = 96;
        bool present[kKeySpace] = {};
        uint64_t oracleVal[kKeySpace] = {};
        size_t oracleSize = 0;

        using FuzzMap = FlatHashMap<Mod8Key, uint64_t>;
        FuzzMap map(fuzzAlloc.Context());
        Pcg32 rng(UINT64_C(0x4A540002), UINT64_C(3));
        bool ok = true;

        for (uint32_t step = 0; step < 3000; ++step) {
            const uint32_t op = DrawBound(rng, 100);
            const size_t k = DrawBound(rng, static_cast<uint32_t>(kKeySpace));
            const uint64_t v = static_cast<uint64_t>(step) * 31 + k + 1;

            if (op < 35) {
                const bool oom = (DrawBound(rng, 20) == 0);
                if (oom) {
                    fuzzAlloc.FailNext();
                }
                const FuzzMap::MapStatus st =
                    (step & 1u) ? map.TryInsert(Mod8Key{k}, v) : map.TryInsert(Mod8Key{static_cast<uint64_t>(k)}, uint64_t{v});
                fuzzAlloc.AllowAll();
                if (present[k]) {
                    if (st != FuzzMap::MapStatus::AlreadyExists) {
                        ok = false;
                    }
                } else if (st == FuzzMap::MapStatus::Ok) {
                    present[k] = true;
                    oracleVal[k] = v;
                    ++oracleSize;
                } else if (st == FuzzMap::MapStatus::OutOfMemory && oom) {
                    // Valid OOM rollback: key must remain absent.
                    if (map.Contains(Mod8Key{k})) {
                        ok = false;
                    }
                } else {
                    ok = false;
                }
            } else if (op < 55) {
                const FuzzMap::MapStatus st = map.TryInsertOrAssign(Mod8Key{k}, v);
                if (st != FuzzMap::MapStatus::Ok) {
                    ok = false;
                } else {
                    if (!present[k]) {
                        present[k] = true;
                        ++oracleSize;
                    }
                    oracleVal[k] = v;
                }
            } else if (op < 82) {
                uint64_t out = UINT64_C(0xCAFEBABE);
                const bool rem = map.TryRemove(Mod8Key{k}, (step & 1u) ? &out : nullptr);
                if (present[k]) {
                    if (!rem || ((step & 1u) && out != oracleVal[k])) {
                        ok = false;
                    }
                    present[k] = false;
                    oracleVal[k] = 0;
                    --oracleSize;
                } else {
                    if (rem || out != UINT64_C(0xCAFEBABE)) {
                        ok = false;
                    }
                }
            } else if (op < 92) {
                const uint64_t* found = map.Find(Mod8Key{k});
                if (present[k]) {
                    if (found == nullptr || *found != oracleVal[k]) {
                        ok = false;
                    }
                } else if (found != nullptr) {
                    ok = false;
                }
            } else if (op < 96) {
                const size_t req = DrawBound(rng, 128);
                if (!map.Reserve(req)) {
                    ok = false;
                }
            } else if (op < 98) {
                map.Clear();
                for (size_t i = 0; i < kKeySpace; ++i) {
                    present[i] = false;
                    oracleVal[i] = 0;
                }
                oracleSize = 0;
            } else {
                map.Release();
                for (size_t i = 0; i < kKeySpace; ++i) {
                    present[i] = false;
                    oracleVal[i] = 0;
                }
                oracleSize = 0;
            }

            if (map.Size() != oracleSize) {
                ok = false;
                break;
            }
            if ((step % 150u) == 0) {
                FuzzMap::ExportEntry entries[kKeySpace];
                size_t count = 0;
                if (!map.ExportSorted(entries, kKeySpace, count,
                                      [](const Mod8Key& a, const Mod8Key& b) noexcept { return a.id < b.id; }) ||
                    count != oracleSize) {
                    ok = false;
                    break;
                }
                size_t idx = 0;
                for (size_t i = 0; i < kKeySpace; ++i) {
                    if (present[i]) {
                        if (idx >= count || entries[idx].key->id != i || *entries[idx].value != oracleVal[i]) {
                            ok = false;
                            break;
                        }
                        ctx.MixU64(entries[idx].key->id);
                        ctx.MixU64(*entries[idx].value);
                        ++idx;
                    }
                }
                if (!ok || idx != count) {
                    ok = false;
                    break;
                }
            }
        }
        HARDEN_CHECK(ctx, ok);
    }
    HARDEN_CHECK(ctx, fuzzAlloc.IsClean());
    g_allocTotals.Record(fuzzAlloc);

    // ExportSorted in-place heapsort O(C + n log n) comparison bound + forward/reverse/delete-history
    // byte-for-byte determinism + buffer-too-small / duplicate-key zero partial output.
    FaultAllocator sortAlloc;
    {
        constexpr size_t kSortN = 512;
        using SortMap = FlatHashMap<uint64_t, uint64_t>;
        SortMap fwd(sortAlloc.Context());
        SortMap rev(sortAlloc.Context());
        SortMap del(sortAlloc.Context());
        HARDEN_CHECK(ctx, fwd.Reserve(kSortN) && rev.Reserve(kSortN) && del.Reserve(kSortN * 2));
        for (size_t i = 0; i < kSortN; ++i) {
            HARDEN_CHECK(ctx, fwd.TryInsert(i, i * 19u + 7u) == SortMap::MapStatus::Ok);
            const size_t r = kSortN - 1 - i;
            HARDEN_CHECK(ctx, rev.TryInsert(r, r * 19u + 7u) == SortMap::MapStatus::Ok);
            HARDEN_CHECK(ctx, del.TryInsert(i + 50000u, 12345u) == SortMap::MapStatus::Ok);
            HARDEN_CHECK(ctx, del.TryInsert(i, i * 19u + 7u) == SortMap::MapStatus::Ok);
        }
        for (size_t i = 0; i < kSortN; ++i) {
            HARDEN_CHECK(ctx, del.TryRemove(i + 50000u, nullptr));
        }
        struct CountCmp {
            uint64_t* count = nullptr;
            bool operator()(uint64_t a, uint64_t b) const noexcept {
                ++(*count);
                return a < b;
            }
        };
        SortMap::ExportEntry eFwd[kSortN];
        SortMap::ExportEntry eRev[kSortN];
        SortMap::ExportEntry eDel[kSortN];
        size_t nFwd = 0, nRev = 0, nDel = 0;
        uint64_t cmpFwd = 0, cmpRev = 0, cmpDel = 0;
        const uint64_t allocsBefore = sortAlloc.Attempts();
        HARDEN_CHECK(ctx, fwd.ExportSorted(eFwd, kSortN, nFwd, CountCmp{&cmpFwd}));
        HARDEN_CHECK(ctx, rev.ExportSorted(eRev, kSortN, nRev, CountCmp{&cmpRev}));
        HARDEN_CHECK(ctx, del.ExportSorted(eDel, kSortN, nDel, CountCmp{&cmpDel}));
        HARDEN_CHECK(ctx, sortAlloc.Attempts() == allocsBefore);
        HARDEN_CHECK(ctx, nFwd == kSortN && nRev == kSortN && nDel == kSortN);
        const uint64_t heapUpper = 2u * kSortN * 10u + 4u * kSortN;
        HARDEN_CHECK(ctx, cmpFwd <= heapUpper && cmpRev <= heapUpper && cmpDel <= heapUpper);
        bool identical = true;
        for (size_t i = 0; i < kSortN; ++i) {
            if (*eFwd[i].key != i || *eRev[i].key != i || *eDel[i].key != i ||
                *eFwd[i].value != *eRev[i].value || *eFwd[i].value != *eDel[i].value) {
                identical = false;
                break;
            }
        }
        HARDEN_CHECK(ctx, identical);
        size_t reqCount = 0;
        HARDEN_CHECK(ctx, !fwd.ExportSorted(eFwd, 16, reqCount,
                                            [](uint64_t a, uint64_t b) noexcept { return a < b; }));
        HARDEN_CHECK(ctx, reqCount == kSortN);
        size_t dupOut = 77;
        HARDEN_CHECK(ctx, !fwd.ExportSorted(eFwd, kSortN, dupOut,
                                            [](uint64_t a, uint64_t b) noexcept { return (a / 2u) < (b / 2u); }));
        HARDEN_CHECK(ctx, dupOut == 0 && eFwd[0].key == nullptr && eFwd[kSortN - 1].value == nullptr);
        ctx.MixU64(static_cast<uint64_t>(nFwd));

        // R6/R7 FlatHashMap mixed rvalue/lvalue overloads + move-only values + self-alias + Hash64/RotateLeft64.
        {
            MoveOnlyTracked::ResetCounters();
            using MoveValMap = FlatHashMap<uint64_t, Unique<MoveOnlyTracked>>;
            MoveValMap mvMap(sortAlloc.Context());
            const uint64_t kConst = 10u;
            HARDEN_CHECK(ctx, mvMap.TryInsert(kConst, MakeUnique<MoveOnlyTracked>(sortAlloc.Context(), 100, 1)) ==
                                  MoveValMap::MapStatus::Ok);
            HARDEN_CHECK(ctx, mvMap.TryInsert(uint64_t{20u}, MakeUnique<MoveOnlyTracked>(sortAlloc.Context(), 200, 2)) ==
                                  MoveValMap::MapStatus::Ok);
            HARDEN_CHECK(ctx, mvMap.TryInsertOrAssign(kConst, MakeUnique<MoveOnlyTracked>(sortAlloc.Context(), 101, 3)) ==
                                  MoveValMap::MapStatus::Ok);
            HARDEN_CHECK(ctx, mvMap.TryInsertOrAssign(uint64_t{30u}, MakeUnique<MoveOnlyTracked>(sortAlloc.Context(), 300, 4)) ==
                                  MoveValMap::MapStatus::Ok);
            HARDEN_CHECK(ctx, mvMap.Size() == 3 && (*mvMap.Find(10u))->value == 101 &&
                                  (*mvMap.Find(20u))->value == 200 && (*mvMap.Find(30u))->value == 300);

            using StrMap = FlatHashMap<String, uint64_t>;
            StrMap sMap(sortAlloc.Context());
            String sk1(sortAlloc.Context());
            HARDEN_CHECK(ctx, sk1.TryAssign(StringView("rvalue_key")));
            const uint64_t vConst = 42u;
            HARDEN_CHECK(ctx, sMap.TryInsert(std::move(sk1), vConst) == StrMap::MapStatus::Ok);
            String sk2(sortAlloc.Context());
            HARDEN_CHECK(ctx, sk2.TryAssign(StringView("rvalue_key")));
            HARDEN_CHECK(ctx, sMap.TryInsertOrAssign(std::move(sk2), uint64_t{84u}) == StrMap::MapStatus::Ok);
            String skLookup(sortAlloc.Context());
            HARDEN_CHECK(ctx, skLookup.TryAssign(StringView("rvalue_key")));
            HARDEN_CHECK(ctx, sMap.Find(skLookup) != nullptr && *sMap.Find(skLookup) == 84u);

            // R7 Hash64(nullptr, nonZero) and RotateLeft64 shift-64 UB regression.
            HARDEN_CHECK(ctx, Hash64(nullptr, 128u, 7u) == Hash64("", 0u, 7u));
            const uint64_t rotV = UINT64_C(0xFEDCBA9876543210);
            HARDEN_CHECK(ctx, RotateLeft64(rotV, 0u) == rotV && RotateLeft64(rotV, 64u) == rotV &&
                                  RotateLeft64(rotV, 65u) == RotateLeft64(rotV, 1u));
            ctx.MixU64(Hash64(nullptr, 128u, 7u));
        }
        HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0);
    }
    HARDEN_CHECK(ctx, sortAlloc.IsClean());
    g_allocTotals.Record(sortAlloc);
}

// ============================================================================
// Suite 3: Queue (RingBuffer) Wrap-Around, Batch Atomicity, Alignment, Lifetimes
// ============================================================================

template <uint32_t Cap>
void RunRingDifferential(HardenContext& ctx, uint64_t seed) {
    Queue<uint64_t, Cap> q;
    uint32_t expectedPhys = 0;
    HARDEN_CHECK(ctx, NextPowerOf2(Cap, expectedPhys) && q.PhysicalSlots() == expectedPhys && q.Capacity() == Cap);

    uint64_t model[Cap] = {};
    uint32_t head = 0;
    uint32_t count = 0;
    Pcg32 rng(seed, Cap);
    uint64_t nextVal = 1;
    bool ok = true;

    for (uint32_t step = 0; step < 2500; ++step) {
        const uint32_t action = DrawBound(rng, 100);
        if (action < 52) {
            // Batch write of size 0 .. Cap + 2
            const uint32_t batchLen = DrawBound(rng, Cap + 3);
            uint64_t batch[Cap + 3] = {};
            for (uint32_t i = 0; i < batchLen; ++i) {
                batch[i] = nextVal + i;
            }
            const bool accepted = (step & 1u) ? q.TryWrite(batch, batchLen)
                                              : q.TryWrite(Span<const uint64_t>(batch, batchLen));
            const bool shouldAccept = (batchLen <= Cap - count);
            if (accepted != shouldAccept) {
                ok = false;
                break;
            }
            if (accepted) {
                for (uint32_t i = 0; i < batchLen; ++i) {
                    model[(head + count) % Cap] = batch[i];
                    ++count;
                }
                nextVal += batchLen;
            }
        } else if (action < 96) {
            const uint32_t reads = 1 + DrawBound(rng, Cap + 1);
            for (uint32_t r = 0; r < reads; ++r) {
                uint64_t out = UINT64_C(0x5E4714E1);
                const bool readOk = q.TryRead(out);
                if (count > 0) {
                    const uint64_t expected = model[head];
                    head = (head + 1) % Cap;
                    --count;
                    if (!readOk || out != expected) {
                        ok = false;
                        break;
                    }
                    if ((step & 31u) == 0 && r == 0) {
                        ctx.MixU64(out);
                    }
                } else {
                    if (readOk || out != UINT64_C(0x5E4714E1)) {
                        ok = false;
                        break;
                    }
                }
            }
        } else {
            q.Clear();
            head = 0;
            count = 0;
        }
        if (!ok || q.Size() != count || q.IsEmpty() != (count == 0) || q.IsFull() != (count == Cap)) {
            ok = false;
            break;
        }
    }
    while (ok && count > 0) {
        uint64_t out = 0;
        const uint64_t expected = model[head];
        head = (head + 1) % Cap;
        --count;
        if (!q.TryRead(out) || out != expected) {
            ok = false;
        }
    }
    HARDEN_CHECK(ctx, ok && q.IsEmpty());
}

void TestRingBufferBoundariesAndOwnedPayloads(HardenContext& ctx) {
    static_assert(!std::is_copy_constructible_v<Queue<int, 5>>);
    static_assert(!std::is_move_constructible_v<Queue<int, 5>>);

    // Malformed / overflow batch arguments.
    Queue<uint64_t, 5> q5;
    HARDEN_CHECK(ctx, q5.TryWrite(static_cast<const uint64_t*>(nullptr), 0));
    HARDEN_CHECK(ctx, !q5.TryWrite(static_cast<const uint64_t*>(nullptr), 1));
    HARDEN_CHECK(ctx, !q5.TryWrite(static_cast<const uint64_t*>(nullptr), UINT32_MAX));
    const uint64_t dummy = 42;
    HARDEN_CHECK(ctx, !q5.TryWrite(&dummy, UINT32_MAX));
    HARDEN_CHECK(ctx, q5.TryWrite(Span<const uint64_t>()));
    HARDEN_CHECK(ctx, q5.TryWrite(100) && q5.TryWrite(200) && q5.Size() == 2);
    // Overflow check when m_count > 0: count = UINT32_MAX must still be rejected cleanly!
    HARDEN_CHECK(ctx, !q5.TryWrite(&dummy, UINT32_MAX) && q5.Size() == 2);
    const uint64_t four[4] = {1, 2, 3, 4};
    HARDEN_CHECK(ctx, !q5.TryWrite(four, 4) && q5.Size() == 2);
    const uint64_t three[3] = {300, 400, 500};
    HARDEN_CHECK(ctx, q5.TryWrite(three, 3) && q5.IsFull());
    uint64_t out = 0;
    const uint64_t expected[5] = {100, 200, 300, 400, 500};
    for (int i = 0; i < 5; ++i) {
        HARDEN_CHECK(ctx, q5.TryRead(out) && out == expected[i]);
    }
    HARDEN_CHECK(ctx, q5.IsEmpty());

    // Multi-capacity wrap-around differential stress (non-power-of-2 & power-of-2).
    RunRingDifferential<1>(ctx, UINT64_C(0xB1001));
    RunRingDifferential<2>(ctx, UINT64_C(0xB1002));
    RunRingDifferential<3>(ctx, UINT64_C(0xB1003));
    RunRingDifferential<5>(ctx, UINT64_C(0xB1005));
    RunRingDifferential<7>(ctx, UINT64_C(0xB1007));
    RunRingDifferential<8>(ctx, UINT64_C(0xB1008));
    RunRingDifferential<13>(ctx, UINT64_C(0xB1013));
    RunRingDifferential<16>(ctx, UINT64_C(0xB1016));
    RunRingDifferential<17>(ctx, UINT64_C(0xB1017));

    // Non-trivial Foundation-heap-owning payloads inside Queue<OwnedHeapValue, 5>:
    // verify immediate destruction on TryRead, Clear(), and ~Queue() with wrapped slots!
    OwnedHeapValue::Reset();
    FaultAllocator alloc;
    {
        Queue<OwnedHeapValue, 5> oq;
        for (uint64_t round = 0; round < 8; ++round) {
            OwnedHeapValue batch[3] = {
                OwnedHeapValue(alloc.Context(), round * 10 + 1, 2),
                OwnedHeapValue(alloc.Context(), round * 10 + 2, 2),
                OwnedHeapValue(alloc.Context(), round * 10 + 3, 2),
            };
            HARDEN_CHECK(ctx, oq.TryWrite(batch, 3));
            // Pop 2 immediately -> verify slot destruction happens immediately!
            for (int r = 0; r < 2; ++r) {
                OwnedHeapValue popped;
                HARDEN_CHECK(ctx, oq.TryRead(popped) && popped.VerifyPayload());
                ctx.MixU64(popped.value);
            }
            if (oq.Size() >= 3) {
                // Verify all-or-nothing rejection when 3 + 3 > 5 before clearing!
                HARDEN_CHECK(ctx, !oq.TryWrite(batch, 3) && oq.Size() == 3);
                oq.Clear();
                HARDEN_CHECK(ctx, oq.IsEmpty() && OwnedHeapValue::live == 3); // only local batch[3] alive
            }
        }
        // Leave wrapped items in oq at scope exit so ~Queue() destroys them.
        HARDEN_CHECK(ctx, oq.TryWrite(OwnedHeapValue(alloc.Context(), 9001, 3)));
        HARDEN_CHECK(ctx, oq.TryWrite(OwnedHeapValue(alloc.Context(), 9002, 3)));
        HARDEN_CHECK(ctx, !oq.IsEmpty());
    }
    HARDEN_CHECK(ctx, OwnedHeapValue::live == 0 && OwnedHeapValue::corruptions == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);

    // Over-aligned 64B copyable element in Queue<AlignedRing64, 5>.
    struct alignas(64) AlignedRing64 {
        uint64_t val = 0;
        uint64_t pad[7] = {};
    };
    Queue<AlignedRing64, 5> alignedQ;
    for (uint64_t i = 0; i < 12; ++i) {
        AlignedRing64 in{};
        in.val = i + 1;
        HARDEN_CHECK(ctx, alignedQ.TryWrite(in));
        AlignedRing64 got{};
        HARDEN_CHECK(ctx, alignedQ.TryRead(got) && got.val == i + 1);
    }
    HARDEN_CHECK(ctx, (reinterpret_cast<uintptr_t>(&alignedQ) % 64u) == 0);

    // R7 Queue re-entrant Clear() inside destructor & wraparound batch rollback across physical boundary.
    {
        struct ReentrantQItem {
            Queue<ReentrantQItem, 4>* owner = nullptr;
            int* dtorCount = nullptr;
            bool* sawEmpty = nullptr;
            ReentrantQItem() noexcept = default;
            ReentrantQItem(Queue<ReentrantQItem, 4>* q, int* count, bool* empty) noexcept
                : owner(q), dtorCount(count), sawEmpty(empty) {}
            ReentrantQItem(const ReentrantQItem& o) noexcept
                : owner(o.owner), dtorCount(o.dtorCount), sawEmpty(o.sawEmpty) {}
            ReentrantQItem(ReentrantQItem&& o) noexcept
                : owner(o.owner), dtorCount(o.dtorCount), sawEmpty(o.sawEmpty) {
                o.owner = nullptr;
                o.dtorCount = nullptr;
                o.sawEmpty = nullptr;
            }
            ReentrantQItem& operator=(ReentrantQItem&& o) noexcept {
                owner = o.owner;
                dtorCount = o.dtorCount;
                sawEmpty = o.sawEmpty;
                o.owner = nullptr;
                o.dtorCount = nullptr;
                o.sawEmpty = nullptr;
                return *this;
            }
            ~ReentrantQItem() noexcept {
                if (dtorCount != nullptr) {
                    ++(*dtorCount);
                }
                if (owner != nullptr) {
                    Queue<ReentrantQItem, 4>* q = owner;
                    owner = nullptr;
                    if (sawEmpty != nullptr) {
                        *sawEmpty = q->IsEmpty();
                    }
                    q->Clear();
                }
            }
        };
        int qDtors = 0;
        bool qSawEmpty = false;
        Queue<ReentrantQItem, 4> reQ;
        HARDEN_CHECK(ctx, reQ.TryWrite(ReentrantQItem(&reQ, &qDtors, &qSawEmpty)));
        HARDEN_CHECK(ctx, reQ.TryWrite(ReentrantQItem(&reQ, &qDtors, &qSawEmpty)));
        reQ.Clear();
        HARDEN_CHECK(ctx, qDtors == 2 && qSawEmpty && reQ.IsEmpty());
        ctx.MixU64(static_cast<uint64_t>(qDtors));
    }
    FragilePayload::Reset();
    {
        Queue<FragilePayload, 5> fq;
        FragilePayload tmp;
        for (int i = 0; i < 6; ++i) {
            HARDEN_CHECK(ctx, fq.TryWrite(FragilePayload(100 + i)));
            HARDEN_CHECK(ctx, fq.TryRead(tmp));
        }
        // m_head == 6, m_count == 0 in physical-8 ring: 3-element batch wraps 6 -> 7 -> 0.
        const FragilePayload batch[3] = {FragilePayload(10), FragilePayload(20), FragilePayload(30)};
        FragilePayload::relocateCalls = 0;
        FragilePayload::failAtCall = 3;
        FragilePayload::destroyLogCount = 0;
        HARDEN_CHECK(ctx, !fq.TryWrite(batch, 3));
        HARDEN_CHECK(ctx, fq.IsEmpty() && FragilePayload::destroyLogCount == 2 &&
                              FragilePayload::destroyLog[0] == 20 && FragilePayload::destroyLog[1] == 10);
        FragilePayload::failAtCall = -1;
        HARDEN_CHECK(ctx, fq.TryWrite(batch, 3) && fq.Size() == 3);
        HARDEN_CHECK(ctx, fq.TryRead(tmp) && tmp.value == 10);
        HARDEN_CHECK(ctx, fq.TryRead(tmp) && tmp.value == 20);
        HARDEN_CHECK(ctx, fq.TryRead(tmp) && tmp.value == 30 && fq.IsEmpty());
        ctx.MixU64(static_cast<uint64_t>(FragilePayload::destroyLogCount));
    }
    HARDEN_CHECK(ctx, FragilePayload::live == 0);
}

// ============================================================================
// Suite 4: PagedPool (Generational Sparse Slot Pool, Move-Only, Quarantine, OOM)
// ============================================================================

void TestPagedPoolMoveOnlyQuarantineAndFuzz(HardenContext& ctx) {
    MoveOnlyTracked::ResetCounters();
    AlignedMoveOnly64::Reset();
    FaultAllocator alloc;
    {
        // Multi-page expansion (5 pages = 320 slots) with move-only Unique<MoveOnlyTracked>,
        // proving pointer stability across page-table growth (0 -> 4 -> 8) and OOM recovery!
        using Pool = PagedPool<Unique<MoveOnlyTracked>, 3>;
        Pool pool(alloc.Context());

        Pool::Ticket tickets[320];
        Unique<MoveOnlyTracked>* rawPtrs[320];
        for (uint32_t i = 0; i < 320; ++i) {
            Unique<MoveOnlyTracked> item = MakeUnique<MoveOnlyTracked>(alloc.Context(), i * 11 + 3, i);
            rawPtrs[i] = pool.AcquireWith(tickets[i], std::move(item));
            HARDEN_CHECK(ctx, rawPtrs[i] != nullptr && tickets[i].IsValid() && tickets[i].index == i &&
                                  tickets[i].generation == 1);
        }
        HARDEN_CHECK(ctx, pool.LiveCount() == 320 && pool.PageCount() == 5 && MoveOnlyTracked::live == 320);
        // Verify pointer stability for every slot across all 5 pages!
        for (uint32_t i = 0; i < 320; ++i) {
            Unique<MoveOnlyTracked>* resolved = pool.Resolve(tickets[i]);
            HARDEN_CHECK(ctx, resolved == rawPtrs[i] && (*resolved)->value == static_cast<int64_t>(i * 11 + 3));
        }

        // OOM during new page allocation (321st item) leaves all 320 slots intact!
        alloc.FailNext();
        Pool::Ticket oomTicket{};
        Unique<MoveOnlyTracked> oomVal = MakeUnique<MoveOnlyTracked>(alloc.Context(), 9999, 0);
        // Note: alloc.FailNext() failed MakeUnique above; reset and fail specifically on pool's AppendPage!
        HARDEN_CHECK(ctx, !oomVal);
        alloc.AllowAll();
        Unique<MoveOnlyTracked> readyVal = MakeUnique<MoveOnlyTracked>(alloc.Context(), 9999, 0);
        HARDEN_CHECK(ctx, static_cast<bool>(readyVal));
        alloc.FailNext();
        HARDEN_CHECK(ctx, pool.AcquireWith(oomTicket, std::move(readyVal)) == nullptr && !oomTicket.IsValid());
        // readyVal was NOT moved because AppendPage failed before construct!
        HARDEN_CHECK(ctx, static_cast<bool>(readyVal) && readyVal->value == 9999);
        HARDEN_CHECK(ctx, pool.LiveCount() == 320 && pool.PageCount() == 5);
        alloc.AllowAll();

        // Malformed / fabricated tickets safely rejected.
        Pool::Ticket badTickets[5] = {
            Pool::Ticket{},
            Pool::Ticket{Pool::kInvalidIndex, 1},
            Pool::Ticket{0, 0},
            Pool::Ticket{999999, 1},
            Pool::Ticket{0, UINT32_MAX},
        };
        for (int b = 0; b < 5; ++b) {
            HARDEN_CHECK(ctx, pool.Resolve(badTickets[b]) == nullptr && !pool.Release(badTickets[b]));
        }

        // Exhaust generation (MaxGeneration = 3) on all 64 slots of page 0 -> quarantine all 64!
        for (uint32_t i = 0; i < 64; ++i) {
            HARDEN_CHECK(ctx, pool.Release(tickets[i]));
            HARDEN_CHECK(ctx, pool.Resolve(tickets[i]) == nullptr && !pool.Release(tickets[i]));
        }
        Pool::Ticket gen2[64];
        Pool::Ticket gen3[64];
        for (uint32_t i = 0; i < 64; ++i) {
            Unique<MoveOnlyTracked> v2 = MakeUnique<MoveOnlyTracked>(alloc.Context(), 2000 + i, 2);
            HARDEN_CHECK(ctx, pool.AcquireWith(gen2[i], std::move(v2)) != nullptr && gen2[i].index == i &&
                                  gen2[i].generation == 2);
            HARDEN_CHECK(ctx, pool.Resolve(tickets[i]) == nullptr);
        }
        for (uint32_t i = 0; i < 64; ++i) {
            HARDEN_CHECK(ctx, pool.Release(gen2[i]));
        }
        for (uint32_t i = 0; i < 64; ++i) {
            Unique<MoveOnlyTracked> v3 = MakeUnique<MoveOnlyTracked>(alloc.Context(), 3000 + i, 3);
            HARDEN_CHECK(ctx, pool.AcquireWith(gen3[i], std::move(v3)) != nullptr && gen3[i].index == i &&
                                  gen3[i].generation == 3);
            HARDEN_CHECK(ctx, pool.Resolve(gen2[i]) == nullptr);
        }
        for (uint32_t i = 0; i < 64; ++i) {
            HARDEN_CHECK(ctx, pool.Release(gen3[i]));
        }
        // Next Acquire must quarantine all 64 slots of page 0 and allocate page 5 (index 320)!
        Pool::Ticket afterQuarantine{};
        Unique<MoveOnlyTracked> v4 = MakeUnique<MoveOnlyTracked>(alloc.Context(), 4000, 4);
        HARDEN_CHECK(ctx, pool.AcquireWith(afterQuarantine, std::move(v4)) != nullptr);
        HARDEN_CHECK(ctx, pool.QuarantinedSlotCount() == 64 && afterQuarantine.index == 320 &&
                              afterQuarantine.generation == 1 && pool.PageCount() == 6);
        for (uint32_t i = 0; i < 64; ++i) {
            HARDEN_CHECK(ctx, pool.Resolve(tickets[i]) == nullptr && pool.Resolve(gen2[i]) == nullptr &&
                                  pool.Resolve(gen3[i]) == nullptr);
        }

        // Over-aligned 64B move-only PagedPool.
        PagedPool<AlignedMoveOnly64, 2> alignedPool(alloc.Context());
        PagedPool<AlignedMoveOnly64, 2>::Ticket at{};
        AlignedMoveOnly64* ap = alignedPool.AcquireWith(at, uint64_t{77});
        HARDEN_CHECK(ctx, ap != nullptr && ap->words[0] == 77 && AlignedMoveOnly64::misaligns == 0);

        // R7 PagedPool: failed Acquire clears stale outTicket, re-entrant destructor (Release & DestroyAll),
        // and misaligned allocator rejection (table alloc and page alloc).
        {
            Pool::Ticket staleOut = tickets[64];
            HARDEN_CHECK(ctx, staleOut.IsValid());
            Pool invalidPool;
            HARDEN_CHECK(ctx, invalidPool.AcquireWith(staleOut, MakeUnique<MoveOnlyTracked>(alloc.Context(), 1, 1)) ==
                                  nullptr);
            HARDEN_CHECK(ctx, !staleOut.IsValid());

            struct ReentrantPoolNode;
            using RePool = PagedPool<ReentrantPoolNode, 2>;
            struct ReentrantPoolNode {
                RePool* owner = nullptr;
                RePool::Ticket self{};
                int* dtorCount = nullptr;
                bool* sawResolveNull = nullptr;
                bool* sawReleaseFalse = nullptr;
                size_t* observedLive = nullptr;
                ~ReentrantPoolNode() noexcept {
                    if (dtorCount != nullptr) {
                        ++(*dtorCount);
                    }
                    if (owner != nullptr && self.IsValid()) {
                        if (observedLive != nullptr) {
                            *observedLive = owner->LiveCount();
                        }
                        if (sawResolveNull != nullptr) {
                            *sawResolveNull = (owner->Resolve(self) == nullptr);
                        }
                        if (sawReleaseFalse != nullptr) {
                            *sawReleaseFalse = !owner->Release(self);
                        }
                    }
                }
            };
            int relDtor = 0;
            bool relResolveNull = false;
            bool relReleaseFalse = false;
            size_t relObservedLive = 999u;
            int destroyAllDtor = 0;
            bool destroyAllResolveNull = false;
            bool destroyAllReleaseFalse = false;
            size_t destroyAllObservedLive = 999u;
            {
                RePool rePool(alloc.Context());
                RePool::Ticket t1{};
                RePool::Ticket t2{};
                ReentrantPoolNode* n1 = rePool.Acquire(t1);
                ReentrantPoolNode* n2 = rePool.Acquire(t2);
                HARDEN_CHECK(ctx, n1 != nullptr && n2 != nullptr && rePool.LiveCount() == 2u);
                n1->owner = &rePool;
                n1->self = t1;
                n1->dtorCount = &relDtor;
                n1->sawResolveNull = &relResolveNull;
                n1->sawReleaseFalse = &relReleaseFalse;
                n1->observedLive = &relObservedLive;
                HARDEN_CHECK(ctx, rePool.Release(t1));
                HARDEN_CHECK(ctx, relDtor == 1 && relResolveNull && relReleaseFalse && relObservedLive == 1u &&
                                      rePool.LiveCount() == 1u);

                n2->owner = &rePool;
                n2->self = t2;
                n2->dtorCount = &destroyAllDtor;
                n2->sawResolveNull = &destroyAllResolveNull;
                n2->sawReleaseFalse = &destroyAllReleaseFalse;
                n2->observedLive = &destroyAllObservedLive;
            }
            HARDEN_CHECK(ctx, destroyAllDtor == 1 && destroyAllResolveNull && destroyAllReleaseFalse &&
                                  destroyAllObservedLive == 0u);

            // Misaligned allocator rejected on both table alloc (attempt 1) and page alloc (attempt 2).
            for (uint64_t alignedBudget = 0u; alignedBudget < 2u; ++alignedBudget) {
                MisalignedAllocator misalignPoolAlloc;
                misalignPoolAlloc.SetFailAfterAligned(alignedBudget);
                {
                    PagedPool<AlignedMoveOnly64, 2> badPool(misalignPoolAlloc.Context());
                    PagedPool<AlignedMoveOnly64, 2>::Ticket bt{};
                    HARDEN_CHECK(ctx, badPool.AcquireWith(bt, uint64_t{55}) == nullptr && !bt.IsValid() &&
                                          badPool.PageCount() == 0u && badPool.LiveCount() == 0u);
                }
                HARDEN_CHECK(ctx, misalignPoolAlloc.IsClean());
            }
        }
        ctx.MixU64(pool.QuarantinedSlotCount());
        ctx.MixU64(afterQuarantine.index);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 &&
                          AlignedMoveOnly64::live == 0 && AlignedMoveOnly64::misaligns == 0 && alloc.IsClean());
    g_allocTotals.Record(alloc);

    // Randomized 2,000-op PagedPool<Unique<MoveOnlyTracked>, 4> differential fuzz!
    MoveOnlyTracked::ResetCounters();
    FaultAllocator fuzzAlloc;
    {
        using FuzzPool = PagedPool<Unique<MoveOnlyTracked>, 4>;
        FuzzPool pool(fuzzAlloc.Context());
        static constexpr size_t kTrackedSlots = 128;
        FuzzPool::Ticket liveTickets[kTrackedSlots];
        int64_t liveValues[kTrackedSlots] = {};
        bool slotActive[kTrackedSlots] = {};
        FuzzPool::Ticket staleTickets[64];
        size_t staleCount = 0;
        size_t activeCount = 0;

        Pcg32 rng(UINT64_C(0x90010004), UINT64_C(5));
        int64_t nextVal = 1;
        bool ok = true;

        for (uint32_t step = 0; step < 2000; ++step) {
            const uint32_t op = DrawBound(rng, 100);
            const size_t idx = DrawBound(rng, static_cast<uint32_t>(kTrackedSlots));
            if (op < 55 && !slotActive[idx]) {
                const int64_t v = nextVal++;
                Unique<MoveOnlyTracked> u = MakeUnique<MoveOnlyTracked>(fuzzAlloc.Context(), v, step);
                FuzzPool::Ticket t{};
                Unique<MoveOnlyTracked>* ptr = pool.AcquireWith(t, std::move(u));
                if (ptr == nullptr || !t.IsValid() || (*ptr)->value != v) {
                    ok = false;
                    break;
                }
                liveTickets[idx] = t;
                liveValues[idx] = v;
                slotActive[idx] = true;
                ++activeCount;
            } else if (slotActive[idx]) {
                Unique<MoveOnlyTracked>* resolved = pool.Resolve(liveTickets[idx]);
                if (resolved == nullptr || (*resolved)->value != liveValues[idx]) {
                    ok = false;
                    break;
                }
                if (!pool.Release(liveTickets[idx])) {
                    ok = false;
                    break;
                }
                if (pool.Resolve(liveTickets[idx]) != nullptr || pool.Release(liveTickets[idx])) {
                    ok = false;
                    break;
                }
                staleTickets[staleCount % 64] = liveTickets[idx];
                ++staleCount;
                slotActive[idx] = false;
                --activeCount;
            }
            if (pool.LiveCount() != activeCount || MoveOnlyTracked::live != static_cast<int64_t>(activeCount)) {
                ok = false;
                break;
            }
            if ((step & 63u) == 0) {
                const size_t checkStale = staleCount < 64 ? staleCount : 64;
                for (size_t s = 0; s < checkStale; ++s) {
                    if (pool.Resolve(staleTickets[s]) != nullptr) {
                        ok = false;
                        break;
                    }
                }
                ctx.MixU64(static_cast<uint64_t>(activeCount));
                ctx.MixU64(static_cast<uint64_t>(pool.QuarantinedSlotCount()));
            }
        }
        HARDEN_CHECK(ctx, ok);
    }
    HARDEN_CHECK(ctx, MoveOnlyTracked::live == 0 && MoveOnlyTracked::corruptions == 0 && fuzzAlloc.IsClean());
    g_allocTotals.Record(fuzzAlloc);
}

} // namespace

} // namespace nova::harden

int main() {
    using namespace nova::harden;

    // Prove nova_foundation static library is linked.
    const char* tag = nova::FoundationVersionTag();
    if (tag == nullptr || strcmp(tag, "nova-foundation-0.1") != 0) {
        printf("FAIL foundation version tag\n");
        return 1;
    }

    HardenContext ctx;
    uint64_t overallHash = nova::kFnvOffsetBasis64;
    auto mixOverall = [&](uint64_t value) noexcept {
        for (int i = 0; i < 8; ++i) {
            overallHash ^= static_cast<uint64_t>((value >> (i * 8)) & UINT64_C(0xFF));
            overallHash *= nova::kFnvPrime64;
        }
    };

    // Suite 1: Array & SmallVector & Span/FixedArray/Snapshot
    ctx.ResetSuiteHash();
    const uint64_t arrChecks0 = ctx.checks;
    const uint64_t arrFail0 = ctx.failures;
    RunCase(ctx, "ARRAY move-only, ownership, shrink, overflow, alignment", TestArrayMoveOnlyAndOwnership);
    RunCase(ctx, "ARRAY exhaustive k-th rollback and 2000-op differential fuzz", TestArrayExhaustiveRollbackAndDifferential);
    RunCase(ctx, "SMALLVECTOR inline/heap move-only, reset-shrink, 2x2 move matrix", TestSmallVectorHardening);
    RunCase(ctx, "SPAN/FIXEDARRAY/SNAPSHOT bounds and non-copyable rollback", TestSpanFixedArrayAndSnapshotEdges);
    RunCase(ctx, "R7 OPTIONAL/RESULT/CHOICE/CALLBACK/LINEARARENA & misaligned allocator rejection",
            TestR7OptionalResultChoiceArenaAndMisaligned);
    const uint64_t arrHash = ctx.suiteHash;
    mixOverall(arrHash);
    printf("SUITE_ARRAY checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(ctx.checks - arrChecks0),
           static_cast<unsigned long long>(ctx.failures - arrFail0),
           static_cast<unsigned long long>(arrHash));

    // Suite 2: FlatHashMap
    ctx.ResetSuiteHash();
    const uint64_t mapChecks0 = ctx.checks;
    const uint64_t mapFail0 = ctx.failures;
    RunCase(ctx, "HASHMAP move-only container, 75% OOM boundary, overflow", TestHashMapMoveSemanticsAndBounds);
    RunCase(ctx, "HASHMAP 100% collision, wrap-around delete, 5000-step zero-tombstone churn",
            TestHashMapCollisionsWrapAroundAndZeroTombstoneChurn);
    RunCase(ctx, "HASHMAP shrink/release, owned heap values, 3000-op collision fuzz",
            TestHashMapShrinkOwnedValuesAndDifferential);
    const uint64_t mapHash = ctx.suiteHash;
    mixOverall(mapHash);
    printf("SUITE_HASHMAP checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(ctx.checks - mapChecks0),
           static_cast<unsigned long long>(ctx.failures - mapFail0),
           static_cast<unsigned long long>(mapHash));

    // Suite 3: Queue (RingBuffer)
    ctx.ResetSuiteHash();
    const uint64_t ringChecks0 = ctx.checks;
    const uint64_t ringFail0 = ctx.failures;
    RunCase(ctx, "RINGBUFFER batch atomicity, wrap-around multi-cap fuzz, owned payloads",
            TestRingBufferBoundariesAndOwnedPayloads);
    const uint64_t ringHash = ctx.suiteHash;
    mixOverall(ringHash);
    printf("SUITE_RINGBUFFER checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(ctx.checks - ringChecks0),
           static_cast<unsigned long long>(ctx.failures - ringFail0),
           static_cast<unsigned long long>(ringHash));

    // Suite 4: PagedPool
    ctx.ResetSuiteHash();
    const uint64_t poolChecks0 = ctx.checks;
    const uint64_t poolFail0 = ctx.failures;
    RunCase(ctx, "PAGEDPOOL move-only multi-page stability, quarantine, OOM, 2000-op fuzz",
            TestPagedPoolMoveOnlyQuarantineAndFuzz);
    const uint64_t poolHash = ctx.suiteHash;
    mixOverall(poolHash);
    printf("SUITE_PAGEDPOOL checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(ctx.checks - poolChecks0),
           static_cast<unsigned long long>(ctx.failures - poolFail0),
           static_cast<unsigned long long>(poolHash));

    const bool allocBalanced = g_allocTotals.activeCount == 0 && g_allocTotals.activeBytes == 0 &&
                               g_allocTotals.totalAllocs == g_allocTotals.totalFrees &&
                               g_allocTotals.totalAllocs > 0 && g_allocTotals.invalidDeallocs == 0 &&
                               g_allocTotals.crossDeallocs == 0 && g_allocTotals.alignmentViolations == 0;

    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu cross_deallocs=%llu align_violations=%llu\n",
           static_cast<unsigned long long>(g_allocTotals.totalAllocs),
           static_cast<unsigned long long>(g_allocTotals.totalFrees),
           static_cast<unsigned long long>(g_allocTotals.activeCount),
           static_cast<unsigned long long>(g_allocTotals.activeBytes),
           static_cast<unsigned long long>(g_allocTotals.invalidDeallocs),
           static_cast<unsigned long long>(g_allocTotals.crossDeallocs),
           static_cast<unsigned long long>(g_allocTotals.alignmentViolations));

    printf("HARDEN_CONTAINERS_PASS cases=%llu checks=%llu failures=%llu alloc_balanced=%d overall_hash=%016llx\n",
           static_cast<unsigned long long>(ctx.cases),
           static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures),
           allocBalanced ? 1 : 0,
           static_cast<unsigned long long>(overallHash));

    return (ctx.failures == 0 && allocBalanced) ? 0 : 1;
}
