#include "asset_manager.hpp"

#include <string.h>
#if !defined(__EMSCRIPTEN__)
#include <thread>
#endif
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#endif

namespace nova::asset {
namespace {
void CpuRelax() noexcept {
#if defined(__clang__) || defined(__GNUC__)
#if defined(__x86_64__) || defined(__i386__)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
    __asm__ __volatile__("yield");
#endif
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    _mm_pause();
#endif
}

struct Guard {
    explicit Guard(std::atomic<bool>& lock) noexcept : m_lock(lock) {
        uint32_t spins = 0;
        for (;;) {
            if (!m_lock.exchange(true, std::memory_order_acquire)) {
                return;
            }
            while (m_lock.load(std::memory_order_relaxed)) {
                if (spins < 64u) {
                    ++spins;
                    CpuRelax();
                } else {
#if !defined(__EMSCRIPTEN__)
                    std::this_thread::yield();
#else
                    CpuRelax();
#endif
                }
            }
        }
    }
    ~Guard() {
        m_lock.store(false, std::memory_order_release);
    }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
    std::atomic<bool>& m_lock;
};

// Generations never alias between managers. Retire the namespace on exhaustion.
uint32_t Generation() {
    static std::atomic<uint32_t> next{1};
    uint32_t n = next.load(std::memory_order_relaxed);
    while (n && !next.compare_exchange_weak(n, n + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
    }
    return n;
}

#if defined(__clang__) || defined(__GNUC__)
__attribute__((noinline))
#elif defined(_MSC_VER)
__declspec(noinline)
#endif
Error Bad(ErrorCode code, const char* reason) {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)reason;
    return {code, "", ""};
#else
    return {code, "Asset", reason};
#endif
}

uint16_t ReadU16Le(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(uint32_t(p[0]) | (uint32_t(p[1]) << 8u));
}

uint32_t ReadU32Le(const uint8_t* p) noexcept {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8u) | (uint32_t(p[2]) << 16u) | (uint32_t(p[3]) << 24u);
}

bool HasMagic4(Span<const uint8_t> data, const char magic[4]) noexcept {
    return data.Size() >= 4u && memcmp(data.Data(), magic, 4u) == 0;
}

bool IsValidNrg1(Span<const uint8_t> data, uint32_t limit) noexcept {
    if (data.Size() < kNrg1HeaderBytes || memcmp(data.Data(), "NRG1", 4u) != 0) {
        return false;
    }
    const uint32_t w = ReadU16Le(data.Data() + 4u);
    const uint32_t h = ReadU16Le(data.Data() + 6u);
    return w > 0u && h > 0u && w <= limit && h <= limit &&
           uint64_t(w) * uint64_t(h) * 4u + kNrg1HeaderBytes == uint64_t(data.Size());
}

bool IsValidFontMagic(Span<const uint8_t> data) noexcept {
    if (!data.Data() || data.Size() < 12u) {
        return false;
    }
    const uint8_t* p = data.Data();
    const bool ttf = (p[0] == 0x00u && p[1] == 0x01u && p[2] == 0x00u && p[3] == 0x00u);
    return ttf || HasMagic4(data, "OTTO") || HasMagic4(data, "true") || HasMagic4(data, "ttcf") ||
           HasMagic4(data, "wOFF") || HasMagic4(data, "wOF2");
}

uint64_t ReadU64Le(const uint8_t* p) noexcept {
    return uint64_t(ReadU32Le(p)) | (uint64_t(ReadU32Le(p + 4u)) << 32u);
}

bool IsValidNat1(Span<const uint8_t> data, uint32_t limit) noexcept {
    if (data.Size() < 16u || memcmp(data.Data(), "NAT1", 4u) != 0) {
        return false;
    }
    const uint32_t w = ReadU16Le(data.Data() + 4u);
    const uint32_t h = ReadU16Le(data.Data() + 6u);
    const uint32_t premul = ReadU32Le(data.Data() + 8u);
    const uint32_t count = ReadU32Le(data.Data() + 12u);
    if (count == 0u || count > 4096u || premul > 1u || w < 3u || h < 3u || w > limit || h > limit) {
        return false;
    }
    const uint64_t expected = 16ull + uint64_t(count) * 16ull + uint64_t(w) * uint64_t(h) * 4ull;
    if (expected != uint64_t(data.Size())) {
        return false;
    }
    uint64_t prevGuid = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t* t = data.Data() + 16u + size_t(i) * 16u;
        const uint64_t guid = ReadU64Le(t);
        const uint32_t tx = ReadU16Le(t + 8u);
        const uint32_t ty = ReadU16Le(t + 10u);
        const uint32_t tw = ReadU16Le(t + 12u);
        const uint32_t th = ReadU16Le(t + 14u);
        if (guid <= prevGuid || tw == 0u || th == 0u || tx == 0u || ty == 0u || tx + tw >= w || ty + th >= h) {
            return false;
        }
        prevGuid = guid;
    }
    return true;
}

bool IsValidNat2(Span<const uint8_t> data, uint32_t limit) noexcept {
    if (data.Size() < 20u || memcmp(data.Data(), "NAT2", 4u) != 0) {
        return false;
    }
    const uint32_t flags = ReadU32Le(data.Data() + 4u);
    const uint32_t pageCount = ReadU32Le(data.Data() + 8u);
    const uint32_t tileCount = ReadU32Le(data.Data() + 12u);
    const uint32_t reserved = ReadU32Le(data.Data() + 16u);
    if ((flags & ~3u) != 0u || reserved != 0u || pageCount == 0u || pageCount > 64u || tileCount == 0u ||
        tileCount > 4096u) {
        return false;
    }
    const uint64_t pageTableOff = 20ull;
    const uint64_t tileTableOff = pageTableOff + uint64_t(pageCount) * 16ull;
    const uint64_t pixelStart = tileTableOff + uint64_t(tileCount) * 20ull;
    if (pixelStart > uint64_t(data.Size())) {
        return false;
    }
    uint64_t cursor = pixelStart;
    for (uint32_t p = 0u; p < pageCount; ++p) {
        const uint8_t* desc = data.Data() + pageTableOff + size_t(p) * 16u;
        const uint32_t pw = ReadU16Le(desc + 0u);
        const uint32_t ph = ReadU16Le(desc + 2u);
        const uint32_t pOff = ReadU32Le(desc + 4u);
        const uint32_t pBytes = ReadU32Le(desc + 8u);
        const uint32_t pRes = ReadU32Le(desc + 12u);
        if (pRes != 0u || pw < 3u || ph < 3u || pw > limit || ph > limit) {
            return false;
        }
        const uint64_t expectedBytes = uint64_t(pw) * uint64_t(ph) * 4ull;
        if (uint64_t(pOff) != cursor || uint64_t(pBytes) != expectedBytes ||
            expectedBytes > uint64_t(data.Size()) - cursor) {
            return false;
        }
        cursor += expectedBytes;
    }
    if (cursor != uint64_t(data.Size())) {
        return false;
    }
    uint64_t prevGuid = 0u;
    for (uint32_t i = 0u; i < tileCount; ++i) {
        const uint8_t* t = data.Data() + size_t(tileTableOff) + size_t(i) * 20u;
        const uint64_t guid = ReadU64Le(t);
        const uint32_t tx = ReadU16Le(t + 8u);
        const uint32_t ty = ReadU16Le(t + 10u);
        const uint32_t tw = ReadU16Le(t + 12u);
        const uint32_t th = ReadU16Le(t + 14u);
        const uint32_t pageIdx = ReadU16Le(t + 16u);
        const uint32_t tileRes = ReadU16Le(t + 18u);
        if (guid <= prevGuid || tileRes != 0u || pageIdx >= pageCount || tw == 0u || th == 0u || tx == 0u || ty == 0u) {
            return false;
        }
        const uint8_t* pdesc = data.Data() + pageTableOff + size_t(pageIdx) * 16u;
        const uint32_t pw = ReadU16Le(pdesc + 0u);
        const uint32_t ph = ReadU16Le(pdesc + 2u);
        if (tx + tw >= pw || ty + th >= ph) {
            return false;
        }
        const uint32_t tx2 = tx + tw + 2u;
        const uint32_t ty2 = ty + th + 2u;
        for (uint32_t j = 0u; j < i; ++j) {
            const uint8_t* oj = data.Data() + size_t(tileTableOff) + size_t(j) * 20u;
            if (ReadU16Le(oj + 16u) != pageIdx) {
                continue;
            }
            const uint32_t ox = ReadU16Le(oj + 8u);
            const uint32_t ow = ReadU16Le(oj + 12u);
            if (tx < ox + ow + 2u && ox < tx2) {
                const uint32_t oy = ReadU16Le(oj + 10u);
                const uint32_t oh = ReadU16Le(oj + 14u);
                if (ty < oy + oh + 2u && oy < ty2) {
                    return false;
                }
            }
        }
        prevGuid = guid;
    }
    return true;
}

bool IsValidNpf1(Span<const uint8_t> data) noexcept {
    if (data.Size() < 20u || memcmp(data.Data(), "NPF1", 4u) != 0) {
        return false;
    }
    const uint64_t base = ReadU64Le(data.Data() + 4u);
    const uint32_t version = ReadU32Le(data.Data() + 12u);
    const uint32_t count = ReadU32Le(data.Data() + 16u);
    if (version == 0u || count > 4096u) {
        return false;
    }
    size_t offset = 20u;
    uint64_t prevFieldId = 0u;
    for (uint32_t i = 0u; i < count; ++i) {
        if (data.Size() - offset < 14u) {
            return false;
        }
        const uint8_t* p = data.Data() + offset;
        const uint64_t fieldId = ReadU64Le(p);
        const uint8_t tag = p[8];
        const uint8_t overridden = p[9];
        const uint32_t len = ReadU32Le(p + 10u);
        if (fieldId <= prevFieldId || overridden > 1u || (base == 0u && overridden != 0u) ||
            len > data.Size() - offset - 14u) {
            return false;
        }
        const uint8_t* val = p + 14u;
        switch (tag) {
            case 1u: // Boolean
                if (len != 1u || val[0] > 1u) {
                    return false;
                }
                break;
            case 2u: // Integer
                if (len != 8u) {
                    return false;
                }
                break;
            case 3u: // Number (IEEE-754 finite double)
                if (len != 8u || (((ReadU64Le(val) >> 52u) & 0x7FFu) == 0x7FFu)) {
                    return false;
                }
                break;
            case 4u: // Text (UTF-8)
                if (len > 0u && !ValidateUtf8(reinterpret_cast<const char*>(val), len).IsValid()) {
                    return false;
                }
                break;
            default:
                return false;
        }
        prevFieldId = fieldId;
        offset += 14u + size_t(len);
    }
    return offset == data.Size();
}

bool IsAsciiSpace(uint8_t c) noexcept {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

Span<const uint8_t> TrimUtf8Text(Span<const uint8_t> data) noexcept {
    size_t begin = 0u;
    size_t end = data.Size();
    if (end >= 3u && data[0] == 0xEFu && data[1] == 0xBBu && data[2] == 0xBFu) {
        begin = 3u;
    }
    while (begin < end && IsAsciiSpace(data[begin])) {
        ++begin;
    }
    while (end > begin && IsAsciiSpace(data[end - 1u])) {
        --end;
    }
    return {data.Data() + begin, end - begin};
}

bool IsValidUtf8Text(Span<const uint8_t> data) noexcept {
    if (!data.Data() || data.Size() == 0u) {
        return false;
    }
    if (!ValidateUtf8(reinterpret_cast<const char*>(data.Data()), data.Size()).IsValid()) {
        return false;
    }
    for (size_t i = 0u; i < data.Size(); ++i) {
        const uint8_t b = data[i];
        if (b < 0x20u && b != '\t' && b != '\n' && b != '\r') {
            return false;
        }
    }
    return true;
}

bool IsValidJsonText(Span<const uint8_t> data) noexcept {
    if (!IsValidUtf8Text(data)) {
        return false;
    }
    const auto trimmed = TrimUtf8Text(data);
    if (trimmed.Size() < 2u) {
        return false;
    }
    return (trimmed[0] == '{' && trimmed[trimmed.Size() - 1u] == '}') ||
           (trimmed[0] == '[' && trimmed[trimmed.Size() - 1u] == ']');
}

bool IsValidRmlText(Span<const uint8_t> data) noexcept {
    if (!IsValidUtf8Text(data)) {
        return false;
    }
    const auto trimmed = TrimUtf8Text(data);
    return trimmed.Size() >= 3u && trimmed[0] == '<' && trimmed[trimmed.Size() - 1u] == '>';
}

bool IsValidRcssText(Span<const uint8_t> data) noexcept {
    if (!IsValidUtf8Text(data)) {
        return false;
    }
    const auto trimmed = TrimUtf8Text(data);
    if (trimmed.Size() == 0u) {
        return false;
    }
    if (trimmed.Size() >= 4u && memcmp(trimmed.Data(), "NUS", 3u) == 0 && trimmed[3] != '1') {
        return false;
    }
    bool hasOpenBrace = false;
    bool hasCloseBrace = false;
    bool hasDirectiveOrComment = false;
    for (size_t i = 0u; i < trimmed.Size(); ++i) {
        if (trimmed[i] == '{') {
            hasOpenBrace = true;
        } else if (trimmed[i] == '}') {
            hasCloseBrace = true;
        } else if (trimmed[i] == '@' || (trimmed[i] == '/' && i + 1u < trimmed.Size() && trimmed[i + 1u] == '*')) {
            hasDirectiveOrComment = true;
        }
    }
    return (hasOpenBrace && hasCloseBrace) || hasDirectiveOrComment;
}

bool IsValidDasText(Span<const uint8_t> data) noexcept {
    if (!IsValidUtf8Text(data)) {
        return false;
    }
    const auto trimmed = TrimUtf8Text(data);
    if (trimmed.Size() == 0u) {
        return false;
    }
    if (trimmed.Size() >= 4u && memcmp(trimmed.Data(), "NSR", 3u) == 0 && trimmed[3] != '1') {
        return false;
    }
    return true;
}
} // namespace

bool DefaultValidateContent(AssetType type, Span<const uint8_t> data, uint32_t limit) noexcept {
    if (!data.Data() || data.Size() == 0u) {
        return false;
    }
    switch (type) {
        case AssetType::Texture:
            return IsValidNrg1(data, limit) || IsValidNat1(data, limit) || IsValidNat2(data, limit);
        case AssetType::Blob:
            if (HasMagic4(data, "NBL1")) {
                return data.Size() > 4u;
            }
            return IsValidNat1(data, limit) || IsValidNat2(data, limit) || IsValidNpf1(data) ||
                   IsValidJsonText(data) || IsValidFontMagic(data);
        case AssetType::Scene:
            if (HasMagic4(data, "NSC1")) {
                return data.Size() > 4u;
            }
            return IsValidJsonText(data);
        case AssetType::Script:
            if (HasMagic4(data, "NSR1")) {
                return data.Size() > 4u;
            }
            return IsValidDasText(data);
        case AssetType::UIDocument:
            if (HasMagic4(data, "NUI1")) {
                return data.Size() > 4u;
            }
            return IsValidRmlText(data);
        case AssetType::UIStyle:
            if (HasMagic4(data, "NUS1")) {
                return data.Size() > 4u;
            }
            return IsValidRcssText(data);
    }
    return false;
}

Result<uint32_t> AssetManager::AcquireReaderSet() {
    Table& table = *m_storage;
    if (table.firstFreeReaderSet != kInvalidReaderSet) {
        const uint32_t idx = table.firstFreeReaderSet;
        ReaderSet& set = table.readerPool.Data()[idx];
        table.firstFreeReaderSet = set.nextFree;
        set = ReaderSet{};
        return idx;
    }
    const size_t size = table.readerPool.Size();
    if (size == table.readerPool.Capacity()) {
        const size_t nextCap = size ? size * 2u : 8u;
        if (!table.readerPool.Reserve(nextCap)) {
            return Bad(ErrorCode::OutOfMemory, "reader pool");
        }
    }
    if (!table.readerPool.TryEmplaceBack()) {
        return Bad(ErrorCode::OutOfMemory, "reader pool");
    }
    return uint32_t(size);
}

void AssetManager::ReleaseReaderSet(uint32_t& readerSetIndex) {
    if (!m_storage || readerSetIndex == kInvalidReaderSet) {
        return;
    }
    Table& table = *m_storage;
    ReaderSet& set = table.readerPool.Data()[readerSetIndex];
    set = ReaderSet{};
    set.nextFree = table.firstFreeReaderSet;
    table.firstFreeReaderSet = readerSetIndex;
    readerSetIndex = kInvalidReaderSet;
}

uint64_t AssetManager::EffectivePinnedCap() const noexcept {
    if (m_limits.maxPinnedBytes > 0u && m_limits.totalBudgetBytes > 0u) {
        return m_limits.maxPinnedBytes < m_limits.totalBudgetBytes ? m_limits.maxPinnedBytes : m_limits.totalBudgetBytes;
    }
    if (m_limits.maxPinnedBytes > 0u) {
        return m_limits.maxPinnedBytes;
    }
    if (m_limits.totalBudgetBytes > 0u) {
        return m_limits.totalBudgetBytes;
    }
    return UINT64_MAX;
}

uint32_t AssetManager::DesiredSlotPinnedCharge(const Slot& slot) noexcept {
    if (slot.tier != AssetResidencyTier::Pinned) {
        return 0u;
    }
    uint32_t charge = slot.live ? slot.published.size : 0u;
    if (slot.loading && slot.expected.size > charge) {
        charge = slot.expected.size;
    }
    if (slot.reloading && slot.reloadExpected.size > charge) {
        charge = slot.reloadExpected.size;
    }
    return charge;
}

Error AssetManager::TryReservePinnedCharge(Table& table, Slot& slot, uint32_t desiredCharge) noexcept {
    if (desiredCharge <= slot.pinnedCharge) {
        table.totalTierPinnedBytes -= uint64_t(slot.pinnedCharge - desiredCharge);
        slot.pinnedCharge = desiredCharge;
        return {};
    }
    const uint64_t delta = uint64_t(desiredCharge - slot.pinnedCharge);
    const uint64_t cap = EffectivePinnedCap();
    if (table.totalTierPinnedBytes > cap || delta > cap - table.totalTierPinnedBytes) {
        return Bad(ErrorCode::OutOfCapacity, "pinned budget exceeded");
    }
    table.totalTierPinnedBytes += delta;
    slot.pinnedCharge = desiredCharge;
    return {};
}

void AssetManager::SyncSlotPinnedCharge(Table& table, Slot& slot) noexcept {
    const uint32_t desired = DesiredSlotPinnedCharge(slot);
    if (desired > slot.pinnedCharge) {
        table.totalTierPinnedBytes += uint64_t(desired - slot.pinnedCharge);
    } else if (desired < slot.pinnedCharge) {
        table.totalTierPinnedBytes -= uint64_t(slot.pinnedCharge - desired);
    }
    slot.pinnedCharge = desired;
}

void AssetManager::RecordPublishStats(Table& table, AssetType type, bool hadLive, uint32_t oldSize,
                                      uint32_t newSize) noexcept {
    const uint32_t typeIdx = static_cast<uint32_t>(type);
    if (typeIdx < kAssetTypeCount) {
        auto& cat = table.categoryStats[typeIdx];
        if (!hadLive) {
            ++cat.liveCount;
        }
        cat.residentBytes = cat.residentBytes - uint64_t(oldSize) + uint64_t(newSize);
        if (cat.residentBytes > cat.peakBytes) {
            cat.peakBytes = cat.residentBytes;
        }
    }
    table.totalResidentBytes = table.totalResidentBytes - uint64_t(oldSize) + uint64_t(newSize);
    if (table.totalResidentBytes > table.totalPeakBytes) {
        table.totalPeakBytes = table.totalResidentBytes;
    }
}

Result<AssetManager::Start> AssetManager::Subscribe(AssetKey key, Content content) {
    PendingRelease retiredCandidate{*this};
    Result<Start> out = Bad(ErrorCode::InternalError, "uninitialized");
    {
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
        if (m_limits.totalBudgetBytes > 0u && uint64_t(content.size) > m_limits.totalBudgetBytes) {
            return Bad(ErrorCode::OutOfCapacity, "residency budget exceeded");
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
        // Preserve high-water mark: never allow an older version to supersede expected.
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
        if (existing && slot.reloading) {
            return Bad(ErrorCode::InvalidState, "asset reload in progress");
        }
        const bool start = !slot.loading || slot.expected != content;
        if (start) {
            if (existing && slot.tier == AssetResidencyTier::Pinned) {
                const uint32_t liveSize = slot.live ? slot.published.size : 0u;
                const uint32_t desiredPin = content.size > liveSize ? content.size : liveSize;
                if (desiredPin > slot.pinnedCharge) {
                    const uint64_t delta = uint64_t(desiredPin - slot.pinnedCharge);
                    const uint64_t cap = EffectivePinnedCap();
                    if (table.totalTierPinnedBytes > cap || delta > cap - table.totalTierPinnedBytes) {
                        return Bad(ErrorCode::OutOfCapacity, "pinned budget exceeded");
                    }
                }
            }
            const uint32_t generation = slot.request.generation ? slot.request.generation : Generation();
            if (!generation) {
                return Bad(ErrorCode::OutOfCapacity, "generation exhausted");
            }
            uint32_t newReaderSet = kInvalidReaderSet;
            if (slot.readerSet == kInvalidReaderSet) {
                auto rs = AcquireReaderSet();
                if (!rs) {
                    return rs.GetError();
                }
                newReaderSet = rs.Value();
            }
            if (!existing) {
                // Publish the new identity only after all per-slot allocations succeeded.
                if (table.lookup.TryInsert(identity, index) != decltype(table.lookup)::MapStatus::Ok) {
                    ReleaseReaderSet(newReaderSet);
                    return Bad(ErrorCode::OutOfMemory, "asset index");
                }
                if (reuse) {
                    table.firstFree = slot.nextFree;
                } else {
                    ++table.count;
                }
            }
            if (slot.readerSet != kInvalidReaderSet) {
                // Reuse existing readerSet slot cleanly after stopping prior load.
                const uint32_t keepSet = slot.readerSet;
                slot.readerSet = kInvalidReaderSet;
                Stop(slot, ErrorCode::Ok, retiredCandidate);
                table.readerPool.Data()[keepSet] = ReaderSet{};
                slot.readerSet = keepSet;
            } else {
                Stop(slot, ErrorCode::Ok, retiredCandidate);
                slot.readerSet = newReaderSet;
            }
            slot.request = {m_domain, key, content.version, ++m_sequence, index, generation};
            slot.expected = content;
            slot.loading = true;
            SyncSlotPinnedCharge(table, slot);
        }
        ReaderSet& readers = table.readerPool.Data()[slot.readerSet];
        uint64_t* freeReader = nullptr;
        for (auto& reader : readers.ids) {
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
        out = Start{{slot.request, *freeReader}, start};
    }
    return out;
}

bool ReadLease::Payload::CopyBytes(Span<const uint8_t> source) noexcept {
    // The validated u32-sized candidate never grows. Retain the trailing
    // zero and own its exact allocation so rejection can be retried.
    size_t capacity = 0;
    if (data || !CheckAddSize(source.Size(), 1u, capacity)) return false;
    data = static_cast<uint8_t*>(allocator.AllocateRaw(capacity, 1u));
    if (!data) return false;
    size = static_cast<uint32_t>(source.Size());
    memcpy(data, source.Data(), size);
    data[size] = 0;
    return true;
}

bool ReadLease::Payload::TryReleaseBytes() noexcept {
    if (data && !allocator.DeallocateRaw(data, static_cast<size_t>(size) + 1u, 1u)) return false;
    data = nullptr;
    return true;
}

ReadLease::Payload::~Payload() {
    if (data) (void)TryReleaseBytes();
}

AssetManager::Table::~Table() {
    // The allocator may have recovered since the last cancellation. Drop
    // detached nodes iteratively even when a whole batch was rejected.
    while (pendingReturns) {
        auto item = std::move(pendingReturns);
        pendingReturns = std::move(item->nextRetired);
    }
}

AssetManager::PendingRelease::~PendingRelease() {
    if (payload) owner.ReleaseCandidate(std::move(payload));
}

bool AssetManager::ReleaseCandidate(Shared<ReadLease::Payload> payload) {
    const uint32_t size = payload->size;
    if (!payload->TryReleaseBytes()) {
        Guard guard(m_lock);
        payload->nextRetired = std::move(m_storage->pendingReturns);
        m_storage->pendingReturns = std::move(payload);
        return false;
    }
    payload = {};
    Guard guard(m_lock);
    m_pending -= size;
    return true;
}

Result<void> AssetManager::RetryPendingReleases() {
    Shared<ReadLease::Payload> batch;
    {
        Guard guard(m_lock);
        if (!m_storage) return Bad(ErrorCode::InvalidState, "registry unavailable");
        batch = std::move(m_storage->pendingReturns);
    }
    bool rejected = false;
    while (batch) {
        auto item = std::move(batch);
        batch = std::move(item->nextRetired);
        if (!ReleaseCandidate(std::move(item))) rejected = true;
    }
    if (rejected) return Bad(ErrorCode::InvalidState, "staging release rejected");
    return {};
}

void AssetManager::Stop(Slot& s, ErrorCode error, PendingRelease& retiredCandidate) {
    if (s.candidate) {
        retiredCandidate.payload = std::move(s.candidate);
    }
    ReleaseReaderSet(s.readerSet);
    s.loading = false;
    s.completing = false;
    s.error = error;
    if (m_storage) {
        SyncSlotPinnedCharge(*m_storage, s);
    }
}

AssetManager::Slot* AssetManager::Pending(LoadTicket t) {
    if (!m_storage || t.index >= m_storage->count) {
        return nullptr;
    }
    Slot& s = m_storage->At(t.index);
    return s.loading && s.request == t ? &s : nullptr;
}

Result<void> AssetManager::Cancel(Subscription sub) {
    PendingRelease retiredCandidate{*this};
    Result<void> res{};
    {
        Guard guard(m_lock);
        Slot* s = Pending(sub.ticket);
        if (!s || !sub.reader || s->readerSet == kInvalidReaderSet) {
            return Bad(ErrorCode::StaleLease, "read ended");
        }
        ReaderSet& readers = m_storage->readerPool.Data()[s->readerSet];
        bool found = false;
        bool others = false;
        for (auto& id : readers.ids) {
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
            Stop(*s, ErrorCode::Canceled, retiredCandidate);
        }
    }
    return res;
}

Result<void> AssetManager::Fail(LoadTicket t, ErrorCode error) {
    PendingRelease retiredCandidate{*this};
    {
        Guard guard(m_lock);
        Slot* s = Pending(t);
        if (!s || s->candidate || s->completing) {
            return Bad(ErrorCode::StaleLease, "late failure");
        }
        if (error == ErrorCode::Ok) {
            return Bad(ErrorCode::InvalidArgument, "missing failure");
        }
        Stop(*s, error, retiredCandidate);
    }
    return {};
}

Result<void> AssetManager::Complete(LoadTicket t, Span<const uint8_t> bytes) {
    Content expected{};
    PendingRelease retiredCandidate{*this};
    {
        Guard guard(m_lock);
        Slot* s = Pending(t);
        if (!s || s->candidate || s->completing) {
            return Bad(ErrorCode::StaleLease, "late completion");
        }
        expected = s->expected;
        if (!bytes.Data() || bytes.Size() != expected.size) {
            Stop(*s, ErrorCode::IncompatibleContent, retiredCandidate);
            return Bad(ErrorCode::IncompatibleContent, "candidate rejected");
        }
        if (m_pending > m_limits.pendingBytes || expected.size > m_limits.pendingBytes - m_pending) {
            Stop(*s, ErrorCode::OutOfCapacity, retiredCandidate);
            return Bad(ErrorCode::OutOfCapacity, "candidate rejected");
        }
        if (m_limits.totalBudgetBytes > 0u) {
            const uint64_t retiredNow = m_storage->retiredBytes->load(std::memory_order_relaxed);
            const uint64_t currentUsed = m_storage->totalResidentBytes + retiredNow + m_pending;
            if (currentUsed > m_limits.totalBudgetBytes ||
                uint64_t(expected.size) > m_limits.totalBudgetBytes - currentUsed) {
                Stop(*s, ErrorCode::OutOfCapacity, retiredCandidate);
                return Bad(ErrorCode::OutOfCapacity, "residency budget exceeded");
            }
        }
        m_pending += expected.size;
        s->completing = true;
    }
    // No IO, decoding, hashing or allocation while holding the registry lock.
    ErrorCode code = ErrorCode::Ok;
    Shared<ReadLease::Payload> candidate;
    const bool contentValid = m_validator.validate
                                  ? m_validator.validate(m_validator.context, t.key.type, bytes, m_limits.maxDimension)
                                  : DefaultValidateContent(t.key.type, bytes, m_limits.maxDimension);
    if (!contentValid || Fnv1a64(bytes.Data(), bytes.Size()) != expected.digest) {
        code = ErrorCode::IncompatibleContent;
    } else {
        candidate = MakeShared<ReadLease::Payload>(m_allocator, m_allocator, t);
        if (!candidate || !candidate->CopyBytes(bytes)) {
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
            Stop(*s, code, retiredCandidate);
            return Bad(code, "candidate rejected");
        } else {
            s->completing = false;
            s->candidate = std::move(candidate);
            return {};
        }
    }
    retiredCandidate.payload = std::move(candidate);
    return Bad(ErrorCode::StaleLease, "completion superseded");
}

Result<void> AssetManager::Publish(LoadTicket t) {
    Shared<ReadLease::Payload> retiredLive;
    PendingRelease retiredCandidate{*this};
    {
        Guard guard(m_lock);
        Slot* s = Pending(t);
        if (!s || !s->candidate) {
            return Bad(ErrorCode::StaleLease, "no matching candidate");
        }
        retiredLive = std::move(s->live);
        const bool hadLive = bool(retiredLive);
        const uint32_t oldSize = hadLive ? s->published.size : 0u;
        if (retiredLive && retiredLive.UseCount() > 1) {
            // One charge per immutable version, regardless of the number of leases.
            auto& charge = retiredLive->retired;
            charge.size = s->published.size;
            charge.counter = m_storage->retiredBytes;
            charge.counter->fetch_add(charge.size, std::memory_order_relaxed);
        }
        s->live = std::move(s->candidate);
        m_pending -= s->expected.size;
        RecordPublishStats(*m_storage, s->request.key.type, hadLive, oldSize, s->expected.size);
        s->published = s->expected;
        Touch(*m_storage, t.index);
        Stop(*s, ErrorCode::Ok, retiredCandidate);
    }
    // Destroy replaced live payload strictly outside m_lock.
    retiredLive = {};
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

Result<Shared<uint8_t>> AssetManager::PinTextureSlot(AssetHandle<Texture> h) {
    Guard guard(m_lock);
    auto check = Check(h.index, h.generation, AssetType::Texture);
    if (!check.IsOk()) {
        return check;
    }
    Slot& s = m_storage->At(h.index);
    if (!s.pin) {
        s.pin = MakeShared<uint8_t>(m_allocator, uint8_t{0});
        if (!s.pin) {
            return Bad(ErrorCode::OutOfMemory, "asset pin");
        }
    }
    return s.pin;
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
    return lease;
}

Result<ReadLease> AssetManager::Acquire(AssetKey key) {
    Guard guard(m_lock);
    if (!m_storage || !key.guid || key.type > AssetType::UIStyle) {
        return Bad(ErrorCode::InvalidHandle, "unknown asset key");
    }
    const auto* found = m_storage->lookup.Find({key.guid, key.variant});
    if (!found) {
        return Bad(ErrorCode::InvalidHandle, "unknown asset key");
    }
    Slot& s = m_storage->At(*found);
    if (s.request.key.type != key.type) {
        return Bad(ErrorCode::IncompatibleContent, "wrong asset type");
    }
    if (!s.live) {
        return Bad(ErrorCode::InvalidState, "not published");
    }
    Touch(*m_storage, *found);
    ReadLease lease;
    lease.m_payload = s.live;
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
                  bool(s.candidate) || bool(s.reloadCandidate)};
}

Result<Status> AssetManager::Inspect(AssetKey key) {
    Guard guard(m_lock);
    if (!m_storage || !key.guid || key.type > AssetType::UIStyle) {
        return Bad(ErrorCode::InvalidHandle, "unknown asset key");
    }
    const auto* found = m_storage->lookup.Find({key.guid, key.variant});
    if (!found) {
        return Bad(ErrorCode::InvalidHandle, "unknown asset key");
    }
    const Slot& s = m_storage->At(*found);
    if (s.request.key.type != key.type) {
        return Bad(ErrorCode::IncompatibleContent, "wrong asset type");
    }
    return Status{s.live ? State::Loaded : (s.loading ? State::Loading : State::Failed), s.published.version, s.error,
                  bool(s.candidate) || bool(s.reloadCandidate)};
}

Result<void> AssetManager::SetResidencyTierSlot(uint32_t index, uint32_t generation, AssetType type,
                                                AssetResidencyTier tier) {
    if (tier > AssetResidencyTier::Pinned) {
        return Bad(ErrorCode::InvalidArgument, "invalid residency tier");
    }
    Guard guard(m_lock);
    auto check = Check(index, generation, type);
    if (!check.IsOk()) {
        return check;
    }
    Table& table = *m_storage;
    Slot& slot = table.At(index);
    if (slot.tier == tier) {
        return {};
    }
    if (tier == AssetResidencyTier::Pinned) {
        if (!slot.live && !slot.loading && !slot.reloading) {
            return Bad(ErrorCode::InvalidState, "cannot pin unloaded asset");
        }
        uint32_t desiredCharge = slot.live ? slot.published.size : 0u;
        if (slot.loading && slot.expected.size > desiredCharge) {
            desiredCharge = slot.expected.size;
        }
        if (slot.reloading && slot.reloadExpected.size > desiredCharge) {
            desiredCharge = slot.reloadExpected.size;
        }
        const auto reserveErr = TryReservePinnedCharge(table, slot, desiredCharge);
        if (!reserveErr.IsOk()) {
            return reserveErr;
        }
        slot.tier = tier;
        Touch(table, index);
        return {};
    }
    slot.tier = tier;
    SyncSlotPinnedCharge(table, slot);
    Touch(table, index);
    return {};
}

Result<void> AssetManager::SetAssetResidencyTier(AssetKey key, AssetResidencyTier tier) {
    if (tier > AssetResidencyTier::Pinned) {
        return Bad(ErrorCode::InvalidArgument, "invalid residency tier");
    }
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0u;
    {
        Guard guard(m_lock);
        if (!m_storage || !key.guid || key.type > AssetType::UIStyle) {
            return Bad(ErrorCode::InvalidHandle, "unknown asset key");
        }
        const auto* found = m_storage->lookup.Find({key.guid, key.variant});
        if (!found) {
            return Bad(ErrorCode::InvalidHandle, "unknown asset key");
        }
        const Slot& slot = m_storage->At(*found);
        if (slot.request.key.type != key.type) {
            return Bad(ErrorCode::IncompatibleContent, "wrong asset type");
        }
        index = *found;
        generation = slot.request.generation;
    }
    return SetResidencyTierSlot(index, generation, key.type, tier);
}

Result<AssetResidencyTier> AssetManager::GetResidencyTierSlot(uint32_t index, uint32_t generation, AssetType type) {
    Guard guard(m_lock);
    auto check = Check(index, generation, type);
    if (!check.IsOk()) {
        return check;
    }
    return m_storage->At(index).tier;
}

Result<AssetResidencyTier> AssetManager::GetAssetResidencyTier(AssetKey key) {
    Guard guard(m_lock);
    if (!m_storage || !key.guid || key.type > AssetType::UIStyle) {
        return Bad(ErrorCode::InvalidHandle, "unknown asset key");
    }
    const auto* found = m_storage->lookup.Find({key.guid, key.variant});
    if (!found) {
        return Bad(ErrorCode::InvalidHandle, "unknown asset key");
    }
    const Slot& slot = m_storage->At(*found);
    if (slot.request.key.type != key.type) {
        return Bad(ErrorCode::IncompatibleContent, "wrong asset type");
    }
    return slot.tier;
}

Result<ReloadTransaction> AssetManager::BeginReloadSlot(uint32_t index, uint32_t generation, AssetType type,
                                                        Span<const uint8_t> bytes, AssetVersion nextVersion) {
    if (!bytes.Data() || bytes.Size() == 0u || bytes.Size() > UINT32_MAX) {
        return Bad(ErrorCode::InvalidArgument, "reload payload empty");
    }
    const uint32_t newSize = static_cast<uint32_t>(bytes.Size());
    LoadTicket reloadTicket{};
    AssetVersion baseVersion = 0u;
    AssetVersion targetVersion = 0u;
    {
        Guard guard(m_lock);
        auto check = Check(index, generation, type);
        if (!check.IsOk()) {
            return check;
        }
        if (newSize > m_limits.maxBytes || m_sequence == UINT64_MAX) {
            return Bad(ErrorCode::OutOfCapacity, "reload limits");
        }
        Table& table = *m_storage;
        Slot& slot = table.At(index);
        if (!slot.live) {
            return Bad(ErrorCode::InvalidState, "asset not live");
        }
        if (slot.loading || slot.completing || slot.reloading || slot.reloadCompleting) {
            return Bad(ErrorCode::InvalidState, "asset busy");
        }
        baseVersion = slot.published.version;
        const AssetVersion highWater =
            slot.published.version > slot.expected.version ? slot.published.version : slot.expected.version;
        if (nextVersion == 0u) {
            if (highWater == UINT64_MAX) {
                return Bad(ErrorCode::OutOfCapacity, "version exhausted");
            }
            targetVersion = highWater + 1u;
        } else {
            if (nextVersion <= highWater) {
                return Bad(ErrorCode::StaleLease, "reload version regressed");
            }
            targetVersion = nextVersion;
        }
        if (m_pending > m_limits.pendingBytes || newSize > m_limits.pendingBytes - m_pending) {
            return Bad(ErrorCode::OutOfCapacity, "staging budget exceeded");
        }
        if (m_limits.totalBudgetBytes > 0u) {
            const uint64_t retiredNow = table.retiredBytes->load(std::memory_order_relaxed);
            const uint64_t currentUsed = table.totalResidentBytes + retiredNow + m_pending;
            if (currentUsed > m_limits.totalBudgetBytes ||
                uint64_t(newSize) > m_limits.totalBudgetBytes - currentUsed) {
                return Bad(ErrorCode::OutOfCapacity, "residency budget exceeded");
            }
        }
        if (slot.tier == AssetResidencyTier::Pinned) {
            const uint32_t desiredPin = slot.published.size > newSize ? slot.published.size : newSize;
            const auto pinErr = TryReservePinnedCharge(table, slot, desiredPin);
            if (!pinErr.IsOk()) {
                return pinErr;
            }
        }
        m_pending += newSize;
        reloadTicket = {m_domain, slot.request.key, targetVersion, ++m_sequence, index, generation};
        slot.reloading = true;
        slot.reloadCompleting = true;
        slot.reloadTicket = reloadTicket;
        slot.reloadExpected = {targetVersion, newSize, 0u};
    }

    // Validate, hash, and copy staged reload bytes strictly outside m_lock.
    ErrorCode code = ErrorCode::Ok;
    uint64_t digest = 0u;
    Shared<ReadLease::Payload> staged;
    const bool contentValid = m_validator.validate
                                  ? m_validator.validate(m_validator.context, type, bytes, m_limits.maxDimension)
                                  : DefaultValidateContent(type, bytes, m_limits.maxDimension);
    if (!contentValid) {
        code = ErrorCode::IncompatibleContent;
    } else {
        digest = Fnv1a64(bytes.Data(), bytes.Size());
        staged = MakeShared<ReadLease::Payload>(m_allocator, m_allocator, reloadTicket);
        if (!staged || !staged->CopyBytes(bytes)) {
            staged = {};
            code = ErrorCode::OutOfMemory;
        }
    }

    {
        Guard guard(m_lock);
        Table& table = *m_storage;
        Slot& slot = table.At(index);
        if (code != ErrorCode::Ok) {
            m_pending -= newSize;
            slot.reloading = false;
            slot.reloadCompleting = false;
            slot.reloadTicket = {};
            slot.reloadExpected = {};
            SyncSlotPinnedCharge(table, slot);
            return Bad(code, "reload staging rejected");
        }
        slot.reloadCompleting = false;
        slot.reloadExpected.digest = digest;
        slot.reloadCandidate = std::move(staged);
        SyncSlotPinnedCharge(table, slot);
    }
    return ReloadTransaction{reloadTicket, baseVersion, targetVersion, newSize};
}

Result<ReloadTransaction> AssetManager::BeginAssetReload(AssetKey key, Span<const uint8_t> bytes,
                                                         AssetVersion nextVersion) {
    uint32_t index = UINT32_MAX;
    uint32_t generation = 0u;
    {
        Guard guard(m_lock);
        if (!m_storage || !key.guid || key.type > AssetType::UIStyle) {
            return Bad(ErrorCode::InvalidHandle, "unknown asset key");
        }
        const auto* found = m_storage->lookup.Find({key.guid, key.variant});
        if (!found) {
            return Bad(ErrorCode::InvalidHandle, "unknown asset key");
        }
        const Slot& slot = m_storage->At(*found);
        if (slot.request.key.type != key.type) {
            return Bad(ErrorCode::IncompatibleContent, "wrong asset type");
        }
        index = *found;
        generation = slot.request.generation;
    }
    return BeginReloadSlot(index, generation, key.type, bytes, nextVersion);
}

Result<AssetVersion> AssetManager::CommitAssetReload(const ReloadTransaction& tx) {
    Shared<ReadLease::Payload> retiredLive;
    AssetVersion committedVersion = 0u;
    {
        Guard guard(m_lock);
        if (!m_storage || !tx.IsValid() || tx.ticket.index >= m_storage->count) {
            return Bad(ErrorCode::StaleLease, "stale reload transaction");
        }
        Table& table = *m_storage;
        Slot& slot = table.At(tx.ticket.index);
        if (!slot.reloading || slot.reloadCompleting || !slot.reloadCandidate || !slot.live ||
            slot.request.generation != tx.ticket.generation || slot.reloadTicket != tx.ticket ||
            slot.published.version != tx.baseVersion) {
            return Bad(ErrorCode::StaleLease, "stale reload transaction");
        }
        retiredLive = std::move(slot.live);
        const uint32_t oldSize = slot.published.size;
        if (retiredLive && retiredLive.UseCount() > 1) {
            auto& charge = retiredLive->retired;
            charge.size = oldSize;
            charge.counter = table.retiredBytes;
            charge.counter->fetch_add(charge.size, std::memory_order_relaxed);
        }
        const uint32_t newSize = slot.reloadExpected.size;
        slot.live = std::move(slot.reloadCandidate);
        m_pending -= newSize;
        RecordPublishStats(table, slot.request.key.type, true, oldSize, newSize);
        slot.published = slot.reloadExpected;
        if (slot.reloadExpected.version > slot.expected.version) {
            slot.expected = slot.reloadExpected;
        }
        slot.request.version = slot.published.version;
        slot.request.sequence = slot.reloadTicket.sequence;
        slot.reloading = false;
        slot.reloadCompleting = false;
        slot.reloadTicket = {};
        slot.reloadExpected = {};
        slot.error = ErrorCode::Ok;
        SyncSlotPinnedCharge(table, slot);
        Touch(table, tx.ticket.index);
        committedVersion = slot.published.version;
    }
    // Destroy replaced live payload strictly outside m_lock.
    retiredLive = {};
    return committedVersion;
}

Result<void> AssetManager::RollbackAssetReload(const ReloadTransaction& tx) {
    PendingRelease retiredCandidate{*this};
    {
        Guard guard(m_lock);
        if (!m_storage || !tx.IsValid() || tx.ticket.index >= m_storage->count) {
            return Bad(ErrorCode::StaleLease, "stale reload transaction");
        }
        Table& table = *m_storage;
        Slot& slot = table.At(tx.ticket.index);
        if (!slot.reloading || slot.reloadCompleting || !slot.reloadCandidate ||
            slot.request.generation != tx.ticket.generation || slot.reloadTicket != tx.ticket) {
            return Bad(ErrorCode::StaleLease, "stale reload transaction");
        }
        retiredCandidate.payload = std::move(slot.reloadCandidate);
        slot.reloading = false;
        slot.reloadCompleting = false;
        slot.reloadTicket = {};
        slot.reloadExpected = {};
        SyncSlotPinnedCharge(table, slot);
    }
    return {};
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
    const uint32_t tier = slot.lruTier < kTierCount ? uint32_t(slot.lruTier) : 0u;
    if (slot.lruPrev != kCapacity) {
        table.At(slot.lruPrev).lruNext = slot.lruNext;
    } else {
        table.lruHead[tier] = slot.lruNext;
    }
    if (slot.lruNext != kCapacity) {
        table.At(slot.lruNext).lruPrev = slot.lruPrev;
    } else {
        table.lruTail[tier] = slot.lruPrev;
    }
    slot.lruPrev = kCapacity;
    slot.lruNext = kCapacity;
    slot.inLru = false;
}

void AssetManager::Touch(Table& table, uint32_t index) {
    Slot& slot = table.At(index);
    const uint32_t targetTier =
        static_cast<uint32_t>(slot.tier) < kTierCount ? static_cast<uint32_t>(slot.tier) : 0u;
    if (slot.inLru) {
        if (slot.lruTier == targetTier && table.lruTail[targetTier] == index) {
            return;
        }
        LruUnlink(table, index);
    }
    slot.lruPrev = table.lruTail[targetTier];
    slot.lruNext = kCapacity;
    if (table.lruTail[targetTier] != kCapacity) {
        table.At(table.lruTail[targetTier]).lruNext = index;
    } else {
        table.lruHead[targetTier] = index;
    }
    table.lruTail[targetTier] = index;
    slot.lruTier = static_cast<uint8_t>(targetTier);
    slot.inLru = true;
}

uint32_t AssetManager::PendingBytes() {
    Guard guard(m_lock);
    return m_pending;
}

Result<void> AssetManager::ConfigureBudgets(uint64_t totalBudgetBytes, uint64_t maxPinnedBytes, uint32_t maxBytes,
                                            uint32_t pendingBytes) {
    Guard guard(m_lock);
    if (!m_storage) {
        return Bad(ErrorCode::InvalidState, "registry unavailable");
    }
    if (totalBudgetBytes > 0u && maxPinnedBytes > totalBudgetBytes) {
        return Bad(ErrorCode::InvalidArgument, "maxPinnedBytes exceeds totalBudgetBytes");
    }
    const uint32_t nextMaxBytes = maxBytes != 0u ? maxBytes : m_limits.maxBytes;
    const uint32_t nextPendingBytes = pendingBytes != 0u ? pendingBytes : m_limits.pendingBytes;
    if (m_pending > nextPendingBytes) {
        return Bad(ErrorCode::OutOfCapacity, "pending staging exceeds requested cap");
    }
    const Table& table = *m_storage;
    const uint64_t retiredNow = table.retiredBytes->load(std::memory_order_relaxed);
    const uint64_t used = table.totalResidentBytes + retiredNow + m_pending;
    if (totalBudgetBytes > 0u && used > totalBudgetBytes) {
        return Bad(ErrorCode::OutOfCapacity, "current residency exceeds requested budget");
    }
    uint64_t nextEffectivePinned = UINT64_MAX;
    if (maxPinnedBytes > 0u && totalBudgetBytes > 0u) {
        nextEffectivePinned = maxPinnedBytes < totalBudgetBytes ? maxPinnedBytes : totalBudgetBytes;
    } else if (maxPinnedBytes > 0u) {
        nextEffectivePinned = maxPinnedBytes;
    } else if (totalBudgetBytes > 0u) {
        nextEffectivePinned = totalBudgetBytes;
    }
    if (table.totalTierPinnedBytes > nextEffectivePinned) {
        return Bad(ErrorCode::OutOfCapacity, "current pinned residency exceeds requested cap");
    }
    m_limits.totalBudgetBytes = totalBudgetBytes;
    m_limits.maxPinnedBytes = maxPinnedBytes;
    m_limits.maxBytes = nextMaxBytes;
    m_limits.pendingBytes = nextPendingBytes;
    return {};
}

Limits AssetManager::CurrentLimits() {
    Guard guard(m_lock);
    return m_limits;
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
    report.retiredLeaseBytes = table.retiredBytes->load(std::memory_order_relaxed);
    report.leasedPinnedBytes = report.retiredLeaseBytes;
    report.pageTableBytes = sizeof(Table) + table.readerPool.Capacity() * sizeof(ReaderSet);
    constexpr uint32_t kPageCount = kCapacity / kPageSize;
    for (uint32_t p = 0; p < kPageCount; ++p) {
        if (table.pages[p]) {
            ++report.allocatedPages;
            report.pageTableBytes += sizeof(Page);
        }
    }
    for (uint32_t tier = 0u; tier < kTierCount; ++tier) {
        uint32_t cursor = table.lruHead[tier];
        while (cursor != kCapacity) {
            const Slot& slot = table.At(cursor);
            ++report.activeSlots;
            const uint64_t liveBytes = slot.live ? uint64_t(slot.published.size) : 0u;
            if (slot.tier == AssetResidencyTier::Pinned) {
                ++report.tierPinnedSlots;
                report.tierPinnedBytes += liveBytes;
            } else if (slot.tier == AssetResidencyTier::HighPriority) {
                ++report.highPrioritySlots;
                report.highPriorityBytes += liveBytes;
            }
            if (slot.loading || slot.reloading) {
                ++report.loadingSlots;
                report.loadingLiveBytes += liveBytes;
            } else if (IsSlotPinned(slot)) {
                ++report.pinnedSlots;
                report.leasedPinnedBytes += liveBytes;
            } else {
                ++report.evictableSlots;
                report.evictableBytes += liveBytes;
            }
            cursor = slot.lruNext;
        }
    }
    return report;
}

AssetManager::ResidencyBreakdown AssetManager::QueryResidencyBreakdown() {
    Guard guard(m_lock);
    ResidencyBreakdown report{};
    for (uint32_t i = 0u; i < kAssetTypeCount; ++i) {
        report.categories[i].type = static_cast<AssetType>(i);
    }
    report.totalBudgetBytes = m_limits.totalBudgetBytes;
    report.maxPinnedBytes = m_limits.maxPinnedBytes;
    if (!m_storage) {
        return report;
    }
    Table& table = *m_storage;
    report.pendingStagingBytes = m_pending;
    report.retiredLeaseBytes = table.retiredBytes->load(std::memory_order_relaxed);
    report.totalPeakBytes = table.totalPeakBytes;
    for (uint32_t i = 0u; i < kAssetTypeCount; ++i) {
        auto& dst = report.categories[i];
        const auto& src = table.categoryStats[i];
        dst.liveCount = src.liveCount;
        dst.residentBytes = src.residentBytes;
        dst.peakBytes = src.peakBytes;
        dst.evictionCount = src.evictionCount;
        dst.evictedBytes = src.evictedBytes;
        report.totalLiveCount += src.liveCount;
        report.totalResidentBytes += src.residentBytes;
        report.totalEvictionCount += src.evictionCount;
        report.totalEvictedBytes += src.evictedBytes;
    }
    for (uint32_t tier = 0u; tier < kTierCount; ++tier) {
        uint32_t cursor = table.lruHead[tier];
        while (cursor != kCapacity) {
            const Slot& slot = table.At(cursor);
            if (slot.live) {
                const uint32_t typeIdx = static_cast<uint32_t>(slot.request.key.type);
                if (typeIdx < kAssetTypeCount) {
                    auto& cat = report.categories[typeIdx];
                    const uint64_t liveBytes = uint64_t(slot.published.size);
                    if (IsSlotPinned(slot)) {
                        cat.pinnedBytes += liveBytes;
                        report.totalPinnedBytes += liveBytes;
                    }
                    if (slot.tier == AssetResidencyTier::Pinned) {
                        cat.tierPinnedBytes += liveBytes;
                        report.totalTierPinnedBytes += liveBytes;
                    } else if (slot.tier == AssetResidencyTier::HighPriority) {
                        cat.highPriorityBytes += liveBytes;
                        report.totalHighPriorityBytes += liveBytes;
                    }
                }
            }
            cursor = slot.lruNext;
        }
    }
    return report;
}

uint64_t AssetManager::Reclaim(uint64_t target) {
    Shared<ReadLease::Payload> retiredHead;
    constexpr uint32_t kPinBatchCap = 16u;
    Shared<uint8_t> retiredPins[kPinBatchCap];
    uint32_t retiredPinCount = 0u;
    uint64_t freed = 0;
    {
        Guard guard(m_lock);
        if (!m_storage) {
            m_lastReclaim = {};
            return 0;
        }
        Table& table = *m_storage;
        uint64_t visited = 0;
        uint64_t evicted = 0;
        uint64_t skippedLoading = 0;
        uint64_t skippedPinned = 0;
        const bool hasAnyActive =
            table.lruHead[0] != kCapacity || table.lruHead[1] != kCapacity || table.lruHead[2] != kCapacity;
        const uint64_t passes = (target > 0 && hasAnyActive) ? 1u : 0u;
        bool removeFailed = false;
        // Evict Tier 0 (Evictable) first in LRU order, then Tier 1 (HighPriority) only if needed.
        for (uint32_t tier = 0u; tier < 2u && freed < target && !removeFailed; ++tier) {
            uint32_t cursor = table.lruHead[tier];
            while (freed < target && cursor != kCapacity) {
                ++visited;
                Slot& slot = table.At(cursor);
                const uint32_t next = slot.lruNext;
                if (!slot.request.generation) {
                    cursor = next;
                    continue;
                }
                if (slot.loading || slot.reloading) {
                    ++skippedLoading;
                    cursor = next;
                    continue;
                }
                if (IsSlotPinned(slot)) {
                    ++skippedPinned;
                    cursor = next;
                    continue;
                }
                const auto key = slot.request.key;
                const uint32_t index = slot.request.index;
                if (!table.lookup.TryRemove({key.guid, key.variant})) {
                    removeFailed = true;
                    break;
                }
                LruUnlink(table, index);
                ReleaseReaderSet(slot.readerSet);
                const bool hadLive = bool(slot.live);
                const uint32_t liveSize = hadLive ? slot.published.size : 0u;
                freed += liveSize;
                ++evicted;
                const uint32_t typeIdx = static_cast<uint32_t>(key.type);
                if (typeIdx < kAssetTypeCount) {
                    auto& cat = table.categoryStats[typeIdx];
                    if (hadLive) {
                        --cat.liveCount;
                        cat.residentBytes -= uint64_t(liveSize);
                        table.totalResidentBytes -= uint64_t(liveSize);
                    }
                    ++cat.evictionCount;
                    cat.evictedBytes += uint64_t(liveSize);
                }
                // Defer payload destruction outside m_lock via intrusive list (zero heap alloc, O(1) stack).
                if (slot.live) {
                    Shared<ReadLease::Payload> livePayload = std::move(slot.live);
                    livePayload->nextRetired = std::move(retiredHead);
                    retiredHead = std::move(livePayload);
                }
                if (slot.pin && retiredPinCount < kPinBatchCap) {
                    retiredPins[retiredPinCount++] = std::move(slot.pin);
                }
                slot = Slot{};
                slot.nextFree = table.firstFree;
                table.firstFree = index;
                cursor = next;
            }
        }
        // Tier 2 (Pinned) is never evicted; account skipped slots if target was not yet satisfied.
        if (freed < target && !removeFailed) {
            uint32_t cursor = table.lruHead[2];
            while (cursor != kCapacity) {
                ++visited;
                const Slot& slot = table.At(cursor);
                if (slot.request.generation) {
                    if (slot.loading || slot.reloading) {
                        ++skippedLoading;
                    } else {
                        ++skippedPinned;
                    }
                }
                cursor = slot.lruNext;
            }
        }
        const uint64_t shortfall = (target == UINT64_MAX || freed >= target) ? 0u : (target - freed);
        m_lastReclaim = {passes, visited, evicted, freed, target, shortfall, skippedLoading, skippedPinned};
    }
    // Iteratively destroy evicted payloads strictly outside m_lock (non-recursive).
    while (retiredHead) {
        Shared<ReadLease::Payload> next = std::move(retiredHead->nextRetired);
        retiredHead = std::move(next);
    }
    for (uint32_t i = 0u; i < retiredPinCount; ++i) {
        retiredPins[i] = {};
    }
    return freed;
}
} // namespace nova::asset
