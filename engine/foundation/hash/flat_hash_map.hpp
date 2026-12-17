#pragma once

#include <stddef.h>
#include <stdint.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "../sequence/array.hpp"
#include "hash.hpp"

namespace nova {

// Robin Hood open-addressing hash map with backward-shift deletion (HASH-01..04).
// Lookups never insert or allocate. Rehash failure keeps the old table fully
// queryable. Traversal order is unspecified; ExportSorted produces a stable
// view ordered by the caller's persistent-key comparator.
template <typename K, typename V>
class FlatHashMap {
public:
    enum class MapStatus : uint8_t {
        Ok = 0,
        AlreadyExists,
        NotFound,
        OutOfMemory,
        OutOfCapacity,
    };

    struct ExportEntry {
        const K* key = nullptr;
        const V* value = nullptr;
    };

    FlatHashMap() noexcept = default;
    explicit FlatHashMap(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    ~FlatHashMap() { Release(); }

    FlatHashMap(const FlatHashMap&) = delete;
    FlatHashMap& operator=(const FlatHashMap&) = delete;

    FlatHashMap(FlatHashMap&& other) noexcept
        : m_allocator(other.m_allocator), m_slots(other.m_slots), m_capacity(other.m_capacity),
          m_size(other.m_size), m_generation(other.m_generation) {
        other.m_slots = nullptr;
        other.m_capacity = 0;
        other.m_size = 0;
        other.m_generation = 0;
    }
    FlatHashMap& operator=(FlatHashMap&& other) noexcept {
        if (this != &other) {
            Release();
            m_allocator = other.m_allocator;
            m_slots = other.m_slots;
            m_capacity = other.m_capacity;
            m_size = other.m_size;
            m_generation = other.m_generation;
            other.m_slots = nullptr;
            other.m_capacity = 0;
            other.m_size = 0;
            other.m_generation = 0;
        }
        return *this;
    }

    [[nodiscard]] size_t Size() const noexcept { return m_size; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] uint64_t RehashGeneration() const noexcept { return m_generation; }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }

    [[nodiscard]] V* Find(const K& key) noexcept {
        Slot* slot = FindSlot(key);
        return slot != nullptr ? slot->ValuePtr() : nullptr;
    }
    [[nodiscard]] const V* Find(const K& key) const noexcept {
        const Slot* slot = FindSlot(key);
        return slot != nullptr ? slot->ValuePtr() : nullptr;
    }
    [[nodiscard]] bool Contains(const K& key) const noexcept { return FindSlot(key) != nullptr; }

    [[nodiscard]] MapStatus TryInsert(const K& key, const V& value) noexcept {
        return InsertInternal(key, value, false);
    }
    [[nodiscard]] MapStatus TryInsert(K&& key, V&& value) noexcept {
        return InsertInternal(std::move(key), std::move(value), false);
    }
    [[nodiscard]] MapStatus TryInsertOrAssign(const K& key, const V& value) noexcept {
        return InsertInternal(key, value, true);
    }
    [[nodiscard]] MapStatus TryInsertOrAssign(K&& key, V&& value) noexcept {
        return InsertInternal(std::move(key), std::move(value), true);
    }

    [[nodiscard]] bool TryRemove(const K& key, V* removedValue = nullptr) noexcept {
        if (m_capacity == 0) {
            return false;
        }
        const uint64_t hash = HashOf(key);
        const size_t mask = m_capacity - 1;
        size_t index = static_cast<size_t>(hash) & mask;
        uint32_t distance = 0;
        size_t found = m_capacity;
        while (m_slots[index].occupied) {
            const Slot& slot = m_slots[index];
            if (slot.hash == hash && *slot.KeyPtr() == key) {
                found = index;
                break;
            }
            if (slot.distance < distance) {
                break;
            }
            index = (index + 1) & mask;
            ++distance;
        }
        if (found == m_capacity) {
            return false;
        }
        if (removedValue != nullptr) {
            *removedValue = std::move(*m_slots[found].ValuePtr());
        }
        size_t hole = found;
        size_t next = (hole + 1) & mask;
        while (m_slots[next].occupied) {
            const size_t ideal = static_cast<size_t>(m_slots[next].hash) & mask;
            if (next == ideal) {
                break;
            }
            MoveSlotInto(m_slots[hole], m_slots[next]);
            m_slots[hole].distance -= 1;
            hole = next;
            next = (next + 1) & mask;
        }
        DestroySlot(m_slots[hole]);
        --m_size;
        return true;
    }

    [[nodiscard]] bool Reserve(size_t expectedCount) noexcept {
        if (expectedCount == 0) {
            return true;
        }
        size_t target = 0;
        if (!ComputeCapacity(expectedCount, target)) {
            return false;
        }
        if (target <= m_capacity) {
            return true;
        }
        return RehashTo(target);
    }

    void Clear() noexcept {
        for (size_t i = 0; i < m_capacity; ++i) {
            DestroySlot(m_slots[i]);
        }
        m_size = 0;
    }

    template <typename KeyLess>
    [[nodiscard]] bool ExportSorted(ExportEntry* outEntries, size_t outCapacity, size_t& outCount,
                                    KeyLess keyLess) const noexcept {
        if (m_size > outCapacity || (m_size != 0 && outEntries == nullptr)) {
            outCount = m_size;
            return false;
        }
        size_t count = 0;
        for (size_t i = 0; i < m_capacity; ++i) {
            if (m_slots[i].occupied) {
                outEntries[count].key = m_slots[i].KeyPtr();
                outEntries[count].value = m_slots[i].ValuePtr();
                ++count;
            }
        }
        if (count > 1) {
            for (size_t i = count / 2; i > 0; --i) {
                SiftDownExportEntries(outEntries, i - 1, count, keyLess);
            }
            for (size_t end = count - 1; end > 0; --end) {
                const ExportEntry temp = outEntries[0];
                outEntries[0] = outEntries[end];
                outEntries[end] = temp;
                SiftDownExportEntries(outEntries, 0, end, keyLess);
            }
        }
        for (size_t i = 1; i < count; ++i) {
            const K& previous = *outEntries[i - 1].key;
            const K& current = *outEntries[i].key;
            if (!keyLess(previous, current) && !keyLess(current, previous)) {
                for (size_t j = 0; j < count; ++j) {
                    outEntries[j] = ExportEntry{};
                }
                outCount = 0;
                return false;
            }
        }
        outCount = count;
        return true;
    }

    void Release() noexcept {
        if (m_slots != nullptr) {
            for (size_t i = 0; i < m_capacity; ++i) {
                DestroySlot(m_slots[i]);
                m_slots[i].~Slot();
            }
            if (m_allocator.IsValid()) {
                size_t bytes = 0;
                if (CheckByteSize(m_capacity, sizeof(Slot), bytes)) {
                    m_allocator.DeallocateRaw(m_slots, bytes, alignof(Slot));
                }
            }
        }
        m_slots = nullptr;
        m_capacity = 0;
        m_size = 0;
        m_generation = 0;
    }

private:
    struct Slot {
        alignas(K) unsigned char keyStorage[sizeof(K)];
        alignas(V) unsigned char valueStorage[sizeof(V)];
        uint64_t hash = 0;
        uint32_t distance = 0;
        bool occupied = false;

        [[nodiscard]] K* KeyPtr() noexcept { return std::launder(reinterpret_cast<K*>(keyStorage)); }
        [[nodiscard]] const K* KeyPtr() const noexcept {
            return std::launder(reinterpret_cast<const K*>(keyStorage));
        }
        [[nodiscard]] V* ValuePtr() noexcept { return std::launder(reinterpret_cast<V*>(valueStorage)); }
        [[nodiscard]] const V* ValuePtr() const noexcept {
            return std::launder(reinterpret_cast<const V*>(valueStorage));
        }
    };
    static constexpr uint64_t kHashSeed = UINT64_C(0xCBF29CE484222325);
    static constexpr bool kCopyKeyOnRelocate =
        detail::HasPreferCopyOnRelocate<K>::value || std::is_copy_constructible_v<K>;

    template <typename KeyLess>
    static void SiftDownExportEntries(ExportEntry* entries, size_t root, size_t heapSize, KeyLess& keyLess) noexcept {
        while (root < heapSize / 2) {
            size_t child = root * 2 + 1;
            if (child + 1 < heapSize && keyLess(*entries[child].key, *entries[child + 1].key)) {
                ++child;
            }
            if (!keyLess(*entries[root].key, *entries[child].key)) {
                break;
            }
            const ExportEntry temp = entries[root];
            entries[root] = entries[child];
            entries[child] = temp;
            root = child;
        }
    }

    template <typename KeyArg, typename ValueArg>
    static void ConstructSlot(Slot& slot, KeyArg&& key, ValueArg&& value, uint64_t hash, uint32_t distance) noexcept {
        ::new (static_cast<void*>(slot.keyStorage)) K(std::forward<KeyArg>(key));
        ::new (static_cast<void*>(slot.valueStorage)) V(std::forward<ValueArg>(value));
        slot.hash = hash;
        slot.distance = distance;
        slot.occupied = true;
    }

    static void DestroySlot(Slot& slot) noexcept {
        if (slot.occupied) {
            ArrayRelocator<V>::Destroy(slot.ValuePtr());
            ArrayRelocator<K>::Destroy(slot.KeyPtr());
            slot.occupied = false;
            slot.distance = 0;
            slot.hash = 0;
        }
    }

    [[nodiscard]] static uint64_t HashOf(const K& key) noexcept { return Mix64(HashKey(key) ^ kHashSeed); }

    [[nodiscard]] Slot* FindSlot(const K& key) noexcept {
        if (m_capacity == 0) {
            return nullptr;
        }
        const uint64_t hash = HashOf(key);
        const size_t mask = m_capacity - 1;
        size_t index = static_cast<size_t>(hash) & mask;
        uint32_t distance = 0;
        while (m_slots[index].occupied) {
            Slot& slot = m_slots[index];
            if (slot.hash == hash && *slot.KeyPtr() == key) {
                return &slot;
            }
            if (slot.distance < distance) {
                return nullptr;
            }
            index = (index + 1) & mask;
            ++distance;
        }
        return nullptr;
    }

    [[nodiscard]] const Slot* FindSlot(const K& key) const noexcept {
        if (m_capacity == 0) {
            return nullptr;
        }
        const uint64_t hash = HashOf(key);
        const size_t mask = m_capacity - 1;
        size_t index = static_cast<size_t>(hash) & mask;
        uint32_t distance = 0;
        while (m_slots[index].occupied) {
            const Slot& slot = m_slots[index];
            if (slot.hash == hash && *slot.KeyPtr() == key) {
                return &slot;
            }
            if (slot.distance < distance) {
                return nullptr;
            }
            index = (index + 1) & mask;
            ++distance;
        }
        return nullptr;
    }

    [[nodiscard]] static bool ComputeCapacity(size_t expectedCount, size_t& outCapacity) noexcept {
        if (expectedCount == 0) {
            outCapacity = 0;
            return true;
        }
        size_t capacity = 8;
        for (;;) {
            const size_t maxEntries = capacity - capacity / 4;
            if (expectedCount <= maxEntries) {
                outCapacity = capacity;
                return true;
            }
            if (capacity > (static_cast<size_t>(1) << (sizeof(size_t) * 8 - 2))) {
                return false;
            }
            capacity *= 2;
        }
    }

    static void SwapFields(Slot& slot, K& key, V& value, uint64_t& hash, uint32_t& distance) noexcept {
        K tempKey(std::move(*slot.KeyPtr()));
        *slot.KeyPtr() = std::move(key);
        key = std::move(tempKey);
        V tempValue(std::move(*slot.ValuePtr()));
        *slot.ValuePtr() = std::move(value);
        value = std::move(tempValue);
        const uint64_t tempHash = slot.hash;
        slot.hash = hash;
        hash = tempHash;
        const uint32_t tempDistance = slot.distance;
        slot.distance = distance;
        distance = tempDistance;
    }

    static void MoveSlotInto(Slot& destination, Slot& source) noexcept {
        *destination.KeyPtr() = std::move(*source.KeyPtr());
        *destination.ValuePtr() = std::move(*source.ValuePtr());
        destination.hash = source.hash;
        destination.distance = source.distance;
        destination.occupied = true;
    }

    [[nodiscard]] bool IsInsideSlots(const void* ptr) const noexcept {
        if (m_slots == nullptr || m_capacity == 0 || ptr == nullptr) {
            return false;
        }
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t begin = reinterpret_cast<uintptr_t>(m_slots);
        const uintptr_t end = begin + m_capacity * sizeof(Slot);
        return addr >= begin && addr < end;
    }

    [[nodiscard]] static bool TryRelocateSlotInto(Slot* slots, size_t capacity, size_t* originIndices,
                                                  size_t sourceIndex, Slot& entry) noexcept {
        alignas(V) unsigned char valueBuf[sizeof(V)];
        V* rawValue = reinterpret_cast<V*>(valueBuf);
        if (!detail::RelocateConstructElement(rawValue, *entry.ValuePtr())) {
            return false;
        }
        V* stagedValue = std::launder(rawValue);
        alignas(K) unsigned char keyBuf[sizeof(K)];
        K* rawKey = reinterpret_cast<K*>(keyBuf);
        bool keyOk = false;
        if constexpr (kCopyKeyOnRelocate) {
            keyOk = ArrayRelocator<K>::CopyConstruct(rawKey, *entry.KeyPtr());
        } else {
            keyOk = detail::RelocateConstructElement(rawKey, *entry.KeyPtr());
        }
        if (!keyOk) {
            detail::RollbackRelocatedElement(entry.ValuePtr(), stagedValue);
            return false;
        }
        K* stagedKey = std::launder(rawKey);
        uint64_t currentHash = entry.hash;
        size_t currentOrigin = sourceIndex;
        const size_t mask = capacity - 1;
        size_t index = static_cast<size_t>(currentHash) & mask;
        uint32_t distance = 0;
        for (;;) {
            Slot& target = slots[index];
            if (!target.occupied) {
                ConstructSlot(target, std::move(*stagedKey), std::move(*stagedValue), currentHash, distance);
                if (originIndices != nullptr) {
                    originIndices[index] = currentOrigin;
                }
                break;
            }
            if (target.distance < distance) {
                SwapFields(target, *stagedKey, *stagedValue, currentHash, distance);
                if (originIndices != nullptr) {
                    const size_t tempOrigin = originIndices[index];
                    originIndices[index] = currentOrigin;
                    currentOrigin = tempOrigin;
                }
            }
            index = (index + 1) & mask;
            ++distance;
        }
        stagedValue->~V();
        stagedKey->~K();
        return true;
    }

    [[nodiscard]] bool RehashTo(size_t newCapacity) noexcept {
        if (!m_allocator.IsValid()) {
            return false;
        }
        size_t bytes = 0;
        if (!CheckByteSize(newCapacity, sizeof(Slot), bytes)) {
            return false;
        }
        size_t originBytes = 0;
        const bool needOriginIndices = (!kCopyKeyOnRelocate) && (m_size != 0);
        if (needOriginIndices && !CheckByteSize(newCapacity, sizeof(size_t), originBytes)) {
            return false;
        }
        void* storage = m_allocator.AllocateRaw(bytes, alignof(Slot));
        if (storage == nullptr) {
            return false;
        }
        size_t* originIndices = nullptr;
        if (needOriginIndices) {
            void* originStorage = m_allocator.AllocateRaw(originBytes, alignof(size_t));
            if (originStorage == nullptr) {
                m_allocator.DeallocateRaw(storage, bytes, alignof(Slot));
                return false;
            }
            originIndices = static_cast<size_t*>(originStorage);
            for (size_t i = 0; i < newCapacity; ++i) {
                originIndices[i] = m_capacity;
            }
        }
        Slot* newSlots = static_cast<Slot*>(storage);
        for (size_t i = 0; i < newCapacity; ++i) {
            ::new (static_cast<void*>(newSlots + i)) Slot();
        }
        bool relocatedAll = true;
        for (size_t i = 0; i < m_capacity; ++i) {
            if (m_slots[i].occupied) {
                if (!TryRelocateSlotInto(newSlots, newCapacity, originIndices, i, m_slots[i])) {
                    relocatedAll = false;
                    break;
                }
            }
        }
        if (!relocatedAll) {
            for (size_t i = newCapacity; i > 0; --i) {
                Slot& candidate = newSlots[i - 1];
                if (!candidate.occupied) {
                    continue;
                }
                Slot* original = nullptr;
                if (originIndices != nullptr) {
                    const size_t srcIdx = originIndices[i - 1];
                    if (srcIdx < m_capacity) {
                        original = &m_slots[srcIdx];
                    }
                } else if constexpr (kCopyKeyOnRelocate) {
                    original = FindSlot(*candidate.KeyPtr());
                }
                if (original != nullptr) {
                    detail::RollbackRelocatedElement(original->ValuePtr(), candidate.ValuePtr());
                    if constexpr (kCopyKeyOnRelocate) {
                        ArrayRelocator<K>::Destroy(candidate.KeyPtr());
                    } else {
                        detail::RollbackRelocatedElement(original->KeyPtr(), candidate.KeyPtr());
                    }
                    candidate.occupied = false;
                    candidate.distance = 0;
                    candidate.hash = 0;
                    continue;
                }
                DestroySlot(candidate);
            }
            for (size_t i = newCapacity; i > 0; --i) {
                newSlots[i - 1].~Slot();
            }
            if (originIndices != nullptr) {
                m_allocator.DeallocateRaw(originIndices, originBytes, alignof(size_t));
            }
            m_allocator.DeallocateRaw(newSlots, bytes, alignof(Slot));
            return false;
        }
        if (originIndices != nullptr) {
            m_allocator.DeallocateRaw(originIndices, originBytes, alignof(size_t));
        }
        for (size_t i = 0; i < m_capacity; ++i) {
            DestroySlot(m_slots[i]);
            m_slots[i].~Slot();
        }
        if (m_slots != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_capacity, sizeof(Slot), oldBytes)) {
                m_allocator.DeallocateRaw(m_slots, oldBytes, alignof(Slot));
            }
        }
        m_slots = newSlots;
        m_capacity = newCapacity;
        ++m_generation;
        return true;
    }

    template <typename KeyArg, typename ValueArg>
    [[nodiscard]] MapStatus InsertInternal(KeyArg&& key, ValueArg&& value, bool overwriteExisting) noexcept {
        Slot* existing = FindSlot(key);
        if (existing != nullptr) {
            if (!overwriteExisting) {
                return MapStatus::AlreadyExists;
            }
            *existing->ValuePtr() = std::forward<ValueArg>(value);
            return MapStatus::Ok;
        }
        const bool needsRehash = (m_capacity == 0 || m_size + 1 > m_capacity - m_capacity / 4);
        if (needsRehash) {
            size_t target = 0;
            if (!ComputeCapacity(m_size + 1, target)) {
                return MapStatus::OutOfCapacity;
            }
            if (IsInsideSlots(&key) || IsInsideSlots(&value)) {
                uint64_t currentHash = HashOf(key);
                K currentKey(std::forward<KeyArg>(key));
                V currentValue(std::forward<ValueArg>(value));
                if (!RehashTo(target)) {
                    return MapStatus::OutOfMemory;
                }
                uint32_t currentDistance = 0;
                const size_t mask = m_capacity - 1;
                size_t index = static_cast<size_t>(currentHash) & mask;
                for (size_t probes = 0; probes < m_capacity; ++probes) {
                    Slot& slot = m_slots[index];
                    if (!slot.occupied) {
                        ConstructSlot(slot, std::move(currentKey), std::move(currentValue), currentHash,
                                      currentDistance);
                        ++m_size;
                        return MapStatus::Ok;
                    }
                    if (slot.distance < currentDistance) {
                        SwapFields(slot, currentKey, currentValue, currentHash, currentDistance);
                    }
                    index = (index + 1) & mask;
                    ++currentDistance;
                }
                return MapStatus::OutOfCapacity;
            }
            if (!RehashTo(target)) {
                return MapStatus::OutOfMemory;
            }
        }
        uint64_t currentHash = HashOf(key);
        K currentKey(std::forward<KeyArg>(key));
        V currentValue(std::forward<ValueArg>(value));
        uint32_t currentDistance = 0;
        const size_t mask = m_capacity - 1;
        size_t index = static_cast<size_t>(currentHash) & mask;
        for (size_t probes = 0; probes < m_capacity; ++probes) {
            Slot& slot = m_slots[index];
            if (!slot.occupied) {
                ConstructSlot(slot, std::move(currentKey), std::move(currentValue), currentHash, currentDistance);
                ++m_size;
                return MapStatus::Ok;
            }
            if (slot.distance < currentDistance) {
                SwapFields(slot, currentKey, currentValue, currentHash, currentDistance);
            }
            index = (index + 1) & mask;
            ++currentDistance;
        }
        return MapStatus::OutOfCapacity;
    }

    AllocatorContext m_allocator{};
    Slot* m_slots = nullptr;
    size_t m_capacity = 0;
    size_t m_size = 0;
    uint64_t m_generation = 0;
};

} // namespace nova
