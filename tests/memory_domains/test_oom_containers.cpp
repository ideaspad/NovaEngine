#include "test_harness.hpp"

#include "components/component_pool.hpp"
#include "hash/flat_hash_map.hpp"
#include "sequence/small_vector.hpp"
#include "world/entity.hpp"

namespace nova::memtest {

// Forced-collision key: all keys with the same bucketGroup produce the exact
// same HashKey(), guaranteeing arbitrarily long Robin Hood probe chains.
struct ChainKey {
    uint64_t id = 0;
    uint64_t bucketGroup = 0;

    bool operator==(const ChainKey& other) const noexcept {
        return id == other.id && bucketGroup == other.bucketGroup;
    }
};

inline uint64_t HashKey(const ChainKey& key) noexcept { return key.bucketGroup; }

namespace {

struct ChainKeyLess {
    bool operator()(const ChainKey& a, const ChainKey& b) const noexcept {
        if (a.bucketGroup != b.bucketGroup) {
            return a.bucketGroup < b.bucketGroup;
        }
        return a.id < b.id;
    }
};

void ArrayAndSmallVectorPointByPointOom(TestContext& context) noexcept {
    TrackedElement::ResetAll();
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId arrDomain = accounting.CreateDomain("containers.array", root);
    FailingAllocator alloc(accounting, arrDomain);

    // 1. Point-by-point allocator OOM across multi-stage Array growth (4 -> 8 -> 16 -> 32 -> 64)
    {
        Array<TrackedElement> arr(alloc.Context());
        const size_t stages[5] = {4, 8, 16, 32, 64};
        int nextVal = 10;

        for (size_t s = 0; s < 5; ++s) {
            const size_t targetCap = stages[s];
            const TrackedElement* oldData = arr.Data();
            const size_t oldSize = arr.Size();
            const size_t oldCap = arr.Capacity();
            const uint64_t oldGen = arr.StorageGeneration();
            const uint64_t oldBlocks = alloc.ActiveBlocks();
            const uint64_t oldBytes = alloc.ActiveReservedBytes();

            // Inject OOM on this exact Reserve allocation attempt
            alloc.FailNext();
            NOVA_MCHECK(context, !arr.Reserve(targetCap));
            NOVA_MCHECK(context, arr.Data() == oldData && arr.Size() == oldSize && arr.Capacity() == oldCap);
            NOVA_MCHECK(context, arr.StorageGeneration() == oldGen);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == oldBlocks && alloc.ActiveReservedBytes() == oldBytes);
            NOVA_MCHECK(context, TrackedElement::live == static_cast<int>(oldSize));
            for (size_t i = 0; i < oldSize; ++i) {
                NOVA_MCHECK(context, arr.Data()[i].value == static_cast<int>(10 + i * 10));
            }

            // Clear OOM and retry exact same Reserve -> must succeed
            alloc.AllowAll();
            NOVA_MCHECK(context, arr.Reserve(targetCap));
            NOVA_MCHECK(context, arr.Capacity() == targetCap && arr.Size() == oldSize);
            NOVA_MCHECK(context, arr.StorageGeneration() == oldGen + 1);
            NOVA_MCHECK(context, arr.Data() != oldData);
            for (size_t i = 0; i < oldSize; ++i) {
                NOVA_MCHECK(context, arr.Data()[i].value == static_cast<int>(10 + i * 10));
            }

            // Fill up to targetCap
            while (arr.Size() < targetCap) {
                NOVA_MCHECK(context, arr.TryEmplaceBack(nextVal, static_cast<uint32_t>(arr.Size())));
                nextVal += 10;
            }
            // Pushing beyond capacity without Reserve must fail cleanly
            NOVA_MCHECK(context, !arr.TryEmplaceBack(99999));
            NOVA_MCHECK(context, arr.Size() == targetCap && TrackedElement::live == static_cast<int>(targetCap));
        }

        // Verify swap-remove at head, middle, and tail
        SwapRemoveResult res{};
        NOVA_MCHECK(context, arr.TrySwapRemove(0, res) && res.moved && res.movedFrom == 63 && res.movedTo == 0);
        NOVA_MCHECK(context, arr.Data()[0].value == 640 && arr.Size() == 63);
        NOVA_MCHECK(context, arr.TrySwapRemove(31, res) && res.moved && res.movedFrom == 62 && res.movedTo == 31);
        NOVA_MCHECK(context, arr.Size() == 62);
        NOVA_MCHECK(context, arr.TrySwapRemove(61, res) && !res.moved && arr.Size() == 61);
        NOVA_MCHECK(context, TrackedElement::live == 61);
    }
    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());

    // 2. Point-by-point k-th element relocation failure (k = 1..8) with strict reverse rollback
    {
        Array<TrackedElement> arr(alloc.Context());
        NOVA_MCHECK(context, arr.Reserve(8));
        for (int i = 1; i <= 8; ++i) {
            NOVA_MCHECK(context, arr.TryEmplaceBack(i * 100));
        }
        const TrackedElement* oldPtr = arr.Data();
        const uint64_t oldGen = arr.StorageGeneration();

        for (int k = 1; k <= 8; ++k) {
            TrackedElement::ResetFaultLog();
            TrackedElement::failAtCall = k;
            const uint64_t blocksBefore = alloc.ActiveBlocks();
            const uint64_t bytesBefore = alloc.ActiveReservedBytes();

            NOVA_MCHECK(context, !arr.Reserve(16));
            NOVA_MCHECK(context, arr.Data() == oldPtr && arr.Size() == 8 && arr.Capacity() == 8);
            NOVA_MCHECK(context, arr.StorageGeneration() == oldGen);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == blocksBefore && alloc.ActiveReservedBytes() == bytesBefore);
            NOVA_MCHECK(context, TrackedElement::live == 8);
            NOVA_MCHECK(context, TrackedElement::relocateCalls == k);
            NOVA_MCHECK(context, TrackedElement::destroyLogCount == k - 1);
            // Verify reverse destruction order: (k-1)*100, ..., 100
            for (int d = 0; d < k - 1; ++d) {
                NOVA_MCHECK(context, TrackedElement::destroyLog[d] == (k - 1 - d) * 100);
            }
            // Original 8 elements untouched
            for (int i = 0; i < 8; ++i) {
                NOVA_MCHECK(context, arr.Data()[i].value == (i + 1) * 100);
            }
        }

        // Retry after clearing relocation fault -> succeeds cleanly!
        TrackedElement::ResetFaultLog();
        NOVA_MCHECK(context, arr.Reserve(16));
        NOVA_MCHECK(context, arr.Capacity() == 16 && arr.Size() == 8 && arr.StorageGeneration() == oldGen + 1);
        NOVA_MCHECK(context, arr.Data() != oldPtr && TrackedElement::live == 8);
        for (int i = 0; i < 8; ++i) {
            NOVA_MCHECK(context, arr.Data()[i].value == (i + 1) * 100);
        }
    }
    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());

    // 3. SmallVector<TrackedElement, 4> inline -> heap OOM and k-th relocation rollback
    {
        SmallVector<TrackedElement, 4> small(alloc.Context());
        for (int i = 1; i <= 4; ++i) {
            NOVA_MCHECK(context, small.TryEmplaceBack(i * 10));
        }
        NOVA_MCHECK(context, small.IsInline() && alloc.ActiveBlocks() == 0);
        const TrackedElement* inlinePtr = small.Data();

        // Allocator OOM on transition
        alloc.FailNext();
        NOVA_MCHECK(context, !small.Reserve(12));
        NOVA_MCHECK(context, small.IsInline() && small.Data() == inlinePtr && small.Size() == 4);
        NOVA_MCHECK(context, alloc.ActiveBlocks() == 0 && TrackedElement::live == 4);
        alloc.AllowAll();

        // Point-by-point k-th relocation failure k = 1..4 on inline -> heap transition
        for (int k = 1; k <= 4; ++k) {
            TrackedElement::ResetFaultLog();
            TrackedElement::failAtCall = k;
            NOVA_MCHECK(context, !small.Reserve(12));
            NOVA_MCHECK(context, small.IsInline() && small.Data() == inlinePtr && small.Size() == 4);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == 0 && TrackedElement::live == 4);
            NOVA_MCHECK(context, TrackedElement::destroyLogCount == k - 1);
            for (int d = 0; d < k - 1; ++d) {
                NOVA_MCHECK(context, TrackedElement::destroyLog[d] == (k - 1 - d) * 10);
            }
        }

        // Retry transition succeeds
        TrackedElement::ResetFaultLog();
        NOVA_MCHECK(context, small.Reserve(12));
        NOVA_MCHECK(context, !small.IsInline() && small.Capacity() == 12 && small.Size() == 4);
        NOVA_MCHECK(context, alloc.ActiveBlocks() == 1 && TrackedElement::live == 4);
        NOVA_MCHECK(context, small.TryEmplaceBack(50) && small.Size() == 5);
    }

    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);
    context.MixDigest(alloc.Failures());
}

Result<TrackedElement> FailingComponentFactory(void* state) noexcept {
    int* calls = static_cast<int*>(state);
    ++(*calls);
    return Result<TrackedElement>::Failure(Error{ErrorCode::OutOfMemory, "Test.Factory", "injected", 1});
}

void SparseSetAndComponentPoolPointByPointOom(TestContext& context) noexcept {
    TrackedElement::ResetAll();
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId sparseDomain = accounting.CreateDomain("containers.sparse_set", root);
    FailingAllocator alloc(accounting, sparseDomain);

    // 1. Engine ComponentPool<TrackedElement> point-by-point OOM across all 3 internal Array::Reserve calls
    for (uint64_t failAttempt = 1; failAttempt <= 3; ++failAttempt) {
        FailingAllocator poolAlloc(accounting, sparseDomain);
        const WorldKey worldKey = PackWorld(1, 1);
        EntityRegistry registry(32, worldKey);
        {
            ComponentPool<TrackedElement> pool(registry, poolAlloc.Context());
            poolAlloc.FailOnAttempt(failAttempt);
            const Result<void> failedReserve = pool.Reserve(16);
            NOVA_MCHECK(context, failedReserve.IsErr() && failedReserve.Code() == ErrorCode::OutOfMemory);
            NOVA_MCHECK(context, pool.Size() == 0);

            // Retry after clearing OOM -> succeeds cleanly (already-reserved internal arrays are reused)
            poolAlloc.AllowAll();
            const Result<void> okReserve = pool.Reserve(16);
            NOVA_MCHECK(context, okReserve.IsOk());

            // Populate entities, verify failing Construct leaves pool untouched, and verify swap-remove
            EntityHandle handles[6]{};
            for (int i = 0; i < 6; ++i) {
                Result<EntityHandle> created = registry.Create(1);
                NOVA_MCHECK(context, created.IsOk());
                handles[i] = created.Value();
                NOVA_MCHECK(context, pool.Add(handles[i], TrackedElement((i + 1) * 10)).IsOk());
            }
            NOVA_MCHECK(context, pool.Size() == 6);

            // Failing Construct factory does not mutate sparse or dense arrays
            Result<EntityHandle> e6 = registry.Create(1);
            NOVA_MCHECK(context, e6.IsOk());
            int factoryCalls = 0;
            const Result<void> badConstruct = pool.Construct(e6.Value(), &FailingComponentFactory, &factoryCalls);
            NOVA_MCHECK(context, badConstruct.IsErr() && factoryCalls == 1 && pool.Size() == 6);
            NOVA_MCHECK(context, pool.Get(e6.Value()) == nullptr);

            // Borrow defers removals until query exits, then swap-remove fixes sparse index
            {
                auto query = pool.Borrow();
                NOVA_MCHECK(context, query.Data().Size() == 6);
                NOVA_MCHECK(context, pool.Remove(handles[1]).IsOk());
                NOVA_MCHECK(context, pool.Remove(handles[3]).IsOk());
                NOVA_MCHECK(context, pool.Size() == 6); // still deferred during active borrow!
            }
            NOVA_MCHECK(context, pool.Size() == 4);
            NOVA_MCHECK(context, pool.Get(handles[1]) == nullptr && pool.Get(handles[3]) == nullptr);
            NOVA_MCHECK(context, pool.Get(handles[0]) != nullptr && pool.Get(handles[0])->value == 10);
            NOVA_MCHECK(context, pool.Get(handles[2]) != nullptr && pool.Get(handles[2])->value == 30);
            NOVA_MCHECK(context, pool.Get(handles[4]) != nullptr && pool.Get(handles[4])->value == 50);
            NOVA_MCHECK(context, pool.Get(handles[5]) != nullptr && pool.Get(handles[5])->value == 60);
        }
        NOVA_MCHECK(context, poolAlloc.IsClean() && TrackedElement::live == 0);
    }

    // 2. Transactional GrowableSparseSet<TrackedElement>: point-by-point OOM across all 3
    // growth allocations (sparse table, dense keys, dense values) AND all k = 1..size relocations!
    {
        GrowableSparseSet<TrackedElement> sparseSet(alloc.Context());
        NOVA_MCHECK(context, sparseSet.Grow(4, 16));
        const uint32_t initialKeys[4] = {2, 7, 11, 15};
        for (uint32_t i = 0; i < 4; ++i) {
            NOVA_MCHECK(context, sparseSet.TryInsert(initialKeys[i], TrackedElement(static_cast<int>((i + 1) * 100))));
        }
        NOVA_MCHECK(context, sparseSet.Size() == 4 && sparseSet.VerifyBijection());

        // Inject OOM at EVERY single allocation inside Grow(8, 32): attempt +1 (sparse), +2 (keys), +3 (values)
        for (uint64_t offset = 1; offset <= 3; ++offset) {
            const TrackedElement* oldVals = sparseSet.ValuesData();
            const uint32_t* oldKeys = sparseSet.DenseKeysData();
            const uint32_t* oldSparse = sparseSet.SparseData();
            const uint64_t oldGen = sparseSet.Generation();
            const uint64_t oldBlocks = alloc.ActiveBlocks();
            const uint64_t oldBytes = alloc.ActiveReservedBytes();

            alloc.FailOnAttempt(alloc.Attempts() + offset);
            NOVA_MCHECK(context, !sparseSet.Grow(8, 32));
            alloc.AllowAll();

            // Exact preservation: addresses, capacities, generation, bijection, values, 0 leaked blocks!
            NOVA_MCHECK(context, sparseSet.ValuesData() == oldVals && sparseSet.DenseKeysData() == oldKeys &&
                                     sparseSet.SparseData() == oldSparse);
            NOVA_MCHECK(context, sparseSet.DenseCapacity() == 4 && sparseSet.SparseCapacity() == 16 &&
                                     sparseSet.Size() == 4 && sparseSet.Generation() == oldGen);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == oldBlocks && alloc.ActiveReservedBytes() == oldBytes);
            NOVA_MCHECK(context, sparseSet.VerifyBijection() && TrackedElement::live == 4);
            for (uint32_t i = 0; i < 4; ++i) {
                const TrackedElement* found = sparseSet.Find(initialKeys[i]);
                NOVA_MCHECK(context, found != nullptr && found->value == static_cast<int>((i + 1) * 100));
            }
        }

        // Inject k-th element relocation failure (k = 1..4) during Grow(8, 32)
        for (int k = 1; k <= 4; ++k) {
            const TrackedElement* oldVals = sparseSet.ValuesData();
            const uint32_t* oldKeys = sparseSet.DenseKeysData();
            const uint32_t* oldSparse = sparseSet.SparseData();
            const uint64_t oldGen = sparseSet.Generation();
            const uint64_t oldBlocks = alloc.ActiveBlocks();

            TrackedElement::ResetFaultLog();
            TrackedElement::failAtCall = k;
            NOVA_MCHECK(context, !sparseSet.Grow(8, 32));
            TrackedElement::ResetFaultLog();

            NOVA_MCHECK(context, sparseSet.ValuesData() == oldVals && sparseSet.DenseKeysData() == oldKeys &&
                                     sparseSet.SparseData() == oldSparse);
            NOVA_MCHECK(context, sparseSet.Generation() == oldGen && sparseSet.Size() == 4);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == oldBlocks && TrackedElement::live == 4);
            NOVA_MCHECK(context, sparseSet.VerifyBijection());
        }

        // Clear all faults -> retry Grow(8, 32) succeeds!
        NOVA_MCHECK(context, sparseSet.Grow(8, 32));
        NOVA_MCHECK(context, sparseSet.DenseCapacity() == 8 && sparseSet.SparseCapacity() == 32 &&
                                 sparseSet.Size() == 4 && sparseSet.VerifyBijection());

        // Insert across new sparse range and trigger another growth (8->16, 32->64) with OOM + retry
        for (uint32_t i = 0; i < 4; ++i) {
            NOVA_MCHECK(context, sparseSet.TryInsert(18u + i * 3u, TrackedElement(static_cast<int>(500 + i * 100))));
        }
        NOVA_MCHECK(context, sparseSet.Size() == 8 && sparseSet.VerifyBijection());

        alloc.FailOnAttempt(alloc.Attempts() + 3); // fail on 3rd allocation during implicit TryInsert growth
        NOVA_MCHECK(context, !sparseSet.TryInsert(50, TrackedElement(900)));
        alloc.AllowAll();
        NOVA_MCHECK(context, sparseSet.Size() == 8 && !sparseSet.Contains(50) && sparseSet.VerifyBijection());
        NOVA_MCHECK(context, sparseSet.TryInsert(50, TrackedElement(900)));
        NOVA_MCHECK(context, sparseSet.Size() == 9 && sparseSet.Find(50) != nullptr &&
                                 sparseSet.Find(50)->value == 900 && sparseSet.VerifyBijection());

        // Swap-remove head, middle, and tail; verify bijection at every single step
        NOVA_MCHECK(context, sparseSet.TrySwapRemove(2) && sparseSet.VerifyBijection());
        NOVA_MCHECK(context, sparseSet.TrySwapRemove(15) && sparseSet.VerifyBijection());
        NOVA_MCHECK(context, sparseSet.TrySwapRemove(50) && sparseSet.VerifyBijection());
        NOVA_MCHECK(context, !sparseSet.TrySwapRemove(2)); // double remove rejected
        NOVA_MCHECK(context, sparseSet.Size() == 6 && TrackedElement::live == 6);
    }

    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);
    context.MixDigest(alloc.TotalAllocations());
}

void FlatHashMapPointByPointOomAndCollisionChains(TestContext& context) noexcept {
    TrackedElement::ResetAll();
    MemoryAccounting accounting;
    const MemoryDomainId root = accounting.CreateDomain("engine");
    const MemoryDomainId hashDomain = accounting.CreateDomain("containers.hashmap", root);
    FailingAllocator alloc(accounting, hashDomain);

    // 1. Heavy Robin Hood collision chain deletion (head, middle, tail, wrap-around) + reinsertion
    {
        using Map = FlatHashMap<ChainKey, TrackedElement>;
        Map map(alloc.Context());

        // Insert 36 keys in ONLY 2 bucket groups (18 per group -> very long probe chains that wrap around!)
        for (uint64_t i = 0; i < 36; ++i) {
            const ChainKey key{i, i % 2};
            NOVA_MCHECK(context, map.TryInsert(key, TrackedElement(static_cast<int>(i * 10 + 1))) == Map::MapStatus::Ok);
        }
        NOVA_MCHECK(context, map.Size() == 36);

        // Verify all 36 present
        for (uint64_t i = 0; i < 36; ++i) {
            const TrackedElement* found = map.Find(ChainKey{i, i % 2});
            NOVA_MCHECK(context, found != nullptr && found->value == static_cast<int>(i * 10 + 1));
        }

        // Delete head (0, 1), middle cluster (10..21), and tail (34, 35) of the collision chains
        bool deleted[36]{};
        const uint64_t toDelete[16] = {0, 1, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 34, 35};
        for (size_t d = 0; d < 16; ++d) {
            const uint64_t id = toDelete[d];
            const ChainKey key{id, id % 2};
            TrackedElement removedVal;
            NOVA_MCHECK(context, map.TryRemove(key, &removedVal));
            NOVA_MCHECK(context, removedVal.value == static_cast<int>(id * 10 + 1));
            NOVA_MCHECK(context, !map.TryRemove(key, nullptr)); // repeated remove rejected
            deleted[id] = true;

            // After EVERY single backward-shift deletion, verify ALL surviving keys remain queryable!
            bool chainIntact = true;
            for (uint64_t k = 0; k < 36; ++k) {
                const TrackedElement* v = map.Find(ChainKey{k, k % 2});
                if (deleted[k]) {
                    if (v != nullptr) {
                        chainIntact = false;
                    }
                } else {
                    if (v == nullptr || v->value != static_cast<int>(k * 10 + 1)) {
                        chainIntact = false;
                    }
                }
            }
            NOVA_MCHECK(context, chainIntact);
        }
        NOVA_MCHECK(context, map.Size() == 20);

        // Reinsert all 16 deleted keys with new values and verify full lookup integrity
        for (size_t d = 0; d < 16; ++d) {
            const uint64_t id = toDelete[d];
            NOVA_MCHECK(context,
                        map.TryInsert(ChainKey{id, id % 2}, TrackedElement(static_cast<int>(id * 100 + 7))) ==
                                Map::MapStatus::Ok);
        }
        NOVA_MCHECK(context, map.Size() == 36);
        for (uint64_t k = 0; k < 36; ++k) {
            const TrackedElement* v = map.Find(ChainKey{k, k % 2});
            const int expected = deleted[k] ? static_cast<int>(k * 100 + 7) : static_cast<int>(k * 10 + 1);
            NOVA_MCHECK(context, v != nullptr && v->value == expected);
        }

        // Canonical ExportSorted must produce identical sorted sequence against reverse-constructed map
        Map reverseMap(alloc.Context());
        for (uint64_t k = 36; k > 0; --k) {
            const uint64_t id = k - 1;
            const int val = deleted[id] ? static_cast<int>(id * 100 + 7) : static_cast<int>(id * 10 + 1);
            NOVA_MCHECK(context, reverseMap.TryInsert(ChainKey{id, id % 2}, TrackedElement(val)) == Map::MapStatus::Ok);
        }
        Map::ExportEntry entriesA[36]{};
        Map::ExportEntry entriesB[36]{};
        size_t countA = 0;
        size_t countB = 0;
        NOVA_MCHECK(context, map.ExportSorted(entriesA, 36, countA, ChainKeyLess{}));
        NOVA_MCHECK(context, reverseMap.ExportSorted(entriesB, 36, countB, ChainKeyLess{}));
        NOVA_MCHECK(context, countA == 36 && countB == 36);
        bool exportMatches = true;
        for (size_t i = 0; i < 36; ++i) {
            if (!(*entriesA[i].key == *entriesB[i].key) || entriesA[i].value->value != entriesB[i].value->value) {
                exportMatches = false;
            }
            context.MixDigest(entriesA[i].key->id * 31u + static_cast<uint64_t>(entriesA[i].value->value));
        }
        NOVA_MCHECK(context, exportMatches);
    }
    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());

    // 2. Exhaustive point-by-point OOM injection at EVERY rehash boundary (0->8->16->32->64->128->256)
    // using colliding keys + non-trivial values, testing strong recovery, in-capacity operations under
    // OOM, collision-chain deletion under OOM, and post-OOM retry growth!
    {
        using Map = FlatHashMap<ChainKey, TrackedElement>;
        Map map(alloc.Context());

        // Load factor threshold is capacity - capacity/4 (0.75):
        // cap 0 -> triggers at insert #0 (to cap 8, max 6)
        // cap 8 -> triggers at insert #6 (to cap 16, max 12)
        // cap 16 -> triggers at insert #12 (to cap 32, max 24)
        // cap 32 -> triggers at insert #24 (to cap 64, max 48)
        // cap 64 -> triggers at insert #48 (to cap 128, max 96)
        // cap 128 -> triggers at insert #96 (to cap 256, max 192)
        const size_t expectedCaps[6] = {8, 16, 32, 64, 128, 256};
        const size_t triggerSizes[6] = {0, 6, 12, 24, 48, 96};

        int oracleValues[200]{};
        bool oraclePresent[200]{};
        uint64_t nextKeyId = 0;

        for (size_t stage = 0; stage < 6; ++stage) {
            // Fill up to triggerSizes[stage] without allocating
            while (map.Size() < triggerSizes[stage]) {
                const uint64_t id = nextKeyId++;
                const int val = static_cast<int>(id * 17 + 3);
                NOVA_MCHECK(context, map.TryInsert(ChainKey{id, id % 4}, TrackedElement(val)) == Map::MapStatus::Ok);
                oracleValues[id] = val;
                oraclePresent[id] = true;
            }
            NOVA_MCHECK(context, map.Size() == triggerSizes[stage]);

            // Now next insert WILL trigger rehash to expectedCaps[stage]!
            const uint64_t failId = nextKeyId;
            const size_t oldCap = map.Capacity();
            const uint64_t oldGen = map.RehashGeneration();
            const uint64_t oldBlocks = alloc.ActiveBlocks();
            const uint64_t oldBytes = alloc.ActiveReservedBytes();

            alloc.FailNext();
            const Map::MapStatus oomStatus =
                    map.TryInsert(ChainKey{failId, failId % 4}, TrackedElement(static_cast<int>(failId * 17 + 3)));
            NOVA_MCHECK(context, oomStatus == Map::MapStatus::OutOfMemory);
            NOVA_MCHECK(context, map.Size() == triggerSizes[stage] && map.Capacity() == oldCap &&
                                     map.RehashGeneration() == oldGen);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == oldBlocks && alloc.ActiveReservedBytes() == oldBytes);
            NOVA_MCHECK(context, !map.Contains(ChainKey{failId, failId % 4}));

            // Verify EVERY existing key is 100% intact after failed rehash
            bool allIntact = true;
            for (uint64_t k = 0; k < nextKeyId; ++k) {
                const TrackedElement* v = map.Find(ChainKey{k, k % 4});
                if (oraclePresent[k]) {
                    if (v == nullptr || v->value != oracleValues[k]) {
                        allIntact = false;
                    }
                } else if (v != nullptr) {
                    allIntact = false;
                }
            }
            NOVA_MCHECK(context, allIntact);

            // Even while FailAll() is active:
            //   (a) overwriting an existing key succeeds with ZERO allocations
            //   (b) deleting a mid-chain key and reinserting it succeeds with ZERO allocations!
            if (map.Size() >= 4) {
                alloc.FailAll();
                const uint64_t attemptsBefore = alloc.Attempts();
                const uint64_t updateId = nextKeyId / 2;
                const int newVal = oracleValues[updateId] + 1000;
                NOVA_MCHECK(context, map.TryInsertOrAssign(ChainKey{updateId, updateId % 4}, TrackedElement(newVal)) ==
                                             Map::MapStatus::Ok);
                oracleValues[updateId] = newVal;

                const uint64_t delId = nextKeyId / 3;
                TrackedElement popped;
                NOVA_MCHECK(context, map.TryRemove(ChainKey{delId, delId % 4}, &popped));
                NOVA_MCHECK(context, popped.value == oracleValues[delId]);
                NOVA_MCHECK(context, !map.Contains(ChainKey{delId, delId % 4}));
                // Reinsert deleted key back into freed slot under OOM -> succeeds without allocating!
                const int reinsertedVal = oracleValues[delId] + 500;
                NOVA_MCHECK(context, map.TryInsert(ChainKey{delId, delId % 4}, TrackedElement(reinsertedVal)) ==
                                             Map::MapStatus::Ok);
                oracleValues[delId] = reinsertedVal;
                NOVA_MCHECK(context, alloc.Attempts() == attemptsBefore);
            }

            // Clear OOM and retry the exact triggering insert -> must rehash and succeed!
            alloc.AllowAll();
            const int retryVal = static_cast<int>(failId * 17 + 3);
            NOVA_MCHECK(context, map.TryInsert(ChainKey{failId, failId % 4}, TrackedElement(retryVal)) ==
                                         Map::MapStatus::Ok);
            oracleValues[failId] = retryVal;
            oraclePresent[failId] = true;
            ++nextKeyId;

            NOVA_MCHECK(context, map.Capacity() == expectedCaps[stage]);
            NOVA_MCHECK(context, map.RehashGeneration() == oldGen + 1);
            NOVA_MCHECK(context, map.Size() == triggerSizes[stage] + 1);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == 1);
        }

        // Also test explicit Reserve() OOM failure + retry on populated map
        const size_t capBefore = map.Capacity();
        const uint64_t genBefore = map.RehashGeneration();
        alloc.FailNext();
        NOVA_MCHECK(context, !map.Reserve(300));
        NOVA_MCHECK(context, map.Capacity() == capBefore && map.RehashGeneration() == genBefore);
        alloc.AllowAll();
        NOVA_MCHECK(context, map.Reserve(300));
        NOVA_MCHECK(context, map.Capacity() == 512 && map.RehashGeneration() == genBefore + 1);

        // Final full lookup verification across all keys
        bool finalIntact = true;
        for (uint64_t k = 0; k < nextKeyId; ++k) {
            const TrackedElement* v = map.Find(ChainKey{k, k % 4});
            if (v == nullptr || v->value != oracleValues[k]) {
                finalIntact = false;
            }
        }
        NOVA_MCHECK(context, finalIntact);
    }

    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());
    NOVA_MCHECK(context, accounting.Global().activeBytes == 0 && accounting.Global().reservedBytes == 0);
    context.MixDigest(alloc.Failures());
}

} // namespace

void RunOomContainerSuite(TestContext& context) noexcept {
    RunCase(context, "OOM-01 Array and SmallVector point-by-point OOM + k-th relocation rollback",
            ArrayAndSmallVectorPointByPointOom);
    RunCase(context, "OOM-02 ComponentPool and GrowableSparseSet point-by-point OOM + bijection recovery",
            SparseSetAndComponentPoolPointByPointOom);
    RunCase(context, "OOM-03 FlatHashMap point-by-point rehash OOM + collision-chain backward-shift deletion",
            FlatHashMapPointByPointOomAndCollisionChains);
}

} // namespace nova::memtest
