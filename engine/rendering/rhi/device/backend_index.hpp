#pragma once

#include <utility>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"

namespace nova::rhi {

// O(1) backend object index strictly isolated from BeginDestroy deferred
// deletion:
//   - Live objects are indexed directly by handle.Index() with strict device
//     epoch + slot generation + raw-handle validation.
//   - When BeginDestroy retires an in-flight resource, DetachToRetired() moves
//     its native object into a separate open-addressed hash table keyed by the
//     monotonic backendId (using backward-shift deletion so tombstones never
//     accumulate and steady-state retire/destroy perform zero heap allocations).
//   - Reusing the logical slot for a new object at (gen + 1) cannot overwrite
//     or alias the retired object, and deferred GPU reclamation via Take()
//     destroys ONLY the exact retired backendId once.
template <typename Tag, typename BackendObject>
class BackendObjectTable {
public:
    using HandleType = Handle<Tag>;
    static constexpr size_t kDefaultMaxSlotCapacity = 4096u;
    static constexpr size_t kDefaultRetiredCapacity = 256u;

    struct LiveSlot {
        bool occupied = false;
        u32 generation = 0;
        u64 handleRaw = 0;
        u64 backendId = 0;
        BackendObject object{};
    };

    struct RetiredBucket {
        bool occupied = false;
        u64 handleRaw = 0;
        u64 backendId = 0;
        BackendObject object{};
    };

    BackendObjectTable() noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialSlotCapacity, u32 epoch,
                                          size_t maxSlotCapacity = 0,
                                          size_t retiredCapacity = kDefaultRetiredCapacity) noexcept {
        constexpr size_t kHardLimit = static_cast<size_t>(kHandleIndexMask) + 1u;
        if (!allocator.IsValid() || initialSlotCapacity == 0 || epoch == 0 || epoch > kHandleEpochMask ||
            initialSlotCapacity > kHardLimit || retiredCapacity == 0) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BackendIndex"),
                                               StringView("invalid backend index init parameters"), 1});
        }
        size_t effectiveMax = maxSlotCapacity;
        if (effectiveMax == 0) {
            effectiveMax = initialSlotCapacity > kDefaultMaxSlotCapacity ? initialSlotCapacity : kDefaultMaxSlotCapacity;
        }
        if (effectiveMax < initialSlotCapacity || effectiveMax > kHardLimit) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BackendIndex"),
                                               StringView("invalid backend index slot budget"), 2});
        }
        // Power-of-two bucket count >= 2 * retiredCapacity guarantees <= 50%
        // load factor and zero allocations during DetachToRetired / TakeRetired.
        if (retiredCapacity > (static_cast<size_t>(1u) << 23u)) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BackendIndex"),
                                               StringView("retired bucket budget overflow"), 3});
        }
        size_t bucketCount = 16u;
        while (bucketCount < retiredCapacity * 2u) {
            bucketCount *= 2u;
        }

        Array<LiveSlot> live(allocator);
        if (!live.Reserve(initialSlotCapacity)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BackendIndex"),
                                               StringView("live slot table allocation failed"), 4});
        }
        Array<RetiredBucket> retired(allocator);
        if (!retired.Reserve(bucketCount)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BackendIndex"),
                                               StringView("retired bucket table allocation failed"), 5});
        }
        for (size_t i = 0; i < bucketCount; ++i) {
            if (!retired.TryPushBack(RetiredBucket{})) {
                return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BackendIndex"),
                                                   StringView("retired bucket init failed"), 6});
            }
        }

        m_live = std::move(live);
        m_retiredBuckets = std::move(retired);
        m_epoch = epoch;
        m_maxSlotCapacity = effectiveMax;
        m_retiredMaxCapacity = retiredCapacity;
        m_liveCount = 0;
        m_retiredCount = 0;
        return Result<void>::Success();
    }

    void Clear() noexcept {
        for (size_t i = 0; i < m_live.Size(); ++i) {
            LiveSlot* slot = m_live.TryGet(i);
            slot->occupied = false;
            slot->generation = 0;
            slot->handleRaw = 0;
            slot->backendId = 0;
            slot->object = BackendObject{};
        }
        for (size_t i = 0; i < m_retiredBuckets.Size(); ++i) {
            RetiredBucket* bucket = m_retiredBuckets.TryGet(i);
            bucket->occupied = false;
            bucket->handleRaw = 0;
            bucket->backendId = 0;
            bucket->object = BackendObject{};
        }
        m_liveCount = 0;
        m_retiredCount = 0;
    }

    void ResetForNewEpoch(u32 newEpoch) noexcept {
        Clear();
        m_epoch = (newEpoch != 0u && newEpoch <= kHandleEpochMask) ? newEpoch : 0u;
    }

    [[nodiscard]] Result<void> Insert(HandleType handle, u64 backendId, BackendObject&& object) noexcept {
        if (m_epoch == 0) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("RHI.BackendIndex"),
                                               StringView("backend index not initialized"), 1});
        }
        if (!handle.IsValid() || backendId == 0) {
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("RHI.BackendIndex"),
                                               StringView("invalid handle or backendId"), 2});
        }
        if (handle.DeviceEpoch() != m_epoch) {
            return Result<void>::Failure(Error{ErrorCode::CrossContext, StringView("RHI.BackendIndex"),
                                               StringView("handle belongs to a different device epoch"), 3});
        }
        const size_t index = static_cast<size_t>(handle.Index());
        if (index >= m_maxSlotCapacity) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BackendIndex"),
                                               StringView("backend index slot budget exceeded"), 4});
        }
        if (index >= m_live.Size()) {
            const size_t needed = index + 1u;
            if (needed > m_live.Capacity()) {
                size_t nextCap = m_live.Capacity() == 0 ? 1u : m_live.Capacity();
                while (nextCap < needed && nextCap < m_maxSlotCapacity) {
                    nextCap = nextCap <= m_maxSlotCapacity / 2u ? nextCap * 2u : m_maxSlotCapacity;
                }
                if (nextCap < needed) {
                    nextCap = needed;
                }
                if (!m_live.Reserve(nextCap)) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BackendIndex"),
                                                       StringView("backend index growth failed"), 5});
                }
            }
            while (m_live.Size() < needed) {
                if (!m_live.TryPushBack(LiveSlot{})) {
                    return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BackendIndex"),
                                                       StringView("backend index slot push failed"), 6});
                }
            }
        }
        LiveSlot* slot = m_live.TryGet(index);
        if (slot->occupied) {
            return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BackendIndex"),
                                               StringView("live backend slot is still occupied"), 7});
        }
        slot->occupied = true;
        slot->generation = handle.Generation();
        slot->handleRaw = handle.value;
        slot->backendId = backendId;
        slot->object = static_cast<BackendObject&&>(object);
        ++m_liveCount;
        return Result<void>::Success();
    }

    [[nodiscard]] BackendObject* Find(HandleType handle) noexcept {
        LiveSlot* slot = ResolveLive(handle);
        return slot != nullptr ? &slot->object : nullptr;
    }

    [[nodiscard]] const BackendObject* Find(HandleType handle) const noexcept {
        const LiveSlot* slot = ResolveLiveConst(handle);
        return slot != nullptr ? &slot->object : nullptr;
    }

    // Moves a live backend object out of its reusable logical slot into the
    // detached retired table keyed solely by monotonic backendId.
    [[nodiscard]] Result<void> DetachToRetired(HandleType handle, u64 expectedBackendId) noexcept {
        if (m_epoch == 0 || m_retiredBuckets.IsEmpty()) {
            return Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("RHI.BackendIndex"),
                                               StringView("backend index not initialized"), 1});
        }
        LiveSlot* slot = ResolveLive(handle);
        if (slot == nullptr || expectedBackendId == 0 || slot->backendId != expectedBackendId) {
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("RHI.BackendIndex"),
                                               StringView("live backend object mismatch on retire"), 2});
        }
        if (m_retiredCount >= m_retiredMaxCapacity) {
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BackendIndex"),
                                               StringView("retired backend object capacity exceeded"), 3});
        }
        const size_t mask = m_retiredBuckets.Size() - 1u;
        size_t pos = HashBucket(expectedBackendId, mask);
        for (size_t probed = 0; probed < m_retiredBuckets.Size(); ++probed) {
            RetiredBucket* bucket = m_retiredBuckets.TryGet(pos);
            if (!bucket->occupied) {
                bucket->occupied = true;
                bucket->handleRaw = slot->handleRaw;
                bucket->backendId = expectedBackendId;
                bucket->object = std::move(slot->object);
                ++m_retiredCount;

                slot->occupied = false;
                slot->generation = 0;
                slot->handleRaw = 0;
                slot->backendId = 0;
                slot->object = BackendObject{};
                --m_liveCount;
                return Result<void>::Success();
            }
            if (bucket->backendId == expectedBackendId) {
                return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BackendIndex"),
                                                   StringView("duplicate retired backendId"), 4});
            }
            pos = (pos + 1u) & mask;
        }
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BackendIndex"),
                                           StringView("retired hash table saturated"), 5});
    }

    [[nodiscard]] BackendObject* FindRetired(u64 backendId) noexcept {
        const size_t pos = FindRetiredBucketIndex(backendId);
        return pos != kInvalidBucket ? &m_retiredBuckets.TryGet(pos)->object : nullptr;
    }

    [[nodiscard]] const BackendObject* FindRetired(u64 backendId) const noexcept {
        const size_t pos = FindRetiredBucketIndex(backendId);
        return pos != kInvalidBucket ? &m_retiredBuckets.TryGet(pos)->object : nullptr;
    }

    // Extracts and removes a detached retired object strictly by backendId.
    [[nodiscard]] bool TakeRetired(u64 backendId, BackendObject& outObject,
                                   u64* outHandleRaw = nullptr) noexcept {
        const size_t pos = FindRetiredBucketIndex(backendId);
        if (pos == kInvalidBucket) {
            return false;
        }
        RetiredBucket* target = m_retiredBuckets.TryGet(pos);
        outObject = std::move(target->object);
        if (outHandleRaw != nullptr) {
            *outHandleRaw = target->handleRaw;
        }
        // Backward-shift deletion preserves probe invariants with zero tombstones.
        const size_t mask = m_retiredBuckets.Size() - 1u;
        size_t hole = pos;
        size_t cur = (pos + 1u) & mask;
        while (m_retiredBuckets.TryGet(cur)->occupied) {
            const size_t ideal = HashBucket(m_retiredBuckets.TryGet(cur)->backendId, mask);
            const size_t distCur = (cur - ideal) & mask;
            const size_t distHole = (hole - ideal) & mask;
            if (distHole < distCur) {
                *m_retiredBuckets.TryGet(hole) = std::move(*m_retiredBuckets.TryGet(cur));
                hole = cur;
            }
            cur = (cur + 1u) & mask;
        }
        RetiredBucket* clearSlot = m_retiredBuckets.TryGet(hole);
        clearSlot->occupied = false;
        clearSlot->handleRaw = 0;
        clearSlot->backendId = 0;
        clearSlot->object = BackendObject{};
        --m_retiredCount;
        return true;
    }

    // Immediate non-in-flight removal from live slot, requiring exact handle
    // generation and backendId match.
    [[nodiscard]] bool TakeImmediate(HandleType handle, u64 expectedBackendId,
                                     BackendObject& outObject) noexcept {
        LiveSlot* slot = ResolveLive(handle);
        if (slot == nullptr || expectedBackendId == 0 || slot->backendId != expectedBackendId) {
            return false;
        }
        outObject = std::move(slot->object);
        slot->occupied = false;
        slot->generation = 0;
        slot->handleRaw = 0;
        slot->backendId = 0;
        slot->object = BackendObject{};
        --m_liveCount;
        return true;
    }

    // Unified destruction lookup for OnBackendDestroy(kind, handleRaw, backendId):
    // always checks the retired table by backendId first so a reused logical slot
    // holding a newer object is NEVER touched.
    [[nodiscard]] bool Take(HandleType handle, u64 backendId, BackendObject& outObject) noexcept {
        if (TakeRetired(backendId, outObject)) {
            return true;
        }
        return TakeImmediate(handle, backendId, outObject);
    }

    [[nodiscard]] size_t LiveCount() const noexcept { return m_liveCount; }
    [[nodiscard]] size_t RetiredCount() const noexcept { return m_retiredCount; }
    [[nodiscard]] size_t MaxSlotCapacity() const noexcept { return m_maxSlotCapacity; }
    [[nodiscard]] size_t RetiredCapacity() const noexcept { return m_retiredMaxCapacity; }
    [[nodiscard]] u32 Epoch() const noexcept { return m_epoch; }
    [[nodiscard]] Span<LiveSlot> LiveSlots() noexcept { return m_live.AsSpan(); }
    [[nodiscard]] Span<const LiveSlot> LiveSlots() const noexcept { return m_live.AsSpan(); }
    [[nodiscard]] Span<RetiredBucket> RetiredBuckets() noexcept { return m_retiredBuckets.AsSpan(); }
    [[nodiscard]] Span<const RetiredBucket> RetiredBuckets() const noexcept { return m_retiredBuckets.AsSpan(); }

private:
    static constexpr size_t kInvalidBucket = static_cast<size_t>(-1);

    [[nodiscard]] static size_t HashBucket(u64 backendId, size_t mask) noexcept {
        u64 x = backendId;
        x ^= x >> 33u;
        x *= UINT64_C(0xff51afd7ed558ccd);
        x ^= x >> 33u;
        x *= UINT64_C(0xc4ceb9fe1a85ec53);
        x ^= x >> 33u;
        return static_cast<size_t>(x) & mask;
    }

    [[nodiscard]] size_t FindRetiredBucketIndex(u64 backendId) const noexcept {
        if (backendId == 0 || m_retiredBuckets.IsEmpty()) {
            return kInvalidBucket;
        }
        const size_t mask = m_retiredBuckets.Size() - 1u;
        size_t pos = HashBucket(backendId, mask);
        for (size_t probed = 0; probed < m_retiredBuckets.Size(); ++probed) {
            const RetiredBucket* bucket = m_retiredBuckets.TryGet(pos);
            if (!bucket->occupied) {
                return kInvalidBucket;
            }
            if (bucket->backendId == backendId) {
                return pos;
            }
            pos = (pos + 1u) & mask;
        }
        return kInvalidBucket;
    }

    [[nodiscard]] LiveSlot* ResolveLive(HandleType handle) noexcept {
        const LiveSlot* slot = ResolveLiveConst(handle);
        return slot != nullptr ? const_cast<LiveSlot*>(slot) : nullptr;
    }

    [[nodiscard]] const LiveSlot* ResolveLiveConst(HandleType handle) const noexcept {
        if (m_epoch == 0 || !handle.IsValid() || handle.DeviceEpoch() != m_epoch) {
            return nullptr;
        }
        const size_t index = static_cast<size_t>(handle.Index());
        if (index >= m_live.Size()) {
            return nullptr;
        }
        const LiveSlot* slot = m_live.TryGet(index);
        if (!slot->occupied || slot->generation != handle.Generation() || slot->handleRaw != handle.value) {
            return nullptr;
        }
        return slot;
    }

    Array<LiveSlot> m_live;
    Array<RetiredBucket> m_retiredBuckets;
    u32 m_epoch = 0;
    size_t m_maxSlotCapacity = 0;
    size_t m_retiredMaxCapacity = 0;
    size_t m_liveCount = 0;
    size_t m_retiredCount = 0;
};

} // namespace nova::rhi
