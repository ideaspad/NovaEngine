#pragma once

#include <foundation.hpp>

#include <atomic>

namespace nova::asset {
using AssetGUID = uint64_t;
using AssetVersion = uint64_t;
enum class AssetType : uint8_t { Blob, Texture, Scene, Script, UIDocument, UIStyle };
static constexpr uint32_t kAssetTypeCount = 6u;
static_assert(static_cast<uint32_t>(AssetType::UIStyle) + 1u == kAssetTypeCount);

// Residency tier controlling eviction priority during Reclaim().
// Evictable slots are reclaimed first in LRU order; HighPriority slots are
// reclaimed only after all eligible Evictable slots are exhausted; Pinned slots
// are never evicted by Reclaim() and count against residency budgets.
enum class AssetResidencyTier : uint8_t {
    Evictable = 0,
    HighPriority = 1,
    Pinned = 2,
};
template <AssetType Type> struct AssetTag {
    static constexpr AssetType kType = Type;
};
using Blob = AssetTag<AssetType::Blob>;
using Texture = AssetTag<AssetType::Texture>;
using Scene = AssetTag<AssetType::Scene>;
using Script = AssetTag<AssetType::Script>;
using UIDocument = AssetTag<AssetType::UIDocument>;
using UIStyle = AssetTag<AssetType::UIStyle>;

struct AssetKey {
    AssetGUID guid = 0;
    AssetType type = AssetType::Blob;
    uint32_t variant = 0;
    bool operator==(const AssetKey&) const = default;
};
struct Content {
    AssetVersion version = 0;
    uint32_t size = 0;
    uint64_t digest = 0;
    bool operator==(const Content&) const = default;
};
struct Domain {
    uint64_t session = 0;
    uint64_t mountEpoch = 0;
    uint64_t world = 0;
    bool operator==(const Domain&) const = default;
};
template <class T> struct AssetHandle {
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;
    bool IsValid() const {
        return generation && index != UINT32_MAX;
    }
    bool operator==(const AssetHandle&) const = default;
};
static_assert(sizeof(AssetHandle<Texture>) == 8);

struct LoadTicket {
    Domain domain{};
    AssetKey key{};
    AssetVersion version = 0;
    uint64_t sequence = 0;
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0;
    bool operator==(const LoadTicket&) const = default;
};
struct Subscription {
    LoadTicket ticket{};
    uint64_t reader = 0;
};
template <class T> struct Request {
    AssetHandle<T> handle{};
    Subscription subscription{};
    bool started = false;
};
enum class State : uint8_t { Unloaded, Loading, Loaded, Failed };
struct Status {
    State state = State::Unloaded;
    AssetVersion published = 0;
    ErrorCode lastError = ErrorCode::Ok;
    bool queued = false;
};
struct ReloadTransaction {
    LoadTicket ticket{};
    AssetVersion baseVersion = 0;
    AssetVersion stagedVersion = 0;
    uint32_t stagedBytes = 0;
    bool IsValid() const noexcept {
        return ticket.generation != 0 && ticket.index != UINT32_MAX && ticket.sequence != 0 &&
               stagedVersion > baseVersion && stagedBytes > 0;
    }
    bool operator==(const ReloadTransaction&) const = default;
};

// Immutable CPU snapshot. Copies hold a strong reference strictly to their own
// published payload version, so old readers never pin a newly published version.
// The injected allocator must outlive all outstanding leases.
class ReadLease {
public:
    explicit operator bool() const {
        return bool(m_payload);
    }
    LoadTicket Ticket() const {
        return m_payload ? m_payload->ticket : LoadTicket{};
    }
    Span<const uint8_t> Bytes() const {
        if (!m_payload) {
            return {};
        }
        return {m_payload->data, m_payload->size};
    }

private:
    friend class AssetManager;
    // A lease may outlive the registry. Retain just its domain's byte counter,
    // never a reference to a slot or to the newer generation.
    using RetiredBytes = std::atomic<uint64_t>;
    struct RetiredCharge {
        Shared<RetiredBytes> counter;
        uint32_t size = 0;
        ~RetiredCharge() {
            if (counter) {
                counter->fetch_sub(size, std::memory_order_relaxed);
            }
        }
    };
    struct Payload {
        Payload(AllocatorContext source, LoadTicket t) : ticket(t), allocator(source) {}
        ~Payload();
        [[nodiscard]] bool CopyBytes(Span<const uint8_t> source) noexcept;
        [[nodiscard]] bool TryReleaseBytes() noexcept;
        LoadTicket ticket;
        RetiredCharge retired; // Destroyed after the byte buffer.
        AllocatorContext allocator;
        uint8_t* data = nullptr;
        uint32_t size = 0;
        Shared<Payload> nextRetired;
    };
    Shared<Payload> m_payload;
};

static constexpr uint32_t kNrg1HeaderBytes = 8u;
static constexpr uint32_t kDefaultMaxTextureDimension = 4096u;
static constexpr uint32_t kDefaultMaxTexturePixelBytes = 2048u * 2048u * 4u;
static constexpr uint32_t kDefaultMaxAssetBytes = kDefaultMaxTexturePixelBytes + kNrg1HeaderBytes;
static constexpr uint32_t kDefaultPendingBytes = 2u * kDefaultMaxAssetBytes;

// Zero-copy decoded view over an NRG1 RGBA8 texture payload inside ReadLease::Bytes().
struct Nrg1View {
    uint32_t width = 0u;
    uint32_t height = 0u;
    Span<const uint8_t> rgbaPixels{};

    [[nodiscard]] bool IsValid() const noexcept {
        return width > 0u && height > 0u && rgbaPixels.Data() != nullptr &&
               uint64_t(width) * uint64_t(height) * 4ull == uint64_t(rgbaPixels.Size());
    }
};

// Decodes an NRG1 RGBA8 payload into a zero-copy pixel span without manual +8B header offsets.
[[nodiscard]] inline Result<Nrg1View> DecodeNrg1View(
    Span<const uint8_t> bytes, uint32_t maxDimension = kDefaultMaxTextureDimension) noexcept {
    auto fail = [](const char* reason) noexcept -> Error {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
        (void)reason;
        return Error{ErrorCode::IncompatibleContent, "", ""};
#else
        return Error{ErrorCode::IncompatibleContent, "Asset", reason};
#endif
    };
    if (!bytes.Data() || bytes.Size() < kNrg1HeaderBytes) {
        return fail("nrg1 header");
    }
    const uint8_t* p = bytes.Data();
    if (p[0] != 'N' || p[1] != 'R' || p[2] != 'G' || p[3] != '1') {
        return fail("nrg1 magic");
    }
    const uint32_t w = uint32_t(p[4]) | (uint32_t(p[5]) << 8u);
    const uint32_t h = uint32_t(p[6]) | (uint32_t(p[7]) << 8u);
    const uint64_t pixelBytes = uint64_t(w) * uint64_t(h) * 4ull;
    if (w == 0u || h == 0u || w > maxDimension || h > maxDimension ||
        pixelBytes != uint64_t(bytes.Size() - kNrg1HeaderBytes)) {
        return fail("nrg1 bounds");
    }
    return Nrg1View{w, h, Span<const uint8_t>(p + kNrg1HeaderBytes, size_t(pixelBytes))};
}

struct Limits {
    uint32_t maxBytes = kDefaultMaxAssetBytes;
    uint32_t pendingBytes = kDefaultPendingBytes;
    uint32_t maxDimension = kDefaultMaxTextureDimension;
    // Optional total CPU residency budget (live + retired leases + staged bytes; 0 = unlimited).
    uint64_t totalBudgetBytes = 0;
    // Optional cap on Pinned-tier bytes (0 = bounded by totalBudgetBytes if set, else unlimited).
    uint64_t maxPinnedBytes = 0;
};
struct ReadSource {
    void* context = nullptr;
    void (*start)(void*, LoadTicket) = nullptr;
};
struct ContentValidator {
    void* context = nullptr;
    bool (*validate)(void* context, AssetType type, Span<const uint8_t> bytes, uint32_t maxDimension) = nullptr;
};

// Built-in default validator supporting cooked/text formats (.das, .rml, .rcss,
// NAT1/NAT2, NPF1, NRG1, JSON) as well as legacy test-tagged payloads.
[[nodiscard]] bool DefaultValidateContent(AssetType type, Span<const uint8_t> bytes, uint32_t maxDimension) noexcept;

// Requests, completion and cancellation are serialized. The optional dispatch
// callback runs outside the lock, once per load. Without it, the caller dispatches
// when started is true. Route completions by value, never retain an unmounted manager.
class AssetManager {
public:
    static constexpr uint32_t kCapacity = 4096;
    static constexpr uint32_t kMaxReadersPerLoad = 16;

    AssetManager(AllocatorContext allocator, Domain domain, ReadSource source = {}, Limits limits = {},
                 ContentValidator validator = {})
        : m_allocator(allocator), m_domain(domain), m_source(source), m_limits(limits), m_validator(validator),
          m_storage(MakeUnique<Table>(allocator, allocator)) {
        if (m_storage && !m_storage->retiredBytes) {
            m_storage.Reset();
        }
    }
    bool IsValid() const {
        return bool(m_storage);
    }
    Domain Identity() const {
        return m_domain;
    }
    template <class T> [[nodiscard]] Result<Request<T>> Load(AssetKey key, Content content) {
        if (key.type != T::kType) {
            return Error{ErrorCode::IncompatibleContent, "Asset", "wrong request type"};
        }
        auto result = Subscribe(key, content);
        if (!result) {
            return result.GetError();
        }
        auto& request = result.Value();
        const LoadTicket t = request.subscription.ticket;
        if (request.started && m_source.start) {
            m_source.start(m_source.context, t);
        }
        return Request<T>{{t.index, t.generation}, request.subscription, request.started};
    }
    template <class T> [[nodiscard]] Result<ReadLease> Acquire(AssetHandle<T> h) {
        return Read(h.index, h.generation, T::kType);
    }
    [[nodiscard]] Result<ReadLease> Acquire(AssetKey key);
    template <class T> [[nodiscard]] Result<Status> Inspect(AssetHandle<T> h) {
        return InspectSlot(h.index, h.generation, T::kType);
    }
    [[nodiscard]] Result<Status> Inspect(AssetKey key);
    [[nodiscard]] Result<void> Cancel(Subscription subscription);
    // Owner thread. Retry a snapshot of canceled staging buffers once, without
    // restarting subscriptions. A rejected return remains charged to PendingBytes.
    // Quiesce callbacks and drain these before teardown. Allocators must accept
    // final releases of published snapshots, control blocks and registry storage.
    [[nodiscard]] Result<void> RetryPendingReleases();
    [[nodiscard]] Result<void> Fail(LoadTicket ticket, ErrorCode error);
    [[nodiscard]] Result<void> Complete(LoadTicket ticket, Span<const uint8_t> bytes);
    // Owner thread, only at a safe publish point. Validated candidates are pinned
    // through publication. Eviction is a separate explicit release point.
    [[nodiscard]] Result<void> Publish(LoadTicket ticket);
    [[nodiscard]] bool IsCurrent(LoadTicket ticket);
    // True when `ticket` is the currently published live payload and no load is
    // in flight (used for device-loss restoration of an already-committed visual).
    [[nodiscard]] bool IsPublishedLive(LoadTicket ticket);
    // Explicit RAII slot pin for decoupled GPU texture hydrators.
    [[nodiscard]] Result<Shared<uint8_t>> PinTextureSlot(AssetHandle<Texture> handle);
    // Pinned / priority eviction tier controls. Fail-closed on budget overshoot.
    template <class T>
    [[nodiscard]] Result<void> SetAssetResidencyTier(AssetHandle<T> handle, AssetResidencyTier tier) {
        return SetResidencyTierSlot(handle.index, handle.generation, T::kType, tier);
    }
    [[nodiscard]] Result<void> SetAssetResidencyTier(AssetKey key, AssetResidencyTier tier);
    template <class T> [[nodiscard]] Result<AssetResidencyTier> GetAssetResidencyTier(AssetHandle<T> handle) {
        return GetResidencyTierSlot(handle.index, handle.generation, T::kType);
    }
    [[nodiscard]] Result<AssetResidencyTier> GetAssetResidencyTier(AssetKey key);

    // Transactional live asset hot-reload.
    // BeginAssetReload validates and stages `bytes` with budget pre-check while keeping
    // the active live payload and existing ReadLeases untouched. When `nextVersion == 0`,
    // assigns `max(published.version, expected.version) + 1`.
    template <class T>
    [[nodiscard]] Result<ReloadTransaction> BeginAssetReload(AssetHandle<T> handle, Span<const uint8_t> bytes,
                                                             AssetVersion nextVersion = 0) {
        return BeginReloadSlot(handle.index, handle.generation, T::kType, bytes, nextVersion);
    }
    [[nodiscard]] Result<ReloadTransaction> BeginAssetReload(AssetKey key, Span<const uint8_t> bytes,
                                                             AssetVersion nextVersion = 0);
    // Atomically publishes the staged reload payload, bumps the version high-water mark,
    // and retires the old live payload (keeping active old ReadLeases valid until dropped).
    [[nodiscard]] Result<AssetVersion> CommitAssetReload(const ReloadTransaction& transaction);
    // Aborts an uncommitted reload transaction, releasing staged bytes and leaving the
    // old live payload and version high-water mark untouched.
    [[nodiscard]] Result<void> RollbackAssetReload(const ReloadTransaction& transaction);

    struct ReclaimStats {
        uint64_t passes = 0;
        uint64_t visited = 0;
        uint64_t evicted = 0;
        uint64_t freedBytes = 0;
        uint64_t targetBytes = 0;
        uint64_t shortfallBytes = 0;
        uint64_t skippedLoading = 0;
        uint64_t skippedPinned = 0;
    };
    struct MemoryBreakdown {
        uint64_t evictableBytes = 0;
        uint64_t leasedPinnedBytes = 0;
        uint64_t loadingLiveBytes = 0;
        uint64_t pendingStagingBytes = 0;
        uint64_t pageTableBytes = 0;
        uint32_t allocatedPages = 0;
        uint32_t activeSlots = 0;
        uint32_t evictableSlots = 0;
        uint32_t pinnedSlots = 0;
        uint32_t loadingSlots = 0;
        // Subset of leasedPinnedBytes. Retired versions occupy no current slots.
        uint64_t retiredLeaseBytes = 0;
        uint64_t tierPinnedBytes = 0;
        uint64_t highPriorityBytes = 0;
        uint32_t tierPinnedSlots = 0;
        uint32_t highPrioritySlots = 0;
    };
    struct CategoryResidencyStats {
        AssetType type = AssetType::Blob;
        uint32_t liveCount = 0;
        uint64_t residentBytes = 0;
        uint64_t peakBytes = 0;
        uint64_t pinnedBytes = 0;
        uint64_t tierPinnedBytes = 0;
        uint64_t highPriorityBytes = 0;
        uint64_t evictionCount = 0;
        uint64_t evictedBytes = 0;
    };
    struct ResidencyBreakdown {
        static constexpr uint32_t kCategoryCount = kAssetTypeCount;
        CategoryResidencyStats categories[kCategoryCount]{};
        uint32_t totalLiveCount = 0;
        uint64_t totalResidentBytes = 0;
        uint64_t totalPeakBytes = 0;
        uint64_t totalPinnedBytes = 0;
        uint64_t totalTierPinnedBytes = 0;
        uint64_t totalHighPriorityBytes = 0;
        uint64_t totalEvictionCount = 0;
        uint64_t totalEvictedBytes = 0;
        uint64_t pendingStagingBytes = 0;
        uint64_t retiredLeaseBytes = 0;
        uint64_t totalBudgetBytes = 0;
        uint64_t maxPinnedBytes = 0;

        const CategoryResidencyStats& Category(AssetType type) const noexcept {
            const uint32_t idx = static_cast<uint32_t>(type);
            return categories[idx < kCategoryCount ? idx : 0u];
        }
    };
    [[nodiscard]] uint64_t Reclaim(uint64_t targetBytes);
    [[nodiscard]] ReclaimStats LastReclaimStats();
    [[nodiscard]] MemoryBreakdown InspectMemory();
    [[nodiscard]] ResidencyBreakdown QueryResidencyBreakdown();
    [[nodiscard]] uint32_t PendingBytes();
    // Atomically updates residency, pinned, single-asset, and staging byte caps under m_lock.
    // Fail-closed with zero heap allocations: passing maxBytes == 0 or pendingBytes == 0
    // preserves the current limit for that field.
    [[nodiscard]] Result<void> ConfigureBudgets(uint64_t totalBudgetBytes, uint64_t maxPinnedBytes,
                                                uint32_t maxBytes = 0u, uint32_t pendingBytes = 0u);
    [[nodiscard]] Limits CurrentLimits();

private:
    friend class Hydration;
    friend class TextureHydrator;
    [[nodiscard]] Result<Shared<uint8_t>> Pin(AssetHandle<Texture> handle) {
        return PinTextureSlot(handle);
    }

    static constexpr uint32_t kInvalidReaderSet = UINT32_MAX;
    static constexpr uint32_t kTierCount = 3u;
    struct ReaderSet {
        uint64_t ids[kMaxReadersPerLoad]{};
        uint32_t nextFree = kInvalidReaderSet;
    };
    struct Slot {
        LoadTicket request{};
        Content expected{};
        Content published{};
        LoadTicket reloadTicket{};
        Content reloadExpected{};
        Shared<uint8_t> pin;
        Shared<ReadLease::Payload> live;
        Shared<ReadLease::Payload> candidate;
        Shared<ReadLease::Payload> reloadCandidate;
        uint32_t readerSet = kInvalidReaderSet;
        uint32_t pinnedCharge = 0;
        ErrorCode error = ErrorCode::Ok;
        AssetResidencyTier tier = AssetResidencyTier::Evictable;
        uint8_t lruTier = 0;
        bool loading = false;
        bool completing = false;
        bool reloading = false;
        bool reloadCompleting = false;
        bool inLru = false;
        uint32_t nextFree = kCapacity;
        uint32_t lruPrev = kCapacity;
        uint32_t lruNext = kCapacity;
    };
    struct Start {
        Subscription subscription{};
        bool started = false;
    };
    Result<Start> Subscribe(AssetKey key, Content content);
    Result<ReadLease> Read(uint32_t index, uint32_t generation, AssetType type);
    Result<Status> InspectSlot(uint32_t index, uint32_t generation, AssetType type);
    Result<void> SetResidencyTierSlot(uint32_t index, uint32_t generation, AssetType type, AssetResidencyTier tier);
    Result<AssetResidencyTier> GetResidencyTierSlot(uint32_t index, uint32_t generation, AssetType type);
    Result<ReloadTransaction> BeginReloadSlot(uint32_t index, uint32_t generation, AssetType type,
                                              Span<const uint8_t> bytes, AssetVersion nextVersion);
    Error Check(uint32_t index, uint32_t generation, AssetType type) const;
    Slot* Pending(LoadTicket ticket);
    // Declare outside the registry guard. A canceled, already copied candidate
    // stays charged until its allocator has returned from releasing the bytes.
    struct PendingRelease {
        AssetManager& owner;
        Shared<ReadLease::Payload> payload{};
        ~PendingRelease();
    };
    bool ReleaseCandidate(Shared<ReadLease::Payload> payload);
    void Stop(Slot& slot, ErrorCode error, PendingRelease& retiredCandidate);
    void ReleaseReaderSet(uint32_t& readerSetIndex);
    Result<uint32_t> AcquireReaderSet();
    uint64_t EffectivePinnedCap() const noexcept;
    static uint32_t DesiredSlotPinnedCharge(const Slot& slot) noexcept;
    static bool IsSlotPinned(const Slot& slot) noexcept {
        return slot.tier == AssetResidencyTier::Pinned || (slot.live && slot.live.UseCount() > 1) ||
               (slot.pin && slot.pin.UseCount() > 1);
    }

    AllocatorContext m_allocator;
    Domain m_domain;
    ReadSource m_source;
    Limits m_limits;
    ContentValidator m_validator;
    std::atomic<bool> m_lock{false};
    // Index by identity, then check the requested type against the existing
    // slot. A different type must not create a second slot for one identity.
    struct IdentityKey {
        AssetGUID guid;
        uint32_t variant;
        bool operator==(const IdentityKey&) const = default;
        friend uint64_t HashKey(const IdentityKey& key) noexcept {
            return Mix64(key.guid ^ Mix64(key.variant));
        }
    };
    static constexpr uint32_t kPageSize = 64;
    struct Page {
        Slot slots[kPageSize]{};
    };
    struct CategoryCounters {
        uint32_t liveCount = 0;
        uint64_t residentBytes = 0;
        uint64_t peakBytes = 0;
        uint64_t evictionCount = 0;
        uint64_t evictedBytes = 0;
    };
    struct Table {
        explicit Table(AllocatorContext allocator)
            : lookup(allocator), readerPool(allocator), retiredBytes(MakeShared<ReadLease::RetiredBytes>(allocator, 0u)) {}
        ~Table();
        Unique<Page> pages[kCapacity / kPageSize];
        FlatHashMap<IdentityKey, uint32_t> lookup;
        Array<ReaderSet> readerPool;
        Shared<ReadLease::RetiredBytes> retiredBytes;
        Shared<ReadLease::Payload> pendingReturns;
        CategoryCounters categoryStats[kAssetTypeCount]{};
        uint64_t totalResidentBytes = 0;
        uint64_t totalPeakBytes = 0;
        uint64_t totalTierPinnedBytes = 0;
        uint32_t firstFreeReaderSet = kInvalidReaderSet;
        uint32_t count = 0;
        uint32_t firstFree = kCapacity;
        uint32_t lruHead[kTierCount]{kCapacity, kCapacity, kCapacity};
        uint32_t lruTail[kTierCount]{kCapacity, kCapacity, kCapacity};
        Slot& At(uint32_t index) {
            return pages[index / kPageSize]->slots[index % kPageSize];
        }
    };
    Error TryReservePinnedCharge(Table& table, Slot& slot, uint32_t desiredCharge) noexcept;
    void SyncSlotPinnedCharge(Table& table, Slot& slot) noexcept;
    void RecordPublishStats(Table& table, AssetType type, bool hadLive, uint32_t oldSize, uint32_t newSize) noexcept;
    void LruUnlink(Table& table, uint32_t index);
    void Touch(Table& table, uint32_t index);
    Unique<Table> m_storage;
    uint64_t m_sequence = 0;
    uint64_t m_reader = 0;
    uint32_t m_pending = 0;
    ReclaimStats m_lastReclaim{};
};
} // namespace nova::asset
