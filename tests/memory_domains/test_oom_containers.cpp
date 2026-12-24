#include "test_harness.hpp"

#include "components/component_pool.hpp"
#include "hash/flat_hash_map.hpp"
#include "sequence/queue.hpp"
#include "sequence/small_vector.hpp"
#include "text/string.hpp"
#include "world/entity.hpp"

namespace nova::memtest {

// Move-only key for exercising FlatHashMap's 2-allocation RehashTo path
// (newSlots + originIndices) under exhaustive N-th OOM and k-th relocation faults.
struct MoveOnlyKey {
    uint64_t id = 0;
    uint64_t bucket = 0;

    MoveOnlyKey() noexcept = default;
    MoveOnlyKey(uint64_t keyId, uint64_t keyBucket) noexcept : id(keyId), bucket(keyBucket) {}
    MoveOnlyKey(const MoveOnlyKey&) = delete;
    MoveOnlyKey& operator=(const MoveOnlyKey&) = delete;
    MoveOnlyKey(MoveOnlyKey&& other) noexcept : id(other.id), bucket(other.bucket) {
        other.id = UINT64_MAX;
        other.bucket = UINT64_MAX;
    }
    MoveOnlyKey& operator=(MoveOnlyKey&& other) noexcept {
        if (this != &other) {
            id = other.id;
            bucket = other.bucket;
            other.id = UINT64_MAX;
            other.bucket = UINT64_MAX;
        }
        return *this;
    }
    bool operator==(const MoveOnlyKey& other) const noexcept {
        return id == other.id && bucket == other.bucket;
    }
};

inline uint64_t HashKey(const MoveOnlyKey& key) noexcept { return key.bucket; }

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

        // Heap -> heap k-th relocation failure rollback (k = 1..5)
        const TrackedElement* heapPtr = small.Data();
        const uint64_t heapGen = small.StorageGeneration();
        for (int k = 1; k <= 5; ++k) {
            TrackedElement::ResetFaultLog();
            TrackedElement::failAtCall = k;
            NOVA_MCHECK(context, !small.Reserve(24));
            NOVA_MCHECK(context, !small.IsInline() && small.Data() == heapPtr && small.Capacity() == 12 &&
                                     small.Size() == 5 && small.StorageGeneration() == heapGen);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == 1 && TrackedElement::live == 5);
            NOVA_MCHECK(context, TrackedElement::destroyLogCount == k - 1);
            for (int d = 0; d < k - 1; ++d) {
                NOVA_MCHECK(context, TrackedElement::destroyLog[d] == (k - 1 - d) * 10);
            }
        }
        TrackedElement::ResetFaultLog();
        NOVA_MCHECK(context, small.Reserve(24));
        NOVA_MCHECK(context, small.Capacity() == 24 && small.Size() == 5 &&
                                 small.StorageGeneration() == heapGen + 1 && TrackedElement::live == 5);
    }
    NOVA_MCHECK(context, TrackedElement::live == 0 && alloc.IsClean());

    // 4. Exhaustive N-th OOM sweep across multi-stage SmallVector growth (inline 4 -> 8 -> 16 -> 32)
    {
        uint64_t totalAllocs = 0;
        {
            FailingAllocator probe(accounting, arrDomain);
            {
                SmallVector<TrackedElement, 4> sv(probe.Context());
                const size_t caps[3] = {8, 16, 32};
                for (int i = 0; i < 4; ++i) {
                    NOVA_MCHECK(context, sv.TryEmplaceBack(i + 1));
                }
                for (size_t c : caps) {
                    NOVA_MCHECK(context, sv.Reserve(c));
                    while (sv.Size() < c) {
                        NOVA_MCHECK(context, sv.TryEmplaceBack(static_cast<int>(sv.Size() + 1)));
                    }
                }
            }
            NOVA_MCHECK(context, probe.IsClean() && TrackedElement::live == 0);
            totalAllocs = probe.Attempts();
        }
        NOVA_MCHECK(context, totalAllocs == 3u);
        for (uint64_t failAt = 1u; failAt <= totalAllocs; ++failAt) {
            FailingAllocator sweep(accounting, arrDomain);
            sweep.FailOnAttempt(failAt);
            bool hitOom = false;
            {
                SmallVector<TrackedElement, 4> sv(sweep.Context());
                for (int i = 0; i < 4; ++i) {
                    NOVA_MCHECK(context, sv.TryEmplaceBack(i + 1));
                }
                const size_t caps[3] = {8, 16, 32};
                for (size_t c : caps) {
                    const TrackedElement* prevData = sv.Data();
                    const size_t prevSize = sv.Size();
                    const size_t prevCap = sv.Capacity();
                    const uint64_t prevGen = sv.StorageGeneration();
                    const bool prevInline = sv.IsInline();
                    if (!sv.Reserve(c)) {
                        hitOom = true;
                        NOVA_MCHECK(context, sv.Data() == prevData && sv.Size() == prevSize &&
                                                 sv.Capacity() == prevCap && sv.StorageGeneration() == prevGen &&
                                                 sv.IsInline() == prevInline);
                        for (size_t i = 0; i < prevSize; ++i) {
                            NOVA_MCHECK(context, sv[i].value == static_cast<int>(i + 1));
                        }
                        sweep.AllowAll();
                        NOVA_MCHECK(context, sv.Reserve(c));
                        NOVA_MCHECK(context, sv.Capacity() == c && sv.StorageGeneration() == prevGen + 1);
                    }
                    while (sv.Size() < c) {
                        NOVA_MCHECK(context, sv.TryEmplaceBack(static_cast<int>(sv.Size() + 1)));
                    }
                }
            }
            NOVA_MCHECK(context, hitOom && sweep.IsClean() && TrackedElement::live == 0);
        }
    }

    // 5. Round 9 Array & SmallVector alignment rejection (over-aligned 64B type, initial + growth, 0 leaks)
    {
        struct alignas(64) OverAligned64 {
            uint64_t value = 0;
            uint64_t pad[7]{};
            explicit OverAligned64(uint64_t v = 0) noexcept : value(v) {}
        };
        class MisalignedTestAllocator final : public IAllocator {
        public:
            MisalignedTestAllocator() noexcept = default;
            ~MisalignedTestAllocator() override = default;

            [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_heap.InstanceId(); }
            [[nodiscard]] void* Allocate(size_t bytes, size_t alignment) noexcept override {
                ++m_attempts;
                if (m_misalign && alignment >= 16u && m_slotCount < kMaxTracked) {
                    const size_t shift = alignment / 2u;
                    void* raw = m_heap.Allocate(bytes + alignment, alignment);
                    if (!raw) {
                        return nullptr;
                    }
                    void* skewed = static_cast<unsigned char*>(raw) + shift;
                    m_tracked[m_slotCount++] = TrackedBlock{skewed, raw, bytes + alignment, alignment};
                    return skewed;
                }
                return m_heap.Allocate(bytes, alignment);
            }
            [[nodiscard]] bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
                for (size_t i = 0u; i < m_slotCount; ++i) {
                    if (m_tracked[i].skewed == ptr) {
                        const TrackedBlock blk = m_tracked[i];
                        m_tracked[i] = m_tracked[--m_slotCount];
                        ++m_misalignedFreed;
                        return m_heap.Deallocate(blk.raw, blk.rawBytes, blk.alignment);
                    }
                }
                return m_heap.Deallocate(ptr, bytes, alignment);
            }
            void SetMisalign(bool enable) noexcept { m_misalign = enable; }
            [[nodiscard]] uint64_t MisalignedFreed() const noexcept { return m_misalignedFreed; }
            [[nodiscard]] bool IsClean() const noexcept {
                return m_slotCount == 0u && m_heap.ActiveCount() == 0u && m_heap.ActiveBytes() == 0u &&
                       m_heap.InvalidDeallocationCount() == 0u;
            }
            [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

        private:
            struct TrackedBlock {
                void* skewed = nullptr;
                void* raw = nullptr;
                size_t rawBytes = 0;
                size_t alignment = 0;
            };
            enum : size_t { kMaxTracked = 8u };
            HeapAllocator m_heap;
            TrackedBlock m_tracked[kMaxTracked]{};
            size_t m_slotCount = 0u;
            uint64_t m_attempts = 0u;
            uint64_t m_misalignedFreed = 0u;
            bool m_misalign = false;
        };

        MisalignedTestAllocator misAlloc;
        {
            Array<OverAligned64> arr(misAlloc.Context());
            misAlloc.SetMisalign(true);
            NOVA_MCHECK(context, !arr.Reserve(4u));
            NOVA_MCHECK(context, arr.Data() == nullptr && arr.Capacity() == 0u && arr.StorageGeneration() == 0u);
            NOVA_MCHECK(context, misAlloc.MisalignedFreed() == 1u && misAlloc.IsClean());

            misAlloc.SetMisalign(false);
            NOVA_MCHECK(context, arr.Reserve(4u));
            for (uint64_t i = 1u; i <= 4u; ++i) {
                NOVA_MCHECK(context, arr.TryEmplaceBack(i * 11u));
            }
            const OverAligned64* goodPtr = arr.Data();
            const uint64_t goodGen = arr.StorageGeneration();

            misAlloc.SetMisalign(true);
            NOVA_MCHECK(context, !arr.Reserve(8u));
            NOVA_MCHECK(context, arr.Data() == goodPtr && arr.Capacity() == 4u && arr.Size() == 4u &&
                                     arr.StorageGeneration() == goodGen && misAlloc.MisalignedFreed() == 2u);
            for (uint64_t i = 0u; i < 4u; ++i) {
                NOVA_MCHECK(context, arr[i].value == (i + 1u) * 11u);
            }

            misAlloc.SetMisalign(false);
            NOVA_MCHECK(context, arr.Reserve(8u) && arr.Capacity() == 8u && arr.StorageGeneration() == goodGen + 1u);

            // SmallVector inline -> heap misaligned rejection preserves inline items
            SmallVector<OverAligned64, 2> sv(misAlloc.Context());
            NOVA_MCHECK(context, sv.TryEmplaceBack(101u) && sv.TryEmplaceBack(202u) && sv.IsInline());
            misAlloc.SetMisalign(true);
            NOVA_MCHECK(context, !sv.Reserve(6u) && sv.IsInline() && sv.Size() == 2u && sv[0].value == 101u &&
                                     sv[1].value == 202u && misAlloc.MisalignedFreed() == 3u);
            misAlloc.SetMisalign(false);
            NOVA_MCHECK(context, sv.Reserve(6u) && !sv.IsInline() && sv.Capacity() == 6u && sv[0].value == 101u &&
                                     sv[1].value == 202u);
        }
        NOVA_MCHECK(context, misAlloc.IsClean());
    }

    // 6. Round 9 Array::Clear / Array::Reset / Array::TrySwapRemove re-entrancy guards (0 double-destroy)
    {
        enum class ReenterMode : uint8_t { None, Clear, Reset, ObserveSwapSize };
        struct ReentrantItem {
            Array<ReentrantItem>* owner = nullptr;
            uint32_t* destroyCounter = nullptr;
            size_t* observedSize = nullptr;
            bool* observedResetEmpty = nullptr;
            ReenterMode mode = ReenterMode::None;
            int id = 0;

            ReentrantItem() noexcept = default;
            ReentrantItem(Array<ReentrantItem>* o, uint32_t* cnt, size_t* obsSz, bool* obsEmpty, ReenterMode m,
                          int i) noexcept
                : owner(o), destroyCounter(cnt), observedSize(obsSz), observedResetEmpty(obsEmpty), mode(m), id(i) {}
            ReentrantItem(const ReentrantItem&) = default;
            ReentrantItem& operator=(const ReentrantItem&) = default;
            ~ReentrantItem() {
                if (destroyCounter) {
                    ++(*destroyCounter);
                }
                if (!owner) {
                    return;
                }
                if (mode == ReenterMode::Clear) {
                    if (observedSize) {
                        *observedSize = owner->Size();
                    }
                    owner->Clear();
                } else if (mode == ReenterMode::Reset) {
                    if (observedResetEmpty) {
                        *observedResetEmpty = (owner->Data() == nullptr && owner->Size() == 0u &&
                                               owner->Capacity() == 0u && owner->StorageGeneration() == 0u);
                    }
                    owner->Reset();
                } else if (mode == ReenterMode::ObserveSwapSize) {
                    if (observedSize) {
                        *observedSize = owner->Size();
                    }
                }
            }
        };

        // 6a. Re-entrant Clear()
        {
            uint32_t destroys = 0u;
            size_t obsSize = 99u;
            {
                Array<ReentrantItem> arr(alloc.Context());
                NOVA_MCHECK(context, arr.Reserve(3u));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, nullptr, ReenterMode::None, 1));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, nullptr, ReenterMode::None, 2));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, &obsSize, nullptr, ReenterMode::Clear, 3));
                arr.Clear();
                NOVA_MCHECK(context, arr.IsEmpty() && destroys == 3u && obsSize == 2u);
            }
            NOVA_MCHECK(context, destroys == 3u && alloc.IsClean());
        }
        // 6b. Re-entrant Reset()
        {
            uint32_t destroys = 0u;
            bool obsEmpty = false;
            {
                Array<ReentrantItem> arr(alloc.Context());
                NOVA_MCHECK(context, arr.Reserve(3u));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, nullptr, ReenterMode::None, 1));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, nullptr, ReenterMode::None, 2));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, &obsEmpty, ReenterMode::Reset, 3));
                arr.Reset();
                NOVA_MCHECK(context, arr.Data() == nullptr && arr.Capacity() == 0u && destroys == 3u && obsEmpty);
            }
            NOVA_MCHECK(context, destroys == 3u && alloc.IsClean());
        }
        // 6c. TrySwapRemove decrements m_size BEFORE destroying moved-from tail element
        {
            uint32_t destroys = 0u;
            size_t obsSize = 99u;
            {
                Array<ReentrantItem> arr(alloc.Context());
                NOVA_MCHECK(context, arr.Reserve(3u));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, nullptr, ReenterMode::None, 1));
                NOVA_MCHECK(context, arr.TryEmplaceBack(&arr, &destroys, nullptr, nullptr, ReenterMode::None, 2));
                NOVA_MCHECK(context,
                            arr.TryEmplaceBack(&arr, &destroys, &obsSize, nullptr, ReenterMode::ObserveSwapSize, 3));
                SwapRemoveResult sr{};
                NOVA_MCHECK(context, arr.TrySwapRemove(0u, sr) && sr.moved && sr.movedFrom == 2u && sr.movedTo == 0u);
                NOVA_MCHECK(context, arr.Size() == 2u && destroys == 1u && obsSize == 2u);
                arr.Clear();
            }
            NOVA_MCHECK(context, destroys == 3u && alloc.IsClean());
        }
    }

    // 7. Round 9 immovable trivially-copyable guard on Array & SmallVector (0 allocation attempts when populated)
    {
        struct ImmovableTrivial {
            int value = 0;
            ImmovableTrivial() = default;
            explicit ImmovableTrivial(int v) noexcept : value(v) {}
            ImmovableTrivial(const ImmovableTrivial&) = delete;
            ImmovableTrivial(ImmovableTrivial&&) = delete;
            ImmovableTrivial& operator=(const ImmovableTrivial&) = default;
            ImmovableTrivial& operator=(ImmovableTrivial&&) = delete;
            ~ImmovableTrivial() = default;
        };
        static_assert(std::is_trivially_copyable_v<ImmovableTrivial>);
        static_assert(!std::is_move_constructible_v<ImmovableTrivial> &&
                      !std::is_copy_constructible_v<ImmovableTrivial>);

        {
            Array<ImmovableTrivial> arr(alloc.Context());
            NOVA_MCHECK(context, arr.Reserve(2u) && arr.TryEmplaceBack(11) && arr.TryEmplaceBack(22));
            const ImmovableTrivial* origPtr = arr.Data();
            const uint64_t attemptsBefore = alloc.Attempts();
            NOVA_MCHECK(context, !arr.Reserve(4u));
            NOVA_MCHECK(context, alloc.Attempts() == attemptsBefore && arr.Data() == origPtr && arr.Capacity() == 2u &&
                                     arr.Size() == 2u && arr.StorageGeneration() == 1u && arr[0].value == 11 &&
                                     arr[1].value == 22);
            arr.Clear();
            NOVA_MCHECK(context, arr.Reserve(4u) && arr.Capacity() == 4u && arr.StorageGeneration() == 2u);
        }
        {
            SmallVector<ImmovableTrivial, 2> sv(alloc.Context());
            NOVA_MCHECK(context, sv.TryEmplaceBack(33) && sv.TryEmplaceBack(44) && sv.IsInline());
            const uint64_t attemptsBefore = alloc.Attempts();
            NOVA_MCHECK(context, !sv.Reserve(6u) && alloc.Attempts() == attemptsBefore && sv.IsInline() &&
                                     sv.Size() == 2u && sv[0].value == 33 && sv[1].value == 44);
            sv.Clear();
            NOVA_MCHECK(context, sv.Reserve(6u) && !sv.IsInline() && sv.Capacity() == 6u);
        }
        NOVA_MCHECK(context, alloc.IsClean());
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

    // 3. Queue<TrackedElement, 6> wrap-around batch k-th failure rollback, re-entrant Clear, and Queue<String, 4> OOM sweep
    {
        Queue<TrackedElement, 6> q;
        NOVA_MCHECK(context, q.Capacity() == 6u && q.PhysicalSlots() == 8u && q.IsEmpty());

        // Advance head to index 3 so a 5-element batch wraps around physical slots 4,5,6,7,0.
        for (int i = 1; i <= 4; ++i) {
            NOVA_MCHECK(context, q.TryWrite(TrackedElement(i * 10)));
        }
        for (int i = 1; i <= 3; ++i) {
            TrackedElement popped;
            NOVA_MCHECK(context, q.TryRead(popped) && popped.value == i * 10);
        }
        NOVA_MCHECK(context, q.Size() == 1u && TrackedElement::live == 1);

        const TrackedElement batch[5] = {TrackedElement(100), TrackedElement(200), TrackedElement(300),
                                         TrackedElement(400), TrackedElement(500)};
        // k-th CopyConstruct failure across wrap-around boundary (k = 1..5): strict reverse rollback!
        for (int k = 1; k <= 5; ++k) {
            TrackedElement::ResetFaultLog();
            TrackedElement::failAtCall = k;
            NOVA_MCHECK(context, !q.TryWrite(batch, 5u));
            NOVA_MCHECK(context, q.Size() == 1u && TrackedElement::live == 6); // 1 in queue + 5 in batch
            NOVA_MCHECK(context, TrackedElement::destroyLogCount == k - 1);
            for (int d = 0; d < k - 1; ++d) {
                NOVA_MCHECK(context, TrackedElement::destroyLog[d] == (k - 1 - d) * 100);
            }
        }
        // Reject oversized batch cleanly without touching relocator
        TrackedElement::ResetFaultLog();
        NOVA_MCHECK(context, !q.TryWrite(batch, 6u) && q.Size() == 1u);

        // Retry valid 5-element batch across wrap-around -> fills queue to capacity 6
        NOVA_MCHECK(context, q.TryWrite(Span<const TrackedElement>(batch, 5u)));
        NOVA_MCHECK(context, q.Size() == 6u && q.IsFull());
        // Full queue rejects move-write cleanly
        TrackedElement extra(999);
        NOVA_MCHECK(context, !q.TryWrite(std::move(extra)) && extra.value == 999);

        // Drain all 6 elements in exact FIFO order across wrap-around
        const int expectedFifo[6] = {40, 100, 200, 300, 400, 500};
        for (int i = 0; i < 6; ++i) {
            TrackedElement out;
            NOVA_MCHECK(context, q.TryRead(out) && out.value == expectedFifo[i]);
        }
        NOVA_MCHECK(context, q.IsEmpty());
        TrackedElement untouched(777);
        NOVA_MCHECK(context, !q.TryRead(untouched) && untouched.value == 777);

        // Single-element move-write failure leaves queue empty
        TrackedElement::ResetFaultLog();
        TrackedElement::failAtCall = 1;
        TrackedElement moveFail(888);
        NOVA_MCHECK(context, !q.TryWrite(std::move(moveFail)) && q.IsEmpty());
        TrackedElement::ResetFaultLog();
    }
    NOVA_MCHECK(context, TrackedElement::live == 0);

    // Queue re-entrant Clear() guard (no double-destroy)
    {
        struct ReentrantQItem {
            Queue<ReentrantQItem, 4>* owner = nullptr;
            uint32_t* destroys = nullptr;
            bool reenter = false;
            bool* sawEmpty = nullptr;
            ~ReentrantQItem() {
                if (destroys) {
                    ++(*destroys);
                }
                if (reenter && owner) {
                    if (sawEmpty) {
                        *sawEmpty = owner->IsEmpty();
                    }
                    owner->Clear();
                }
            }
        };
        uint32_t destroys = 0u;
        bool sawEmpty = false;
        {
            Queue<ReentrantQItem, 4> rq;
            {
                ReentrantQItem a{&rq, &destroys, true, &sawEmpty};
                ReentrantQItem b{&rq, &destroys, false, nullptr};
                NOVA_MCHECK(context, rq.TryWrite(a) && rq.TryWrite(b));
                a.destroys = nullptr;
                a.reenter = false;
                b.destroys = nullptr;
            }
            rq.Clear();
            NOVA_MCHECK(context, rq.IsEmpty() && destroys == 2u && sawEmpty);
        }
        NOVA_MCHECK(context, destroys == 2u);
    }

    // Queue<String, 4> N-th OOM sweep + wrap-around move-enqueue/drain (0 leaks)
    {
        const MemoryDomainId strDomain = accounting.CreateDomain("containers.string_queue", root);
        const char* words[6] = {"alpha_item_0", "beta_item_1", "gamma_item_2", "delta_item_3",
                                "epsilon_item_4", "zeta_item_5"};
        for (uint64_t failAt = 1u; failAt <= 6u; ++failAt) {
            FailingAllocator qAlloc(accounting, strDomain);
            qAlloc.FailOnAttempt(failAt);
            bool hitOom = false;
            {
                Queue<String, 4> sq;
                for (uint32_t i = 0u; i < 6u; ++i) {
                    if (sq.IsFull()) {
                        String popped;
                        NOVA_MCHECK(context, sq.TryRead(popped));
                        NOVA_MCHECK(context, popped.View() == words[i - 4u]);
                    }
                    String s(qAlloc.Context());
                    if (!s.TryAssign(words[i])) {
                        hitOom = true;
                        qAlloc.AllowAll();
                        NOVA_MCHECK(context, s.TryAssign(words[i]));
                    }
                    NOVA_MCHECK(context, sq.TryWrite(std::move(s)));
                }
                for (uint32_t i = 2u; i < 6u; ++i) {
                    String popped;
                    NOVA_MCHECK(context, sq.TryRead(popped) && popped.View() == words[i]);
                }
                NOVA_MCHECK(context, sq.IsEmpty());
            }
            NOVA_MCHECK(context, hitOom && qAlloc.IsClean());
        }

        // 4. String exhaustive N-th OOM sweep + self-aliasing under OOM + embedded-NUL rejection + move-assign cleanup
        uint64_t totalStrAllocs = 0u;
        {
            FailingAllocator probe(accounting, strDomain);
            {
                String s(probe.Context());
                NOVA_MCHECK(context, s.Reserve(8u));
                NOVA_MCHECK(context, s.TryAssign("hello"));
                NOVA_MCHECK(context, s.TryAppend("_world_12345")); // grows past 8
                NOVA_MCHECK(context, s.TryAppend(s.View()));       // self-alias growth
                NOVA_MCHECK(context, s.Reserve(128u));             // explicit growth
                String copy(probe.Context());
                NOVA_MCHECK(context, copy.TryCopyFrom(s));
                NOVA_MCHECK(context, copy == s);
            }
            NOVA_MCHECK(context, probe.IsClean());
            totalStrAllocs = probe.Attempts();
        }
        NOVA_MCHECK(context, totalStrAllocs >= 5u);

        for (uint64_t failAt = 1u; failAt <= totalStrAllocs; ++failAt) {
            FailingAllocator sweep(accounting, strDomain);
            sweep.FailOnAttempt(failAt);
            bool hitOom = false;
            {
                String s(sweep.Context());
                if (!s.Reserve(8u)) {
                    hitOom = true;
                    NOVA_MCHECK(context, s.IsEmpty() && s.Capacity() == 0u && s.StorageGeneration() == 0u);
                    sweep.AllowAll();
                    NOVA_MCHECK(context, s.Reserve(8u));
                }
                NOVA_MCHECK(context, s.TryAssign("hello"));
                const uint64_t genBeforeAppend = s.StorageGeneration();
                if (!s.TryAppend("_world_12345")) {
                    hitOom = true;
                    NOVA_MCHECK(context, s.View() == "hello" && s.StorageGeneration() == genBeforeAppend &&
                                             s.TryCStr() != nullptr && strcmp(s.TryCStr(), "hello") == 0);
                    sweep.AllowAll();
                    NOVA_MCHECK(context, s.TryAppend("_world_12345"));
                }
                const size_t lenBeforeSelf = s.Size();
                const uint64_t genBeforeSelf = s.StorageGeneration();
                if (!s.TryAppend(s.View())) {
                    hitOom = true;
                    NOVA_MCHECK(context, s.Size() == lenBeforeSelf && s.View() == "hello_world_12345" &&
                                             s.StorageGeneration() == genBeforeSelf);
                    sweep.AllowAll();
                    NOVA_MCHECK(context, s.TryAppend(s.View()));
                }
                NOVA_MCHECK(context, s.View() == "hello_world_12345hello_world_12345");
                const uint64_t genBeforeRes = s.StorageGeneration();
                if (!s.Reserve(128u)) {
                    hitOom = true;
                    NOVA_MCHECK(context, s.View() == "hello_world_12345hello_world_12345" &&
                                             s.StorageGeneration() == genBeforeRes);
                    sweep.AllowAll();
                    NOVA_MCHECK(context, s.Reserve(128u));
                }
                String copy(sweep.Context());
                if (!copy.TryCopyFrom(s)) {
                    hitOom = true;
                    NOVA_MCHECK(context, copy.IsEmpty() && copy.Capacity() == 0u);
                    sweep.AllowAll();
                    NOVA_MCHECK(context, copy.TryCopyFrom(s));
                }
                NOVA_MCHECK(context, copy == s);
            }
            NOVA_MCHECK(context, hitOom && sweep.IsClean());
        }

        // Embedded-NUL C-string guards, self-aliased substring assign, and move-assignment cleanup
        {
            FailingAllocator sAlloc(accounting, strDomain);
            {
                String s(sAlloc.Context());
                NOVA_MCHECK(context, s.TryAssignCString("clean_text"));
                const char rawWithNul[5] = {'a', 'b', '\0', 'c', 'd'};
                const StringView nulView(rawWithNul, 5u);
                const uint64_t attemptsBefore = sAlloc.Attempts();
                NOVA_MCHECK(context, !s.TryAssignCString(nulView));
                NOVA_MCHECK(context, !s.TryAppendCString(nulView));
                NOVA_MCHECK(context, sAlloc.Attempts() == attemptsBefore && s.View() == "clean_text");

                // Raw TryAssign accepts embedded NUL, and TryCStr() returns nullptr
                NOVA_MCHECK(context, s.TryAssign(nulView) && s.ContainsEmbeddedNul() && s.TryCStr() == nullptr);
                // Self-aliased substring assign clears NUL
                NOVA_MCHECK(context, s.TryAssign(s.View().Substr(3u, 2u)) && s.View() == "cd" &&
                                         !s.ContainsEmbeddedNul() && strcmp(s.TryCStr(), "cd") == 0);

                String target(sAlloc.Context());
                NOVA_MCHECK(context, target.TryAssign("previous_allocation_must_free"));
                NOVA_MCHECK(context, sAlloc.ActiveBlocks() == 2u);
                target = std::move(s);
                NOVA_MCHECK(context, sAlloc.ActiveBlocks() == 1u && target.View() == "cd" && s.IsEmpty() &&
                                         s.Capacity() == 0u);
            }
            NOVA_MCHECK(context, sAlloc.IsClean());
        }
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

    // 3. Exhaustive N-th OOM sweep on move-only key FlatHashMap<MoveOnlyKey, TrackedElement>:
    //    covers BOTH allocations inside RehashTo (newSlots #1 AND originIndices #2) with 0 leaks!
    {
        using MoveMap = FlatHashMap<MoveOnlyKey, TrackedElement>;
        uint64_t totalMoveAllocs = 0u;
        {
            FailingAllocator probe(accounting, hashDomain);
            {
                MoveMap mm(probe.Context());
                for (uint64_t id = 0u; id < 20u; ++id) {
                    NOVA_MCHECK(context, mm.TryInsert(MoveOnlyKey(id, id % 2u),
                                                      TrackedElement(static_cast<int>(id * 13u + 5u))) ==
                                                 MoveMap::MapStatus::Ok);
                }
                NOVA_MCHECK(context, mm.Size() == 20u && mm.Capacity() == 32u);
            }
            NOVA_MCHECK(context, probe.IsClean() && TrackedElement::live == 0);
            totalMoveAllocs = probe.Attempts();
        }
        // cap 0->8 (1 alloc, empty), 8->16 (2 allocs: slots + originIndices), 16->32 (2 allocs) = 5 allocs!
        NOVA_MCHECK(context, totalMoveAllocs >= 5u);

        for (uint64_t failAt = 1u; failAt <= totalMoveAllocs; ++failAt) {
            FailingAllocator sweep(accounting, hashDomain);
            sweep.FailOnAttempt(failAt);
            bool hitOom = false;
            {
                MoveMap mm(sweep.Context());
                for (uint64_t id = 0u; id < 20u; ++id) {
                    const size_t prevSize = mm.Size();
                    const size_t prevCap = mm.Capacity();
                    const uint64_t prevGen = mm.RehashGeneration();
                    const uint64_t prevBlocks = sweep.ActiveBlocks();
                    const MoveMap::MapStatus st =
                            mm.TryInsert(MoveOnlyKey(id, id % 2u), TrackedElement(static_cast<int>(id * 13u + 5u)));
                    if (st == MoveMap::MapStatus::OutOfMemory) {
                        hitOom = true;
                        NOVA_MCHECK(context, mm.Size() == prevSize && mm.Capacity() == prevCap &&
                                                 mm.RehashGeneration() == prevGen &&
                                                 sweep.ActiveBlocks() == prevBlocks);
                        // All previously inserted move-only keys remain queryable and uncorrupted!
                        for (uint64_t k = 0u; k < id; ++k) {
                            const TrackedElement* v = mm.Find(MoveOnlyKey(k, k % 2u));
                            NOVA_MCHECK(context, v != nullptr && v->value == static_cast<int>(k * 13u + 5u));
                        }
                        sweep.AllowAll();
                        NOVA_MCHECK(context, mm.TryInsert(MoveOnlyKey(id, id % 2u),
                                                          TrackedElement(static_cast<int>(id * 13u + 5u))) ==
                                                     MoveMap::MapStatus::Ok);
                    } else {
                        NOVA_MCHECK(context, st == MoveMap::MapStatus::Ok);
                    }
                }
                NOVA_MCHECK(context, mm.Size() == 20u);
                for (uint64_t k = 0u; k < 20u; ++k) {
                    const TrackedElement* v = mm.Find(MoveOnlyKey(k, k % 2u));
                    NOVA_MCHECK(context, v != nullptr && v->value == static_cast<int>(k * 13u + 5u));
                }
            }
            NOVA_MCHECK(context, hitOom && sweep.IsClean() && TrackedElement::live == 0);
        }
    }

    // 4. FlatHashMap k-th relocation failure rollback during Reserve + self-referencing insert across rehash & OOM
    {
        using Map = FlatHashMap<ChainKey, TrackedElement>;
        Map map(alloc.Context());
        for (uint64_t id = 0u; id < 6u; ++id) {
            NOVA_MCHECK(context, map.TryInsert(ChainKey{id, id % 2u},
                                               TrackedElement(static_cast<int>((id + 1u) * 100u))) ==
                                         Map::MapStatus::Ok);
        }
        NOVA_MCHECK(context, map.Size() == 6u && map.Capacity() == 8u);
        const uint64_t genBefore = map.RehashGeneration();
        const uint64_t blocksBefore = alloc.ActiveBlocks();

        for (int k = 1; k <= 6; ++k) {
            TrackedElement::ResetFaultLog();
            TrackedElement::failAtCall = k;
            NOVA_MCHECK(context, !map.Reserve(16u));
            NOVA_MCHECK(context, map.Size() == 6u && map.Capacity() == 8u && map.RehashGeneration() == genBefore);
            NOVA_MCHECK(context, alloc.ActiveBlocks() == blocksBefore && TrackedElement::live == 6);
            for (uint64_t id = 0u; id < 6u; ++id) {
                const TrackedElement* v = map.Find(ChainKey{id, id % 2u});
                NOVA_MCHECK(context, v != nullptr && v->value == static_cast<int>((id + 1u) * 100u));
            }
        }
        TrackedElement::ResetFaultLog();

        // Self-referencing TryInsert(newKey, *map.Find(existingKey)) triggering rehash:
        // first under OOM (old table untouched), then retry succeeds without UAF!
        const TrackedElement* existingRef = map.Find(ChainKey{2u, 0u});
        NOVA_MCHECK(context, existingRef != nullptr && existingRef->value == 300);
        alloc.FailNext();
        NOVA_MCHECK(context, map.TryInsert(ChainKey{99u, 0u}, *existingRef) == Map::MapStatus::OutOfMemory);
        NOVA_MCHECK(context, map.Size() == 6u && map.Capacity() == 8u && map.Find(ChainKey{99u, 0u}) == nullptr);
        NOVA_MCHECK(context, map.Find(ChainKey{2u, 0u}) == existingRef && existingRef->value == 300);

        alloc.AllowAll();
        NOVA_MCHECK(context, map.TryInsert(ChainKey{99u, 0u}, *existingRef) == Map::MapStatus::Ok);
        NOVA_MCHECK(context, map.Size() == 7u && map.Capacity() == 16u);
        NOVA_MCHECK(context, map.Find(ChainKey{99u, 0u}) != nullptr && map.Find(ChainKey{99u, 0u})->value == 300);
        NOVA_MCHECK(context, map.Find(ChainKey{2u, 0u}) != nullptr && map.Find(ChainKey{2u, 0u})->value == 300);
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
