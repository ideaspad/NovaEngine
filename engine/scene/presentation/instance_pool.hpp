#pragma once

#include "prefab_tree.hpp"

namespace nova::scene {

struct PoolBucketKey {
    WorldKey world = 0u;
    uint64_t catalogEpoch = 1u;
    AssetGUID assetGuid = kInvalidAssetGuid;
    uint64_t contentDigest = 0u;
    uint32_t layoutVersion = kNptrBodyVersion;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return world != 0u && catalogEpoch != 0u && IsValidAssetGuid(assetGuid) && layoutVersion != 0u;
    }
    constexpr bool operator==(const PoolBucketKey&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<PoolBucketKey>);
static_assert(std::is_standard_layout_v<PoolBucketKey>);

enum class PoolSlotState : uint8_t {
    Available = 0,
    Active = 1,
    DrainingTail = 2,
    WaitingFence = 3,
    Retired = 4,
};

[[nodiscard]] constexpr bool IsValidPoolSlotState(PoolSlotState state) noexcept {
    return static_cast<uint8_t>(state) <= static_cast<uint8_t>(PoolSlotState::Retired);
}

enum class ReleaseTailPolicy : uint8_t {
    Immediate = 0,
    DetachTail = 1,
};

[[nodiscard]] constexpr bool IsValidReleaseTailPolicy(ReleaseTailPolicy policy) noexcept {
    return policy == ReleaseTailPolicy::Immediate || policy == ReleaseTailPolicy::DetachTail;
}

enum class AsyncTicketState : uint8_t {
    Pending = 0,
    Canceled = 1,
    Published = 2,
    Failed = 3,
};

[[nodiscard]] constexpr bool IsValidAsyncTicketState(AsyncTicketState state) noexcept {
    return static_cast<uint8_t>(state) <= static_cast<uint8_t>(AsyncTicketState::Failed);
}

struct PoolInstanceRef {
    WorldKey world = 0u;
    uint32_t bucketIndex = UINT32_MAX;
    uint32_t slotIndex = UINT32_MAX;
    uint32_t generation = 0u;
    uint64_t instanceId = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return world != 0u && bucketIndex != UINT32_MAX && slotIndex != UINT32_MAX && generation != 0u &&
               instanceId != 0u;
    }
    constexpr bool operator==(const PoolInstanceRef&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<PoolInstanceRef>);
static_assert(std::is_standard_layout_v<PoolInstanceRef>);

struct TailLeaseRef {
    WorldKey world = 0u;
    uint32_t bucketIndex = UINT32_MAX;
    uint32_t slotIndex = UINT32_MAX;
    uint32_t tailGeneration = 0u;
    Transform2D detachedWorldTransform{};

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return world != 0u && bucketIndex != UINT32_MAX && slotIndex != UINT32_MAX && tailGeneration != 0u;
    }
    constexpr bool operator==(const TailLeaseRef& other) const noexcept {
        return world == other.world && bucketIndex == other.bucketIndex && slotIndex == other.slotIndex &&
               tailGeneration == other.tailGeneration && detachedWorldTransform.m00 == other.detachedWorldTransform.m00 &&
               detachedWorldTransform.m01 == other.detachedWorldTransform.m01 &&
               detachedWorldTransform.m02 == other.detachedWorldTransform.m02 &&
               detachedWorldTransform.m10 == other.detachedWorldTransform.m10 &&
               detachedWorldTransform.m11 == other.detachedWorldTransform.m11 &&
               detachedWorldTransform.m12 == other.detachedWorldTransform.m12;
    }
};
static_assert(std::is_trivially_copyable_v<TailLeaseRef>);
static_assert(std::is_standard_layout_v<TailLeaseRef>);

struct AsyncInstantiateTicket {
    uint64_t session = 0u;
    WorldKey world = 0u;
    uint64_t requestId = 0u;
    uint64_t catalogEpoch = 0u;
    uint32_t bucketIndex = UINT32_MAX;
    AssetGUID assetGuid = kInvalidAssetGuid;
    uint64_t contentDigest = 0u;
    EntityRef parent{};
    bool parentIsRoot = true;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        const bool parentOk =
            parentIsRoot || (parent.world == world && parent.local.IsValid() &&
                             parent.local.Generation() != 0u && parent.local.TypeTag() != 0u);
        return session != 0u && world != 0u && requestId != 0u && catalogEpoch != 0u &&
               bucketIndex != UINT32_MAX && IsValidAssetGuid(assetGuid) && parentOk;
    }
    constexpr bool operator==(const AsyncInstantiateTicket&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<AsyncInstantiateTicket>);
static_assert(std::is_standard_layout_v<AsyncInstantiateTicket>);

struct PoolInstanceState {
    double playbackTime = 0.0;
    uint32_t materialOverrideTag = 0u;
    uint32_t callbackCount = 0u;
    uint64_t rngState = 0u;
};
static_assert(std::is_trivially_copyable_v<PoolInstanceState>);
static_assert(std::is_standard_layout_v<PoolInstanceState>);

struct PoolBucketStats {
    uint32_t maxSlots = 0u;
    uint32_t available = 0u;
    uint32_t active = 0u;
    uint32_t drainingTail = 0u;
    uint32_t waitingFence = 0u;
    uint32_t retired = 0u;
    uint32_t totalAcquisitions = 0u;
    uint32_t totalReuses = 0u;
    uint32_t peakActive = 0u;
};
static_assert(std::is_trivially_copyable_v<PoolBucketStats>);
static_assert(std::is_standard_layout_v<PoolBucketStats>);

// Generation-checked PrefabTree object pool isolated per (WorldKey, catalogEpoch, AssetGUID, contentDigest, layout).
class PrefabInstancePool {
public:
    PrefabInstancePool(uint64_t session, WorldKey worldKey, AllocatorContext allocator,
                       uint32_t maxPendingTickets = 64u,
                       uint32_t maxSlotGeneration = kDefaultMaxSlotGeneration) noexcept;
    ~PrefabInstancePool() = default;
    PrefabInstancePool(const PrefabInstancePool&) = delete;
    PrefabInstancePool& operator=(const PrefabInstancePool&) = delete;

    [[nodiscard]] uint64_t Session() const noexcept {
        return m_session;
    }
    [[nodiscard]] WorldKey World() const noexcept {
        return m_worldKey;
    }
    [[nodiscard]] uint64_t CatalogEpoch() const noexcept {
        return m_catalogEpoch;
    }
    [[nodiscard]] uint32_t MaxSlotGeneration() const noexcept {
        return m_maxSlotGeneration;
    }

    // Releases 100% of pool-owned bucket/slot/ticket allocations and invalidates prior bucket keys & handles.
    void Reset() noexcept;
    void Shutdown() noexcept {
        Reset();
    }

    // Prepares an immutable PrefabTree bucket and prewarms `prewarmCount` slots (without spawning visible entities).
    [[nodiscard]] Result<PoolBucketKey> PrepareAndPrewarm(const PresentationScene& scene, AssetGUID assetGuid,
                                                          uint64_t contentDigest, uint32_t layoutVersion,
                                                          const PrefabTree& tree, uint32_t prewarmCount,
                                                          uint32_t maxSlots,
                                                          PrefabTreeDiagnostic* outDiag = nullptr) noexcept;

    // Synchronous acquisition from a prepared bucket (reuses Available slots first).
    [[nodiscard]] Result<PoolInstanceRef> Acquire(PresentationScene& scene, const PoolBucketKey& key,
                                                  const PrefabTreeInstantiateOptions& options,
                                                  PrefabTreeDiagnostic* outDiag = nullptr) noexcept;

    // Asynchronous ticket flow: Request -> Complete or Cancel (rejects stale/canceled/cross-world/dead-parent).
    [[nodiscard]] Result<AsyncInstantiateTicket> RequestAsync(const PresentationScene& scene, const PoolBucketKey& key,
                                                              EntityRef parent = {}, bool parentIsRoot = true) noexcept;
    [[nodiscard]] Result<void> CancelAsync(const AsyncInstantiateTicket& ticket) noexcept;
    [[nodiscard]] Result<PoolInstanceRef> CompleteAsync(const AsyncInstantiateTicket& ticket, PresentationScene& scene,
                                                        const PrefabTreeInstantiateOptions& options,
                                                        PrefabTreeDiagnostic* outDiag = nullptr) noexcept;
    [[nodiscard]] Result<AsyncTicketState> TicketState(const AsyncInstantiateTicket& ticket) const noexcept;

    // Release invalidates PoolInstanceRef immediately; optional tail lease & GPU fence delay slot reuse.
    [[nodiscard]] Result<void> Release(PresentationScene& scene, PoolInstanceRef ref,
                                       ReleaseTailPolicy tailPolicy = ReleaseTailPolicy::Immediate,
                                       uint64_t pendingFenceToken = 0u, TailLeaseRef* outTailLease = nullptr) noexcept;
    [[nodiscard]] Result<void> CompleteTail(TailLeaseRef lease) noexcept;
    void NotifyFenceComplete(uint64_t completedFenceToken) noexcept;

    // Safe instance lookup / callback delivery (rejects stale generations & cross-world refs).
    [[nodiscard]] Result<const PrefabTreeInstance*> ResolveInstance(PoolInstanceRef ref) const noexcept;
    [[nodiscard]] Result<PoolInstanceState*> ResolveStateMutable(PoolInstanceRef ref) noexcept;
    [[nodiscard]] Result<PoolInstanceState> ReadState(PoolInstanceRef ref) const noexcept;
    [[nodiscard]] Result<void> DeliverCallback(PoolInstanceRef ref, double deltaTime,
                                               uint32_t materialTag) noexcept;

    // Same-version hot-replace: validates candidate before advancing catalogEpoch; failure leaves active pool intact.
    [[nodiscard]] Result<PoolBucketKey> HotReplace(const PresentationScene& scene, AssetGUID assetGuid,
                                                   uint64_t newContentDigest, uint32_t layoutVersion,
                                                   const PrefabTree& candidateTree, uint32_t prewarmCount,
                                                   uint32_t maxSlots,
                                                   PrefabTreeDiagnostic* outDiag = nullptr) noexcept;

    [[nodiscard]] Result<PoolBucketStats> BucketStats(const PoolBucketKey& key) const noexcept;
    [[nodiscard]] uint32_t PendingTicketCount() const noexcept;

private:
    struct PoolSlot {
        PoolSlotState state = PoolSlotState::Available;
        uint32_t generation = 1u;
        uint32_t tailGeneration = 1u;
        uint64_t activeInstanceId = 0u;
        uint64_t waitFenceToken = 0u;
        bool hasBeenUsed = false;
        bool retireAfterTail = false;
        PoolInstanceState runtimeState{};
        PrefabTreeInstance instance;

        explicit PoolSlot(AllocatorContext allocator) noexcept : instance(allocator) {}
        PoolSlot(PoolSlot&&) noexcept = default;
        PoolSlot& operator=(PoolSlot&&) noexcept = default;
        PoolSlot(const PoolSlot&) = delete;
        PoolSlot& operator=(const PoolSlot&) = delete;
    };

    struct Bucket {
        PoolBucketKey key{};
        PrefabTree plan;
        uint32_t maxSlots = 0u;
        uint32_t totalAcquisitions = 0u;
        uint32_t totalReuses = 0u;
        uint32_t peakActive = 0u;
        Array<PoolSlot> slots;

        explicit Bucket(AllocatorContext allocator) noexcept : plan(allocator), slots(allocator) {}
        Bucket(Bucket&&) noexcept = default;
        Bucket& operator=(Bucket&&) noexcept = default;
        Bucket(const Bucket&) = delete;
        Bucket& operator=(const Bucket&) = delete;
    };

    struct TicketRecord {
        AsyncInstantiateTicket ticket{};
        AsyncTicketState state = AsyncTicketState::Pending;
    };

    [[nodiscard]] uint32_t FindBucketIndex(const PoolBucketKey& key) const noexcept;
    [[nodiscard]] Result<PoolSlot*> ResolveSlotMutable(PoolInstanceRef ref) noexcept;
    [[nodiscard]] Result<const PoolSlot*> ResolveSlotConst(PoolInstanceRef ref) const noexcept;
    [[nodiscard]] Result<PoolInstanceRef> AcquireFromBucket(PresentationScene& scene, uint32_t bucketIdx,
                                                            const PrefabTreeInstantiateOptions& options,
                                                            PrefabTreeDiagnostic* outDiag) noexcept;
    void TryRecycleSlot(PoolSlot& slot) noexcept;

    AllocatorContext m_alloc;
    uint64_t m_session = 0u;
    WorldKey m_worldKey = 0u;
    uint64_t m_catalogEpoch = 1u;
    uint64_t m_nextRequestId = 1u;
    uint64_t m_completedFenceToken = 0u;
    uint32_t m_maxPendingTickets = 64u;
    uint32_t m_maxSlotGeneration = kDefaultMaxSlotGeneration;
    Array<Bucket> m_buckets;
    Array<TicketRecord> m_tickets;
};

} // namespace nova::scene
