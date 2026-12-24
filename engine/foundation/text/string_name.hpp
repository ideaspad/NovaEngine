#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <atomic>
#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif
#include <new>
#include <type_traits>
#include <utility>

#include "../memory/allocator.hpp"
#include "../memory/capacity.hpp"
#include "../hash/hash.hpp"
#include "string_view.hpp"

namespace nova {

namespace detail {
class LiveInternTableRegistry;
} // namespace detail

class StringInternTable;

// Instance-scoped interned name handle (TEXT-03, TEXT-04). Equality compares
// the owning table identity and local 1-based index; equal indices from two
// tables are never considered equal. The name is only valid while its table is
// alive.
class StringName {
public:
    constexpr StringName() noexcept = default;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return m_table != nullptr && m_indexPlusOne != 0 && m_tableInstanceId != 0 && m_tableGeneration != 0;
    }
    // Local 1-based intern index (0 when invalid). Only meaningful with Table().
    [[nodiscard]] constexpr uint32_t Index() const noexcept { return m_indexPlusOne; }
    [[nodiscard]] constexpr const StringInternTable* Table() const noexcept { return m_table; }
    [[nodiscard]] constexpr uint64_t TableInstanceId() const noexcept { return m_tableInstanceId; }
    [[nodiscard]] constexpr uint32_t TableGeneration() const noexcept { return m_tableGeneration; }

    // Hash copies its result. View borrows the bytes, which survive append-only
    // growth. The owner must finish all view use before Clear/Release/destruction.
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
// collisions in tests. Table operations have one owner. Published names may
// resolve concurrently with TryIntern. Publish names with external synchronization.
class StringInternTable {
public:
    using HashFn = uint64_t (*)(void* context, const char* data, size_t size, uint64_t seed) noexcept;
    static constexpr uint64_t kDefaultSeed = UINT64_C(0x9E3779B97F4A7C15);

    StringInternTable() noexcept = default;
    explicit StringInternTable(AllocatorContext allocator, HashFn hashFn = nullptr, void* hashContext = nullptr,
                               uint64_t seed = kDefaultSeed) noexcept
        : m_allocator(allocator), m_hashFn(hashFn), m_hashContext(hashContext), m_seed(seed),
          m_instanceId(NextNonZeroInstanceId()), m_generation(1) {
        RegisterLiveTable();
    }
    ~StringInternTable() noexcept {
        UnregisterLiveTable();
        Release();
    }

    StringInternTable(const StringInternTable&) = delete;
    StringInternTable& operator=(const StringInternTable&) = delete;
    StringInternTable(StringInternTable&&) = delete;
    StringInternTable& operator=(StringInternTable&&) = delete;

    [[nodiscard]] bool TryIntern(StringView text, StringName& outName) noexcept {
        if (!m_allocator.IsValid() || m_instanceId == 0) {
            return false;
        }
        if (text.Size() != 0 && text.Data() == nullptr) {
            return false;
        }
        size_t allocationBytes = 0;
        if (!CheckAddSize(text.Size(), 1, allocationBytes)) {
            return false;
        }
        const uint64_t hash = ComputeHash(text);
        if (m_bucketCount != 0 && m_buckets != nullptr && m_entries != nullptr) {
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
        uint64_t publishedInstanceId = 0;
        uint32_t publishedGeneration = 0;
        LockLiveRegistry();
        Entry* entryPtr = ::new (static_cast<void*>(m_entries + entryIndex)) Entry{};
        entryPtr->bytes = bytes;
        entryPtr->length = text.Size();
        entryPtr->hash = hash;
        entryPtr->nextPlusOne = m_buckets[bucketIndex];
        m_buckets[bucketIndex] = static_cast<uint32_t>(entryIndex + 1);
        ++m_entryCount;
        publishedInstanceId = m_instanceId;
        publishedGeneration = m_generation;
        UnlockLiveRegistry();
        outName = StringName(this, static_cast<uint32_t>(entryIndex + 1), publishedInstanceId, publishedGeneration);
        return true;
    }

    [[nodiscard]] StringName Find(StringView text) const noexcept {
        if (m_bucketCount == 0 || m_buckets == nullptr || m_entries == nullptr) {
            return StringName();
        }
        if (text.Size() != 0 && text.Data() == nullptr) {
            return StringName();
        }
        size_t allocationBytes = 0;
        if (!CheckAddSize(text.Size(), 1, allocationBytes)) {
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
        if (indexPlusOne == 0 || indexPlusOne > m_entryCount || m_entries == nullptr) {
            return StringView();
        }
        const Entry& entry = m_entries[indexPlusOne - 1];
        return StringView(entry.bytes, entry.length);
    }

    [[nodiscard]] uint64_t EntryHash(uint32_t indexPlusOne) const noexcept {
        if (indexPlusOne == 0 || indexPlusOne > m_entryCount || m_entries == nullptr) {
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
        LockLiveRegistry();
        const size_t oldCount = m_entryCount;
        m_entryCount = 0;
        if (m_buckets != nullptr) {
            size_t bucketBytes = 0;
            if (CheckByteSize(m_bucketCount, sizeof(uint32_t), bucketBytes) && bucketBytes != 0) {
                memset(m_buckets, 0, bucketBytes);
            }
        }
        if (m_instanceId != 0) {
            if (m_generation == UINT32_MAX) {
                m_instanceId = NextNonZeroInstanceId();
                m_generation = 1;
            } else {
                ++m_generation;
            }
        }
        UnlockLiveRegistry();
        if (m_entries != nullptr) {
            for (size_t i = 0; i < oldCount; ++i) {
                Entry& entry = m_entries[i];
                char* const entryBytes = entry.bytes;
                const size_t entryLength = entry.length;
                entry.bytes = nullptr;
                entry.length = 0;
                entry.hash = 0;
                entry.nextPlusOne = 0;
                if (entryBytes != nullptr && m_allocator.IsValid()) {
                    size_t bytes = 0;
                    if (CheckAddSize(entryLength, 1, bytes)) {
                        (void)m_allocator.DeallocateRaw(entryBytes, bytes, 1);
                    }
                }
            }
        }
    }

    void Release() noexcept {
        Clear();
        LockLiveRegistry();
        Entry* const oldEntries = m_entries;
        const size_t oldEntryCapacity = m_entryCapacity;
        uint32_t* const oldBuckets = m_buckets;
        const size_t oldBucketCount = m_bucketCount;
        m_entries = nullptr;
        m_entryCapacity = 0;
        m_entryCount = 0;
        m_buckets = nullptr;
        m_bucketCount = 0;
        UnlockLiveRegistry();
        if (oldEntries != nullptr && m_allocator.IsValid()) {
            size_t bytes = 0;
            if (CheckByteSize(oldEntryCapacity, sizeof(Entry), bytes)) {
                (void)m_allocator.DeallocateRaw(oldEntries, bytes, alignof(Entry));
            }
        }
        if (oldBuckets != nullptr && m_allocator.IsValid()) {
            size_t bytes = 0;
            if (CheckByteSize(oldBucketCount, sizeof(uint32_t), bytes)) {
                (void)m_allocator.DeallocateRaw(oldBuckets, bytes, alignof(uint32_t));
            }
        }
    }

private:
    friend class detail::LiveInternTableRegistry;

    [[nodiscard]] static uint64_t NextNonZeroInstanceId() noexcept {
        uint64_t id = NextAllocatorInstanceId();
        if (id == 0) {
            id = NextAllocatorInstanceId();
        }
        return id;
    }

    void RegisterLiveTable() noexcept;
    void UnregisterLiveTable() noexcept;
    void LockLiveRegistry() noexcept;
    void UnlockLiveRegistry() noexcept;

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
        if (!IsPowerOfTwo(newBucketCount)) {
            return false;
        }
        size_t bytes = 0;
        if (!CheckByteSize(newBucketCount, sizeof(uint32_t), bytes)) {
            return false;
        }
        void* storage = m_allocator.AllocateRaw(bytes, alignof(uint32_t));
        if (storage == nullptr) {
            return false;
        }
        if ((reinterpret_cast<uintptr_t>(storage) & (alignof(uint32_t) - 1u)) != 0u) {
            (void)m_allocator.DeallocateRaw(storage, bytes, alignof(uint32_t));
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
        uint32_t* const oldBuckets = m_buckets;
        const size_t oldBucketCount = m_bucketCount;
        m_buckets = newBuckets;
        m_bucketCount = newBucketCount;
        if (oldBuckets != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(oldBucketCount, sizeof(uint32_t), oldBytes)) {
                (void)m_allocator.DeallocateRaw(oldBuckets, oldBytes, alignof(uint32_t));
            }
        }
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
        if ((reinterpret_cast<uintptr_t>(storage) & (alignof(Entry) - 1u)) != 0u) {
            (void)m_allocator.DeallocateRaw(storage, bytes, alignof(Entry));
            return false;
        }
        Entry* newEntries = static_cast<Entry*>(storage);
        for (size_t i = 0; i < m_entryCount; ++i) {
            ::new (static_cast<void*>(newEntries + i)) Entry(m_entries[i]);
        }
        LockLiveRegistry();
        Entry* const oldEntries = m_entries;
        const size_t oldCapacity = m_entryCapacity;
        m_entries = newEntries;
        m_entryCapacity = newCapacity;
        UnlockLiveRegistry();
        if (oldEntries != nullptr) {
            size_t oldBytes = 0;
            if (CheckByteSize(oldCapacity, sizeof(Entry), oldBytes)) {
                (void)m_allocator.DeallocateRaw(oldEntries, oldBytes, alignof(Entry));
            }
        }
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
    StringInternTable* m_registryPrev = nullptr;
    StringInternTable* m_registryNext = nullptr;
    bool m_registered = false;
};

namespace detail {

// Zero-allocation intrusive registry of live StringInternTable instances so
// StringName::View() and StringName::Hash() never dereference a destroyed table.
class LiveInternTableRegistry {
public:
    constexpr LiveInternTableRegistry() noexcept = default;

    [[nodiscard]] static LiveInternTableRegistry& For(const StringInternTable* table) noexcept {
#if defined(__wasm__) && !defined(__EMSCRIPTEN_PTHREADS__)
        // Single-threaded Web has no lock contention. Preserve its size budget.
        (void)table;
        static LiveInternTableRegistry registry;
        return registry;
#else
        // The address is available even for stale names. Never read identity
        // from the target before locking and confirming membership. Clear may
        // rotate the instance ID, so it must not change the selected lock.
        static LiveInternTableRegistry stripes[32];
        const uintptr_t address = reinterpret_cast<uintptr_t>(table);
        return stripes[((address >> 4u) ^ (address >> 11u)) & 31u];
#endif
    }

    void Register(StringInternTable* table) noexcept {
        if (table == nullptr || table->m_instanceId == 0) {
            return;
        }
        Lock();
        if (!table->m_registered) {
            table->m_registryPrev = nullptr;
            table->m_registryNext = m_head;
            if (m_head != nullptr) {
                m_head->m_registryPrev = table;
            }
            m_head = table;
            table->m_registered = true;
        }
        Unlock();
    }

    void Unregister(StringInternTable* table) noexcept {
        if (table == nullptr) {
            return;
        }
        Lock();
        if (table->m_registered) {
            if (table->m_registryPrev != nullptr) {
                table->m_registryPrev->m_registryNext = table->m_registryNext;
            } else {
                m_head = table->m_registryNext;
            }
            if (table->m_registryNext != nullptr) {
                table->m_registryNext->m_registryPrev = table->m_registryPrev;
            }
            table->m_registryPrev = nullptr;
            table->m_registryNext = nullptr;
            table->m_registered = false;
        }
        Unlock();
    }

    [[nodiscard]] StringView LookupEntryView(const StringInternTable* table, uint64_t instanceId,
                                             uint32_t generation, uint32_t indexPlusOne) noexcept {
        if (table == nullptr || instanceId == 0 || generation == 0 || indexPlusOne == 0) {
            return StringView();
        }
        const uintptr_t targetAddr = reinterpret_cast<uintptr_t>(table);
        StringView result;
        Lock();
        for (const StringInternTable* cur = m_head; cur != nullptr; cur = cur->m_registryNext) {
            if (reinterpret_cast<uintptr_t>(cur) == targetAddr) {
                if (cur->m_instanceId == instanceId && cur->m_generation == generation) {
                    result = cur->EntryView(indexPlusOne);
                }
                break;
            }
        }
        Unlock();
        return result;
    }

    [[nodiscard]] uint64_t LookupEntryHash(const StringInternTable* table, uint64_t instanceId,
                                           uint32_t generation, uint32_t indexPlusOne) noexcept {
        if (table == nullptr || instanceId == 0 || generation == 0 || indexPlusOne == 0) {
            return 0;
        }
        const uintptr_t targetAddr = reinterpret_cast<uintptr_t>(table);
        uint64_t result = 0;
        Lock();
        for (const StringInternTable* cur = m_head; cur != nullptr; cur = cur->m_registryNext) {
            if (reinterpret_cast<uintptr_t>(cur) == targetAddr) {
                if (cur->m_instanceId == instanceId && cur->m_generation == generation) {
                    result = cur->EntryHash(indexPlusOne);
                }
                break;
            }
        }
        Unlock();
        return result;
    }

    void Lock() noexcept {
        uint32_t spins = 1u;
        while (m_locked.exchange(true, std::memory_order_acquire)) {
            do {
                for (uint32_t i = 0; i < spins; ++i) {
                    CpuPause();
                }
                if (spins < 64u) {
                    spins <<= 1u;
                }
            } while (m_locked.load(std::memory_order_relaxed));
        }
    }

    void Unlock() noexcept { m_locked.store(false, std::memory_order_release); }

private:
    static void CpuPause() noexcept {
#if defined(_MSC_VER) && defined(_M_X64)
        _mm_pause();
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(__i386__))
        __builtin_ia32_pause();
#elif (defined(__GNUC__) || defined(__clang__)) && (defined(__aarch64__) || defined(__arm__))
        __asm__ __volatile__("yield" ::: "memory");
#else
        volatile uint32_t sink = 0u;
        (void)sink;
#endif
    }

#if !defined(__wasm__) || defined(__EMSCRIPTEN_PTHREADS__)
    alignas(64)
#endif
    std::atomic<bool> m_locked{false};
    StringInternTable* m_head = nullptr;
};

} // namespace detail

inline void StringInternTable::RegisterLiveTable() noexcept {
    detail::LiveInternTableRegistry::For(this).Register(this);
}

inline void StringInternTable::UnregisterLiveTable() noexcept {
    detail::LiveInternTableRegistry::For(this).Unregister(this);
}

inline void StringInternTable::LockLiveRegistry() noexcept {
    detail::LiveInternTableRegistry::For(this).Lock();
}

inline void StringInternTable::UnlockLiveRegistry() noexcept {
    detail::LiveInternTableRegistry::For(this).Unlock();
}

inline StringView StringName::View() const noexcept {
    return detail::LiveInternTableRegistry::For(m_table).LookupEntryView(m_table, m_tableInstanceId,
                                                                       m_tableGeneration, m_indexPlusOne);
}

inline uint64_t StringName::Hash() const noexcept {
    return detail::LiveInternTableRegistry::For(m_table).LookupEntryHash(m_table, m_tableInstanceId,
                                                                       m_tableGeneration, m_indexPlusOne);
}

// HashKey support for StringName. Template form avoids redefinition with the
// legacy non-template overload in reflection/registry/type_info.hpp while still
// being found by ADL for FlatHashMap<StringName, V>. Keys stored in a
// FlatHashMap<StringName, V> must outlive map lookup/removal (their owning
// StringInternTable must remain alive and not be cleared while queried).
template <typename T, std::enable_if_t<std::is_same_v<T, StringName>, int> = 0>
[[nodiscard]] inline uint64_t HashKey(const T& name) noexcept {
    return name.IsValid() ? name.Hash() : 0;
}

static_assert(std::is_trivially_copyable_v<StringName>, "StringName must remain trivially copyable");
static_assert(std::is_trivially_destructible_v<StringName>, "StringName must remain trivially destructible");
static_assert(std::is_standard_layout_v<StringName>, "StringName must remain standard-layout");
static_assert(std::is_nothrow_default_constructible_v<StringName>, "StringName must be nothrow default-constructible");
static_assert(sizeof(StringName) == (alignof(uint64_t) == 8u ? 24u : 20u), "StringName ABI size invariant");
static_assert(alignof(StringName) == (alignof(uint64_t) >= alignof(void*) ? alignof(uint64_t) : alignof(void*)),
              "StringName ABI alignment invariant");
static_assert(!StringName{}.IsValid() && StringName{}.Index() == 0u && StringName{}.Table() == nullptr &&
                  StringName{}.TableInstanceId() == 0u && StringName{}.TableGeneration() == 0u &&
                  StringName{} == StringName{},
              "Default StringName invalid handle invariant");
static_assert(!std::is_copy_constructible_v<StringInternTable> && !std::is_copy_assignable_v<StringInternTable>,
              "StringInternTable must be non-copyable");
static_assert(!std::is_move_constructible_v<StringInternTable> && !std::is_move_assignable_v<StringInternTable>,
              "StringInternTable must be non-movable");
static_assert(std::is_nothrow_default_constructible_v<StringInternTable> &&
                  std::is_nothrow_destructible_v<StringInternTable>,
              "StringInternTable default construction and destruction must be noexcept");
static_assert(StringInternTable::kDefaultSeed != 0u, "StringInternTable default seed must be non-zero");

} // namespace nova
