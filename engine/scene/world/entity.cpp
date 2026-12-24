#include "entity.hpp"
namespace nova {
namespace {
constexpr uint32_t LowestBit64(uint64_t mask) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<uint32_t>(__builtin_ctzll(mask));
#else
    uint32_t idx = 0;
    if ((mask & UINT64_C(0x00000000FFFFFFFF)) == 0) {
        idx += 32;
        mask >>= 32;
    }
    if ((mask & UINT64_C(0x000000000000FFFF)) == 0) {
        idx += 16;
        mask >>= 16;
    }
    if ((mask & UINT64_C(0x00000000000000FF)) == 0) {
        idx += 8;
        mask >>= 8;
    }
    if ((mask & UINT64_C(0x000000000000000F)) == 0) {
        idx += 4;
        mask >>= 4;
    }
    if ((mask & UINT64_C(0x0000000000000003)) == 0) {
        idx += 2;
        mask >>= 2;
    }
    if ((mask & UINT64_C(0x0000000000000001)) == 0) {
        idx += 1;
    }
    return idx;
#endif
}
} // namespace

void EntityRegistry::InitAvailableBits(uint32_t capacity) {
    m_availRoot = 0;
    for (uint32_t g = 0; g < kSummaryWords; ++g) {
        m_availSummary[g] = 0;
    }
    for (uint32_t w = 0; w < kInlineAvailWords; ++w) {
        m_availInline[w] = 0;
    }
    const uint32_t wordCount = (capacity + 63u) / 64u;
    for (uint32_t w = 0; w < wordCount; ++w) {
        const uint32_t start = w * 64u;
        const uint32_t rem = capacity - start;
        const uint64_t bits = rem >= 64u ? ~UINT64_C(0) : ((UINT64_C(1) << rem) - UINT64_C(1));
        LeafWord(w) = bits;
        const uint32_t grp = w / 64u;
        const uint32_t bit = w % 64u;
        m_availSummary[grp] |= (UINT64_C(1) << bit);
        m_availRoot |= (UINT64_C(1) << grp);
    }
}

EntityRegistry::EntityRegistry(uint32_t capacity, WorldKey key, uint32_t first) : m_key(key) {
    if (first && first <= EntityHandle::kMaxGeneration && capacity <= kMaxEntities && key) {
        m_limit = capacity;
        for (unsigned i = 0; i < capacity; ++i) {
            AtSlot(i).generation = first;
        }
        InitAvailableBits(capacity);
    }
}
Result<void> EntityRegistry::PrepareWorldSlots(uint32_t capacity, AllocatorContext allocator) {
    if (m_limit || !m_key || !capacity || capacity > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidArgument, "world capacity");
    }
    if (capacity > kMaxEntities) {
        m_extra = Array<Slot>(allocator);
        if (!scene::PrepareColumn(m_extra, capacity - kMaxEntities)) {
            return scene::Fail(ErrorCode::OutOfMemory, "entity slots");
        }
        const uint32_t totalWords = (capacity + 63u) / 64u;
        const uint32_t extraWords = totalWords > kInlineAvailWords ? (totalWords - kInlineAvailWords) : 0u;
        if (extraWords > 0u) {
            m_availExtra = Array<uint64_t>(allocator);
            if (!scene::PrepareColumn(m_availExtra, extraWords, UINT64_C(0))) {
                m_extra.Reset();
                return scene::Fail(ErrorCode::OutOfMemory, "entity bitmap");
            }
        }
    }
    m_limit = capacity;
    InitAvailableBits(capacity);
    return {};
}
Result<EntityHandle> EntityRegistry::Create(uint8_t tag) {
    if (!tag) {
        return scene::Fail(ErrorCode::InvalidArgument, "tag");
    }
    // Lowest available index is deterministic, independent of the deletion order.
    if (!m_availRoot) {
        return scene::Fail(ErrorCode::OutOfCapacity, "entity slots");
    }
    const uint32_t grp = LowestBit64(m_availRoot);
    const uint32_t wInGrp = LowestBit64(m_availSummary[grp]);
    const uint32_t wordIdx = grp * 64u + wInGrp;
    uint64_t& leaf = LeafWord(wordIdx);
    const uint32_t bit = LowestBit64(leaf);
    const uint32_t i = wordIdx * 64u + bit;
    leaf &= ~(UINT64_C(1) << bit);
    if (leaf == 0u) {
        m_availSummary[grp] &= ~(UINT64_C(1) << wInGrp);
        if (m_availSummary[grp] == 0u) {
            m_availRoot &= ~(UINT64_C(1) << grp);
        }
    }
    Slot& slot = AtSlot(i);
    slot.tag = tag;
    ++m_alive;
    if (i >= m_high) {
        m_high = i + 1;
    }
    return At(i);
}
EntityHandle EntityRegistry::At(unsigned i) const {
    if (i >= m_high) {
        return {};
    }
    const Slot& slot = AtSlot(i);
    return EntityHandle::Pack(i, slot.generation, slot.tag);
}
bool EntityRegistry::IsAlive(EntityHandle h) const {
    return h.IsValid() && At(h.Index()) == h;
}
bool EntityRegistry::Pending(EntityHandle h) const {
    return IsAlive(h) && AtSlot(h.Index()).pending;
}
Result<void> EntityRegistry::MarkPendingDestroy(EntityHandle h) {
    if (!IsAlive(h)) {
        return scene::Fail(ErrorCode::InvalidHandle, "destroy");
    }
    AtSlot(h.Index()).pending = true;
    return {};
}
void EntityRegistry::ClearPendingDestroy(EntityHandle h) noexcept {
    if (IsAlive(h)) {
        AtSlot(h.Index()).pending = false;
    }
}
void EntityRegistry::RevertCreate(EntityHandle h) noexcept {
    if (!IsAlive(h) || Pending(h)) {
        return;
    }
    const uint32_t idx = h.Index();
    Slot& slot = AtSlot(idx);
    slot.tag = 0;
    --m_alive;
    const uint32_t wordIdx = idx / 64u;
    const uint32_t bit = idx % 64u;
    const uint32_t grp = wordIdx / 64u;
    const uint32_t wInGrp = wordIdx % 64u;
    LeafWord(wordIdx) |= (UINT64_C(1) << bit);
    m_availSummary[grp] |= (UINT64_C(1) << wInGrp);
    m_availRoot |= (UINT64_C(1) << grp);
}
Result<void> EntityRegistry::CommitDestroyImmediate(EntityHandle h) {
    if (!Pending(h)) {
        return scene::Fail(ErrorCode::InvalidHandle, "commit destroy");
    }
    Slot& slot = AtSlot(h.Index());
    slot.tag = 0;
    slot.pending = false;
    --m_alive;
    if (slot.generation == EntityHandle::kMaxGeneration) {
        slot.retired = true;
        ++m_retired;
    } else {
        ++slot.generation;
        const uint32_t idx = h.Index();
        const uint32_t wordIdx = idx / 64u;
        const uint32_t bit = idx % 64u;
        const uint32_t grp = wordIdx / 64u;
        const uint32_t wInGrp = wordIdx % 64u;
        LeafWord(wordIdx) |= (UINT64_C(1) << bit);
        m_availSummary[grp] |= (UINT64_C(1) << wInGrp);
        m_availRoot |= (UINT64_C(1) << grp);
    }
    return {};
}
} // namespace nova
