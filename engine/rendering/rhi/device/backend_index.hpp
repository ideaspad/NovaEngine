#pragma once

#include <stddef.h>
#include <type_traits>
#include <utility>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::rhi {

namespace detail {

struct BackendLiveSlotHeader {
    bool occupied = false;
    u32 generation = 0;
    u64 handleRaw = 0;
    u64 backendId = 0;
};

struct BackendRetiredBucketHeader {
    bool occupied = false;
    u64 handleRaw = 0;
    u64 backendId = 0;
};

struct BackendTableLayout {
    size_t liveStride = 0;
    size_t liveAlign = 1;
    size_t liveObjOffset = 0;
    size_t retiredStride = 0;
    size_t retiredAlign = 1;
    size_t retiredObjOffset = 0;
    size_t objSize = 0;
};

class RawBackendObjectTable {
public:
    RawBackendObjectTable() noexcept = default;
    ~RawBackendObjectTable() noexcept;

    RawBackendObjectTable(const RawBackendObjectTable&) = delete;
    RawBackendObjectTable& operator=(const RawBackendObjectTable&) = delete;

    RawBackendObjectTable(RawBackendObjectTable&& other) noexcept;
    RawBackendObjectTable& operator=(RawBackendObjectTable&& other) noexcept;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialSlotCapacity, u32 epoch,
                                          size_t maxSlotCapacity, size_t defaultMaxSlotCapacity, size_t retiredCapacity,
                                          const BackendTableLayout& layout) noexcept;
    void Clear() noexcept;
    void ResetForNewEpoch(u32 newEpoch) noexcept;
    [[nodiscard]] Result<void> Insert(u64 handleRaw, u64 backendId, const void* objSrc) noexcept;
    [[nodiscard]] void* Find(u64 handleRaw) const noexcept;
    [[nodiscard]] Result<void> DetachToRetired(u64 handleRaw, u64 expectedBackendId) noexcept;
    [[nodiscard]] void* FindRetired(u64 backendId) const noexcept;
    [[nodiscard]] bool TakeRetired(u64 backendId, void* outObj, u64* outHandleRaw) noexcept;
    [[nodiscard]] bool TakeImmediate(u64 handleRaw, u64 expectedBackendId, void* outObj) noexcept;
    [[nodiscard]] bool Take(u64 handleRaw, u64 backendId, void* outObj) noexcept;

    [[nodiscard]] size_t LiveCount() const noexcept { return m_liveCount; }
    [[nodiscard]] size_t RetiredCount() const noexcept { return m_retiredCount; }
    [[nodiscard]] size_t MaxSlotCapacity() const noexcept { return m_maxSlotCapacity; }
    [[nodiscard]] size_t RetiredCapacity() const noexcept { return m_retiredMaxCapacity; }
    [[nodiscard]] u32 Epoch() const noexcept { return m_epoch; }
    [[nodiscard]] void* LiveData() noexcept { return m_liveData; }
    [[nodiscard]] const void* LiveData() const noexcept { return m_liveData; }
    [[nodiscard]] size_t LiveSize() const noexcept { return m_liveSize; }
    [[nodiscard]] void* RetiredData() noexcept { return m_retiredData; }
    [[nodiscard]] const void* RetiredData() const noexcept { return m_retiredData; }
    [[nodiscard]] size_t RetiredBucketCount() const noexcept { return m_retiredBucketCount; }

private:
    void ReleaseStorage() noexcept;
    [[nodiscard]] BackendLiveSlotHeader* ResolveLive(u64 handleRaw) const noexcept;
    [[nodiscard]] size_t FindRetiredBucket(u64 backendId) const noexcept;

    AllocatorContext m_allocator{};
    BackendTableLayout m_layout{};
    void* m_liveData = nullptr;
    size_t m_liveSize = 0;
    size_t m_liveCapacity = 0;
    void* m_retiredData = nullptr;
    size_t m_retiredBucketCount = 0;
    u32 m_epoch = 0;
    size_t m_maxSlotCapacity = 0;
    size_t m_retiredMaxCapacity = 0;
    size_t m_liveCount = 0;
    size_t m_retiredCount = 0;
};

} // namespace detail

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
    static_assert(std::is_trivially_copyable_v<BackendObject>,
                  "BackendObjectTable requires trivially copyable BackendObject");
    static_assert(std::is_standard_layout_v<BackendObject>,
                  "BackendObjectTable requires standard-layout BackendObject");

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

    static_assert(std::is_standard_layout_v<detail::BackendLiveSlotHeader>,
                  "BackendLiveSlotHeader must be standard-layout");
    static_assert(std::is_standard_layout_v<detail::BackendRetiredBucketHeader>,
                  "BackendRetiredBucketHeader must be standard-layout");
    static_assert(std::is_standard_layout_v<LiveSlot>,
                  "LiveSlot must be standard-layout for offsetof and header prefix layout");
    static_assert(std::is_standard_layout_v<RetiredBucket>,
                  "RetiredBucket must be standard-layout for offsetof and header prefix layout");
    static_assert(offsetof(LiveSlot, occupied) == offsetof(detail::BackendLiveSlotHeader, occupied) &&
                  offsetof(LiveSlot, generation) == offsetof(detail::BackendLiveSlotHeader, generation) &&
                  offsetof(LiveSlot, handleRaw) == offsetof(detail::BackendLiveSlotHeader, handleRaw) &&
                  offsetof(LiveSlot, backendId) == offsetof(detail::BackendLiveSlotHeader, backendId) &&
                  offsetof(LiveSlot, object) >= sizeof(detail::BackendLiveSlotHeader),
                  "LiveSlot prefix layout must match BackendLiveSlotHeader");
    static_assert(offsetof(RetiredBucket, occupied) == offsetof(detail::BackendRetiredBucketHeader, occupied) &&
                  offsetof(RetiredBucket, handleRaw) == offsetof(detail::BackendRetiredBucketHeader, handleRaw) &&
                  offsetof(RetiredBucket, backendId) == offsetof(detail::BackendRetiredBucketHeader, backendId) &&
                  offsetof(RetiredBucket, object) >= sizeof(detail::BackendRetiredBucketHeader),
                  "RetiredBucket prefix layout must match BackendRetiredBucketHeader");

    BackendObjectTable() noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialSlotCapacity, u32 epoch,
                                          size_t maxSlotCapacity = 0,
                                          size_t retiredCapacity = kDefaultRetiredCapacity) noexcept {
        static constexpr detail::BackendTableLayout kLayout{
                sizeof(LiveSlot),
                alignof(LiveSlot),
                offsetof(LiveSlot, object),
                sizeof(RetiredBucket),
                alignof(RetiredBucket),
                offsetof(RetiredBucket, object),
                sizeof(BackendObject),
        };
        return m_raw.Initialize(allocator, initialSlotCapacity, epoch, maxSlotCapacity, kDefaultMaxSlotCapacity,
                                retiredCapacity, kLayout);
    }

    void Clear() noexcept { m_raw.Clear(); }
    void ResetForNewEpoch(u32 newEpoch) noexcept { m_raw.ResetForNewEpoch(newEpoch); }

    [[nodiscard]] Result<void> Insert(HandleType handle, u64 backendId, BackendObject&& object) noexcept {
        return m_raw.Insert(handle.value, backendId, &object);
    }

    [[nodiscard]] BackendObject* Find(HandleType handle) noexcept {
        return static_cast<BackendObject*>(m_raw.Find(handle.value));
    }

    [[nodiscard]] const BackendObject* Find(HandleType handle) const noexcept {
        return static_cast<const BackendObject*>(m_raw.Find(handle.value));
    }

    [[nodiscard]] Result<void> DetachToRetired(HandleType handle, u64 expectedBackendId) noexcept {
        return m_raw.DetachToRetired(handle.value, expectedBackendId);
    }

    [[nodiscard]] BackendObject* FindRetired(u64 backendId) noexcept {
        return static_cast<BackendObject*>(m_raw.FindRetired(backendId));
    }

    [[nodiscard]] const BackendObject* FindRetired(u64 backendId) const noexcept {
        return static_cast<const BackendObject*>(m_raw.FindRetired(backendId));
    }

    [[nodiscard]] bool TakeRetired(u64 backendId, BackendObject& outObject,
                                   u64* outHandleRaw = nullptr) noexcept {
        return m_raw.TakeRetired(backendId, &outObject, outHandleRaw);
    }

    [[nodiscard]] bool TakeImmediate(HandleType handle, u64 expectedBackendId,
                                     BackendObject& outObject) noexcept {
        return m_raw.TakeImmediate(handle.value, expectedBackendId, &outObject);
    }

    [[nodiscard]] bool Take(HandleType handle, u64 backendId, BackendObject& outObject) noexcept {
        return m_raw.Take(handle.value, backendId, &outObject);
    }

    [[nodiscard]] size_t LiveCount() const noexcept { return m_raw.LiveCount(); }
    [[nodiscard]] size_t RetiredCount() const noexcept { return m_raw.RetiredCount(); }
    [[nodiscard]] size_t MaxSlotCapacity() const noexcept { return m_raw.MaxSlotCapacity(); }
    [[nodiscard]] size_t RetiredCapacity() const noexcept { return m_raw.RetiredCapacity(); }
    [[nodiscard]] u32 Epoch() const noexcept { return m_raw.Epoch(); }
    [[nodiscard]] Span<LiveSlot> LiveSlots() noexcept {
        return Span<LiveSlot>(static_cast<LiveSlot*>(m_raw.LiveData()), m_raw.LiveSize());
    }
    [[nodiscard]] Span<const LiveSlot> LiveSlots() const noexcept {
        return Span<const LiveSlot>(static_cast<const LiveSlot*>(m_raw.LiveData()), m_raw.LiveSize());
    }
    [[nodiscard]] Span<RetiredBucket> RetiredBuckets() noexcept {
        return Span<RetiredBucket>(static_cast<RetiredBucket*>(m_raw.RetiredData()), m_raw.RetiredBucketCount());
    }
    [[nodiscard]] Span<const RetiredBucket> RetiredBuckets() const noexcept {
        return Span<const RetiredBucket>(static_cast<const RetiredBucket*>(m_raw.RetiredData()),
                                         m_raw.RetiredBucketCount());
    }

private:
    detail::RawBackendObjectTable m_raw;
};

} // namespace nova::rhi
