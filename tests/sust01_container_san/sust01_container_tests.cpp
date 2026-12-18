#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "foundation.hpp"
#include "components/component_pool.hpp"
#include "sust01_support.hpp"

namespace nova::sust01 {

struct CollideKey {
    uint64_t id = 0;
    bool operator==(const CollideKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const CollideKey&) noexcept { return UINT64_C(0x13572468); }

namespace {

template <typename T>
void MoveAssignAlias(T& dst, T& src) noexcept {
    dst = std::move(src);
}

AllocLedger g_ledger{};

// ============================================================================
// Suite 1: Array<MoveOnlyResourcePayload> destructive-move + k-th failure rollback
// ============================================================================
void TestArrayMoveOnlyDestructiveRollback(TestStats& ctx) {
    MoveOnlyResourcePayload::Reset();
    AllocationGate containerGate;
    AllocationGate payloadGate;
    AllocationGate auxGate;
    {
        constexpr int kCount = 5;
        Array<MoveOnlyResourcePayload> arr(containerGate.Context());
        SUST01_CHECK(ctx, arr.Reserve(kCount));
        for (int i = 0; i < kCount; ++i) {
            SUST01_CHECK(ctx, arr.TryEmplaceBack(payloadGate.Context(), (i + 1) * 100, 4));
        }
        SUST01_CHECK(ctx, arr.Size() == kCount && arr.Capacity() == kCount);
        SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == kCount && payloadGate.ActiveCount() == kCount);

        // Full-capacity append MUST fail with ZERO allocation attempts.
        const uint64_t attemptsAtFull = containerGate.Attempts();
        containerGate.FailAll();
        SUST01_CHECK(ctx, !arr.TryEmplaceBack(payloadGate.Context(), 999, 4));
        SUST01_CHECK(ctx, containerGate.Attempts() == attemptsAtFull && arr.Size() == kCount);
        containerGate.AllowAll();

        // Snapshot exact original storage pointer & each element's heap buffer pointer.
        MoveOnlyResourcePayload* origStorage = arr.Data();
        uint64_t* origBufs[kCount] = {};
        for (int i = 0; i < kCount; ++i) {
            origBufs[i] = arr.Data()[i].buffer;
            SUST01_CHECK(ctx, origBufs[i] != nullptr);
        }

        // Exhaustive k = 1..kCount failure: items 1..k-1 STEAL ownership from arr[0..k-2],
        // then item k fails! Array::Reserve MUST restore ownership to arr[0..k-2] in reverse
        // order and leave ALL kCount old values & buffers intact.
        for (int k = 1; k <= kCount; ++k) {
            MoveOnlyResourcePayload::relocateCalls = 0;
            MoveOnlyResourcePayload::failAtCall = k;
            MoveOnlyResourcePayload::destroyLogCount = 0;
            const uint64_t containerActiveBefore = containerGate.ActiveCount();
            const uint64_t payloadActiveBefore = payloadGate.ActiveCount();

            SUST01_CHECK(ctx, !arr.Reserve(16));
            SUST01_CHECK(ctx, arr.Data() == origStorage && arr.Capacity() == kCount && arr.Size() == kCount);
            SUST01_CHECK(ctx, arr.StorageGeneration() == 1);
            SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == kCount);
            SUST01_CHECK(ctx, MoveOnlyResourcePayload::corruptions == 0);
            SUST01_CHECK(ctx, MoveOnlyResourcePayload::destroyLogCount == k - 1);
            SUST01_CHECK(ctx, containerGate.ActiveCount() == containerActiveBefore);
            SUST01_CHECK(ctx, payloadGate.ActiveCount() == payloadActiveBefore);

            // Every candidate destroyed during rollback must have been restored back to source
            // (so destroyed candidate id == -1, meaning ZERO owned buffers were destroyed).
            for (int d = 0; d < k - 1; ++d) {
                SUST01_CHECK(ctx, MoveOnlyResourcePayload::destroyLog[d] == -1);
            }
            for (int i = 0; i < kCount; ++i) {
                SUST01_CHECK(ctx, arr.Data()[i].VerifyIntact((i + 1) * 100, 4));
                SUST01_CHECK(ctx, arr.Data()[i].buffer == origBufs[i]);
            }
        }

        // Now drive k-th failure through real AllocationGate (auxGate fails on 3rd item).
        MoveOnlyResourcePayload::relocateCalls = 0;
        MoveOnlyResourcePayload::failAtCall = -1;
        MoveOnlyResourcePayload::destroyLogCount = 0;
        MoveOnlyResourcePayload::auxGate = auxGate.Context();
        auxGate.FailAfterSuccesses(2);
        SUST01_CHECK(ctx, !arr.Reserve(16));
        SUST01_CHECK(ctx, arr.Data() == origStorage && arr.Capacity() == kCount && arr.Size() == kCount);
        SUST01_CHECK(ctx, arr.StorageGeneration() == 1 && MoveOnlyResourcePayload::live == kCount);
        for (int i = 0; i < kCount; ++i) {
            SUST01_CHECK(ctx, arr.Data()[i].VerifyIntact((i + 1) * 100, 4));
            SUST01_CHECK(ctx, arr.Data()[i].buffer == origBufs[i]);
        }

        // Recover auxGate and retry Reserve -> succeeds!
        auxGate.AllowAll();
        MoveOnlyResourcePayload::destroyLogCount = 0;
        SUST01_CHECK(ctx, arr.Reserve(16));
        SUST01_CHECK(ctx, arr.Data() != origStorage && arr.Capacity() == 16 && arr.Size() == kCount);
        SUST01_CHECK(ctx, arr.StorageGeneration() == 2 && MoveOnlyResourcePayload::live == kCount);
        for (int i = 0; i < kCount; ++i) {
            SUST01_CHECK(ctx, arr.Data()[i].VerifyIntact((i + 1) * 100, 4));
            SUST01_CHECK(ctx, arr.Data()[i].buffer == origBufs[i]);
        }
        ctx.MixU64(arr.StorageGeneration());
        ctx.MixU64(static_cast<uint64_t>(arr.Size()));
    }
    MoveOnlyResourcePayload::auxGate = AllocatorContext{};
    SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 0 && MoveOnlyResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, containerGate.IsClean() && payloadGate.IsClean() && auxGate.IsClean());
    g_ledger.Absorb(containerGate);
    g_ledger.Absorb(payloadGate);
    g_ledger.Absorb(auxGate);

    // 1B. MoveConstructOnlyResourcePayload (deleted move-assign) on Array & SmallVector
    //     failing at first (k=1), middle (k=3), and last (k=5): verifies in-place move-construct rollback.
    MoveConstructOnlyResourcePayload::Reset();
    AllocationGate mcoContainerGate;
    AllocationGate mcoPayloadGate;
    auto checkMco = [&](auto& vec, size_t initCap) {
        SUST01_CHECK(ctx, vec.Reserve(initCap));
        const uint64_t containerAllocs = mcoContainerGate.Attempts();
        for (int i = 0; i < 5; ++i) {
            SUST01_CHECK(ctx, vec.TryEmplaceBack(mcoPayloadGate.Context(), (i + 1) * 100, 3));
        }
        SUST01_CHECK(ctx, mcoContainerGate.Attempts() == containerAllocs);
        MoveConstructOnlyResourcePayload* origPtr = vec.Data();
        const uint64_t origGen = vec.StorageGeneration();
        const size_t origCap = vec.Capacity();
        uint64_t* origBufs[5] = {};
        for (int i = 0; i < 5; ++i) {
            origBufs[i] = vec.Data()[i].buffer;
        }
        const int failKs[3] = {1, 3, 5};
        for (int f = 0; f < 3; ++f) {
            const int k = failKs[f];
            MoveConstructOnlyResourcePayload::relocateCalls = 0;
            MoveConstructOnlyResourcePayload::failAtCall = k;
            const uint64_t destBefore = MoveConstructOnlyResourcePayload::destroyed;
            SUST01_CHECK(ctx, !vec.Reserve(16));
            SUST01_CHECK(ctx, vec.Data() == origPtr && vec.StorageGeneration() == origGen &&
                                  vec.Capacity() == origCap && vec.Size() == 5);
            SUST01_CHECK(ctx, MoveConstructOnlyResourcePayload::live == 5 &&
                                  MoveConstructOnlyResourcePayload::corruptions == 0);
            SUST01_CHECK(ctx, MoveConstructOnlyResourcePayload::destroyed - destBefore ==
                                  static_cast<uint64_t>((k - 1) * 2));
            SUST01_CHECK(ctx, mcoPayloadGate.ActiveCount() == 5);
            for (int i = 0; i < 5; ++i) {
                SUST01_CHECK(ctx, vec.Data()[i].VerifyIntact((i + 1) * 100, 3) && vec.Data()[i].buffer == origBufs[i]);
            }
        }
        MoveConstructOnlyResourcePayload::failAtCall = -1;
        SUST01_CHECK(ctx, vec.Reserve(16) && vec.Data() != origPtr && vec.StorageGeneration() == origGen + 1 &&
                              vec.Capacity() == 16 && vec.Size() == 5);
        for (int i = 0; i < 5; ++i) {
            SUST01_CHECK(ctx, vec.Data()[i].VerifyIntact((i + 1) * 100, 3) && vec.Data()[i].buffer == origBufs[i]);
        }
    };
    {
        Array<MoveConstructOnlyResourcePayload> arr(mcoContainerGate.Context());
        checkMco(arr, 5);
    }
    SUST01_CHECK(ctx, MoveConstructOnlyResourcePayload::live == 0 &&
                          MoveConstructOnlyResourcePayload::corruptions == 0);
    {
        SmallVector<MoveConstructOnlyResourcePayload, 5> sv(mcoContainerGate.Context());
        checkMco(sv, 5);
    }
    SUST01_CHECK(ctx, MoveConstructOnlyResourcePayload::live == 0 &&
                          MoveConstructOnlyResourcePayload::corruptions == 0 &&
                          mcoContainerGate.IsClean() && mcoPayloadGate.IsClean());
    g_ledger.Absorb(mcoContainerGate);
    g_ledger.Absorb(mcoPayloadGate);
}

// ============================================================================
// Suite 2: Array<CopyPreferredResourcePayload> gated by AllocationGate (0 destructive moves)
// ============================================================================
void TestArrayCopyPreferredAllocationGate(TestStats& ctx) {
    CopyPreferredResourcePayload::Reset();
    AllocationGate containerGate;
    AllocationGate payloadGate;
    {
        constexpr int kCount = 5;
        Array<CopyPreferredResourcePayload> arr(containerGate.Context());
        SUST01_CHECK(ctx, arr.Reserve(kCount));
        for (int i = 0; i < kCount; ++i) {
            SUST01_CHECK(ctx, arr.TryEmplaceBack(payloadGate.Context(), (i + 1) * 10, 4));
        }
        SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == kCount && payloadGate.ActiveCount() == kCount);
        SUST01_CHECK(ctx, CopyPreferredResourcePayload::destructiveMoves == 0);

        CopyPreferredResourcePayload* origStorage = arr.Data();
        uint64_t* origBufs[kCount] = {};
        for (int i = 0; i < kCount; ++i) {
            origBufs[i] = arr.Data()[i].buffer;
        }

        // Inject real OOM via payloadGate on the k-th clone (k = 1..kCount).
        for (int k = 1; k <= kCount; ++k) {
            CopyPreferredResourcePayload::destroyLogCount = 0;
            payloadGate.FailAfterSuccesses(k - 1);
            SUST01_CHECK(ctx, !arr.Reserve(16));
            payloadGate.AllowAll();

            SUST01_CHECK(ctx, arr.Data() == origStorage && arr.Capacity() == kCount && arr.Size() == kCount);
            SUST01_CHECK(ctx, arr.StorageGeneration() == 1);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destructiveMoves == 0);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == kCount);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::corruptions == 0);
            SUST01_CHECK(ctx, containerGate.ActiveCount() == 1 && payloadGate.ActiveCount() == kCount);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLogCount == k - 1);
            // Reverse destruction order of candidates: [(k-1)*10, ..., 10]
            for (int d = 0; d < k - 1; ++d) {
                const int expectedId = (k - 1 - d) * 10;
                SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLog[d] == expectedId);
            }
            // Source values and exact buffer pointers untouched!
            for (int i = 0; i < kCount; ++i) {
                SUST01_CHECK(ctx, arr.Data()[i].VerifyIntact((i + 1) * 10, 4));
                SUST01_CHECK(ctx, arr.Data()[i].buffer == origBufs[i]);
            }
        }

        // Retry after payloadGate allows allocations -> succeeds with 0 destructive moves!
        CopyPreferredResourcePayload::destroyLogCount = 0;
        SUST01_CHECK(ctx, arr.Reserve(16));
        SUST01_CHECK(ctx, arr.Data() != origStorage && arr.Capacity() == 16 && arr.Size() == kCount);
        SUST01_CHECK(ctx, arr.StorageGeneration() == 2);
        SUST01_CHECK(ctx, CopyPreferredResourcePayload::destructiveMoves == 0);
        SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == kCount && payloadGate.ActiveCount() == kCount);
        SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLogCount == kCount);
        // Old elements destroyed in reverse order [50, 40, 30, 20, 10]
        for (int d = 0; d < kCount; ++d) {
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLog[d] == (kCount - d) * 10);
        }
        for (int i = 0; i < kCount; ++i) {
            SUST01_CHECK(ctx, arr.Data()[i].VerifyIntact((i + 1) * 10, 4));
        }
        ctx.MixU64(CopyPreferredResourcePayload::copyAttempts);
    }
    SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == 0 && CopyPreferredResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, containerGate.IsClean() && payloadGate.IsClean());
    g_ledger.Absorb(containerGate);
    g_ledger.Absorb(payloadGate);
}

// ============================================================================
// Suite 3: SmallVector inline->heap & heap->heap k-th rollback + CustomRollback
// ============================================================================
void TestSmallVectorRollbackMatrix(TestStats& ctx) {
    // 3A. MoveOnlyResourcePayload on BOTH inline->heap AND heap->heap transitions!
    MoveOnlyResourcePayload::Reset();
    AllocationGate svGate;
    AllocationGate payloadGate;
    {
        SmallVector<MoveOnlyResourcePayload, 4> sv(svGate.Context());
        for (int i = 0; i < 4; ++i) {
            SUST01_CHECK(ctx, sv.TryEmplaceBack(payloadGate.Context(), (i + 1) * 10, 3));
        }
        SUST01_CHECK(ctx, sv.IsInline() && sv.Size() == 4 && sv.Capacity() == 4 && svGate.Attempts() == 0);
        // Full inline capacity append rejected with 0 allocations.
        svGate.FailAll();
        SUST01_CHECK(ctx, !sv.TryEmplaceBack(payloadGate.Context(), 99, 3));
        SUST01_CHECK(ctx, svGate.Attempts() == 0 && sv.Size() == 4);
        svGate.AllowAll();

        MoveOnlyResourcePayload* inlineAddr = sv.Data();
        uint64_t* origBufs[5] = {};
        for (int i = 0; i < 4; ++i) {
            origBufs[i] = sv.Data()[i].buffer;
        }

        // Inline -> Heap exhaustive k = 1..4 rollback!
        for (int k = 1; k <= 4; ++k) {
            MoveOnlyResourcePayload::relocateCalls = 0;
            MoveOnlyResourcePayload::failAtCall = k;
            MoveOnlyResourcePayload::destroyLogCount = 0;
            SUST01_CHECK(ctx, !sv.Reserve(8));
            SUST01_CHECK(ctx, sv.IsInline() && sv.Data() == inlineAddr && sv.Size() == 4 && sv.Capacity() == 4);
            SUST01_CHECK(ctx, sv.StorageGeneration() == 0 && svGate.ActiveCount() == 0);
            SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 4 && payloadGate.ActiveCount() == 4);
            for (int i = 0; i < 4; ++i) {
                SUST01_CHECK(ctx, sv.Data()[i].VerifyIntact((i + 1) * 10, 3));
                SUST01_CHECK(ctx, sv.Data()[i].buffer == origBufs[i]);
            }
        }

        // Transition inline -> heap succeeds.
        MoveOnlyResourcePayload::relocateCalls = 0;
        MoveOnlyResourcePayload::failAtCall = -1;
        SUST01_CHECK(ctx, sv.Reserve(8) && !sv.IsInline() && sv.Capacity() == 8 && sv.StorageGeneration() == 1);
        SUST01_CHECK(ctx, sv.TryEmplaceBack(payloadGate.Context(), 50, 3));
        origBufs[4] = sv.Data()[4].buffer;
        MoveOnlyResourcePayload* heapAddr = sv.Data();

        // Heap -> Larger Heap exhaustive k = 1..5 rollback!
        for (int k = 1; k <= 5; ++k) {
            MoveOnlyResourcePayload::relocateCalls = 0;
            MoveOnlyResourcePayload::failAtCall = k;
            SUST01_CHECK(ctx, !sv.Reserve(16));
            SUST01_CHECK(ctx, !sv.IsInline() && sv.Data() == heapAddr && sv.Size() == 5 && sv.Capacity() == 8);
            SUST01_CHECK(ctx, sv.StorageGeneration() == 1 && svGate.ActiveCount() == 1);
            SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 5 && payloadGate.ActiveCount() == 5);
            for (int i = 0; i < 5; ++i) {
                SUST01_CHECK(ctx, sv.Data()[i].VerifyIntact((i + 1) * 10, 3));
                SUST01_CHECK(ctx, sv.Data()[i].buffer == origBufs[i]);
            }
        }

        MoveOnlyResourcePayload::failAtCall = -1;
        SUST01_CHECK(ctx, sv.Reserve(16) && sv.Capacity() == 16 && sv.Size() == 5 && sv.StorageGeneration() == 2);
        for (int i = 0; i < 5; ++i) {
            SUST01_CHECK(ctx, sv.Data()[i].VerifyIntact((i + 1) * 10, 3));
            SUST01_CHECK(ctx, sv.Data()[i].buffer == origBufs[i]);
        }
        ctx.MixU64(sv.StorageGeneration());
    }
    SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 0 && MoveOnlyResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, svGate.IsClean() && payloadGate.IsClean());
    g_ledger.Absorb(svGate);
    g_ledger.Absorb(payloadGate);

    // 3B. CopyPreferredResourcePayload on SmallVector (inline->heap via AllocationGate, 0 destructive moves)
    CopyPreferredResourcePayload::Reset();
    AllocationGate svCopyGate;
    AllocationGate copyPayloadGate;
    {
        SmallVector<CopyPreferredResourcePayload, 3> sv(svCopyGate.Context());
        for (int i = 0; i < 3; ++i) {
            SUST01_CHECK(ctx, sv.TryEmplaceBack(copyPayloadGate.Context(), (i + 1) * 7, 2));
        }
        for (int k = 1; k <= 3; ++k) {
            CopyPreferredResourcePayload::destroyLogCount = 0;
            copyPayloadGate.FailAfterSuccesses(k - 1);
            SUST01_CHECK(ctx, !sv.Reserve(8));
            copyPayloadGate.AllowAll();
            SUST01_CHECK(ctx, sv.IsInline() && sv.Size() == 3 && sv.StorageGeneration() == 0);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destructiveMoves == 0);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLogCount == k - 1);
            for (int i = 0; i < 3; ++i) {
                SUST01_CHECK(ctx, sv.Data()[i].VerifyIntact((i + 1) * 7, 2));
            }
        }
        SUST01_CHECK(ctx, sv.Reserve(8) && !sv.IsInline() && sv.Size() == 3 &&
                              CopyPreferredResourcePayload::destructiveMoves == 0);
    }
    SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == 0 && svCopyGate.IsClean() && copyPayloadGate.IsClean());
    g_ledger.Absorb(svCopyGate);
    g_ledger.Absorb(copyPayloadGate);

    // 3C. CustomRollbackPayload hook verification on Array & SmallVector.
    CustomRollbackPayload::Reset();
    AllocationGate customGate;
    {
        Array<CustomRollbackPayload> arr(customGate.Context());
        SUST01_CHECK(ctx, arr.Reserve(4));
        SUST01_CHECK(ctx, arr.TryEmplaceBack(11) && arr.TryEmplaceBack(22) && arr.TryEmplaceBack(33));
        CustomRollbackPayload::relocateCalls = 0;
        CustomRollbackPayload::failAtCall = 3;
        CustomRollbackPayload::rollbackLogCount = 0;
        CustomRollbackPayload::destroyLogCount = 0;
        SUST01_CHECK(ctx, !arr.Reserve(8));
        SUST01_CHECK(ctx, CustomRollbackPayload::rollbackLogCount == 2);
        SUST01_CHECK(ctx, CustomRollbackPayload::rollbackLog[0] == 22 && CustomRollbackPayload::rollbackLog[1] == 11);
        SUST01_CHECK(ctx, CustomRollbackPayload::destroyLogCount == 2);
        SUST01_CHECK(ctx, arr.Data()[0].value == 11 && arr.Data()[0].ownsToken);
        SUST01_CHECK(ctx, arr.Data()[1].value == 22 && arr.Data()[1].ownsToken);
        SUST01_CHECK(ctx, arr.Data()[2].value == 33 && arr.Data()[2].ownsToken);
        ctx.MixU64(static_cast<uint64_t>(CustomRollbackPayload::rollbackLogCount));
    }
    SUST01_CHECK(ctx, CustomRollbackPayload::live == 0 && customGate.IsClean());
    g_ledger.Absorb(customGate);
}

// ============================================================================
// Suite 4: FlatHashMap k-th Rehash Rollback + Self-Aliasing Insert UAF Protection
// ============================================================================
void TestFlatHashMapRollbackAndAliasing(TestStats& ctx) {
    // 4A. MoveOnlyResourcePayload k-th rehash rollback under 100% hash collisions!
    MoveOnlyResourcePayload::Reset();
    AllocationGate mapGate;
    AllocationGate payloadGate;
    {
        using Map = FlatHashMap<CollideKey, MoveOnlyResourcePayload>;
        Map map(mapGate.Context());
        SUST01_CHECK(ctx, map.Reserve(6) && map.Capacity() == 8 && map.RehashGeneration() == 1);
        uint64_t* origBufs[6] = {};
        for (int i = 0; i < 6; ++i) {
            MoveOnlyResourcePayload val(payloadGate.Context(), (i + 1) * 100, 4);
            origBufs[i] = val.buffer;
            SUST01_CHECK(ctx, map.TryInsert(CollideKey{static_cast<uint64_t>(i + 1)}, std::move(val)) ==
                                  Map::MapStatus::Ok);
        }
        SUST01_CHECK(ctx, map.Size() == 6 && MoveOnlyResourcePayload::live == 6);

        // Exhaustive k = 1..6 failure during Reserve (triggering RehashTo(16))
        for (int k = 1; k <= 6; ++k) {
            MoveOnlyResourcePayload::relocateCalls = 0;
            MoveOnlyResourcePayload::failAtCall = k;
            SUST01_CHECK(ctx, !map.Reserve(12));
            SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
            SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 6 && MoveOnlyResourcePayload::corruptions == 0);
            SUST01_CHECK(ctx, mapGate.ActiveCount() == 1 && payloadGate.ActiveCount() == 6);
            for (int i = 0; i < 6; ++i) {
                const MoveOnlyResourcePayload* found = map.Find(CollideKey{static_cast<uint64_t>(i + 1)});
                SUST01_CHECK(ctx, found != nullptr && found->VerifyIntact((i + 1) * 100, 4) &&
                                      found->buffer == origBufs[i]);
            }
        }

        // Trigger rehash via 7th TryInsert failing at item k = 4: caller's rvalue stays intact!
        MoveOnlyResourcePayload::relocateCalls = 0;
        MoveOnlyResourcePayload::failAtCall = 4;
        MoveOnlyResourcePayload seventh(payloadGate.Context(), 700, 4);
        uint64_t* seventhBuf = seventh.buffer;
        SUST01_CHECK(ctx, map.TryInsert(CollideKey{7}, std::move(seventh)) == Map::MapStatus::OutOfMemory);
        SUST01_CHECK(ctx, seventh.VerifyIntact(700, 4) && seventh.buffer == seventhBuf);
        SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);

        // Recover and retry 7th insert -> succeeds!
        MoveOnlyResourcePayload::failAtCall = -1;
        SUST01_CHECK(ctx, map.TryInsert(CollideKey{7}, std::move(seventh)) == Map::MapStatus::Ok);
        SUST01_CHECK(ctx, map.Size() == 7 && map.Capacity() == 16 && map.RehashGeneration() == 2);
        for (int i = 0; i < 6; ++i) {
            const MoveOnlyResourcePayload* found = map.Find(CollideKey{static_cast<uint64_t>(i + 1)});
            SUST01_CHECK(ctx, found != nullptr && found->VerifyIntact((i + 1) * 100, 4) &&
                                  found->buffer == origBufs[i]);
        }
        const MoveOnlyResourcePayload* found7 = map.Find(CollideKey{7});
        SUST01_CHECK(ctx, found7 != nullptr && found7->VerifyIntact(700, 4) && found7->buffer == seventhBuf);
        ctx.MixU64(map.RehashGeneration());
    }
    SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 0 && MoveOnlyResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, mapGate.IsClean() && payloadGate.IsClean());
    g_ledger.Absorb(mapGate);
    g_ledger.Absorb(payloadGate);

    // 4B. CopyPreferredResourcePayload AllocationGate k-th failure on FlatHashMap::Reserve
    //     + Self-aliasing TryInsert(newKey, *map.Find(existingKey)) triggering Rehash!
    CopyPreferredResourcePayload::Reset();
    AllocationGate copyMapGate;
    AllocationGate copyPayloadGate;
    {
        using CopyMap = FlatHashMap<uint64_t, CopyPreferredResourcePayload>;
        CopyMap map(copyMapGate.Context());
        SUST01_CHECK(ctx, map.Reserve(6) && map.Capacity() == 8);
        uint64_t* origBufs[6] = {};
        for (uint64_t i = 0; i < 6; ++i) {
            CopyPreferredResourcePayload val(copyPayloadGate.Context(), static_cast<int>((i + 1) * 11), 3);
            origBufs[i] = val.buffer;
            SUST01_CHECK(ctx, map.TryInsert(i + 1, std::move(val)) == CopyMap::MapStatus::Ok);
        }
        for (int k = 1; k <= 6; ++k) {
            copyPayloadGate.FailAfterSuccesses(k - 1);
            SUST01_CHECK(ctx, !map.Reserve(16));
            copyPayloadGate.AllowAll();
            SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
            SUST01_CHECK(ctx, copyPayloadGate.ActiveCount() == 6 && CopyPreferredResourcePayload::live == 6);
            for (uint64_t i = 0; i < 6; ++i) {
                const CopyPreferredResourcePayload* found = map.Find(i + 1);
                SUST01_CHECK(ctx, found != nullptr && found->VerifyIntact(static_cast<int>((i + 1) * 11), 3) &&
                                      found->buffer == origBufs[i]);
            }
        }

        // Self-aliasing insert at exact 6/8 load boundary -> triggers RehashTo(16) while
        // value reference points into the old m_slots table! Must NOT UAF under ASan!
        const CopyPreferredResourcePayload* aliasedRef = map.Find(3);
        SUST01_CHECK(ctx, aliasedRef != nullptr);
        SUST01_CHECK(ctx, map.TryInsert(99, *aliasedRef) == CopyMap::MapStatus::Ok);
        SUST01_CHECK(ctx, map.Size() == 7 && map.Capacity() == 16 && map.RehashGeneration() == 2);
        const CopyPreferredResourcePayload* inserted = map.Find(99);
        SUST01_CHECK(ctx, inserted != nullptr && inserted->VerifyIntact(33, 3));
        const CopyPreferredResourcePayload* original3 = map.Find(3);
        SUST01_CHECK(ctx, original3 != nullptr && original3->VerifyIntact(33, 3));
        SUST01_CHECK(ctx, inserted->buffer != original3->buffer);

        // Also test self-aliasing insert OOM preserves old table without UAF.
        for (uint64_t i = 100; i < 105; ++i) {
            CopyPreferredResourcePayload val(copyPayloadGate.Context(), static_cast<int>(i), 3);
            SUST01_CHECK(ctx, map.TryInsert(i, std::move(val)) == CopyMap::MapStatus::Ok);
        }
        SUST01_CHECK(ctx, map.Size() == 12 && map.Capacity() == 16);
        copyMapGate.FailNext();
        const CopyPreferredResourcePayload* aliasedAgain = map.Find(99);
        SUST01_CHECK(ctx, map.TryInsert(200, *aliasedAgain) == CopyMap::MapStatus::OutOfMemory);
        copyMapGate.AllowAll();
        SUST01_CHECK(ctx, map.Size() == 12 && map.Capacity() == 16 && map.Find(200) == nullptr);
        SUST01_CHECK(ctx, map.Find(99) != nullptr && map.Find(99)->VerifyIntact(33, 3));
        ctx.MixU64(map.Size());
    }
    SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == 0 && CopyPreferredResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, copyMapGate.IsClean() && copyPayloadGate.IsClean());
    g_ledger.Absorb(copyMapGate);
    g_ledger.Absorb(copyPayloadGate);

    // 4C. Move-only colliding key + move-only value rehash recovery (originIndices path):
    //     tests originIndices OOM, value k-th failure (k=1..6), key k-th failure (k=1..6),
    //     retry success, and ExportSorted heapsort O(C + n log n) determinism & zero partial output!
    MoveOnlyCollideKey::Reset();
    MoveOnlyResourcePayload::Reset();
    AllocationGate moMapGate;
    AllocationGate moKeyGate;
    AllocationGate moValGate;
    {
        using MoveKeyMap = FlatHashMap<MoveOnlyCollideKey, MoveOnlyResourcePayload>;
        MoveKeyMap map(moMapGate.Context());
        SUST01_CHECK(ctx, map.Reserve(6) && map.Capacity() == 8 && map.RehashGeneration() == 1);
        uint64_t* origKeyBufs[6] = {};
        uint64_t* origValBufs[6] = {};
        const uint64_t allocsAfterReserve = moMapGate.Attempts();
        for (int i = 0; i < 6; ++i) {
            MoveOnlyCollideKey k(moKeyGate.Context(), static_cast<uint64_t>(i + 1));
            MoveOnlyResourcePayload v(moValGate.Context(), (i + 1) * 100, 4);
            origKeyBufs[i] = k.tagBuf;
            origValBufs[i] = v.buffer;
            SUST01_CHECK(ctx, map.TryInsert(std::move(k), std::move(v)) == MoveKeyMap::MapStatus::Ok);
        }
        // In-capacity insert & lookup must do zero map heap allocations.
        SUST01_CHECK(ctx, moMapGate.Attempts() == allocsAfterReserve);
        for (int i = 0; i < 6; ++i) {
            MoveOnlyCollideKey probe;
            probe.id = static_cast<uint64_t>(i + 1);
            SUST01_CHECK(ctx, map.Find(probe) != nullptr);
        }
        SUST01_CHECK(ctx, moMapGate.Attempts() == allocsAfterReserve);

        // Fail originIndices allocation (2nd allocation in RehashTo): source table untouched!
        moMapGate.FailAfterSuccesses(1);
        SUST01_CHECK(ctx, !map.Reserve(16));
        moMapGate.AllowAll();
        SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1 &&
                              moMapGate.ActiveCount() == 1 && moKeyGate.ActiveCount() == 6 &&
                              moValGate.ActiveCount() == 6);

        // Fail value relocation k = 1..6 under 100% Robin Hood collisions.
        for (int k = 1; k <= 6; ++k) {
            MoveOnlyCollideKey::relocateCalls = 0;
            MoveOnlyCollideKey::failAtCall = -1;
            MoveOnlyResourcePayload::relocateCalls = 0;
            MoveOnlyResourcePayload::failAtCall = k;
            SUST01_CHECK(ctx, !map.Reserve(16));
            SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
            SUST01_CHECK(ctx, MoveOnlyCollideKey::live == 6 && MoveOnlyCollideKey::corruptions == 0 &&
                                  MoveOnlyResourcePayload::live == 6 && MoveOnlyResourcePayload::corruptions == 0);
            for (int i = 0; i < 6; ++i) {
                MoveOnlyCollideKey probe;
                probe.id = static_cast<uint64_t>(i + 1);
                const MoveOnlyResourcePayload* found = map.Find(probe);
                SUST01_CHECK(ctx, found != nullptr && found->VerifyIntact((i + 1) * 100, 4) &&
                                      found->buffer == origValBufs[i]);
            }
        }

        // Fail key relocation k = 1..6 under 100% Robin Hood collisions.
        for (int k = 1; k <= 6; ++k) {
            MoveOnlyResourcePayload::relocateCalls = 0;
            MoveOnlyResourcePayload::failAtCall = -1;
            MoveOnlyCollideKey::relocateCalls = 0;
            MoveOnlyCollideKey::failAtCall = k;
            SUST01_CHECK(ctx, !map.Reserve(16));
            SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
            SUST01_CHECK(ctx, MoveOnlyCollideKey::live == 6 && MoveOnlyCollideKey::corruptions == 0 &&
                                  MoveOnlyResourcePayload::live == 6 && MoveOnlyResourcePayload::corruptions == 0);
            for (int i = 0; i < 6; ++i) {
                MoveOnlyCollideKey probe;
                probe.id = static_cast<uint64_t>(i + 1);
                const MoveOnlyResourcePayload* found = map.Find(probe);
                SUST01_CHECK(ctx, found != nullptr && found->VerifyIntact((i + 1) * 100, 4) &&
                                      found->buffer == origValBufs[i]);
            }
        }

        // Retry rehash succeeds and ExportSorted verifies all keys/values & exact buffer pointers!
        MoveOnlyCollideKey::failAtCall = -1;
        MoveOnlyResourcePayload::failAtCall = -1;
        SUST01_CHECK(ctx, map.Reserve(16) && map.Capacity() == 32 && map.Size() == 6 && map.RehashGeneration() == 2);
        MoveKeyMap::ExportEntry exported[6];
        size_t exportCount = 0;
        SUST01_CHECK(ctx, map.ExportSorted(exported, 6, exportCount,
                                           [](const MoveOnlyCollideKey& a, const MoveOnlyCollideKey& b) noexcept {
                                               return a.id < b.id;
                                           }));
        SUST01_CHECK(ctx, exportCount == 6);
        for (int i = 0; i < 6; ++i) {
            SUST01_CHECK(ctx, exported[i].key->VerifyIntact(static_cast<uint64_t>(i + 1)) &&
                                  exported[i].key->tagBuf == origKeyBufs[i] &&
                                  exported[i].value->VerifyIntact((i + 1) * 100, 4) &&
                                  exported[i].value->buffer == origValBufs[i]);
        }
        // Equivalent persistent key rejection must zero output entries (no partial output consumption).
        size_t dupCount = 99;
        SUST01_CHECK(ctx, !map.ExportSorted(exported, 6, dupCount,
                                            [](const MoveOnlyCollideKey&, const MoveOnlyCollideKey&) noexcept {
                                                return false;
                                            }));
        SUST01_CHECK(ctx, dupCount == 0 && exported[0].key == nullptr && exported[5].value == nullptr);
        ctx.MixU64(map.RehashGeneration());
    }
    SUST01_CHECK(ctx, MoveOnlyCollideKey::live == 0 && MoveOnlyCollideKey::corruptions == 0 &&
                          MoveOnlyResourcePayload::live == 0 && MoveOnlyResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, moMapGate.IsClean() && moKeyGate.IsClean() && moValGate.IsClean());
    g_ledger.Absorb(moMapGate);
    g_ledger.Absorb(moKeyGate);
    g_ledger.Absorb(moValGate);

    // 4D. Self-referencing rvalue TryInsert across rehash failure (OOM & k-th rollback) and success!
    MoveOnlyResourcePayload::Reset();
    AllocationGate rvMapGate;
    AllocationGate rvValGate;
    {
        using RvalMap = FlatHashMap<uint64_t, MoveOnlyResourcePayload>;
        RvalMap map(rvMapGate.Context());
        SUST01_CHECK(ctx, map.Reserve(6) && map.Capacity() == 8);
        uint64_t* origBufs[6] = {};
        for (uint64_t i = 0; i < 6; ++i) {
            MoveOnlyResourcePayload v(rvValGate.Context(), static_cast<int>((i + 1) * 100), 4);
            origBufs[i] = v.buffer;
            SUST01_CHECK(ctx, map.TryInsert(i + 1, std::move(v)) == RvalMap::MapStatus::Ok);
        }
        // OOM during rehash must leave the aliased slot 3 untouched!
        rvMapGate.FailNext();
        MoveOnlyResourcePayload* slot3 = map.Find(3);
        SUST01_CHECK(ctx, slot3 != nullptr);
        SUST01_CHECK(ctx, map.TryInsert(99, std::move(*slot3)) == RvalMap::MapStatus::OutOfMemory);
        rvMapGate.AllowAll();
        SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.Find(99) == nullptr);
        for (uint64_t i = 0; i < 6; ++i) {
            const MoveOnlyResourcePayload* f = map.Find(i + 1);
            SUST01_CHECK(ctx, f != nullptr && f->VerifyIntact(static_cast<int>((i + 1) * 100), 4) &&
                                  f->buffer == origBufs[i]);
        }
        // k-th relocation failure during rehash must also leave the aliased slot 3 untouched!
        MoveOnlyResourcePayload::relocateCalls = 0;
        MoveOnlyResourcePayload::failAtCall = 3;
        slot3 = map.Find(3);
        SUST01_CHECK(ctx, map.TryInsert(99, std::move(*slot3)) == RvalMap::MapStatus::OutOfMemory);
        MoveOnlyResourcePayload::failAtCall = -1;
        SUST01_CHECK(ctx, map.Size() == 6 && map.Capacity() == 8 && map.Find(99) == nullptr);
        for (uint64_t i = 0; i < 6; ++i) {
            const MoveOnlyResourcePayload* f = map.Find(i + 1);
            SUST01_CHECK(ctx, f != nullptr && f->VerifyIntact(static_cast<int>((i + 1) * 100), 4) &&
                                  f->buffer == origBufs[i]);
        }
        // Retry with rehash succeeding: must move cleanly without UAF under ASan!
        slot3 = map.Find(3);
        SUST01_CHECK(ctx, map.TryInsert(99, std::move(*slot3)) == RvalMap::MapStatus::Ok);
        SUST01_CHECK(ctx, map.Size() == 7 && map.Capacity() == 16);
        const MoveOnlyResourcePayload* moved99 = map.Find(99);
        SUST01_CHECK(ctx, moved99 != nullptr && moved99->VerifyIntact(300, 4) && moved99->buffer == origBufs[2]);
        ctx.MixU64(map.Size());
    }
    SUST01_CHECK(ctx, MoveOnlyResourcePayload::live == 0 && MoveOnlyResourcePayload::corruptions == 0 &&
                          rvMapGate.IsClean() && rvValGate.IsClean());
    g_ledger.Absorb(rvMapGate);
    g_ledger.Absorb(rvValGate);
}

// ============================================================================
// Suite 5: Queue Batch k-th Failure Rollback + SnapshotPublisher k-th Rollback
// ============================================================================
void TestQueueAndSnapshotKthRollback(TestStats& ctx) {
    CopyPreferredResourcePayload::Reset();
    AllocationGate payloadGate;
    AllocationGate pubGate;
    {
        // 5A. Queue<CopyPreferredResourcePayload, 5> wrap-around batch k-th failure rollback!
        Queue<CopyPreferredResourcePayload, 5> q;
        CopyPreferredResourcePayload seed[4] = {
            CopyPreferredResourcePayload(payloadGate.Context(), 1, 2),
            CopyPreferredResourcePayload(payloadGate.Context(), 2, 2),
            CopyPreferredResourcePayload(payloadGate.Context(), 3, 2),
            CopyPreferredResourcePayload(payloadGate.Context(), 4, 2),
        };
        // Advance head to 3 so subsequent batch wraps across physical slot 7 -> 0!
        SUST01_CHECK(ctx, q.TryWrite(seed, 3));
        CopyPreferredResourcePayload popped;
        SUST01_CHECK(ctx, q.TryRead(popped) && popped.VerifyIntact(1, 2));
        SUST01_CHECK(ctx, q.TryRead(popped) && popped.VerifyIntact(2, 2));
        SUST01_CHECK(ctx, q.Size() == 1); // Only item 3 at slot 2.

        // Batch of 4 items fails at k = 1..4 via AllocationGate!
        for (int k = 1; k <= 4; ++k) {
            CopyPreferredResourcePayload::destroyLogCount = 0;
            payloadGate.FailAfterSuccesses(k - 1);
            SUST01_CHECK(ctx, !q.TryWrite(seed, 4));
            payloadGate.AllowAll();
            SUST01_CHECK(ctx, q.Size() == 1);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLogCount == k - 1);
            for (int d = 0; d < k - 1; ++d) {
                SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLog[d] == (k - 1 - d));
            }
        }
        // Retry batch after recovery -> all 4 written cleanly across wrap boundary!
        SUST01_CHECK(ctx, q.TryWrite(seed, 4) && q.Size() == 5 && q.IsFull());
        const int expectedOrder[5] = {3, 1, 2, 3, 4};
        for (int i = 0; i < 5; ++i) {
            SUST01_CHECK(ctx, q.TryRead(popped) && popped.VerifyIntact(expectedOrder[i], 2));
        }
        SUST01_CHECK(ctx, q.IsEmpty());

        // 5B. SnapshotPublisher k-th copy failure via AllocationGate preserves old snapshot!
        Array<CopyPreferredResourcePayload> writer(pubGate.Context());
        SUST01_CHECK(ctx, writer.Reserve(4));
        for (int i = 0; i < 3; ++i) {
            SUST01_CHECK(ctx, writer.TryEmplaceBack(payloadGate.Context(), (i + 1) * 100, 3));
        }
        SnapshotPublisher<CopyPreferredResourcePayload> pub(pubGate.Context());
        SUST01_CHECK(ctx, pub.TryPublish(writer) && pub.PublishedGeneration() == 1);
        Snapshot<CopyPreferredResourcePayload> readerV1 = pub.Current();
        SUST01_CHECK(ctx, readerV1.Size() == 3 && readerV1.View()[2].VerifyIntact(300, 3));

        SUST01_CHECK(ctx, writer.TryEmplaceBack(payloadGate.Context(), 400, 3));
        for (int k = 1; k <= 4; ++k) {
            CopyPreferredResourcePayload::destroyLogCount = 0;
            payloadGate.FailAfterSuccesses(k - 1);
            SUST01_CHECK(ctx, !pub.TryPublish(writer));
            payloadGate.AllowAll();
            SUST01_CHECK(ctx, pub.PublishedGeneration() == 1);
            SUST01_CHECK(ctx, CopyPreferredResourcePayload::destroyLogCount == k - 1);
            Snapshot<CopyPreferredResourcePayload> cur = pub.Current();
            SUST01_CHECK(ctx, cur.Size() == 3 && cur.View()[0].VerifyIntact(100, 3) &&
                                  cur.View()[2].VerifyIntact(300, 3));
        }
        SUST01_CHECK(ctx, pub.TryPublish(writer) && pub.PublishedGeneration() == 2);
        Snapshot<CopyPreferredResourcePayload> readerV2 = pub.Current();
        SUST01_CHECK(ctx, readerV2.Size() == 4 && readerV2.View()[3].VerifyIntact(400, 3));
        SUST01_CHECK(ctx, readerV1.Size() == 3 && readerV1.View()[0].VerifyIntact(100, 3));
        ctx.MixU64(pub.PublishedGeneration());

        // 5C. Self-nested Optional<T>, Result<T>, and Choice<...> assignment under ASan/UBSan (no UAF!).
        struct NestedOpt {
            int id = 0;
            Unique<Optional<NestedOpt>> child;
        };
        struct NestedRes {
            int id = 0;
            Unique<Result<NestedRes>> child;
        };
        {
            Optional<NestedOpt> root;
            auto leaf = MakeUnique<Optional<NestedOpt>>(pubGate.Context());
            leaf->Emplace(NestedOpt{33, {}});
            auto mid = MakeUnique<Optional<NestedOpt>>(pubGate.Context());
            mid->Emplace(NestedOpt{22, std::move(leaf)});
            root.Emplace(NestedOpt{11, std::move(mid)});
            root = std::move(*root.Value().child);
            SUST01_CHECK(ctx, root.HasValue() && root.Value().id == 22 && root.Value().child &&
                                  root.Value().child->Value().id == 33);
            root.Emplace(std::move(root.Value().child->Value()));
            SUST01_CHECK(ctx, root.HasValue() && root.Value().id == 33 && !root.Value().child);

            auto errLeaf = MakeUnique<Result<NestedRes>>(
                pubGate.Context(), Error{ErrorCode::NotFound, "SUST01", "nested_err", 9});
            auto midRes = MakeUnique<Result<NestedRes>>(pubGate.Context(), NestedRes{200, std::move(errLeaf)});
            Result<NestedRes> resRoot = Result<NestedRes>::Success(NestedRes{100, std::move(midRes)});
            resRoot = std::move(*resRoot.Value().child);
            SUST01_CHECK(ctx, resRoot.IsOk() && resRoot.Value().id == 200);
            resRoot = std::move(*resRoot.Value().child);
            SUST01_CHECK(ctx, resRoot.IsErr() && resRoot.Code() == ErrorCode::NotFound &&
                                  resRoot.GetError().position == 9);
            ctx.MixU64(static_cast<uint64_t>(resRoot.GetError().position));
        }
    }
    SUST01_CHECK(ctx, CopyPreferredResourcePayload::live == 0 && CopyPreferredResourcePayload::corruptions == 0);
    SUST01_CHECK(ctx, payloadGate.IsClean() && pubGate.IsClean());
    g_ledger.Absorb(payloadGate);
    g_ledger.Absorb(pubGate);
}

// ============================================================================
// Suite 6: String Self-Aliasing Growth/Overlap Protection & Intern Table OOM
// ============================================================================
void TestStringSelfAliasingAndInternSafety(TestStats& ctx) {
    AllocationGate gate;
    {
        String s(gate.Context());
        SUST01_CHECK(ctx, s.TryAssign(StringView("Nova")));
        // Repeated self-append forcing multiple buffer reallocations (catches UAF under ASan!)
        SUST01_CHECK(ctx, s.TryAppend(s.View())); // "NovaNova" (8)
        SUST01_CHECK(ctx, s.View() == StringView("NovaNova"));
        SUST01_CHECK(ctx, s.TryAppend(s.View().Substr(2, 4))); // "NovaNovavaNo" (12)
        SUST01_CHECK(ctx, s.View() == StringView("NovaNovavaNo"));
        for (int round = 0; round < 5; ++round) {
            SUST01_CHECK(ctx, s.TryAppend(s.View()));
        }
        SUST01_CHECK(ctx, s.Size() == 12u * 32u && s.View().StartsWith("NovaNovavaNoNovaNovavaNo"));

        // Self-assign overlapping substring (catches memcpy-param-overlap under ASan/UBSan!)
        const uint64_t genBeforeAssign = s.StorageGeneration();
        SUST01_CHECK(ctx, s.TryAssign(s.View().Substr(4, 16)));
        SUST01_CHECK(ctx, s.View() == StringView("NovavaNoNovaNova") && s.StorageGeneration() == genBeforeAssign);
        SUST01_CHECK(ctx, s.TryAssign(s.View().Substr(1, 10)));
        SUST01_CHECK(ctx, s.View() == StringView("ovavaNoNov"));

        // OOM during self-append growth preserves old content, address, capacity, generation!
        String tight(gate.Context());
        SUST01_CHECK(ctx, tight.TryAssign(StringView("12345678")));
        const char* oldPtr = tight.Data();
        const size_t oldCap = tight.Capacity();
        const uint64_t oldGen = tight.StorageGeneration();
        gate.FailNext();
        SUST01_CHECK(ctx, !tight.TryAppend(tight.View()));
        gate.AllowAll();
        SUST01_CHECK(ctx, tight.View() == StringView("12345678") && tight.Data() == oldPtr &&
                              tight.Capacity() == oldCap && tight.StorageGeneration() == oldGen);
        SUST01_CHECK(ctx, tight.TryAppend(tight.View()) && tight.View() == StringView("1234567812345678") &&
                              tight.StorageGeneration() == oldGen + 1);

        // StringInternTable OOM & Clear generation invalidation
        StringInternTable tableA(gate.Context());
        StringInternTable tableB(gate.Context());
        SUST01_CHECK(ctx, tableA.GetAllocator().instanceId == gate.InstanceId());
        StringName nA;
        StringName nB;
        SUST01_CHECK(ctx, tableA.TryIntern(StringView("shared_key"), nA));
        SUST01_CHECK(ctx, tableB.TryIntern(StringView("shared_key"), nB));
        SUST01_CHECK(ctx, nA.Index() == 1 && nB.Index() == 1 && nA != nB);
        const uint32_t genA = tableA.Generation();
        tableA.Clear();
        SUST01_CHECK(ctx, tableA.Generation() != genA && nA.View().IsEmpty() && nA.Hash() == 0);
        StringName nA2;
        SUST01_CHECK(ctx, tableA.TryIntern(StringView("shared_key"), nA2));
        SUST01_CHECK(ctx, nA2 != nA && nA2.View() == StringView("shared_key"));

        // StringInternTable bucket growth succeeds (8 -> 16) then name byte allocation fails:
        // free bucket capacity is retained, entry is NOT published, old names & outName stay intact.
        StringInternTable growTable(gate.Context());
        const char* seeds[6] = {"k0", "k1", "k2", "k3", "k4", "k5"};
        StringName seedHandles[6];
        for (int i = 0; i < 6; ++i) {
            SUST01_CHECK(ctx, growTable.TryIntern(StringView(seeds[i]), seedHandles[i]));
        }
        SUST01_CHECK(ctx, growTable.Count() == 6 && growTable.BucketCount() == 8);
        const uint32_t growGenBefore = growTable.Generation();
        gate.FailAfterSuccesses(1); // GrowBuckets(16) succeeds, then name byte alloc fails.
        StringName sentinelOut = seedHandles[0];
        SUST01_CHECK(ctx, !growTable.TryIntern(StringView("k6_oom"), sentinelOut));
        gate.AllowAll();
        SUST01_CHECK(ctx, sentinelOut == seedHandles[0] && growTable.Count() == 6 &&
                              growTable.BucketCount() == 16 && growTable.Generation() == growGenBefore &&
                              !growTable.Find(StringView("k6_oom")).IsValid());
        for (int i = 0; i < 6; ++i) {
            SUST01_CHECK(ctx, growTable.Find(StringView(seeds[i])) == seedHandles[i]);
        }
        StringName k6;
        SUST01_CHECK(ctx, growTable.TryIntern(StringView("k6_oom"), k6) && growTable.Count() == 7 &&
                              k6.View() == StringView("k6_oom"));
        ctx.MixU64(tight.Size());
    }
    SUST01_CHECK(ctx, gate.IsClean());
    g_ledger.Absorb(gate);
}

// ============================================================================
// Suite 7: Allocator Ownership & Cross-Allocator Move / Rejection Audit
// ============================================================================
void TestAllocatorOwnershipAndCrossContext(TestStats& ctx) {
    AllocationGate gateA;
    AllocationGate gateB;
    {
        // Explicit cross-context raw deallocation negative check (expected 1 cross rejection on gateB).
        void* rawFromA = gateA.Allocate(128, 32);
        SUST01_CHECK(ctx, rawFromA != nullptr && gateA.ActiveCount() == 1);
        SUST01_CHECK(ctx, !gateB.Deallocate(rawFromA, 128, 32));
        SUST01_CHECK(ctx, gateB.CrossDeallocs() == 1 && gateA.ActiveCount() == 1 && gateA.ActiveBytes() == 128);
        SUST01_CHECK(ctx, gateA.Deallocate(rawFromA, 128, 32) && gateA.ActiveCount() == 0);

        // Array cross-allocator move-assign + self-move-assign
        Array<uint64_t> arrA(gateA.Context());
        Array<uint64_t> arrB(gateB.Context());
        SUST01_CHECK(ctx, arrA.Reserve(8) && arrA.TryPushBack(111));
        SUST01_CHECK(ctx, arrB.Reserve(4) && arrB.TryPushBack(222) && arrB.TryPushBack(333));
        SUST01_CHECK(ctx, arrA.GetAllocator().instanceId == gateA.InstanceId());
        SUST01_CHECK(ctx, arrB.GetAllocator().instanceId == gateB.InstanceId());
        MoveAssignAlias(arrA, arrA);
        SUST01_CHECK(ctx, arrA.Size() == 1 && arrA.Data()[0] == 111);
        arrA = std::move(arrB);
        SUST01_CHECK(ctx, arrA.GetAllocator().instanceId == gateB.InstanceId());
        SUST01_CHECK(ctx, gateA.ActiveCount() == 0 && gateB.ActiveCount() == 1);
        SUST01_CHECK(ctx, arrA.Size() == 2 && arrA.Data()[1] == 333 && arrB.IsEmpty());

        // SmallVector cross-allocator 2x2 matrix (inline/heap) + GetAllocator()
        SmallVector<uint64_t, 2> svA(gateA.Context());
        SmallVector<uint64_t, 2> svB(gateB.Context());
        SUST01_CHECK(ctx, svA.Reserve(6) && svA.TryPushBack(10) && !svA.IsInline() && gateA.ActiveCount() == 1);
        SUST01_CHECK(ctx, svB.Reserve(8) && svB.TryPushBack(20) && svB.TryPushBack(30) && !svB.IsInline());
        svA = std::move(svB);
        SUST01_CHECK(ctx, svA.GetAllocator().instanceId == gateB.InstanceId());
        SUST01_CHECK(ctx, gateA.ActiveCount() == 0 && gateB.ActiveCount() == 2);
        SmallVector<uint64_t, 2> svInline(gateA.Context());
        SUST01_CHECK(ctx, svInline.TryPushBack(42) && svInline.IsInline());
        svA = std::move(svInline);
        SUST01_CHECK(ctx, svA.IsInline() && svA.GetAllocator().instanceId == gateA.InstanceId() &&
                              gateB.ActiveCount() == 1);

        // FlatHashMap cross-allocator move-assign + GetAllocator()
        FlatHashMap<uint64_t, uint64_t> mapA(gateA.Context());
        FlatHashMap<uint64_t, uint64_t> mapB(gateB.Context());
        SUST01_CHECK(ctx, mapA.TryInsert(1, 10) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        SUST01_CHECK(ctx, mapB.TryInsert(2, 20) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        SUST01_CHECK(ctx, mapA.GetAllocator().instanceId == gateA.InstanceId());
        mapA = std::move(mapB);
        SUST01_CHECK(ctx, mapA.GetAllocator().instanceId == gateB.InstanceId());
        SUST01_CHECK(ctx, gateA.ActiveCount() == 0 && mapA.Size() == 1 && *mapA.Find(2) == 20);

        // String cross-allocator move-assign + GetAllocator()
        String strA(gateA.Context());
        String strB(gateB.Context());
        SUST01_CHECK(ctx, strA.TryAssign(StringView("alloc-A-storage")));
        SUST01_CHECK(ctx, strB.TryAssign(StringView("alloc-B-storage")));
        strA = std::move(strB);
        SUST01_CHECK(ctx, strA.GetAllocator().instanceId == gateB.InstanceId() && gateA.ActiveCount() == 0);
        SUST01_CHECK(ctx, strA.View() == StringView("alloc-B-storage"));

        // Unique & Shared cross-allocator ownership return
        Unique<uint64_t> uA = MakeUnique<uint64_t>(gateA.Context(), 555);
        Unique<uint64_t> uB = MakeUnique<uint64_t>(gateB.Context(), 666);
        uA = std::move(uB);
        SUST01_CHECK(ctx, gateA.ActiveCount() == 0 && uA && *uA == 666);
        Shared<uint64_t> shA = MakeShared<uint64_t>(gateA.Context(), 777);
        Shared<uint64_t> shB = MakeShared<uint64_t>(gateB.Context(), 888);
        shA = shB;
        SUST01_CHECK(ctx, gateA.ActiveCount() == 0 && shA.UseCount() == 2 && *shA == 888);

        // PagedPool GetAllocator()
        PagedPool<uint64_t> poolA(gateA.Context());
        SUST01_CHECK(ctx, poolA.GetAllocator().instanceId == gateA.InstanceId());
        PagedPool<uint64_t>::Ticket tk{};
        SUST01_CHECK(ctx, poolA.AcquireWith(tk, 999) != nullptr && gateA.ActiveCount() >= 2);
        ctx.MixU64(gateB.CrossDeallocs());
    }
    SUST01_CHECK(ctx, gateA.IsClean(false) && gateB.IsClean(true) && gateB.CrossDeallocs() == 1);
    g_ledger.Absorb(gateA, 0);
    g_ledger.Absorb(gateB, 1);
}

// ============================================================================
// Suite 8: Iterator / Borrow Invalidation & ComponentPool Reverse-Index Audit
// ============================================================================
struct CompPayload {
    uint64_t tag = 0;
    int32_t score = 0;
};

struct UnbindTracker {
    uint64_t count = 0;
    uint64_t tagSum = 0;
};

void TrackUnbind(void* state, EntityHandle /*h*/, CompPayload& p) noexcept {
    UnbindTracker* tr = static_cast<UnbindTracker*>(state);
    ++tr->count;
    tr->tagSum += p.tag;
}

void TestIteratorInvalidationAndComponentPool(TestStats& ctx) {
    AllocationGate gate;
    {
        // 8A. Array storage-generation & Span re-acquisition after Reserve + SwapRemove
        Array<uint64_t> arr(gate.Context());
        SUST01_CHECK(ctx, arr.Reserve(4));
        const uint64_t gen1 = arr.StorageGeneration();
        const uint64_t* ptr1 = arr.Data();
        for (uint64_t i = 0; i < 4; ++i) {
            SUST01_CHECK(ctx, arr.TryPushBack(100 + i));
        }
        Span<uint64_t> span1 = arr.AsSpan();
        SUST01_CHECK(ctx, span1.Data() == ptr1 && span1.Size() == 4);
        // Reallocate -> old span1 is invalidated (detected via StorageGeneration & Data change).
        SUST01_CHECK(ctx, arr.Reserve(16));
        SUST01_CHECK(ctx, arr.StorageGeneration() == gen1 + 1 && arr.Data() != ptr1);
        Span<uint64_t> span2 = arr.AsSpan();
        SUST01_CHECK(ctx, span2.Data() == arr.Data() && span2.Size() == 4 && span2[3] == 103);
        // SwapRemove index 1 -> element 3 moves to index 1; re-check moved row.
        SwapRemoveResult sr{};
        SUST01_CHECK(ctx, arr.TrySwapRemove(1, sr) && sr.moved && sr.removedIndex == 1 &&
                              sr.movedFrom == 3 && sr.movedTo == 1);
        Span<uint64_t> span3 = arr.AsSpan();
        SUST01_CHECK(ctx, span3.Size() == 3 && span3[1] == 103 && arr.TryGet(3) == nullptr);

        // 8B. FlatHashMap RehashGeneration invalidation detection
        FlatHashMap<uint64_t, uint64_t> map(gate.Context());
        SUST01_CHECK(ctx, map.Reserve(4) && map.RehashGeneration() == 1);
        for (uint64_t i = 0; i < 6; ++i) {
            SUST01_CHECK(ctx, map.TryInsert(i, i * 5) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        }
        const uint64_t mapGen1 = map.RehashGeneration();
        const uint64_t* oldFoundPtr = map.Find(2);
        SUST01_CHECK(ctx, oldFoundPtr != nullptr && *oldFoundPtr == 10);
        // 7th insert forces rehash -> RehashGeneration increments -> old pointer invalidated, re-fetch valid.
        SUST01_CHECK(ctx, map.TryInsert(6, 30) == FlatHashMap<uint64_t, uint64_t>::MapStatus::Ok);
        SUST01_CHECK(ctx, map.RehashGeneration() == mapGen1 + 1);
        const uint64_t* newFoundPtr = map.Find(2);
        SUST01_CHECK(ctx, newFoundPtr != nullptr && newFoundPtr != oldFoundPtr && *newFoundPtr == 10);

        // 8C. PagedPool generation invalidation, quarantine, cross-pool & same-address ABA rejection
        PagedPool<uint64_t, 2> pool1(gate.Context());
        PagedPool<uint64_t, 2> pool2(gate.Context());
        PagedPool<uint64_t, 2>::Ticket t1{};
        PagedPool<uint64_t, 2>::Ticket t2{};
        SUST01_CHECK(ctx, pool1.AcquireWith(t1, 10) != nullptr && pool2.AcquireWith(t2, 20) != nullptr);
        SUST01_CHECK(ctx, pool2.Resolve(t1) == nullptr && !pool2.Release(t1));
        SUST01_CHECK(ctx, pool1.Release(t1) && pool1.Resolve(t1) == nullptr && !pool1.Release(t1));
        PagedPool<uint64_t, 2>::Ticket t1Gen2{};
        SUST01_CHECK(ctx, pool1.AcquireWith(t1Gen2, 30) != nullptr && t1Gen2.index == 0 && t1Gen2.generation == 2);
        SUST01_CHECK(ctx, pool1.Resolve(t1) == nullptr && *pool1.Resolve(t1Gen2) == 30);
        SUST01_CHECK(ctx, pool1.Release(t1Gen2) && pool1.QuarantinedSlotCount() == 1);
        PagedPool<uint64_t, 2>::Ticket tSlot1{};
        SUST01_CHECK(ctx, pool1.AcquireWith(tSlot1, 40) != nullptr && tSlot1.index == 1);

        // 8D. LeaseSpace frame epoch invalidation vs cross-frame survival
        LeaseSpace leases(gate.Context(), 256, 256);
        SUST01_CHECK(ctx, leases.IsValid() && leases.BeginFrame());
        LeaseSpace::Lease fl{};
        LeaseSpace::Lease cl{};
        SUST01_CHECK(ctx, leases.AllocateFrame(32, 16, fl) && leases.AllocateCrossFrame(32, 16, cl));
        SUST01_CHECK(ctx, leases.BeginFrame());
        SUST01_CHECK(ctx, leases.Resolve(fl) == nullptr && !leases.Release(fl));
        SUST01_CHECK(ctx, leases.Resolve(cl) != nullptr && leases.Release(cl));

        // 8E. ComponentPool full-capacity rejection, Borrow deferral, SwapRemove reverse-index audit!
        EntityRegistry registry(16, PackWorld(1, 1), 1);
        UnbindTracker unbind{};
        {
            ComponentPool<CompPayload> pool(registry, gate.Context(),
                                            ComponentPool<CompPayload>::Unbind(&TrackUnbind, &unbind, nullptr));
            SUST01_CHECK(ctx, pool.Reserve(6).IsOk());

            EntityHandle ents[7]{};
            for (int i = 0; i < 7; ++i) {
                Result<EntityHandle> created = registry.Create(1);
                SUST01_CHECK(ctx, created.IsOk());
                ents[i] = created.Value();
            }
            for (int i = 0; i < 6; ++i) {
                SUST01_CHECK(ctx, pool.Add(ents[i], CompPayload{static_cast<uint64_t>(100 + i), i * 10}).IsOk());
            }
            // 7th entity exceeds pool limit (6) -> rejected with 0 allocations!
            const uint64_t allocsAtCap = gate.Attempts();
            gate.FailAll();
            SUST01_CHECK(ctx, pool.Add(ents[6], CompPayload{999, 999}).Code() == ErrorCode::OutOfCapacity);
            SUST01_CHECK(ctx, gate.Attempts() == allocsAtCap && pool.Size() == 6);
            gate.AllowAll();

            // Borrow scope: removals are deferred until Query exits, keeping Span stable during iteration!
            {
                auto query = pool.Borrow();
                SUST01_CHECK(ctx, pool.Borrowed() && query.Data().Size() == 6 && query.Entities().Size() == 6);
                SUST01_CHECK(ctx, pool.Remove(ents[1]).IsOk());
                SUST01_CHECK(ctx, pool.Remove(ents[3]).IsOk());
                // Still 6 rows visible while borrowed!
                SUST01_CHECK(ctx, query.Data().Size() == 6 && unbind.count == 0);
            }
            // Flush executed on Query destruction: 2 removed, 4 remaining, dense & sparse reverse index match!
            SUST01_CHECK(ctx, !pool.Borrowed() && pool.Size() == 4 && unbind.count == 2 &&
                                  unbind.tagSum == (101u + 103u));
            SUST01_CHECK(ctx, pool.Get(ents[1]) == nullptr && pool.Get(ents[3]) == nullptr);
            {
                auto queryAfter = pool.Borrow();
                Span<CompPayload> dense = queryAfter.Data();
                Span<const EntityHandle> handles = queryAfter.Entities();
                SUST01_CHECK(ctx, dense.Size() == 4 && handles.Size() == 4);
                for (size_t row = 0; row < dense.Size(); ++row) {
                    const CompPayload* resolved = pool.Get(handles[row]);
                    SUST01_CHECK(ctx, resolved == dense.Data() + row);
                }
            }
            const int survivors[4] = {0, 2, 4, 5};
            for (int s = 0; s < 4; ++s) {
                const CompPayload* p = pool.Get(ents[survivors[s]]);
                SUST01_CHECK(ctx, p != nullptr && p->tag == static_cast<uint64_t>(100 + survivors[s]) &&
                                      p->score == survivors[s] * 10);
            }
        }
        // Pool destructor unbinds remaining 4 entities cleanly!
        SUST01_CHECK(ctx, unbind.count == 6);
        ctx.MixU64(unbind.tagSum);
    }
    SUST01_CHECK(ctx, gate.IsClean());
    g_ledger.Absorb(gate);
}

struct SuiteEntry {
    const char* name;
    void (*fn)(TestStats&);
};

} // namespace

} // namespace nova::sust01

int main() {
    using namespace nova::sust01;

    const SuiteEntry suites[] = {
        {"SUITE_ARR_MOVEONLY_ROLLBACK", TestArrayMoveOnlyDestructiveRollback},
        {"SUITE_ARR_COPY_GATE", TestArrayCopyPreferredAllocationGate},
        {"SUITE_SMALLVEC_ROLLBACK", TestSmallVectorRollbackMatrix},
        {"SUITE_HASHMAP_ROLLBACK_ALIAS", TestFlatHashMapRollbackAndAliasing},
        {"SUITE_QUEUE_SNAPSHOT_ROLLBACK", TestQueueAndSnapshotKthRollback},
        {"SUITE_STRING_ALIAS_OOM", TestStringSelfAliasingAndInternSafety},
        {"SUITE_ALLOCATOR_OWNERSHIP", TestAllocatorOwnershipAndCrossContext},
        {"SUITE_ITERATOR_BORROW_POOL", TestIteratorInvalidationAndComponentPool},
    };

    uint64_t totalCases = 0;
    uint64_t totalChecks = 0;
    uint64_t totalFailures = 0;
    uint64_t overallHash = nova::kFnvOffsetBasis64;

    for (size_t i = 0; i < sizeof(suites) / sizeof(suites[0]); ++i) {
        TestStats st;
        st.ResetSuiteHash();
        RunCase(st, suites[i].name, suites[i].fn);
        printf("%s cases=%llu checks=%llu failures=%llu hash=%016llx\n", suites[i].name,
               static_cast<unsigned long long>(st.cases), static_cast<unsigned long long>(st.checks),
               static_cast<unsigned long long>(st.failures), static_cast<unsigned long long>(st.suiteHash));
        totalCases += st.cases;
        totalChecks += st.checks;
        totalFailures += st.failures;
        overallHash ^= st.suiteHash;
        overallHash *= nova::kFnvPrime64;
    }

    const bool allocBalanced =
            (g_ledger.activeCount == 0 && g_ledger.activeBytes == 0 && g_ledger.totalAllocs == g_ledger.totalFrees &&
             g_ledger.totalAllocs > 0 && g_ledger.invalidDeallocs == 0 && g_ledger.unexpectedCrossDeallocs == 0 &&
             g_ledger.alignmentViolations == 0);

    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu unexpected_cross=%llu align_violations=%llu\n",
           static_cast<unsigned long long>(g_ledger.totalAllocs),
           static_cast<unsigned long long>(g_ledger.totalFrees),
           static_cast<unsigned long long>(g_ledger.activeCount),
           static_cast<unsigned long long>(g_ledger.activeBytes),
           static_cast<unsigned long long>(g_ledger.invalidDeallocs),
           static_cast<unsigned long long>(g_ledger.unexpectedCrossDeallocs),
           static_cast<unsigned long long>(g_ledger.alignmentViolations));

    printf("SUST01_CONTAINER_SAN_PASS suites=%llu checks=%llu failures=%llu alloc_balanced=%d overall_hash=%016llx\n",
           static_cast<unsigned long long>(totalCases), static_cast<unsigned long long>(totalChecks),
           static_cast<unsigned long long>(totalFailures), allocBalanced ? 1 : 0,
           static_cast<unsigned long long>(overallHash));

    return (totalFailures == 0 && allocBalanced) ? 0 : 1;
}
