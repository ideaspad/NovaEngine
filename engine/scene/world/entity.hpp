#pragma once
#include <foundation.hpp>

namespace nova {
using WorldKey = uint64_t;
inline constexpr uint64_t kMaxWorldGeneration = UINT64_MAX >> 16;
// Kept for existing default-size consumers. A live registry reports its own Capacity().
inline constexpr unsigned kMaxEntities = 256;
inline constexpr uint32_t kWorldEntityCapacityLimit = (UINT16_MAX + 1u) / 2u;
constexpr WorldKey PackWorld(uint16_t slot, uint64_t generation) {
    return slot && generation && generation <= kMaxWorldGeneration ? (generation << 16) | slot : 0;
}
struct EntityHandle {
    uint64_t raw = 0;
    static constexpr uint32_t kMaxGeneration = 0x00ffffffu;
    static constexpr uint32_t kMaxIndex = UINT32_MAX;
    constexpr bool IsValid() const {
        return raw != 0;
    }
    constexpr uint32_t Index() const {
        return static_cast<uint32_t>(raw);
    }
    constexpr uint32_t Generation() const {
        return static_cast<uint32_t>(raw >> 32) & kMaxGeneration;
    }
    constexpr uint8_t TypeTag() const {
        return static_cast<uint8_t>(raw >> 56);
    }
    static constexpr EntityHandle Pack(uint32_t index, uint32_t generation, uint8_t tag = 1) {
        if (!generation || generation > kMaxGeneration || !tag) {
            return {};
        }
        return {(uint64_t{tag} << 56) | (uint64_t{generation} << 32) | index};
    }
    bool operator==(const EntityHandle&) const = default;
};
using EntityHandle64 = EntityHandle;
static_assert(sizeof(EntityHandle) == 8);
struct EntityRef {
    WorldKey world = 0;
    EntityHandle local{};
    bool operator==(const EntityRef&) const = default;
};
struct EntityUUID {
    uint64_t high = 0;
    uint64_t low = 0;
    bool Valid() const {
        return high || low;
    }
    bool operator==(const EntityUUID&) const = default;
    bool Before(EntityUUID b) const {
        return high != b.high ? high < b.high : low < b.low;
    }
};
[[nodiscard]] inline uint64_t HashKey(const EntityUUID& id) noexcept {
    return Mix64(id.high ^ Mix64(id.low + UINT64_C(0x9E3779B97F4A7C15)));
}
namespace scene {
// Preallocate and construct each entry before exposing indexed access.
template <class T> bool PrepareColumn(Array<T>& column, uint32_t count, const T& initial = {}) {
    if (!column.Reserve(count)) {
        return false;
    }
    while (column.Size() < count) {
        if (!column.TryPushBack(initial)) {
            return false;
        }
    }
    return true;
}
inline Error Fail(ErrorCode code, StringView message, uint32_t position = 0) {
    return {code, "Scene", message, position};
}
} // namespace scene
// Owner thread. A pending entity stays readable until the structural commit.
class EntityRegistry {
public:
    explicit EntityRegistry(uint32_t maxCapacity, WorldKey worldKey, uint32_t initialGeneration = 1);
    [[nodiscard]] Result<EntityHandle> Create(uint8_t typeTag = 1);
    [[nodiscard]] bool IsAlive(EntityHandle h) const;
    [[nodiscard]] bool Pending(EntityHandle h) const;
    [[nodiscard]] Result<void> MarkPendingDestroy(EntityHandle h);
    [[nodiscard]] Result<void> CommitDestroyImmediate(EntityHandle h);
    EntityHandle At(unsigned index) const;
    uint32_t Capacity() const {
        return m_limit;
    }
    uint32_t AliveCount() const {
        return m_alive;
    }
    uint32_t RetiredCount() const noexcept {
        return m_retired;
    }
    uint32_t AvailableCount() const noexcept {
        return m_limit - m_alive - m_retired;
    }
    bool WillRetireOnDestroy(EntityHandle h) const noexcept {
        return IsAlive(h) && AtSlot(h.Index()).generation == EntityHandle::kMaxGeneration;
    }
    uint32_t HighWaterMark() const {
        return m_high;
    }
    WorldKey Key() const {
        return m_key;
    }

private:
    static constexpr uint32_t kInlineAvailWords = kMaxEntities / 64u;
    static constexpr uint32_t kSummaryWords = 8u;
    static_assert(kMaxEntities % 64u == 0u, "kMaxEntities must be a multiple of 64");
    static_assert(kWorldEntityCapacityLimit <= kSummaryWords * 64u * 64u, "bitmap must cover world capacity limit");
    struct Slot {
        uint32_t generation = 1;
        uint8_t tag = 0;
        bool pending = false;
        bool retired = false;
    };
    friend class SceneWorld;
    [[nodiscard]] Result<void> PrepareWorldSlots(uint32_t capacity, AllocatorContext allocator);
    void InitAvailableBits(uint32_t capacity);
    void ClearPendingDestroy(EntityHandle h) noexcept;
    void RevertCreate(EntityHandle h) noexcept;
    void RestoreHighWaterMark(uint32_t highWater) noexcept {
        m_high = highWater;
    }
    uint64_t& LeafWord(uint32_t wordIndex) {
        return wordIndex < kInlineAvailWords ? m_availInline[wordIndex]
                                             : m_availExtra.Data()[wordIndex - kInlineAvailWords];
    }
    Slot& AtSlot(uint32_t i) {
        return i < kMaxEntities ? m_slots[i] : m_extra.Data()[i - kMaxEntities];
    }
    const Slot& AtSlot(uint32_t i) const {
        return i < kMaxEntities ? m_slots[i] : m_extra.Data()[i - kMaxEntities];
    }
    FixedArray<Slot, kMaxEntities> m_slots;
    Array<Slot> m_extra;
    FixedArray<uint64_t, kInlineAvailWords> m_availInline{};
    Array<uint64_t> m_availExtra;
    FixedArray<uint64_t, kSummaryWords> m_availSummary{};
    uint64_t m_availRoot = 0;
    uint32_t m_limit = 0;
    uint32_t m_alive = 0;
    uint32_t m_retired = 0;
    uint32_t m_high = 0;
    WorldKey m_key = 0;
};
} // namespace nova
