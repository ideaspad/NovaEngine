#include "asset_manager.hpp"

namespace nova::asset {
namespace {
struct Guard {
    explicit Guard(std::atomic_flag& lock) : flag(lock) {
        while (flag.test_and_set(std::memory_order_acquire)) {
        }
    }
    ~Guard() {
        flag.clear(std::memory_order_release);
    }
    std::atomic_flag& flag;
};
// Generations never alias between managers. Retire the namespace on exhaustion.
uint32_t Generation() {
    static std::atomic<uint32_t> next{1};
    uint32_t n = next.load();
    while (n && !next.compare_exchange_weak(n, n + 1)) {
    }
    return n;
}
Error Bad(ErrorCode code, const char* reason) {
    return {code, "Asset", reason};
}
bool Valid(AssetType type, Span<const uint8_t> data, uint32_t limit) {
    if (type != AssetType::Texture) {
        constexpr const char* headers[] = {"NBL1", nullptr, "NSC1", "NSR1", "NUI1", "NUS1"};
        return data.Size() > 4 && !memcmp(data.Data(), headers[uint32_t(type)], 4);
    }
    if (data.Size() < 8 || memcmp(data.Data(), "NRG1", 4)) {
        return false;
    }
    const uint32_t w = data[4] + 256u * data[5];
    const uint32_t h = data[6] + 256u * data[7];
    return w && h && w <= limit && h <= limit && uint64_t(w) * h * 4 + 8 == data.Size();
}
} // namespace
Result<AssetManager::Start> AssetManager::Subscribe(AssetKey key, Content content) {
    Guard guard(m_lock);
    if (!m_storage) {
        return Bad(ErrorCode::OutOfMemory, "asset table");
    }
    if (!key.guid || key.type > AssetType::UIStyle || !content.version || !content.size || !m_domain.session ||
        !m_domain.mountEpoch || !m_domain.world) {
        return Bad(ErrorCode::InvalidArgument, "asset identity");
    }
    if (content.size > m_limits.maxBytes || m_sequence == UINT64_MAX || m_reader == UINT64_MAX) {
        return Bad(ErrorCode::OutOfCapacity, "asset limits");
    }
    Table& table = *m_storage;
    const IdentityKey identity{key.guid, key.variant};
    const auto* existing = table.lookup.Find(identity);
    const bool reuse = table.firstFree != kCapacity;
    const uint32_t index = existing ? *existing : (reuse ? table.firstFree : table.count);
    if (index == kCapacity) {
        return Bad(ErrorCode::OutOfCapacity, "asset table");
    }
    auto& page = table.pages[index / kPageSize];
    if (!page) {
        page = MakeUnique<Page>(m_allocator);
        if (!page) {
            return Bad(ErrorCode::OutOfMemory, "asset page");
        }
    }
    Slot& slot = table.At(index);
    if (existing && slot.request.key.type != key.type) {
        return Bad(ErrorCode::IncompatibleContent, "asset type");
    }
    if (content.version < slot.expected.version) {
        return Bad(ErrorCode::StaleLease, "superseded version");
    }
    if (content.version == slot.expected.version && content != slot.expected) {
        return Bad(ErrorCode::IncompatibleContent, "version metadata changed");
    }
    if (slot.live && slot.published == content) {
        Touch(table, index);
        return Start{{slot.live->ticket, 0}, false};
    }
    bool start = !slot.loading || slot.expected != content;
    if (start) {
        uint32_t generation = slot.request.generation ? slot.request.generation : Generation();
        if (!generation) {
            return Bad(ErrorCode::OutOfCapacity, "generation exhausted");
        }
        if (!slot.pin) {
            slot.pin = MakeShared<uint8_t>(m_allocator, 0);
        }
        if (!slot.pin) {
            return Bad(ErrorCode::OutOfMemory, "asset pin");
        }
        if (!existing) {
            // Publish the new identity only after all per-slot allocations succeeded.
            if (table.lookup.TryInsert(identity, index) != decltype(table.lookup)::MapStatus::Ok) {
                slot.pin = {};
                return Bad(ErrorCode::OutOfMemory, "asset index");
            }
            if (reuse) {
                table.firstFree = slot.nextFree;
            } else {
                ++table.count;
            }
        }
        Stop(slot, ErrorCode::Ok);
        slot.request = {m_domain, key, content.version, ++m_sequence, index, generation};
        slot.expected = content;
        slot.loading = true;
    }
    uint64_t* freeReader = nullptr;
    for (auto& reader : slot.readers) {
        if (!reader) {
            freeReader = &reader;
            break;
        }
    }
    if (!freeReader) {
        return Bad(ErrorCode::OutOfCapacity, "reader count");
    }
    Touch(table, index);
    *freeReader = ++m_reader;
    return Start{{slot.request, *freeReader}, start};
}
void AssetManager::Stop(Slot& s, ErrorCode error) {
    if (s.candidate) {
        s.candidate = {};
        m_pending -= s.expected.size;
    }
    for (auto& id : s.readers) {
        id = 0;
    }
    s.loading = false;
    s.completing = false;
    s.error = error;
}
AssetManager::Slot* AssetManager::Pending(LoadTicket t) {
    if (!m_storage || t.index >= m_storage->count) {
        return nullptr;
    }
    Slot& s = m_storage->At(t.index);
    return s.loading && s.request == t ? &s : nullptr;
}
Result<void> AssetManager::Cancel(Subscription sub) {
    Guard guard(m_lock);
    Slot* s = Pending(sub.ticket);
    if (!s || !sub.reader) {
        return Bad(ErrorCode::StaleLease, "read ended");
    }
    bool found = false;
    bool others = false;
    for (auto& id : s->readers) {
        if (id == sub.reader) {
            found = true;
            id = 0;
        } else if (id) {
            others = true;
        }
    }
    if (!found) {
        return Bad(ErrorCode::StaleLease, "reader canceled");
    }
    if (!others) {
        Stop(*s, ErrorCode::Canceled);
    }
    return {};
}
Result<void> AssetManager::Fail(LoadTicket t, ErrorCode error) {
    Guard guard(m_lock);
    Slot* s = Pending(t);
    if (!s || s->candidate || s->completing) {
        return Bad(ErrorCode::StaleLease, "late failure");
    }
    if (error == ErrorCode::Ok) {
        return Bad(ErrorCode::InvalidArgument, "missing failure");
    }
    Stop(*s, error);
    return {};
}
Result<void> AssetManager::Complete(LoadTicket t, Span<const uint8_t> bytes) {
    Content expected{};
    {
        Guard guard(m_lock);
        Slot* s = Pending(t);
        if (!s || s->candidate || s->completing) {
            return Bad(ErrorCode::StaleLease, "late completion");
        }
        expected = s->expected;
        if (!bytes.Data() || bytes.Size() != expected.size) {
            Stop(*s, ErrorCode::IncompatibleContent);
            return Bad(ErrorCode::IncompatibleContent, "candidate rejected");
        }
        if (expected.size > m_limits.pendingBytes - m_pending) {
            Stop(*s, ErrorCode::OutOfCapacity);
            return Bad(ErrorCode::OutOfCapacity, "candidate rejected");
        }
        m_pending += expected.size;
        s->completing = true;
    }
    // No IO, decoding, hashing or allocation while holding the registry lock.
    ErrorCode code = ErrorCode::Ok;
    Shared<ReadLease::Payload> candidate;
    if (!Valid(t.key.type, bytes, m_limits.maxDimension) || Fnv1a64(bytes.Data(), bytes.Size()) != expected.digest) {
        code = ErrorCode::IncompatibleContent;
    } else {
        candidate = MakeShared<ReadLease::Payload>(m_allocator, m_allocator, t);
        if (!candidate || !candidate->bytes.TryAssign({reinterpret_cast<const char*>(bytes.Data()), bytes.Size()})) {
            candidate = {};
            code = ErrorCode::OutOfMemory;
        }
    }
    {
        Guard guard(m_lock);
        Slot* s = Pending(t);
        if (!s || !s->completing || s->candidate) {
            if (!candidate) {
                m_pending -= expected.size;
                return Bad(ErrorCode::StaleLease, "completion superseded");
            }
        } else if (code != ErrorCode::Ok) {
            m_pending -= expected.size;
            s->completing = false;
            Stop(*s, code);
            return Bad(code, "candidate rejected");
        } else {
            s->completing = false;
            s->candidate = std::move(candidate);
            return {};
        }
    }
    // Drop the staged payload before releasing reserved budget so no concurrent
    // Complete() can allocate into the reclaimed budget before deallocation finishes.
    candidate = {};
    {
        Guard guard(m_lock);
        m_pending -= expected.size;
    }
    return Bad(ErrorCode::StaleLease, "completion superseded");
}
Result<void> AssetManager::Publish(LoadTicket t) {
    Guard guard(m_lock);
    Slot* s = Pending(t);
    if (!s || !s->candidate) {
        return Bad(ErrorCode::StaleLease, "no matching candidate");
    }
    s->live = std::move(s->candidate);
    m_pending -= s->expected.size;
    s->published = s->expected;
    Touch(*m_storage, t.index);
    Stop(*s, ErrorCode::Ok);
    return {};
}
Error AssetManager::Check(uint32_t index, uint32_t generation, AssetType type) const {
    if (!m_storage || index >= m_storage->count || !generation || m_storage->At(index).request.generation != generation) {
        return Bad(ErrorCode::InvalidHandle, "stale asset handle");
    }
    if (m_storage->At(index).request.key.type != type) {
        return Bad(ErrorCode::IncompatibleContent, "wrong handle type");
    }
    return {};
}
Result<Shared<uint8_t>> AssetManager::Pin(AssetHandle<Texture> h) {
    Guard guard(m_lock);
    auto check = Check(h.index, h.generation, AssetType::Texture);
    if (!check.IsOk()) {
        return check;
    }
    return m_storage->At(h.index).pin;
}
Result<ReadLease> AssetManager::Read(uint32_t index, uint32_t generation, AssetType type) {
    Guard guard(m_lock);
    auto check = Check(index, generation, type);
    if (!check.IsOk()) {
        return check;
    }
    Slot& s = m_storage->At(index);
    if (!s.live) {
        return Bad(ErrorCode::InvalidState, "not published");
    }
    Touch(*m_storage, index);
    ReadLease lease;
    lease.m_payload = s.live;
    lease.m_pin = s.pin;
    return lease;
}
Result<Status> AssetManager::InspectSlot(uint32_t index, uint32_t generation, AssetType type) {
    Guard guard(m_lock);
    auto check = Check(index, generation, type);
    if (!check.IsOk()) {
        return check;
    }
    const auto& s = m_storage->At(index);
    return Status{s.live ? State::Loaded : (s.loading ? State::Loading : State::Failed), s.published.version, s.error,
                  bool(s.candidate)};
}
bool AssetManager::IsCurrent(LoadTicket t) {
    Guard guard(m_lock);
    if (!m_storage || t.index >= m_storage->count) {
        return false;
    }
    const Slot& s = m_storage->At(t.index);
    return s.live && s.live->ticket == t && !s.loading && s.published == s.expected;
}
bool AssetManager::IsPublishedLive(LoadTicket t) {
    Guard guard(m_lock);
    if (!m_storage || t.index >= m_storage->count) {
        return false;
    }
    const Slot& s = m_storage->At(t.index);
    return s.live && s.live->ticket == t && !s.loading;
}
void AssetManager::LruUnlink(Table& table, uint32_t index) {
    Slot& slot = table.At(index);
    if (!slot.inLru) {
        return;
    }
    if (slot.lruPrev != kCapacity) {
        table.At(slot.lruPrev).lruNext = slot.lruNext;
    } else {
        table.lruHead = slot.lruNext;
    }
    if (slot.lruNext != kCapacity) {
        table.At(slot.lruNext).lruPrev = slot.lruPrev;
    } else {
        table.lruTail = slot.lruPrev;
    }
    slot.lruPrev = kCapacity;
    slot.lruNext = kCapacity;
    slot.inLru = false;
}
void AssetManager::Touch(Table& table, uint32_t index) {
    Slot& slot = table.At(index);
    slot.touched = ++m_clock;
    if (slot.inLru) {
        if (table.lruTail == index) {
            return;
        }
        LruUnlink(table, index);
    }
    slot.lruPrev = table.lruTail;
    slot.lruNext = kCapacity;
    if (table.lruTail != kCapacity) {
        table.At(table.lruTail).lruNext = index;
    } else {
        table.lruHead = index;
    }
    table.lruTail = index;
    slot.inLru = true;
}
uint32_t AssetManager::PendingBytes() {
    Guard guard(m_lock);
    return m_pending;
}
AssetManager::ReclaimStats AssetManager::LastReclaimStats() {
    Guard guard(m_lock);
    return m_lastReclaim;
}
AssetManager::MemoryBreakdown AssetManager::InspectMemory() {
    Guard guard(m_lock);
    MemoryBreakdown report{};
    if (!m_storage) {
        return report;
    }
    Table& table = *m_storage;
    report.pendingStagingBytes = m_pending;
    report.pageTableBytes = sizeof(Table);
    constexpr uint32_t kPageCount = kCapacity / kPageSize;
    for (uint32_t p = 0; p < kPageCount; ++p) {
        if (table.pages[p]) {
            ++report.allocatedPages;
            report.pageTableBytes += sizeof(Page);
        }
    }
    uint32_t cursor = table.lruHead;
    while (cursor != kCapacity) {
        const Slot& slot = table.At(cursor);
        ++report.activeSlots;
        const uint64_t liveBytes = slot.live ? uint64_t(slot.published.size) : 0u;
        if (slot.loading) {
            ++report.loadingSlots;
            report.loadingLiveBytes += liveBytes;
        } else if (slot.pin.UseCount() > 1) {
            ++report.pinnedSlots;
            report.leasedPinnedBytes += liveBytes;
        } else {
            ++report.evictableSlots;
            report.evictableBytes += liveBytes;
        }
        cursor = slot.lruNext;
    }
    return report;
}
uint64_t AssetManager::Reclaim(uint64_t target) {
    Guard guard(m_lock);
    if (!m_storage) {
        m_lastReclaim = {};
        return 0;
    }
    Table& table = *m_storage;
    uint64_t freed = 0;
    uint64_t visited = 0;
    uint64_t evicted = 0;
    uint64_t skippedLoading = 0;
    uint64_t skippedPinned = 0;
    const uint64_t passes = (target > 0 && table.lruHead != kCapacity) ? 1u : 0u;
    uint32_t cursor = table.lruHead;
    while (freed < target && cursor != kCapacity) {
        ++visited;
        Slot& slot = table.At(cursor);
        const uint32_t next = slot.lruNext;
        if (!slot.request.generation) {
            cursor = next;
            continue;
        }
        if (slot.loading) {
            ++skippedLoading;
            cursor = next;
            continue;
        }
        if (slot.pin.UseCount() > 1) {
            ++skippedPinned;
            cursor = next;
            continue;
        }
        const auto key = slot.request.key;
        const uint32_t index = slot.request.index;
        if (!table.lookup.TryRemove({key.guid, key.variant})) {
            break;
        }
        LruUnlink(table, index);
        freed += slot.published.size;
        ++evicted;
        slot = Slot{};
        slot.nextFree = table.firstFree;
        table.firstFree = index;
        cursor = next;
    }
    const uint64_t shortfall = (target == UINT64_MAX || freed >= target) ? 0u : (target - freed);
    m_lastReclaim = {passes, visited, evicted, freed, target, shortfall, skippedLoading, skippedPinned};
    return freed;
}
} // namespace nova::asset
