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
            const AllocatorContext nextAllocator = other.m_allocator;
            Slot* nextSlots = other.m_slots;
            const uint32_t nextCapacity = other.m_capacity;
            const uint32_t nextSize = other.m_size;
            const uint32_t nextGeneration = other.m_generation;
            other.m_slots = nullptr;
            other.m_capacity = 0;
            other.m_size = 0;
            other.m_generation = 0;
            Release();
            m_allocator = nextAllocator;
            m_slots = nextSlots;
            m_capacity = nextCapacity;
            m_size = nextSize;
            m_generation = nextGeneration;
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
        return InsertInternal<false>(key, value);
    }
    [[nodiscard]] MapStatus TryInsert(const K& key, V&& value) noexcept {
        return InsertInternal<false>(key, std::move(value));
    }
    [[nodiscard]] MapStatus TryInsert(K&& key, const V& value) noexcept {
        return InsertInternal<false>(std::move(key), value);
    }
    [[nodiscard]] MapStatus TryInsert(K&& key, V&& value) noexcept {
        return InsertInternal<false>(std::move(key), std::move(value));
    }
    [[nodiscard]] MapStatus TryInsertOrAssign(const K& key, const V& value) noexcept {
        return InsertInternal<true>(key, value);
    }
    [[nodiscard]] MapStatus TryInsertOrAssign(const K& key, V&& value) noexcept {
        return InsertInternal<true>(key, std::move(value));
    }
    [[nodiscard]] MapStatus TryInsertOrAssign(K&& key, const V& value) noexcept {
        return InsertInternal<true>(std::move(key), value);
    }
    [[nodiscard]] MapStatus TryInsertOrAssign(K&& key, V&& value) noexcept {
        return InsertInternal<true>(std::move(key), std::move(value));
    }

    [[nodiscard]] bool TryRemove(const K& key, V* removedValue = nullptr) noexcept {
        if (m_capacity == 0) {
            return false;
        }
        const uint64_t hash = HashOf(key);
        const size_t mask = static_cast<size_t>(m_capacity) - 1;
        size_t index = static_cast<size_t>(hash) & mask;
        size_t distance = 0;
        size_t found = m_capacity;
        while (m_slots[index].IsOccupied()) {
            const Slot& slot = m_slots[index];
            if (slot.hash == hash && *slot.KeyPtr() == key) {
                found = index;
                break;
            }
            if (ProbeDistance(slot.hash, index, mask) < distance) {
                break;
            }
            index = (index + 1) & mask;
            ++distance;
        }
        if (found == m_capacity) {
            return false;
        }
        if (removedValue != nullptr) {
            detail::TransferAssignElement(removedValue, *m_slots[found].ValuePtr());
        }
        size_t hole = found;
        size_t next = (hole + 1) & mask;
        while (m_slots[next].IsOccupied()) {
            if (ProbeDistance(m_slots[next].hash, next, mask) == 0) {
                break;
            }
            MoveSlotInto(m_slots[hole], m_slots[next]);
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
            if (m_slots[i].IsOccupied()) {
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
    // Occupied state is encoded by hash != 0; probe distance is computed on the
    // fly from (index - hash) & mask so slots carry no redundant distance/flag fields.
    struct Slot {
        alignas(K) unsigned char keyStorage[sizeof(K)];
        alignas(V) unsigned char valueStorage[sizeof(V)];
        uint64_t hash = 0;

        [[nodiscard]] bool IsOccupied() const noexcept { return hash != 0; }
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

    [[nodiscard]] static size_t ProbeDistance(uint64_t hash, size_t index, size_t mask) noexcept {
        return (index - static_cast<size_t>(hash)) & mask;
    }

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

    template <typename Target, typename Arg>
    static void ConstructFromArg(Target* destination, std::remove_reference_t<Arg>& arg) noexcept {
        if constexpr (!std::is_lvalue_reference_v<Arg> && std::is_move_constructible_v<Target>) {
            ::new (static_cast<void*>(destination)) Target(std::move(arg));
        } else {
            ::new (static_cast<void*>(destination)) Target(static_cast<const Target&>(arg));
        }
    }

    template <typename Target, typename Arg>
    static void AssignFromArg(Target* destination, std::remove_reference_t<Arg>& arg) noexcept {
        if (static_cast<const void*>(destination) == static_cast<const void*>(&arg)) {
            return;
        }
        if constexpr (!std::is_lvalue_reference_v<Arg>) {
            detail::TransferAssignElement(destination, arg);
        } else if constexpr (std::is_copy_assignable_v<Target>) {
            *destination = static_cast<const Target&>(arg);
        } else {
            ArrayRelocator<Target>::Destroy(destination);
            ::new (static_cast<void*>(destination)) Target(static_cast<const Target&>(arg));
        }
    }

    template <typename T>
    static void SwapElement(T* a, T* b) noexcept {
        alignas(T) unsigned char tempStorage[sizeof(T)];
        T* rawTemp = reinterpret_cast<T*>(tempStorage);
        detail::TransferConstructElement(rawTemp, *a);
        T* temp = std::launder(rawTemp);
        detail::TransferAssignElement(a, *b);
        detail::TransferAssignElement(b, *temp);
        ArrayRelocator<T>::Destroy(temp);
    }

    static void ConstructSlot(Slot& slot, K& key, V& value, uint64_t hash) noexcept {
        detail::TransferConstructElement(reinterpret_cast<K*>(slot.keyStorage), key);
        detail::TransferConstructElement(reinterpret_cast<V*>(slot.valueStorage), value);
        slot.hash = hash;
    }

    static void DestroySlot(Slot& slot) noexcept {
        if (slot.IsOccupied()) {
            ArrayRelocator<V>::Destroy(slot.ValuePtr());
            ArrayRelocator<K>::Destroy(slot.KeyPtr());
            slot.hash = 0;
        }
    }

    [[nodiscard]] static uint64_t HashOf(const K& key) noexcept {
        const uint64_t mixed = Mix64(HashKey(key) ^ kHashSeed);
        // Reserve 0 for empty slots while preserving all low bucket bits (< 2^63).
        return mixed != 0 ? mixed : (UINT64_C(1) << 63);
    }

    [[nodiscard]] Slot* FindSlot(const K& key) noexcept {
        if (m_capacity == 0) {
            return nullptr;
        }
        const uint64_t hash = HashOf(key);
        const size_t mask = static_cast<size_t>(m_capacity) - 1;
        size_t index = static_cast<size_t>(hash) & mask;
        size_t distance = 0;
        while (m_slots[index].IsOccupied()) {
            Slot& slot = m_slots[index];
            if (slot.hash == hash && *slot.KeyPtr() == key) {
                return &slot;
            }
            if (ProbeDistance(slot.hash, index, mask) < distance) {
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
        const size_t mask = static_cast<size_t>(m_capacity) - 1;
        size_t index = static_cast<size_t>(hash) & mask;
        size_t distance = 0;
        while (m_slots[index].IsOccupied()) {
            const Slot& slot = m_slots[index];
            if (slot.hash == hash && *slot.KeyPtr() == key) {
                return &slot;
            }
            if (ProbeDistance(slot.hash, index, mask) < distance) {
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
        constexpr size_t kMaxCapacity = static_cast<size_t>(UINT32_C(1) << 31);
        size_t capacity = 8;
        for (;;) {
            const size_t maxEntries = capacity - capacity / 4;
            if (expectedCount <= maxEntries) {
                outCapacity = capacity;
                return true;
            }
            if (capacity >= kMaxCapacity) {
                return false;
            }
            capacity *= 2;
        }
    }

    static void SwapFields(Slot& slot, K* key, V* value, uint64_t& hash) noexcept {
        SwapElement(slot.KeyPtr(), key);
        SwapElement(slot.ValuePtr(), value);
        const uint64_t tempHash = slot.hash;
        slot.hash = hash;
        hash = tempHash;
    }

    static void MoveSlotInto(Slot& destination, Slot& source) noexcept {
        detail::TransferAssignElement(destination.KeyPtr(), *source.KeyPtr());
        detail::TransferAssignElement(destination.ValuePtr(), *source.ValuePtr());
        destination.hash = source.hash;
    }

    [[nodiscard]] bool LocateInsideSlots(const void* ptr, size_t& outSlotIndex, size_t& outByteOffset) const noexcept {
        if (m_slots == nullptr || m_capacity == 0 || ptr == nullptr) {
            return false;
        }
        const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
        const uintptr_t begin = reinterpret_cast<uintptr_t>(m_slots);
        if (addr < begin) {
            return false;
        }
        const uintptr_t delta = addr - begin;
        const uintptr_t totalBytes = static_cast<uintptr_t>(m_capacity) * sizeof(Slot);
        if (delta >= totalBytes) {
            return false;
        }
        outSlotIndex = static_cast<size_t>(delta / sizeof(Slot));
        outByteOffset = static_cast<size_t>(delta % sizeof(Slot));
        return true;
    }

    [[nodiscard]] static bool TryRelocateSlotInto(Slot* slots, size_t capacity, size_t* originIndices,
                                                  size_t sourceIndex, Slot& entry, const size_t* trackedSrc,
                                                  size_t* trackedDst, size_t trackedCount) noexcept {
        alignas(V) unsigned char valueBuf[sizeof(V)];
        V* rawValue = reinterpret_cast<V*>(valueBuf);
        if (!detail::RelocateConstructElement(rawValue, *entry.ValuePtr())) {
            return false;
        }
        alignas(K) unsigned char keyBuf[sizeof(K)];
        K* rawKey = reinterpret_cast<K*>(keyBuf);
        bool keyOk = false;
        if constexpr (kCopyKeyOnRelocate) {
            keyOk = ArrayRelocator<K>::CopyConstruct(rawKey, *entry.KeyPtr());
        } else {
            keyOk = detail::RelocateConstructElement(rawKey, *entry.KeyPtr());
        }
        if (!keyOk) {
            detail::RollbackRelocatedElement(entry.ValuePtr(), std::launder(rawValue));
            return false;
        }
        uint64_t currentHash = entry.hash;
        size_t currentOrigin = sourceIndex;
        uint8_t stagedTrackMask = 0;
        for (size_t t = 0; t < trackedCount; ++t) {
            if (trackedSrc[t] == sourceIndex) {
                stagedTrackMask |= static_cast<uint8_t>(1u << t);
            }
        }
        const size_t mask = capacity - 1;
        size_t index = static_cast<size_t>(currentHash) & mask;
        size_t distance = 0;
        for (;;) {
            Slot& target = slots[index];
            if (!target.IsOccupied()) {
                ConstructSlot(target, *std::launder(rawKey), *std::launder(rawValue), currentHash);
                if (originIndices != nullptr) {
                    originIndices[index] = currentOrigin;
                }
                for (size_t t = 0; t < trackedCount; ++t) {
                    if ((stagedTrackMask & static_cast<uint8_t>(1u << t)) != 0) {
                        trackedDst[t] = index;
                    }
                }
                break;
            }
            const size_t targetDistance = ProbeDistance(target.hash, index, mask);
            if (targetDistance < distance) {
                SwapFields(target, std::launder(rawKey), std::launder(rawValue), currentHash);
                distance = targetDistance;
                if (originIndices != nullptr) {
                    const size_t tempOrigin = originIndices[index];
                    originIndices[index] = currentOrigin;
                    currentOrigin = tempOrigin;
                }
                if (trackedCount != 0) {
                    uint8_t targetMask = 0;
                    for (size_t t = 0; t < trackedCount; ++t) {
                        if (trackedDst[t] == index) {
                            targetMask |= static_cast<uint8_t>(1u << t);
                            trackedDst[t] = capacity;
                        }
                    }
                    for (size_t t = 0; t < trackedCount; ++t) {
                        if ((stagedTrackMask & static_cast<uint8_t>(1u << t)) != 0) {
                            trackedDst[t] = index;
                        }
                    }
                    stagedTrackMask = targetMask;
                }
            }
            index = (index + 1) & mask;
            ++distance;
        }
        ArrayRelocator<V>::Destroy(std::launder(rawValue));
        ArrayRelocator<K>::Destroy(std::launder(rawKey));
        return true;
    }

    [[nodiscard]] bool RehashTo(size_t newCapacity, const size_t* trackedSrc = nullptr, size_t* trackedDst = nullptr,
                                size_t trackedCount = 0) noexcept {
        if (!m_allocator.IsValid() || newCapacity > UINT32_MAX) {
            return false;
        }
        size_t bytes = 0;
        if (!CheckByteSize(newCapacity, sizeof(Slot), bytes)) {
            return false;
        }
        size_t originBytes = 0;
        bool needOriginIndices = false;
        if constexpr (!kCopyKeyOnRelocate) {
            needOriginIndices = (m_size != 0);
            if (needOriginIndices && !CheckByteSize(newCapacity, sizeof(size_t), originBytes)) {
                return false;
            }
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
        for (size_t t = 0; t < trackedCount; ++t) {
            trackedDst[t] = newCapacity;
        }
        Slot* newSlots = static_cast<Slot*>(storage);
        for (size_t i = 0; i < newCapacity; ++i) {
            ::new (static_cast<void*>(newSlots + i)) Slot();
        }
        bool relocatedAll = true;
        for (size_t i = 0; i < m_capacity; ++i) {
            if (m_slots[i].IsOccupied()) {
                if (!TryRelocateSlotInto(newSlots, newCapacity, originIndices, i, m_slots[i], trackedSrc, trackedDst,
                                         trackedCount)) {
                    relocatedAll = false;
                    break;
                }
            }
        }
        if (!relocatedAll) {
            for (size_t i = newCapacity; i > 0; --i) {
                Slot& candidate = newSlots[i - 1];
                if (!candidate.IsOccupied()) {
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
        m_capacity = static_cast<uint32_t>(newCapacity);
        ++m_generation;
        return true;
    }

    template <bool OverwriteExisting, typename KeyArg, typename ValueArg>
    [[nodiscard]] MapStatus InsertInternal(KeyArg&& key, ValueArg&& value) noexcept {
        Slot* existing = FindSlot(key);
        if (existing != nullptr) {
            if constexpr (!OverwriteExisting) {
                return MapStatus::AlreadyExists;
            } else {
                AssignFromArg<V, ValueArg>(existing->ValuePtr(), value);
                return MapStatus::Ok;
            }
        }
        using KeyRaw = std::remove_reference_t<KeyArg>;
        using ValueRaw = std::remove_reference_t<ValueArg>;
        KeyRaw* keyPtr = &key;
        ValueRaw* valuePtr = &value;

        const bool needsRehash = (m_capacity == 0 || static_cast<size_t>(m_size) + 1 > m_capacity - m_capacity / 4);
        if (needsRehash) {
            size_t target = 0;
            if (!ComputeCapacity(static_cast<size_t>(m_size) + 1, target)) {
                return MapStatus::OutOfCapacity;
            }
            // Track self-referencing arguments across rehash without moving from old slots first,
            // so a failed rehash leaves the existing table completely untouched.
            size_t keySrcSlot = 0;
            size_t keyByteOffset = 0;
            const bool keyInside = LocateInsideSlots(keyPtr, keySrcSlot, keyByteOffset);
            size_t valSrcSlot = 0;
            size_t valByteOffset = 0;
            const bool valInside = LocateInsideSlots(valuePtr, valSrcSlot, valByteOffset);

            size_t trackedSrc[2] = {0, 0};
            size_t trackedDst[2] = {0, 0};
            size_t trackedCount = 0;
            size_t keyTrackIdx = 2;
            size_t valTrackIdx = 2;
            if (keyInside) {
                keyTrackIdx = trackedCount;
                trackedSrc[trackedCount++] = keySrcSlot;
            }
            if (valInside) {
                valTrackIdx = trackedCount;
                trackedSrc[trackedCount++] = valSrcSlot;
            }
            if (!RehashTo(target, trackedCount != 0 ? trackedSrc : nullptr, trackedCount != 0 ? trackedDst : nullptr,
                          trackedCount)) {
                return MapStatus::OutOfMemory;
            }
            if (keyInside) {
                if (trackedDst[keyTrackIdx] >= m_capacity) {
                    return MapStatus::OutOfCapacity;
                }
                using KeyBytePtr = std::conditional_t<std::is_const_v<KeyRaw>, const unsigned char*, unsigned char*>;
                KeyBytePtr base = reinterpret_cast<KeyBytePtr>(&m_slots[trackedDst[keyTrackIdx]]);
                keyPtr = std::launder(reinterpret_cast<KeyRaw*>(base + keyByteOffset));
            }
            if (valInside) {
                if (trackedDst[valTrackIdx] >= m_capacity) {
                    return MapStatus::OutOfCapacity;
                }
                using ValBytePtr = std::conditional_t<std::is_const_v<ValueRaw>, const unsigned char*, unsigned char*>;
                ValBytePtr base = reinterpret_cast<ValBytePtr>(&m_slots[trackedDst[valTrackIdx]]);
                valuePtr = std::launder(reinterpret_cast<ValueRaw*>(base + valByteOffset));
            }
        }
        uint64_t currentHash = HashOf(*keyPtr);
        alignas(K) unsigned char currentKeyBuf[sizeof(K)];
        alignas(V) unsigned char currentValueBuf[sizeof(V)];
        K* rawCurrentKey = reinterpret_cast<K*>(currentKeyBuf);
        V* rawCurrentValue = reinterpret_cast<V*>(currentValueBuf);
        ConstructFromArg<K, KeyArg>(rawCurrentKey, *keyPtr);
        ConstructFromArg<V, ValueArg>(rawCurrentValue, *valuePtr);
        size_t currentDistance = 0;
        const size_t mask = static_cast<size_t>(m_capacity) - 1;
        size_t index = static_cast<size_t>(currentHash) & mask;
        for (size_t probes = 0; probes < m_capacity; ++probes) {
            Slot& slot = m_slots[index];
            if (!slot.IsOccupied()) {
                ConstructSlot(slot, *std::launder(rawCurrentKey), *std::launder(rawCurrentValue), currentHash);
                ArrayRelocator<V>::Destroy(std::launder(rawCurrentValue));
                ArrayRelocator<K>::Destroy(std::launder(rawCurrentKey));
                ++m_size;
                return MapStatus::Ok;
            }
            const size_t slotDistance = ProbeDistance(slot.hash, index, mask);
            if (slotDistance < currentDistance) {
                SwapFields(slot, std::launder(rawCurrentKey), std::launder(rawCurrentValue), currentHash);
                currentDistance = slotDistance;
            }
            index = (index + 1) & mask;
            ++currentDistance;
        }
        ArrayRelocator<V>::Destroy(std::launder(rawCurrentValue));
        ArrayRelocator<K>::Destroy(std::launder(rawCurrentKey));
        return MapStatus::OutOfCapacity;
    }

    AllocatorContext m_allocator{};
    Slot* m_slots = nullptr;
    uint32_t m_capacity = 0;
    uint32_t m_size = 0;
    uint32_t m_generation = 0;
};

} // namespace nova
