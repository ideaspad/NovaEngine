#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "../hash/hash.hpp"
#include "string_view.hpp"

namespace nova {

class StringInternTable;

// Instance-scoped interned name handle (TEXT-03, TEXT-04). Equality compares
// the owning table identity and local 1-based index; equal indices from two
// tables are never considered equal. The name is only valid while its table is
// alive.
class StringName {
public:
    constexpr StringName() noexcept = default;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return m_table != nullptr && m_indexPlusOne != 0; }
    // Local 1-based intern index (0 when invalid). Only meaningful with Table().
    [[nodiscard]] constexpr uint32_t Index() const noexcept { return m_indexPlusOne; }
    [[nodiscard]] constexpr const StringInternTable* Table() const noexcept { return m_table; }
    [[nodiscard]] constexpr uint64_t TableInstanceId() const noexcept { return m_tableInstanceId; }
    [[nodiscard]] constexpr uint32_t TableGeneration() const noexcept { return m_tableGeneration; }

    [[nodiscard]] StringView View() const noexcept;
    [[nodiscard]] uint64_t Hash() const noexcept;

    [[nodiscard]] constexpr bool operator==(const StringName& other) const noexcept {
        return m_table == other.m_table && m_tableInstanceId == other.m_tableInstanceId &&
               m_tableGeneration == other.m_tableGeneration && m_indexPlusOne == other.m_indexPlusOne;
    }
    [[nodiscard]] constexpr bool operator!=(const StringName& other) const noexcept { return !(*this == other); }

private:
    friend class StringInternTable;
    constexpr StringName(const StringInternTable* table, uint32_t indexPlusOne, uint64_t tableInstanceId,
                         uint32_t tableGeneration) noexcept
        : m_table(table), m_indexPlusOne(indexPlusOne), m_tableGeneration(tableGeneration),
          m_tableInstanceId(tableInstanceId) {}

    const StringInternTable* m_table = nullptr;
    uint32_t m_indexPlusOne = 0;
    uint32_t m_tableGeneration = 0;
    uint64_t m_tableInstanceId = 0;
};

// Instance-owned intern table (TEXT-03, TEXT-04). Hash collisions are always
// resolved by byte comparison; entries and buckets are owned by the instance
// and freed on destruction. An injectable hash function lets callers force
// collisions in tests.
class StringInternTable {
public:
    using HashFn = uint64_t (*)(void* context, const char* data, size_t size, uint64_t seed) noexcept;
    static constexpr uint64_t kDefaultSeed = UINT64_C(0x9E3779B97F4A7C15);

    StringInternTable() noexcept = default;
    explicit StringInternTable(AllocatorContext allocator, HashFn hashFn = nullptr, void* hashContext = nullptr,
                               uint64_t seed = kDefaultSeed) noexcept
        : m_allocator(allocator), m_hashFn(hashFn), m_hashContext(hashContext), m_seed(seed),
          m_instanceId(NextAllocatorInstanceId()), m_generation(1) {}
    ~StringInternTable() { Release(); }

    StringInternTable(const StringInternTable&) = delete;
    StringInternTable& operator=(const StringInternTable&) = delete;
    StringInternTable(StringInternTable&&) = delete;
    StringInternTable& operator=(StringInternTable&&) = delete;

    [[nodiscard]] bool TryIntern(StringView text, StringName& outName) noexcept {
        if (!m_allocator.IsValid()) {
            return false;
        }
        const uint64_t hash = ComputeHash(text);
        if (m_bucketCount != 0) {
            const size_t bucketIndex = static_cast<size_t>(hash) & (m_bucketCount - 1);
            uint32_t cursor = m_buckets[bucketIndex];
            while (cursor != 0) {
                const Entry& entry = m_entries[cursor - 1];
                if (entry.hash == hash && entry.length == text.Size() &&
                    (entry.length == 0 || memcmp(entry.bytes, text.Data(), entry.length) == 0)) {
                    outName = StringName(this, cursor, m_instanceId, m_generation);
                    return true;
                }
                cursor = entry.nextPlusOne;
            }
        }
        if (m_entryCount >= UINT32_MAX - 1) {
            return false;
        }
        if (m_bucketCount == 0 || m_entryCount + 1 > m_bucketCount - (m_bucketCount / 4)) {
            size_t newBucketCount = m_bucketCount == 0 ? 8 : m_bucketCount;
            if (m_bucketCount != 0) {
                size_t doubled = 0;
                if (!CheckAddSize(m_bucketCount, m_bucketCount, doubled)) {
                    return false;
                }
                newBucketCount = doubled;
            }
            if (!GrowBuckets(newBucketCount)) {
                return false;
            }
        }
        if (m_entryCount == m_entryCapacity) {
            size_t newCapacity = m_entryCapacity == 0 ? 8 : m_entryCapacity;
            if (m_entryCapacity != 0) {
                size_t doubled = 0;
                if (!CheckAddSize(m_entryCapacity, m_entryCapacity, doubled)) {
                    return false;
                }
                newCapacity = doubled;
            }
            if (!GrowEntries(newCapacity)) {
                return false;
            }
        }
        size_t allocationBytes = 0;
        if (!CheckAddSize(text.Size(), 1, allocationBytes)) {
            return false;
        }
        void* bytesStorage = m_allocator.AllocateRaw(allocationBytes, 1);
        if (bytesStorage == nullptr) {
            return false;
        }
        char* bytes = static_cast<char*>(bytesStorage);
        if (text.Size() != 0) {
            memcpy(bytes, text.Data(), text.Size());
        }
        bytes[text.Size()] = '\0';
        const size_t entryIndex = m_entryCount;
        const size_t bucketIndex = static_cast<size_t>(hash) & (m_bucketCount - 1);
        Entry& entry = m_entries[entryIndex];
        entry.bytes = bytes;
        entry.length = text.Size();
        entry.hash = hash;
        entry.nextPlusOne = m_buckets[bucketIndex];
        m_buckets[bucketIndex] = static_cast<uint32_t>(entryIndex + 1);
        ++m_entryCount;
        outName = StringName(this, static_cast<uint32_t>(entryIndex + 1), m_instanceId, m_generation);
        return true;
    }

    [[nodiscard]] StringName Find(StringView text) const noexcept {
        if (m_bucketCount == 0) {
            return StringName();
        }
        const uint64_t hash = ComputeHash(text);
        const size_t bucketIndex = static_cast<size_t>(hash) & (m_bucketCount - 1);
        uint32_t cursor = m_buckets[bucketIndex];
        while (cursor != 0) {
            const Entry& entry = m_entries[cursor - 1];
            if (entry.hash == hash && entry.length == text.Size() &&
                (entry.length == 0 || memcmp(entry.bytes, text.Data(), entry.length) == 0)) {
                return StringName(this, cursor, m_instanceId, m_generation);
            }
            cursor = entry.nextPlusOne;
        }
        return StringName();
    }

    [[nodiscard]] StringView EntryView(uint32_t indexPlusOne) const noexcept {
        if (indexPlusOne == 0 || indexPlusOne > m_entryCount) {
            return StringView();
        }
        const Entry& entry = m_entries[indexPlusOne - 1];
        return StringView(entry.bytes, entry.length);
    }

    [[nodiscard]] uint64_t EntryHash(uint32_t indexPlusOne) const noexcept {
        if (indexPlusOne == 0 || indexPlusOne > m_entryCount) {
            return 0;
        }
        return m_entries[indexPlusOne - 1].hash;
    }

    [[nodiscard]] size_t Count() const noexcept { return m_entryCount; }
    [[nodiscard]] uint64_t InstanceId() const noexcept { return m_instanceId; }
    [[nodiscard]] uint32_t Generation() const noexcept { return m_generation; }
    [[nodiscard]] size_t BucketCount() const noexcept { return m_bucketCount; }
    [[nodiscard]] AllocatorContext GetAllocator() const noexcept { return m_allocator; }

    void Clear() noexcept {
        if (m_entries != nullptr) {
            for (size_t i = 0; i < m_entryCount; ++i) {
                Entry& entry = m_entries[i];
                if (entry.bytes != nullptr) {
                    if (m_allocator.IsValid()) {
                        size_t bytes = 0;
                        if (CheckAddSize(entry.length, 1, bytes)) {
                            m_allocator.DeallocateRaw(entry.bytes, bytes, 1);
                        }
                    }
                    entry.bytes = nullptr;
                }
            }
        }
        if (m_buckets != nullptr) {
            memset(m_buckets, 0, m_bucketCount * sizeof(uint32_t));
        }
        m_entryCount = 0;
        if (m_instanceId != 0) {
            if (m_generation == UINT32_MAX) {
                m_instanceId = NextAllocatorInstanceId();
                m_generation = 1;
            } else {
                ++m_generation;
            }
        }
    }

    void Release() noexcept {
        Clear();
        if (m_entries != nullptr) {
            if (m_allocator.IsValid()) {
                size_t bytes = 0;
                if (CheckByteSize(m_entryCapacity, sizeof(Entry), bytes)) {
                    m_allocator.DeallocateRaw(m_entries, bytes, alignof(Entry));
                }
            }
            m_entries = nullptr;
        }
        if (m_buckets != nullptr) {
            if (m_allocator.IsValid()) {
                size_t bytes = 0;
                if (CheckByteSize(m_bucketCount, sizeof(uint32_t), bytes)) {
                    m_allocator.DeallocateRaw(m_buckets, bytes, alignof(uint32_t));
                }
            }
            m_buckets = nullptr;
        }
        m_entryCapacity = 0;
        m_entryCount = 0;
        m_bucketCount = 0;
    }

private:
    struct Entry {
        char* bytes = nullptr;
        size_t length = 0;
        uint64_t hash = 0;
        uint32_t nextPlusOne = 0;
    };

    [[nodiscard]] uint64_t ComputeHash(StringView text) const noexcept {
        if (m_hashFn != nullptr) {
            return m_hashFn(m_hashContext, text.Data(), text.Size(), m_seed);
        }
        return Fnv1a64(text.Data(), text.Size()) ^ m_seed;
    }

    [[nodiscard]] bool GrowBuckets(size_t newBucketCount) noexcept {
        size_t bytes = 0;
        if (!CheckByteSize(newBucketCount, sizeof(uint32_t), bytes)) {
            return false;
        }
        void* storage = m_allocator.AllocateRaw(bytes, alignof(uint32_t));
        if (storage == nullptr) {
            return false;
        }
        uint32_t* newBuckets = static_cast<uint32_t*>(storage);
        memset(newBuckets, 0, bytes);
        const size_t mask = newBucketCount - 1;
        for (size_t i = 0; i < m_entryCount; ++i) {
            const size_t bucketIndex = static_cast<size_t>(m_entries[i].hash) & mask;
            m_entries[i].nextPlusOne = newBuckets[bucketIndex];
            newBuckets[bucketIndex] = static_cast<uint32_t>(i + 1);
        }
        if (m_buckets != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_bucketCount, sizeof(uint32_t), oldBytes)) {
                m_allocator.DeallocateRaw(m_buckets, oldBytes, alignof(uint32_t));
            }
        }
        m_buckets = newBuckets;
        m_bucketCount = newBucketCount;
        return true;
    }

    [[nodiscard]] bool GrowEntries(size_t newCapacity) noexcept {
        size_t bytes = 0;
        if (!CheckByteSize(newCapacity, sizeof(Entry), bytes)) {
            return false;
        }
        void* storage = m_allocator.AllocateRaw(bytes, alignof(Entry));
        if (storage == nullptr) {
            return false;
        }
        Entry* newEntries = static_cast<Entry*>(storage);
        for (size_t i = 0; i < m_entryCount; ++i) {
            newEntries[i] = m_entries[i];
        }
        if (m_entries != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(m_entryCapacity, sizeof(Entry), oldBytes)) {
                m_allocator.DeallocateRaw(m_entries, oldBytes, alignof(Entry));
            }
        }
        m_entries = newEntries;
        m_entryCapacity = newCapacity;
        return true;
    }

    AllocatorContext m_allocator{};
    HashFn m_hashFn = nullptr;
    void* m_hashContext = nullptr;
    uint64_t m_seed = kDefaultSeed;
    uint64_t m_instanceId = 0;
    uint32_t m_generation = 0;
    Entry* m_entries = nullptr;
    size_t m_entryCapacity = 0;
    size_t m_entryCount = 0;
    uint32_t* m_buckets = nullptr;
    size_t m_bucketCount = 0;
};

inline StringView StringName::View() const noexcept {
    if (m_table == nullptr || m_indexPlusOne == 0 || m_tableInstanceId != m_table->InstanceId() ||
        m_tableGeneration != m_table->Generation()) {
        return StringView();
    }
    return m_table->EntryView(m_indexPlusOne);
}

inline uint64_t StringName::Hash() const noexcept {
    if (m_table == nullptr || m_indexPlusOne == 0 || m_tableInstanceId != m_table->InstanceId() ||
        m_tableGeneration != m_table->Generation()) {
        return 0;
    }
    return m_table->EntryHash(m_indexPlusOne);
}

} // namespace nova
