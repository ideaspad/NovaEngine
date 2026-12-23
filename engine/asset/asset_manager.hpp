#pragma once

#include <foundation.hpp>

#include <atomic>

namespace nova::asset {
using AssetGUID = uint64_t;
using AssetVersion = uint64_t;
enum class AssetType : uint8_t { Blob, Texture, Scene, Script, UIDocument, UIStyle };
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

struct Limits {
    uint32_t maxBytes = 16 * 1024 * 1024;
    uint32_t pendingBytes = 32 * 1024 * 1024;
    uint32_t maxDimension = 4096;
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
    template <class T> [[nodiscard]] Result<Status> Inspect(AssetHandle<T> h) {
        return InspectSlot(h.index, h.generation, T::kType);
    }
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
    };
    [[nodiscard]] uint64_t Reclaim(uint64_t targetBytes);
    [[nodiscard]] ReclaimStats LastReclaimStats();
    [[nodiscard]] MemoryBreakdown InspectMemory();
    [[nodiscard]] uint32_t PendingBytes();

private:
    friend class Hydration;
    friend class TextureHydrator;
    [[nodiscard]] Result<Shared<uint8_t>> Pin(AssetHandle<Texture> handle) {
        return PinTextureSlot(handle);
    }

    static constexpr uint32_t kInvalidReaderSet = UINT32_MAX;
    struct ReaderSet {
        uint64_t ids[kMaxReadersPerLoad]{};
        uint32_t nextFree = kInvalidReaderSet;
    };
    struct Slot {
        LoadTicket request{};
        Content expected{};
        Content published{};
        Shared<uint8_t> pin;
        Shared<ReadLease::Payload> live;
        Shared<ReadLease::Payload> candidate;
        uint32_t readerSet = kInvalidReaderSet;
        ErrorCode error = ErrorCode::Ok;
        bool loading = false;
        bool completing = false;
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
    static bool IsSlotPinned(const Slot& slot) noexcept {
        return (slot.live && slot.live.UseCount() > 1) || (slot.pin && slot.pin.UseCount() > 1);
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
    struct Table {
        explicit Table(AllocatorContext allocator)
            : lookup(allocator), readerPool(allocator), retiredBytes(MakeShared<ReadLease::RetiredBytes>(allocator, 0u)) {}
        ~Table();
        Unique<Page> pages[kCapacity / kPageSize];
        FlatHashMap<IdentityKey, uint32_t> lookup;
        Array<ReaderSet> readerPool;
        Shared<ReadLease::RetiredBytes> retiredBytes;
        Shared<ReadLease::Payload> pendingReturns;
        uint32_t firstFreeReaderSet = kInvalidReaderSet;
        uint32_t count = 0;
        uint32_t firstFree = kCapacity;
        uint32_t lruHead = kCapacity;
        uint32_t lruTail = kCapacity;
        Slot& At(uint32_t index) {
            return pages[index / kPageSize]->slots[index % kPageSize];
        }
    };
    void LruUnlink(Table& table, uint32_t index);
    void Touch(Table& table, uint32_t index);
    Unique<Table> m_storage;
    uint64_t m_sequence = 0;
    uint64_t m_reader = 0;
    uint32_t m_pending = 0;
    ReclaimStats m_lastReclaim{};
};
} // namespace nova::asset
