#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <utility>

#include "test_harness.hpp"
#include "../hash/flat_hash_map.hpp"
#include "../hash/hash.hpp"
#include "../sequence/optional.hpp"

namespace nova::test {

struct CollidingKey {
    uint64_t id = 0;
    bool operator==(const CollidingKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const CollidingKey& key) noexcept { return key.id % 3; }

struct MoveOnlyCollideKey {
    AllocatorContext allocator{};
    uint64_t* tagBuf = nullptr;
    uint64_t id = 0;
    inline static int live = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;

    MoveOnlyCollideKey() noexcept { ++live; }
    MoveOnlyCollideKey(AllocatorContext alloc, uint64_t keyId) noexcept : allocator(alloc), id(keyId) {
        ++live;
        if (allocator.IsValid()) {
            void* mem = allocator.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                tagBuf = static_cast<uint64_t*>(mem);
                *tagBuf = keyId ^ UINT64_C(0xA5A5A5A5A5A5A5A5);
            }
        }
    }
    MoveOnlyCollideKey(const MoveOnlyCollideKey&) = delete;
    MoveOnlyCollideKey& operator=(const MoveOnlyCollideKey&) = delete;
    MoveOnlyCollideKey(MoveOnlyCollideKey&& other) noexcept
        : allocator(other.allocator), tagBuf(other.tagBuf), id(other.id) {
        other.tagBuf = nullptr;
        other.id = UINT64_MAX;
        ++live;
    }
    MoveOnlyCollideKey& operator=(MoveOnlyCollideKey&& other) noexcept {
        if (this != &other) {
            if (tagBuf != nullptr && allocator.IsValid()) {
                (void)allocator.DeallocateRaw(tagBuf, sizeof(uint64_t), alignof(uint64_t));
            }
            allocator = other.allocator;
            tagBuf = other.tagBuf;
            id = other.id;
            other.tagBuf = nullptr;
            other.id = UINT64_MAX;
        }
        return *this;
    }
    ~MoveOnlyCollideKey() {
        if (tagBuf != nullptr && allocator.IsValid()) {
            (void)allocator.DeallocateRaw(tagBuf, sizeof(uint64_t), alignof(uint64_t));
            tagBuf = nullptr;
        }
        --live;
    }
    bool operator==(const MoveOnlyCollideKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const MoveOnlyCollideKey&) noexcept { return UINT64_C(0x42424242); }

struct MoveOnlyMapValue {
    AllocatorContext allocator{};
    uint64_t* payload = nullptr;
    uint64_t value = 0;
    inline static int live = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;

    MoveOnlyMapValue() noexcept { ++live; }
    MoveOnlyMapValue(AllocatorContext alloc, uint64_t v) noexcept : allocator(alloc), value(v) {
        ++live;
        if (allocator.IsValid()) {
            void* mem = allocator.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                payload = static_cast<uint64_t*>(mem);
                *payload = v * 17u + 3u;
            }
        }
    }
    MoveOnlyMapValue(const MoveOnlyMapValue&) = delete;
    MoveOnlyMapValue& operator=(const MoveOnlyMapValue&) = delete;
    MoveOnlyMapValue(MoveOnlyMapValue&& other) noexcept
        : allocator(other.allocator), payload(other.payload), value(other.value) {
        other.payload = nullptr;
        other.value = UINT64_MAX;
        ++live;
    }
    MoveOnlyMapValue& operator=(MoveOnlyMapValue&& other) noexcept {
        if (this != &other) {
            if (payload != nullptr && allocator.IsValid()) {
                (void)allocator.DeallocateRaw(payload, sizeof(uint64_t), alignof(uint64_t));
            }
            allocator = other.allocator;
            payload = other.payload;
            value = other.value;
            other.payload = nullptr;
            other.value = UINT64_MAX;
        }
        return *this;
    }
    ~MoveOnlyMapValue() {
        if (payload != nullptr && allocator.IsValid()) {
            (void)allocator.DeallocateRaw(payload, sizeof(uint64_t), alignof(uint64_t));
            payload = nullptr;
        }
        --live;
    }
};

struct NonNoexceptMoveOnlyVal {
    AllocatorContext allocator{};
    uint64_t* payload = nullptr;
    uint64_t value = 0;
    inline static int live = 0;
    inline static int ctors = 0;
    inline static int dtors = 0;
    inline static int relocateCalls = 0;
    inline static int failAtCall = -1;

    static void ResetCounters() noexcept {
        live = 0;
        ctors = 0;
        dtors = 0;
        relocateCalls = 0;
        failAtCall = -1;
    }

    NonNoexceptMoveOnlyVal() noexcept(false) {
        ++live;
        ++ctors;
    }
    NonNoexceptMoveOnlyVal(AllocatorContext alloc, uint64_t v) noexcept(false) : allocator(alloc), value(v) {
        ++live;
        ++ctors;
        if (allocator.IsValid()) {
            void* mem = allocator.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
            if (mem != nullptr) {
                payload = static_cast<uint64_t*>(mem);
                *payload = v * 31u + 11u;
            }
        }
    }
    NonNoexceptMoveOnlyVal(const NonNoexceptMoveOnlyVal&) = delete;
    NonNoexceptMoveOnlyVal& operator=(const NonNoexceptMoveOnlyVal&) = delete;
    NonNoexceptMoveOnlyVal(NonNoexceptMoveOnlyVal&& other) noexcept(false)
        : allocator(other.allocator), payload(other.payload), value(other.value) {
        other.payload = nullptr;
        other.value = UINT64_MAX;
        ++live;
        ++ctors;
    }
    NonNoexceptMoveOnlyVal& operator=(NonNoexceptMoveOnlyVal&& other) noexcept(false) {
        if (this != &other) {
            if (payload != nullptr && allocator.IsValid()) {
                (void)allocator.DeallocateRaw(payload, sizeof(uint64_t), alignof(uint64_t));
            }
            allocator = other.allocator;
            payload = other.payload;
            value = other.value;
            other.payload = nullptr;
            other.value = UINT64_MAX;
        }
        return *this;
    }
    ~NonNoexceptMoveOnlyVal() {
        if (payload != nullptr && allocator.IsValid()) {
            (void)allocator.DeallocateRaw(payload, sizeof(uint64_t), alignof(uint64_t));
            payload = nullptr;
        }
        --live;
        ++dtors;
    }
};

struct ForcedBucketKey {
    uint64_t id = 0;
    uint64_t hashInput = 0;
    bool operator==(const ForcedBucketKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const ForcedBucketKey& k) noexcept { return k.hashInput; }

} // namespace nova::test

namespace nova {

template <>
struct ArrayRelocator<test::MoveOnlyCollideKey> {
    [[nodiscard]] static bool MoveConstruct(test::MoveOnlyCollideKey* dst, test::MoveOnlyCollideKey& src) noexcept {
        ++test::MoveOnlyCollideKey::relocateCalls;
        if (test::MoveOnlyCollideKey::failAtCall > 0 &&
            test::MoveOnlyCollideKey::relocateCalls == test::MoveOnlyCollideKey::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dst)) test::MoveOnlyCollideKey(std::move(src));
        return true;
    }
    [[nodiscard]] static bool CopyConstruct(test::MoveOnlyCollideKey*, const test::MoveOnlyCollideKey&) noexcept {
        return false;
    }
    static void Destroy(test::MoveOnlyCollideKey* obj) noexcept { obj->~MoveOnlyCollideKey(); }
};

template <>
struct ArrayRelocator<test::MoveOnlyMapValue> {
    [[nodiscard]] static bool MoveConstruct(test::MoveOnlyMapValue* dst, test::MoveOnlyMapValue& src) noexcept {
        ++test::MoveOnlyMapValue::relocateCalls;
        if (test::MoveOnlyMapValue::failAtCall > 0 &&
            test::MoveOnlyMapValue::relocateCalls == test::MoveOnlyMapValue::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dst)) test::MoveOnlyMapValue(std::move(src));
        return true;
    }
    [[nodiscard]] static bool CopyConstruct(test::MoveOnlyMapValue*, const test::MoveOnlyMapValue&) noexcept {
        return false;
    }
    static void Destroy(test::MoveOnlyMapValue* obj) noexcept { obj->~MoveOnlyMapValue(); }
};

template <>
struct ArrayRelocator<test::NonNoexceptMoveOnlyVal> {
    [[nodiscard]] static bool MoveConstruct(test::NonNoexceptMoveOnlyVal* dst,
                                            test::NonNoexceptMoveOnlyVal& src) noexcept {
        ++test::NonNoexceptMoveOnlyVal::relocateCalls;
        if (test::NonNoexceptMoveOnlyVal::failAtCall > 0 &&
            test::NonNoexceptMoveOnlyVal::relocateCalls == test::NonNoexceptMoveOnlyVal::failAtCall) {
            return false;
        }
        ::new (static_cast<void*>(dst)) test::NonNoexceptMoveOnlyVal(std::move(src));
        return true;
    }
    [[nodiscard]] static bool CopyConstruct(test::NonNoexceptMoveOnlyVal*,
                                            const test::NonNoexceptMoveOnlyVal&) noexcept {
        return false;
    }
    static void Destroy(test::NonNoexceptMoveOnlyVal* obj) noexcept { obj->~NonNoexceptMoveOnlyVal(); }
};

} // namespace nova

namespace nova::test {

namespace {

void HashDeterministicVectors(TestContext& context) {
    NOVA_CHECK(context, Fnv1a64("", 0) == kFnvOffsetBasis64);
    NOVA_CHECK(context, Fnv1a64(nullptr, 0) == kFnvOffsetBasis64);
    NOVA_CHECK(context, Fnv1a64(StringView("a")) == UINT64_C(12638187200555641996));
    NOVA_CHECK(context, Fnv1a64(StringView("hello")) == UINT64_C(11831194018420276491));
    NOVA_CHECK(context, Fnv1a64(StringView()) == kFnvOffsetBasis64);
    NOVA_CHECK(context, Hash64(StringView(""), 0) == UINT64_C(18245329596460922824));
    NOVA_CHECK(context, Hash64(StringView("hello"), 0) == UINT64_C(8598028013266430258));
    NOVA_CHECK(context, Hash64(StringView("hello"), 42) == UINT64_C(2054570879657029220));
    uint8_t sequence[64];
    for (int i = 0; i < 64; ++i) {
        sequence[i] = static_cast<uint8_t>(i);
    }
    NOVA_CHECK(context, Hash64(sequence, 64, 0) == UINT64_C(12399524303766013417));
    alignas(16) uint8_t unalignedBuf[144] = {};
    for (size_t i = 0; i < 128; ++i) {
        unalignedBuf[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
    }
    for (size_t shift = 1; shift <= 7; ++shift) {
        uint8_t shifted[144] = {};
        memcpy(shifted + shift, unalignedBuf, 128);
        for (size_t len = 0; len <= 128; len += 13) {
            NOVA_CHECK(context, Hash64(unalignedBuf, len, 77) == Hash64(shifted + shift, len, 77));
        }
        NOVA_CHECK(context, Hash64(unalignedBuf, 64, 0) == Hash64(shifted + shift, 64, 0));
    }
    NOVA_CHECK(context, Hash64("hello", 5, 0) == Hash64("hello", 5, 0));
    NOVA_CHECK(context, Hash64("hello", 5, 1) != Hash64("hello", 5, 0));
    NOVA_CHECK(context, kHashAlgorithmVersion == 1);
    NOVA_CHECK(context, Mix64(0) == 0);
    NOVA_CHECK(context, Mix64(1) == UINT64_C(6238072747940578789));
    NOVA_CHECK(context, nova::HashKey(static_cast<uint64_t>(0)) == Mix64(0));
    NOVA_CHECK(context, nova::HashKey(static_cast<uint32_t>(1)) == Mix64(1));
    NOVA_CHECK(context, nova::HashKey(static_cast<int64_t>(-1)) == Mix64(UINT64_MAX));
    NOVA_CHECK(context, Fnv1a64("abc", 3) != Fnv1a64("abd", 3));
}

void FlatHashMapCollisionsAndLookup(TestContext& context) {
    TestAllocator allocator;
    using Map = FlatHashMap<CollidingKey, int>;
    {
        Map map(allocator.Context());
        NOVA_CHECK(context, map.Size() == 0 && map.Capacity() == 0);
        const CollidingKey missing{99};
        NOVA_CHECK(context, map.Find(missing) == nullptr && !map.Contains(missing));
        NOVA_CHECK(context, map.Size() == 0 && map.Capacity() == 0 && allocator.Attempts() == 0);
        for (uint64_t i = 1; i <= 12; ++i) {
            NOVA_CHECK(context, map.TryInsert(CollidingKey{i}, static_cast<int>(i * 10)) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.Size() == 12);
        for (uint64_t i = 1; i <= 12; ++i) {
            int* found = map.Find(CollidingKey{i});
            NOVA_CHECK(context, found != nullptr && *found == static_cast<int>(i * 10));
        }
        const uint64_t attemptsBefore = allocator.Attempts();
        for (uint64_t i = 20; i < 40; ++i) {
            NOVA_CHECK(context, map.Find(CollidingKey{i}) == nullptr);
        }
        NOVA_CHECK(context, map.Size() == 12 && allocator.Attempts() == attemptsBefore);
        NOVA_CHECK(context, map.TryInsert(CollidingKey{5}, -1) == Map::MapStatus::AlreadyExists);
        NOVA_CHECK(context, map.Find(CollidingKey{5}) != nullptr && *map.Find(CollidingKey{5}) == 50);
        NOVA_CHECK(context, map.TryInsertOrAssign(CollidingKey{5}, 55) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Find(CollidingKey{5}) != nullptr && *map.Find(CollidingKey{5}) == 55);
        for (uint64_t i = 1; i <= 12; i += 2) {
            int removed = -1;
            const int expectedValue = i == 5 ? 55 : static_cast<int>(i * 10);
            NOVA_CHECK(context, map.TryRemove(CollidingKey{i}, &removed) && removed == expectedValue);
            NOVA_CHECK(context, map.Find(CollidingKey{i}) == nullptr);
            NOVA_CHECK(context, !map.TryRemove(CollidingKey{i}, nullptr));
        }
        NOVA_CHECK(context, map.Size() == 6);
        for (uint64_t i = 2; i <= 12; i += 2) {
            int* found = map.Find(CollidingKey{i});
            NOVA_CHECK(context, found != nullptr && *found == static_cast<int>(i * 10));
        }
        for (uint64_t i = 1; i <= 12; i += 2) {
            NOVA_CHECK(context, map.TryInsert(CollidingKey{i}, static_cast<int>(i * 100)) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.Size() == 12);
        for (uint64_t i = 1; i <= 12; ++i) {
            int* found = map.Find(CollidingKey{i});
            const int expectedValue = (i & 1u) ? static_cast<int>(i * 100) : static_cast<int>(i * 10);
            NOVA_CHECK(context, found != nullptr && *found == expectedValue);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    using U64Map = FlatHashMap<uint64_t, uint64_t>;
    {
        U64Map map(allocator.Context());
        for (uint64_t i = 0; i < 50; ++i) {
            NOVA_CHECK(context, map.TryInsert(i, i * 3 + 1) == U64Map::MapStatus::Ok);
        }
        for (uint64_t i = 0; i < 50; ++i) {
            const uint64_t* value = map.Find(i);
            NOVA_CHECK(context, value != nullptr && *value == i * 3 + 1);
        }
        for (uint64_t i = 10; i < 40; ++i) {
            NOVA_CHECK(context, map.TryRemove(i, nullptr));
        }
        NOVA_CHECK(context, map.Size() == 20);
        for (uint64_t i = 0; i < 10; ++i) {
            NOVA_CHECK(context, map.Contains(i));
        }
        for (uint64_t i = 10; i < 40; ++i) {
            NOVA_CHECK(context, !map.Contains(i));
        }
        for (uint64_t i = 40; i < 50; ++i) {
            NOVA_CHECK(context, map.Contains(i));
        }
        for (uint64_t i = 0; i < 10; ++i) {
            NOVA_CHECK(context, map.TryRemove(i, nullptr));
        }
        for (uint64_t i = 40; i < 50; ++i) {
            NOVA_CHECK(context, map.TryRemove(i, nullptr));
        }
        NOVA_CHECK(context, map.Size() == 0);
        NOVA_CHECK(context, !map.TryRemove(0, nullptr));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    // Non-trivial value destruction on Reserve/TryRemove/Clear + move-only value insertion.
    Counted::ResetLive();
    {
        FlatHashMap<uint64_t, Counted> countedMap(allocator.Context());
        NOVA_CHECK(context, countedMap.Reserve(16) && Counted::live == 0);
        for (uint64_t i = 1; i <= 10; ++i) {
            NOVA_CHECK(context, countedMap.TryInsert(i, Counted(static_cast<int>(i * 10))) ==
                                    FlatHashMap<uint64_t, Counted>::MapStatus::Ok);
        }
        NOVA_CHECK(context, countedMap.Size() == 10 && Counted::live == 10);
        NOVA_CHECK(context, countedMap.TryRemove(3, nullptr));
        NOVA_CHECK(context, countedMap.Size() == 9 && Counted::live == 9);
        NOVA_CHECK(context, countedMap.TryRemove(7, nullptr));
        NOVA_CHECK(context, countedMap.Size() == 8 && Counted::live == 8);
        countedMap.Clear();
        NOVA_CHECK(context, countedMap.Size() == 0 && Counted::live == 0);
        NOVA_CHECK(context, countedMap.TryInsert(42, Counted(420)) == FlatHashMap<uint64_t, Counted>::MapStatus::Ok);
        NOVA_CHECK(context, countedMap.Size() == 1 && Counted::live == 1 && countedMap.Find(42)->value == 420);
    }
    NOVA_CHECK(context, Counted::live == 0 && allocator.ActiveBlocks() == 0);
}

void FlatHashMapRehashOOMFallback(TestContext& context) {
    TestAllocator allocator;
    using Map = FlatHashMap<uint64_t, uint64_t>;
    {
        Map map(allocator.Context());
        NOVA_CHECK(context, map.Reserve(4));
        NOVA_CHECK(context, map.Capacity() == 8 && map.RehashGeneration() == 1);
        for (uint64_t i = 0; i < 6; ++i) {
            NOVA_CHECK(context, map.TryInsert(i, i + 100) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
        allocator.FailNext();
        NOVA_CHECK(context, map.TryInsert(6, 106) == Map::MapStatus::OutOfMemory);
        NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
        for (uint64_t i = 0; i < 6; ++i) {
            const uint64_t* value = map.Find(i);
            NOVA_CHECK(context, value != nullptr && *value == i + 100);
        }
        NOVA_CHECK(context, map.Find(6) == nullptr);
        allocator.AllowAll();
        NOVA_CHECK(context, map.TryInsert(6, 106) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Size() == 7 && map.Capacity() == 16 && map.RehashGeneration() == 2);
        for (uint64_t i = 0; i < 7; ++i) {
            const uint64_t* value = map.Find(i);
            NOVA_CHECK(context, value != nullptr && *value == i + 100);
        }
        const uint64_t attemptsBefore = allocator.Attempts();
        NOVA_CHECK(context, map.TryInsertOrAssign(3, 333) == Map::MapStatus::Ok);
        NOVA_CHECK(context, allocator.Attempts() == attemptsBefore && map.Size() == 7);
        NOVA_CHECK(context, map.Find(3) != nullptr && *map.Find(3) == 333);
        allocator.FailNext();
        NOVA_CHECK(context, !map.Reserve(100));
        NOVA_CHECK(context, map.Capacity() == 16 && map.Size() == 7);
        for (uint64_t i = 0; i < 7; ++i) {
            NOVA_CHECK(context, map.Contains(i));
        }
        allocator.AllowAll();
        NOVA_CHECK(context, map.Reserve(100));
        NOVA_CHECK(context, map.Capacity() >= 100 && map.Size() == 7);
        for (uint64_t i = 0; i < 7; ++i) {
            const uint64_t* value = map.Find(i);
            NOVA_CHECK(context, value != nullptr && *value == (i == 3 ? 333 : i + 100));
        }
        map.Clear();
        NOVA_CHECK(context, map.Size() == 0 && map.Capacity() >= 100);
        NOVA_CHECK(context, map.TryInsert(9, 900) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(9, 901) == Map::MapStatus::AlreadyExists);
        NOVA_CHECK(context, map.Find(9) != nullptr && *map.Find(9) == 900);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void FlatHashMapExportSorted(TestContext& context) {
    TestAllocator allocator;
    using Map = FlatHashMap<uint64_t, uint64_t>;
    struct LessU64 {
        bool operator()(uint64_t a, uint64_t b) const noexcept { return a < b; }
    };
    {
        Map first(allocator.Context());
        Map second(allocator.Context());
        const uint64_t keys[16] = {42, 7, 99, 0, 15, 88, 3, 1000, 5, 11, 2, 64, 13, 1, 77, 26};
        for (size_t i = 0; i < 16; ++i) {
            NOVA_CHECK(context, first.TryInsert(keys[i], keys[i] * 7 + 1) == Map::MapStatus::Ok);
        }
        for (size_t i = 16; i > 0; --i) {
            NOVA_CHECK(context, second.TryInsert(keys[i - 1], keys[i - 1] * 7 + 1) == Map::MapStatus::Ok);
        }
        Map::ExportEntry entriesA[16];
        Map::ExportEntry entriesB[16];
        size_t countA = 0;
        size_t countB = 0;
        const LessU64 less;
        NOVA_CHECK(context, first.ExportSorted(entriesA, 16, countA, less));
        NOVA_CHECK(context, second.ExportSorted(entriesB, 16, countB, less));
        NOVA_CHECK(context, countA == 16 && countB == 16);
        bool sorted = true;
        bool identical = true;
        for (size_t i = 0; i < 16; ++i) {
            if (i > 0 && !less(*entriesA[i - 1].key, *entriesA[i].key)) {
                sorted = false;
            }
            if (*entriesA[i].key != *entriesB[i].key || *entriesA[i].value != *entriesB[i].value) {
                identical = false;
            }
        }
        NOVA_CHECK(context, sorted && identical);
        uint8_t bytesA[256] = {};
        uint8_t bytesB[256] = {};
        size_t lengthA = 0;
        size_t lengthB = 0;
        for (size_t i = 0; i < 16; ++i) {
            const uint64_t keyA = *entriesA[i].key;
            const uint64_t valueA = *entriesA[i].value;
            const uint64_t keyB = *entriesB[i].key;
            const uint64_t valueB = *entriesB[i].value;
            for (int byte = 0; byte < 8; ++byte) {
                bytesA[lengthA++] = static_cast<uint8_t>((keyA >> (byte * 8)) & 0xFFu);
            }
            for (int byte = 0; byte < 8; ++byte) {
                bytesA[lengthA++] = static_cast<uint8_t>((valueA >> (byte * 8)) & 0xFFu);
            }
            for (int byte = 0; byte < 8; ++byte) {
                bytesB[lengthB++] = static_cast<uint8_t>((keyB >> (byte * 8)) & 0xFFu);
            }
            for (int byte = 0; byte < 8; ++byte) {
                bytesB[lengthB++] = static_cast<uint8_t>((valueB >> (byte * 8)) & 0xFFu);
            }
        }
        NOVA_CHECK(context, lengthA == lengthB && lengthA == 256);
        NOVA_CHECK(context, memcmp(bytesA, bytesB, lengthA) == 0);
        size_t required = 0;
        NOVA_CHECK(context, !first.ExportSorted(entriesA, 5, required, less));
        NOVA_CHECK(context, required == 16);
        size_t nullCount = 0;
        NOVA_CHECK(context, !first.ExportSorted(nullptr, 0, nullCount, less));
        NOVA_CHECK(context, nullCount == 16);

        Map duplicate(allocator.Context());
        NOVA_CHECK(context, duplicate.TryInsert(1, 10) == Map::MapStatus::Ok);
        NOVA_CHECK(context, duplicate.TryInsert(9, 20) == Map::MapStatus::Ok);
        struct EquivalentOrder {
            bool operator()(uint64_t a, uint64_t b) const noexcept { return (a / 10) < (b / 10); }
        };
        Map::ExportEntry duplicateEntries[2];
        size_t duplicateCount = 99;
        NOVA_CHECK(context, !duplicate.ExportSorted(duplicateEntries, 2, duplicateCount, EquivalentOrder{}));
        NOVA_CHECK(context, duplicateCount == 0);
        NOVA_CHECK(context, duplicateEntries[0].key == nullptr && duplicateEntries[0].value == nullptr &&
                                duplicateEntries[1].key == nullptr && duplicateEntries[1].value == nullptr);

        // Buffer-too-small must report required size without overwriting caller's buffer.
        Map::ExportEntry untouched[2] = {};
        const uint64_t sentinelKey = 777;
        untouched[0].key = &sentinelKey;
        size_t reqOut = 0;
        NOVA_CHECK(context, !first.ExportSorted(untouched, 2, reqOut, less));
        NOVA_CHECK(context, reqOut == 16 && untouched[0].key == &sentinelKey);

        // Forward, reverse, and churned-deletion histories must produce byte-identical output and O(n log n) comparisons.
        constexpr size_t kLargeN = 512;
        Map fwdMap(allocator.Context());
        Map revMap(allocator.Context());
        Map delMap(allocator.Context());
        NOVA_CHECK(context, fwdMap.Reserve(kLargeN) && revMap.Reserve(kLargeN) && delMap.Reserve(kLargeN * 2));
        for (size_t i = 0; i < kLargeN; ++i) {
            NOVA_CHECK(context, fwdMap.TryInsert(i, i * 11u + 5u) == Map::MapStatus::Ok);
            const size_t r = kLargeN - 1 - i;
            NOVA_CHECK(context, revMap.TryInsert(r, r * 11u + 5u) == Map::MapStatus::Ok);
            NOVA_CHECK(context, delMap.TryInsert(i + 10000u, 999u) == Map::MapStatus::Ok);
            NOVA_CHECK(context, delMap.TryInsert(i, i * 11u + 5u) == Map::MapStatus::Ok);
        }
        for (size_t i = 0; i < kLargeN; ++i) {
            NOVA_CHECK(context, delMap.TryRemove(i + 10000u, nullptr));
        }
        struct CountingLess {
            uint64_t* comparisons = nullptr;
            bool operator()(uint64_t a, uint64_t b) const noexcept {
                ++(*comparisons);
                return a < b;
            }
        };
        Map::ExportEntry outFwd[kLargeN];
        Map::ExportEntry outRev[kLargeN];
        Map::ExportEntry outDel[kLargeN];
        size_t cFwd = 0;
        size_t cRev = 0;
        size_t cDel = 0;
        uint64_t cmpFwd = 0;
        uint64_t cmpRev = 0;
        uint64_t cmpDel = 0;
        const uint64_t allocsBeforeExport = allocator.Attempts();
        NOVA_CHECK(context, fwdMap.ExportSorted(outFwd, kLargeN, cFwd, CountingLess{&cmpFwd}));
        NOVA_CHECK(context, revMap.ExportSorted(outRev, kLargeN, cRev, CountingLess{&cmpRev}));
        NOVA_CHECK(context, delMap.ExportSorted(outDel, kLargeN, cDel, CountingLess{&cmpDel}));
        NOVA_CHECK(context, allocator.Attempts() == allocsBeforeExport);
        NOVA_CHECK(context, cFwd == kLargeN && cRev == kLargeN && cDel == kLargeN);
        // Heapsort O(n log n): for n=512 (log2=9), <= 2*n*9 + 4*n = 11264 comparisons (vs insertion sort worst 130816).
        const uint64_t maxAllowedComparisons = 2u * kLargeN * 10u + 4u * kLargeN;
        NOVA_CHECK(context, cmpFwd <= maxAllowedComparisons && cmpRev <= maxAllowedComparisons &&
                                cmpDel <= maxAllowedComparisons);
        bool allByteIdentical = true;
        for (size_t i = 0; i < kLargeN; ++i) {
            if (*outFwd[i].key != i || *outRev[i].key != i || *outDel[i].key != i ||
                *outFwd[i].value != *outRev[i].value || *outFwd[i].value != *outDel[i].value) {
                allByteIdentical = false;
                break;
            }
        }
        NOVA_CHECK(context, allByteIdentical);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    {
        FlatHashMap<StringView, int> map(allocator.Context());
        NOVA_CHECK(context, map.TryInsert(StringView("pear"), 3) == FlatHashMap<StringView, int>::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(StringView("apple"), 1) == FlatHashMap<StringView, int>::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(StringView("cat"), 2) == FlatHashMap<StringView, int>::MapStatus::Ok);
        struct LessView {
            bool operator()(StringView left, StringView right) const noexcept {
                const size_t common = left.Size() < right.Size() ? left.Size() : right.Size();
                for (size_t i = 0; i < common; ++i) {
                    const unsigned char a = static_cast<unsigned char>(left[i]);
                    const unsigned char b = static_cast<unsigned char>(right[i]);
                    if (a != b) {
                        return a < b;
                    }
                }
                return left.Size() < right.Size();
            }
        };
        FlatHashMap<StringView, int>::ExportEntry entries[3];
        size_t count = 0;
        NOVA_CHECK(context, map.ExportSorted(entries, 3, count, LessView{}));
        NOVA_CHECK(context, count == 3);
        NOVA_CHECK(context, entries[0].key != nullptr && entries[0].key->Equals(StringView("apple")));
        NOVA_CHECK(context, entries[1].key != nullptr && entries[1].key->Equals(StringView("cat")));
        NOVA_CHECK(context, entries[2].key != nullptr && entries[2].key->Equals(StringView("pear")));
        NOVA_CHECK(context, *entries[0].value == 1 && *entries[1].value == 2 && *entries[2].value == 3);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void FlatHashMapMoveOnlyKeyRecoveryAndWrapDelete(TestContext& context) {
    TestAllocator mapAlloc;
    TestAllocator keyAlloc;
    TestAllocator valAlloc;
    MoveOnlyCollideKey::live = 0;
    MoveOnlyCollideKey::relocateCalls = 0;
    MoveOnlyCollideKey::failAtCall = -1;
    MoveOnlyMapValue::live = 0;
    MoveOnlyMapValue::relocateCalls = 0;
    MoveOnlyMapValue::failAtCall = -1;

    using Map = FlatHashMap<MoveOnlyCollideKey, MoveOnlyMapValue>;
    {
        Map map(mapAlloc.Context());
        NOVA_CHECK(context, map.Reserve(6) && map.Capacity() == 8 && map.RehashGeneration() == 1);
        uint64_t* origKeyBufs[6] = {};
        uint64_t* origValBufs[6] = {};
        const uint64_t mapAllocsAfterReserve = mapAlloc.Attempts();
        for (uint64_t i = 0; i < 6; ++i) {
            MoveOnlyCollideKey key(keyAlloc.Context(), i + 1);
            MoveOnlyMapValue val(valAlloc.Context(), (i + 1) * 100);
            origKeyBufs[i] = key.tagBuf;
            origValBufs[i] = val.payload;
            NOVA_CHECK(context, map.TryInsert(std::move(key), std::move(val)) == Map::MapStatus::Ok);
        }
        // In-capacity inserts and lookups must perform zero map heap allocations.
        NOVA_CHECK(context, mapAlloc.Attempts() == mapAllocsAfterReserve);
        for (uint64_t i = 0; i < 6; ++i) {
            MoveOnlyCollideKey probe;
            probe.id = i + 1;
            const MoveOnlyMapValue* found = map.Find(probe);
            NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100 && found->payload == origValBufs[i]);
        }
        NOVA_CHECK(context, mapAlloc.Attempts() == mapAllocsAfterReserve);

        // 1) Fail temporary origin-index allocation (2nd alloc in RehashTo): source table untouched.
        mapAlloc.FailOnAttempt(mapAlloc.Attempts() + 2);
        NOVA_CHECK(context, !map.Reserve(16));
        mapAlloc.AllowAll();
        NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
        NOVA_CHECK(context, MoveOnlyCollideKey::live == 6 && MoveOnlyMapValue::live == 6);
        NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 1 && keyAlloc.ActiveBlocks() == 6 && valAlloc.ActiveBlocks() == 6);

        // 2) Fail value relocation at k = 1, 3, 6 under 100% collision: both moved keys and moved values restored!
        const int failPoints[3] = {1, 3, 6};
        for (int f = 0; f < 3; ++f) {
            MoveOnlyCollideKey::relocateCalls = 0;
            MoveOnlyCollideKey::failAtCall = -1;
            MoveOnlyMapValue::relocateCalls = 0;
            MoveOnlyMapValue::failAtCall = failPoints[f];
            NOVA_CHECK(context, !map.Reserve(16));
            NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
            NOVA_CHECK(context, MoveOnlyCollideKey::live == 6 && MoveOnlyMapValue::live == 6);
            NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 1 && keyAlloc.ActiveBlocks() == 6 &&
                                    valAlloc.ActiveBlocks() == 6);
            for (uint64_t i = 0; i < 6; ++i) {
                MoveOnlyCollideKey probe;
                probe.id = i + 1;
                const MoveOnlyMapValue* found = map.Find(probe);
                NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100 &&
                                        found->payload == origValBufs[i] &&
                                        *found->payload == (i + 1) * 100 * 17u + 3u);
            }
        }

        // 3) Fail key construction/relocation at k = 1, 3, 6: current value AND all prior keys+values restored!
        for (int f = 0; f < 3; ++f) {
            MoveOnlyMapValue::relocateCalls = 0;
            MoveOnlyMapValue::failAtCall = -1;
            MoveOnlyCollideKey::relocateCalls = 0;
            MoveOnlyCollideKey::failAtCall = failPoints[f];
            NOVA_CHECK(context, !map.Reserve(16));
            NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1);
            NOVA_CHECK(context, MoveOnlyCollideKey::live == 6 && MoveOnlyMapValue::live == 6);
            NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 1 && keyAlloc.ActiveBlocks() == 6 &&
                                    valAlloc.ActiveBlocks() == 6);
            for (uint64_t i = 0; i < 6; ++i) {
                MoveOnlyCollideKey probe;
                probe.id = i + 1;
                const MoveOnlyMapValue* found = map.Find(probe);
                NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100 &&
                                        found->payload == origValBufs[i]);
            }
        }

        // 4) Retry rehash succeeds; verify exact key/value buffers survived without double-free.
        MoveOnlyCollideKey::failAtCall = -1;
        MoveOnlyMapValue::failAtCall = -1;
        NOVA_CHECK(context, map.Reserve(16) && map.Capacity() == 32 && map.Size() == 6 && map.RehashGeneration() == 2);
        Map::ExportEntry entries[6];
        size_t exportCount = 0;
        NOVA_CHECK(context, map.ExportSorted(entries, 6, exportCount,
                                             [](const MoveOnlyCollideKey& a, const MoveOnlyCollideKey& b) noexcept {
                                                 return a.id < b.id;
                                             }));
        NOVA_CHECK(context, exportCount == 6);
        for (uint64_t i = 0; i < 6; ++i) {
            NOVA_CHECK(context, entries[i].key->id == i + 1 && entries[i].key->tagBuf == origKeyBufs[i] &&
                                    entries[i].value->value == (i + 1) * 100 &&
                                    entries[i].value->payload == origValBufs[i]);
        }
    }
    NOVA_CHECK(context, MoveOnlyCollideKey::live == 0 && MoveOnlyMapValue::live == 0);
    NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0 && keyAlloc.ActiveBlocks() == 0 && valAlloc.ActiveBlocks() == 0);

    // 5) Cross-tail wrap-around backward-shift deletion (ideal bucket 6 wrapping 6 -> 7 -> 0 -> 1).
    {
        uint64_t bucketInputs[8] = {};
        bool foundBucket[8] = {};
        uint32_t foundCount = 0;
        for (uint64_t h = 1; foundCount < 8 && h < 10000; ++h) {
            const size_t b = static_cast<size_t>(Mix64(h ^ kFnvOffsetBasis64)) & 7u;
            if (!foundBucket[b]) {
                foundBucket[b] = true;
                bucketInputs[b] = h;
                ++foundCount;
            }
        }
        NOVA_CHECK(context, foundCount == 8);
        using WrapMap = FlatHashMap<ForcedBucketKey, int>;
        WrapMap wmap(mapAlloc.Context());
        NOVA_CHECK(context, wmap.Reserve(6) && wmap.Capacity() == 8);
        const ForcedBucketKey k6a{1, bucketInputs[6]};
        const ForcedBucketKey k6b{2, bucketInputs[6]};
        const ForcedBucketKey k6c{3, bucketInputs[6]};
        const ForcedBucketKey k0{4, bucketInputs[0]};
        const ForcedBucketKey k2{5, bucketInputs[2]};
        NOVA_CHECK(context, wmap.TryInsert(k6a, 10) == WrapMap::MapStatus::Ok);
        NOVA_CHECK(context, wmap.TryInsert(k6b, 20) == WrapMap::MapStatus::Ok);
        NOVA_CHECK(context, wmap.TryInsert(k6c, 30) == WrapMap::MapStatus::Ok);
        NOVA_CHECK(context, wmap.TryInsert(k0, 40) == WrapMap::MapStatus::Ok);
        NOVA_CHECK(context, wmap.TryInsert(k2, 50) == WrapMap::MapStatus::Ok);
        int removed = 0;
        NOVA_CHECK(context, wmap.TryRemove(k6a, &removed) && removed == 10);
        NOVA_CHECK(context, wmap.Find(k6a) == nullptr && *wmap.Find(k6b) == 20 && *wmap.Find(k6c) == 30 &&
                                *wmap.Find(k0) == 40 && *wmap.Find(k2) == 50);
        NOVA_CHECK(context, wmap.TryRemove(k6c, &removed) && removed == 30);
        NOVA_CHECK(context, wmap.Find(k6c) == nullptr && *wmap.Find(k6b) == 20 && *wmap.Find(k0) == 40 &&
                                *wmap.Find(k2) == 50 && wmap.Size() == 3);
    }
    NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0);

    // 6) Mixed move-only fallible Key + copyable AND nothrow-movable Value:
    //    when Key relocation fails after Value was moved into candidate staging, original Value MUST be restored!
    struct CopyableMovableValue {
        AllocatorContext allocator{};
        uint64_t* payload = nullptr;
        uint64_t value = 0;
        CopyableMovableValue(AllocatorContext alloc, uint64_t v) noexcept : allocator(alloc), value(v) {
            if (allocator.IsValid()) {
                void* mem = allocator.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
                if (mem != nullptr) {
                    payload = static_cast<uint64_t*>(mem);
                    *payload = v * 29u + 7u;
                }
            }
        }
        CopyableMovableValue(const CopyableMovableValue& other) noexcept
            : allocator(other.allocator), value(other.value) {
            if (other.payload != nullptr && allocator.IsValid()) {
                void* mem = allocator.AllocateRaw(sizeof(uint64_t), alignof(uint64_t));
                if (mem != nullptr) {
                    payload = static_cast<uint64_t*>(mem);
                    *payload = *other.payload;
                }
            }
        }
        CopyableMovableValue(CopyableMovableValue&& other) noexcept
            : allocator(other.allocator), payload(other.payload), value(other.value) {
            other.payload = nullptr;
            other.value = 0;
        }
        CopyableMovableValue& operator=(CopyableMovableValue&& other) noexcept {
            if (this != &other) {
                if (payload != nullptr && allocator.IsValid()) {
                    (void)allocator.DeallocateRaw(payload, sizeof(uint64_t), alignof(uint64_t));
                }
                allocator = other.allocator;
                payload = other.payload;
                value = other.value;
                other.payload = nullptr;
                other.value = 0;
            }
            return *this;
        }
        CopyableMovableValue& operator=(const CopyableMovableValue&) = delete;
        ~CopyableMovableValue() noexcept {
            if (payload != nullptr && allocator.IsValid()) {
                (void)allocator.DeallocateRaw(payload, sizeof(uint64_t), alignof(uint64_t));
            }
        }
    };
    {
        using MixedMap = FlatHashMap<MoveOnlyCollideKey, CopyableMovableValue>;
        MixedMap mixed(mapAlloc.Context());
        MoveOnlyCollideKey::failAtCall = -1;
        NOVA_CHECK(context, mixed.Reserve(6) && mixed.Capacity() == 8);
        uint64_t* origMixedPayloads[6] = {};
        for (uint64_t i = 0; i < 6; ++i) {
            MoveOnlyCollideKey k(keyAlloc.Context(), i + 1);
            CopyableMovableValue v(valAlloc.Context(), (i + 1) * 1000u);
            origMixedPayloads[i] = v.payload;
            NOVA_CHECK(context, origMixedPayloads[i] != nullptr);
            NOVA_CHECK(context, mixed.TryInsert(std::move(k), std::move(v)) == MixedMap::MapStatus::Ok);
        }
        const int mixedFailPoints[3] = {1, 3, 6};
        for (int f = 0; f < 3; ++f) {
            MoveOnlyCollideKey::relocateCalls = 0;
            MoveOnlyCollideKey::failAtCall = mixedFailPoints[f];
            NOVA_CHECK(context, !mixed.Reserve(16));
            NOVA_CHECK(context, mixed.Size() == 6 && mixed.Capacity() == 8);
            NOVA_CHECK(context, keyAlloc.ActiveBlocks() == 6 && valAlloc.ActiveBlocks() == 6);
            for (uint64_t i = 0; i < 6; ++i) {
                MoveOnlyCollideKey probe;
                probe.id = i + 1;
                const CopyableMovableValue* found = mixed.Find(probe);
                NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 1000u &&
                                        found->payload == origMixedPayloads[i] &&
                                        *found->payload == (i + 1) * 1000u * 29u + 7u);
            }
        }
        MoveOnlyCollideKey::failAtCall = -1;
        NOVA_CHECK(context, mixed.Reserve(16) && mixed.Capacity() == 32 && mixed.Size() == 6);
    }
    NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0 && keyAlloc.ActiveBlocks() == 0 && valAlloc.ActiveBlocks() == 0);
}

struct ZeroMixHashKey {
    uint64_t id = 0;
    bool operator==(const ZeroMixHashKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const ZeroMixHashKey&) noexcept {
    // Forces HashKey(key) ^ kFnvOffsetBasis64 == 0 -> Mix64(0) == 0.
    return kFnvOffsetBasis64;
}

void FlatHashMapSelfReferencingRvalueAndCompactSlots(TestContext& context) {
    TestAllocator mapAlloc;
    TestAllocator valAlloc;

    // 1) Compact slot footprint: no stored distance/occupied bloat (8B key + 8B val + 8B hash = 24B/slot).
    {
        FlatHashMap<uint64_t, uint64_t> compactMap(mapAlloc.Context());
        NOVA_CHECK(context, compactMap.Reserve(6) && compactMap.Capacity() == 8);
        NOVA_CHECK(context, mapAlloc.ActiveBytes() == 8u * 24u);
    }
    NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0);

    // 2) Zero-Mix64 preimage key must never be treated as an empty slot.
    {
        FlatHashMap<ZeroMixHashKey, int> zeroMap(mapAlloc.Context());
        NOVA_CHECK(context, zeroMap.TryInsert(ZeroMixHashKey{1}, 10) == FlatHashMap<ZeroMixHashKey, int>::MapStatus::Ok);
        NOVA_CHECK(context, zeroMap.TryInsert(ZeroMixHashKey{2}, 20) == FlatHashMap<ZeroMixHashKey, int>::MapStatus::Ok);
        NOVA_CHECK(context, zeroMap.Size() == 2 && *zeroMap.Find(ZeroMixHashKey{1}) == 10 &&
                                *zeroMap.Find(ZeroMixHashKey{2}) == 20);
        int removed = 0;
        NOVA_CHECK(context, zeroMap.TryRemove(ZeroMixHashKey{1}, &removed) && removed == 10);
        NOVA_CHECK(context, zeroMap.Find(ZeroMixHashKey{1}) == nullptr && *zeroMap.Find(ZeroMixHashKey{2}) == 20);
    }
    NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0);

    // 3) Self-referencing rvalue insert across rehash failure MUST NOT corrupt old table,
    //    and across rehash success MUST transfer payload cleanly without UAF.
    MoveOnlyMapValue::live = 0;
    MoveOnlyMapValue::relocateCalls = 0;
    MoveOnlyMapValue::failAtCall = -1;
    {
        using Map = FlatHashMap<uint64_t, MoveOnlyMapValue>;
        Map map(mapAlloc.Context());
        NOVA_CHECK(context, map.Reserve(6) && map.Capacity() == 8);
        uint64_t* origPayloads[6] = {};
        for (uint64_t i = 0; i < 6; ++i) {
            MoveOnlyMapValue v(valAlloc.Context(), (i + 1) * 100u);
            origPayloads[i] = v.payload;
            NOVA_CHECK(context, map.TryInsert(i + 1, std::move(v)) == Map::MapStatus::Ok);
        }

        // 3A) OOM during rehash on self-referencing rvalue: key 3 must stay 100% intact!
        mapAlloc.FailNext();
        MoveOnlyMapValue* slot3 = map.Find(3);
        NOVA_CHECK(context, slot3 != nullptr);
        NOVA_CHECK(context, map.TryInsert(99, std::move(*slot3)) == Map::MapStatus::OutOfMemory);
        mapAlloc.AllowAll();
        NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.Find(99) == nullptr);
        for (uint64_t i = 0; i < 6; ++i) {
            const MoveOnlyMapValue* found = map.Find(i + 1);
            NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100u &&
                                    found->payload == origPayloads[i] &&
                                    *found->payload == (i + 1) * 100u * 17u + 3u);
        }

        // 3B) Relocation k-th failure during rehash on self-referencing rvalue: key 3 must stay 100% intact!
        MoveOnlyMapValue::relocateCalls = 0;
        MoveOnlyMapValue::failAtCall = 3;
        slot3 = map.Find(3);
        NOVA_CHECK(context, map.TryInsert(99, std::move(*slot3)) == Map::MapStatus::OutOfMemory);
        MoveOnlyMapValue::failAtCall = -1;
        NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.Find(99) == nullptr);
        for (uint64_t i = 0; i < 6; ++i) {
            const MoveOnlyMapValue* found = map.Find(i + 1);
            NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100u &&
                                    found->payload == origPayloads[i] &&
                                    *found->payload == (i + 1) * 100u * 17u + 3u);
        }

        // 3C) Self-assign overwrite on existing key keeps value intact.
        slot3 = map.Find(3);
        NOVA_CHECK(context, map.TryInsertOrAssign(3, std::move(*slot3)) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Find(3)->value == 300u && map.Find(3)->payload == origPayloads[2]);

        // 3D) Rehash succeeds on self-referencing rvalue: key 99 receives key 3's payload cleanly!
        slot3 = map.Find(3);
        NOVA_CHECK(context, map.TryInsert(99, std::move(*slot3)) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Size() == 7 && map.Capacity() == 16);
        const MoveOnlyMapValue* moved99 = map.Find(99);
        NOVA_CHECK(context, moved99 != nullptr && moved99->value == 300u && moved99->payload == origPayloads[2] &&
                                *moved99->payload == 300u * 17u + 3u);
        const MoveOnlyMapValue* movedFrom3 = map.Find(3);
        NOVA_CHECK(context, movedFrom3 != nullptr && movedFrom3->payload == nullptr);
    }
    NOVA_CHECK(context, MoveOnlyMapValue::live == 0 && mapAlloc.ActiveBlocks() == 0 && valAlloc.ActiveBlocks() == 0);
}

struct CopyOnlyMapKey {
    uint64_t id = 0;
    CopyOnlyMapKey() noexcept = default;
    explicit CopyOnlyMapKey(uint64_t v) noexcept : id(v) {}
    CopyOnlyMapKey(const CopyOnlyMapKey& other) noexcept : id(other.id) {}
    CopyOnlyMapKey& operator=(const CopyOnlyMapKey& other) noexcept {
        id = other.id;
        return *this;
    }
    CopyOnlyMapKey(CopyOnlyMapKey&&) = delete;
    CopyOnlyMapKey& operator=(CopyOnlyMapKey&&) = delete;
    bool operator==(const CopyOnlyMapKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const CopyOnlyMapKey& key) noexcept { return key.id % 3; }

struct CopyOnlyMapVal {
    int value = 0;
    CopyOnlyMapVal() noexcept = default;
    explicit CopyOnlyMapVal(int v) noexcept : value(v) {}
    CopyOnlyMapVal(const CopyOnlyMapVal& other) noexcept : value(other.value) {}
    CopyOnlyMapVal& operator=(const CopyOnlyMapVal& other) noexcept {
        value = other.value;
        return *this;
    }
    CopyOnlyMapVal(CopyOnlyMapVal&&) = delete;
    CopyOnlyMapVal& operator=(CopyOnlyMapVal&&) = delete;
};

struct MoveConstructOnlyMapKey {
    uint64_t id = 0;
    MoveConstructOnlyMapKey() noexcept = default;
    explicit MoveConstructOnlyMapKey(uint64_t v) noexcept : id(v) {}
    MoveConstructOnlyMapKey(const MoveConstructOnlyMapKey&) = delete;
    MoveConstructOnlyMapKey& operator=(const MoveConstructOnlyMapKey&) = delete;
    MoveConstructOnlyMapKey(MoveConstructOnlyMapKey&& other) noexcept : id(other.id) { other.id = 0; }
    MoveConstructOnlyMapKey& operator=(MoveConstructOnlyMapKey&&) = delete;
    bool operator==(const MoveConstructOnlyMapKey& other) const noexcept { return id == other.id; }
};

inline uint64_t HashKey(const MoveConstructOnlyMapKey& key) noexcept { return key.id % 3; }

struct MoveConstructOnlyMapVal {
    int value = 0;
    MoveConstructOnlyMapVal() noexcept = default;
    explicit MoveConstructOnlyMapVal(int v) noexcept : value(v) {}
    MoveConstructOnlyMapVal(const MoveConstructOnlyMapVal&) = delete;
    MoveConstructOnlyMapVal& operator=(const MoveConstructOnlyMapVal&) = delete;
    MoveConstructOnlyMapVal(MoveConstructOnlyMapVal&& other) noexcept : value(other.value) { other.value = -1; }
    MoveConstructOnlyMapVal& operator=(MoveConstructOnlyMapVal&&) = delete;
};

struct OptMoveOnlyPayload {
    uint64_t id = 0;
    explicit OptMoveOnlyPayload(uint64_t v = 0) noexcept : id(v) {}
    OptMoveOnlyPayload(const OptMoveOnlyPayload&) = delete;
    OptMoveOnlyPayload& operator=(const OptMoveOnlyPayload&) = delete;
    OptMoveOnlyPayload(OptMoveOnlyPayload&& other) noexcept : id(other.id) { other.id = 0; }
    OptMoveOnlyPayload& operator=(OptMoveOnlyPayload&& other) noexcept {
        if (this != &other) {
            id = other.id;
            other.id = 0;
        }
        return *this;
    }
};

struct OptMoveOnlyKey {
    Optional<OptMoveOnlyPayload> inner;
    explicit OptMoveOnlyKey(uint64_t v) noexcept { inner.Emplace(v); }
    bool operator==(const OptMoveOnlyKey& other) const noexcept {
        return inner.HasValue() == other.inner.HasValue() &&
               (!inner.HasValue() || inner.Value().id == other.inner.Value().id);
    }
};

inline uint64_t HashKey(const OptMoveOnlyKey& key) noexcept {
    return key.inner.HasValue() ? key.inner.Value().id : 0u;
}

void FlatHashMapSpecialValueSemantics(TestContext& context) {
    TestAllocator alloc;

    // 1) CopyOnly key + CopyOnly value (rvalue and lvalue insert/assign, colliding Robin Hood swaps, rehash, remove).
    {
        using Map = FlatHashMap<CopyOnlyMapKey, CopyOnlyMapVal>;
        Map map(alloc.Context());
        for (uint64_t i = 1; i <= 10; ++i) {
            CopyOnlyMapKey k(i);
            CopyOnlyMapVal v(static_cast<int>(i * 10));
            NOVA_CHECK(context, map.TryInsert(k, v) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.TryInsert(CopyOnlyMapKey(11), CopyOnlyMapVal(110)) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.TryInsert(CopyOnlyMapKey(5), CopyOnlyMapVal(999)) == Map::MapStatus::AlreadyExists);
        NOVA_CHECK(context, map.TryInsertOrAssign(CopyOnlyMapKey(5), CopyOnlyMapVal(555)) == Map::MapStatus::Ok);
        CopyOnlyMapKey k6(6);
        CopyOnlyMapVal v6(666);
        NOVA_CHECK(context, map.TryInsertOrAssign(k6, v6) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Reserve(32));
        NOVA_CHECK(context, map.Find(CopyOnlyMapKey(5))->value == 555);
        NOVA_CHECK(context, map.Find(CopyOnlyMapKey(6))->value == 666);
        NOVA_CHECK(context, map.Find(CopyOnlyMapKey(11))->value == 110);
        CopyOnlyMapVal removed(0);
        NOVA_CHECK(context, map.TryRemove(CopyOnlyMapKey(5), &removed) && removed.value == 555);
        NOVA_CHECK(context, map.Find(CopyOnlyMapKey(5)) == nullptr && map.Size() == 10);
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);

    // 2) MoveConstructOnly key + MoveConstructOnly value (TryInsert, TryInsertOrAssign, Robin Hood swap, rehash, remove).
    {
        using Map = FlatHashMap<MoveConstructOnlyMapKey, MoveConstructOnlyMapVal>;
        Map map(alloc.Context());
        for (uint64_t i = 1; i <= 10; ++i) {
            NOVA_CHECK(context, map.TryInsert(MoveConstructOnlyMapKey(i),
                                              MoveConstructOnlyMapVal(static_cast<int>(i * 10))) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.TryInsert(MoveConstructOnlyMapKey(4), MoveConstructOnlyMapVal(999)) ==
                                Map::MapStatus::AlreadyExists);
        NOVA_CHECK(context, map.TryInsertOrAssign(MoveConstructOnlyMapKey(4), MoveConstructOnlyMapVal(444)) ==
                                Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Reserve(32));
        NOVA_CHECK(context, map.Find(MoveConstructOnlyMapKey(4))->value == 444);
        MoveConstructOnlyMapVal removed(0);
        NOVA_CHECK(context, map.TryRemove(MoveConstructOnlyMapKey(4), &removed) && removed.value == 444);
        NOVA_CHECK(context, map.Find(MoveConstructOnlyMapKey(4)) == nullptr && map.Size() == 9);
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);

    // 3) Key wrapping Optional<MoveOnly> (must have std::is_copy_constructible_v == false and relocate by move).
    static_assert(!std::is_copy_constructible_v<OptMoveOnlyKey>);
    {
        using Map = FlatHashMap<OptMoveOnlyKey, int>;
        Map map(alloc.Context());
        for (uint64_t i = 1; i <= 12; ++i) {
            NOVA_CHECK(context, map.TryInsert(OptMoveOnlyKey(i), static_cast<int>(i * 7)) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.Reserve(32) && map.Size() == 12);
        for (uint64_t i = 1; i <= 12; ++i) {
            const int* found = map.Find(OptMoveOnlyKey(i));
            NOVA_CHECK(context, found != nullptr && *found == static_cast<int>(i * 7));
        }
    }
    NOVA_CHECK(context, alloc.ActiveBlocks() == 0);
}

template <typename MapType>
void SelfMoveAssignMap(MapType& a, MapType& b) noexcept {
    a = std::move(b);
}

void FlatHashMapHardeningRound6(TestContext& context) {
    static_assert(!std::is_copy_constructible_v<FlatHashMap<uint64_t, uint64_t>>);
    static_assert(!std::is_copy_assignable_v<FlatHashMap<uint64_t, uint64_t>>);
    static_assert(!std::is_nothrow_move_constructible_v<NonNoexceptMoveOnlyVal>);
    static_assert(!std::is_nothrow_move_assignable_v<NonNoexceptMoveOnlyVal>);
    static_assert(!std::is_copy_constructible_v<NonNoexceptMoveOnlyVal>);

    TestAllocator mapAlloc;
    TestAllocator mapAllocB;
    TestAllocator valAlloc;

    // 1) Heavy insert+erase churn under 100% hash collision & normal hashing:
    //    backward-shift deletion keeps table tombstone-free (0 rehashes, 0 allocations, exact dtor counts).
    Counted::ResetLive();
    {
        using ChurnMap = FlatHashMap<CollidingKey, Counted>;
        ChurnMap map(mapAlloc.Context());
        NOVA_CHECK(context, map.Reserve(12) && map.Capacity() == 16 && map.RehashGeneration() == 1);
        for (uint64_t i = 0; i < 12; ++i) {
            NOVA_CHECK(context, map.TryInsert(CollidingKey{i}, Counted(static_cast<int>(i * 5 + 1))) ==
                                    ChurnMap::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.Size() == 12 && Counted::live == 12);
        const uint64_t allocAttemptsBefore = mapAlloc.Attempts();
        bool churnOk = true;
        for (uint64_t step = 0; step < 10000; ++step) {
            Counted removed(-1);
            if (!map.TryRemove(CollidingKey{step}, &removed) || removed.value != static_cast<int>(step * 5 + 1)) {
                churnOk = false;
                break;
            }
            const uint64_t nextKey = step + 12;
            if (map.TryInsert(CollidingKey{nextKey}, Counted(static_cast<int>(nextKey * 5 + 1))) !=
                ChurnMap::MapStatus::Ok) {
                churnOk = false;
                break;
            }
            if (map.Size() != 12 || map.Capacity() != 16 || map.RehashGeneration() != 1 || Counted::live != 13) {
                churnOk = false;
                break;
            }
        }
        NOVA_CHECK(context, churnOk && mapAlloc.Attempts() == allocAttemptsBefore && Counted::live == 12);
        for (uint64_t i = 10000; i < 10012; ++i) {
            const Counted* found = map.Find(CollidingKey{i});
            NOVA_CHECK(context, found != nullptr && found->value == static_cast<int>(i * 5 + 1));
        }
        NOVA_CHECK(context, map.Find(CollidingKey{0}) == nullptr && map.Find(CollidingKey{9999}) == nullptr);
        for (uint64_t i = 10000; i < 10012; ++i) {
            NOVA_CHECK(context, map.TryRemove(CollidingKey{i}, nullptr));
        }
        NOVA_CHECK(context, map.Size() == 0 && Counted::live == 0);
    }
    NOVA_CHECK(context, Counted::live == 0 && mapAlloc.ActiveBlocks() == 0);

    // 2) Non-noexcept move-only values: mixed lvalue-key + rvalue-val overloads, Robin Hood swaps,
    //    self-insertion across rehash-OOM and rehash-success, k-th relocation rollback, exact ctor==dtor.
    NonNoexceptMoveOnlyVal::ResetCounters();
    {
        using Map = FlatHashMap<uint64_t, NonNoexceptMoveOnlyVal>;
        Map map(mapAlloc.Context());
        NOVA_CHECK(context, map.Reserve(6) && map.Capacity() == 8 && map.RehashGeneration() == 1);
        uint64_t* origPayloads[6] = {};
        for (uint64_t i = 0; i < 6; ++i) {
            const uint64_t lvalKey = i + 1;
            NonNoexceptMoveOnlyVal val(valAlloc.Context(), lvalKey * 100u);
            origPayloads[i] = val.payload;
            // Exercises TryInsert(const K&, V&&) overload with lvalue key + rvalue non-noexcept move-only value.
            NOVA_CHECK(context, map.TryInsert(lvalKey, std::move(val)) == Map::MapStatus::Ok);
        }
        NOVA_CHECK(context, map.Size() == 6 && NonNoexceptMoveOnlyVal::live == 6 && valAlloc.ActiveBlocks() == 6);

        // 2A) OOM on slot allocation during rehash: exact live count, all values intact, 0 leaks.
        mapAlloc.FailNext();
        const uint64_t kNew = 77;
        NonNoexceptMoveOnlyVal* slot2 = map.Find(2);
        NOVA_CHECK(context, slot2 != nullptr);
        NOVA_CHECK(context, map.TryInsert(kNew, std::move(*slot2)) == Map::MapStatus::OutOfMemory);
        mapAlloc.AllowAll();
        NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1 &&
                                NonNoexceptMoveOnlyVal::live == 6 && valAlloc.ActiveBlocks() == 6);
        for (uint64_t i = 0; i < 6; ++i) {
            const NonNoexceptMoveOnlyVal* found = map.Find(i + 1);
            NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100u &&
                                    found->payload == origPayloads[i] &&
                                    *found->payload == (i + 1) * 100u * 31u + 11u);
        }

        // 2B) Mid-rehash k-th relocation rollback for non-noexcept move-only values (k = 1, 4, 6).
        const int failPoints[3] = {1, 4, 6};
        for (int f = 0; f < 3; ++f) {
            NonNoexceptMoveOnlyVal::relocateCalls = 0;
            NonNoexceptMoveOnlyVal::failAtCall = failPoints[f];
            NOVA_CHECK(context, !map.Reserve(16));
            NOVA_CHECK(context, map.Size() == 6 && map.Capacity() == 8 && map.RehashGeneration() == 1 &&
                                    NonNoexceptMoveOnlyVal::live == 6 && mapAlloc.ActiveBlocks() == 1 &&
                                    valAlloc.ActiveBlocks() == 6);
            for (uint64_t i = 0; i < 6; ++i) {
                const NonNoexceptMoveOnlyVal* found = map.Find(i + 1);
                NOVA_CHECK(context, found != nullptr && found->value == (i + 1) * 100u &&
                                        found->payload == origPayloads[i]);
            }
        }
        NonNoexceptMoveOnlyVal::failAtCall = -1;

        // 2C) Self-insert-or-assign (lvalue key + rvalue self-value) on existing key: no-op, preserves payload.
        const uint64_t k2 = 2;
        slot2 = map.Find(k2);
        NOVA_CHECK(context, map.TryInsertOrAssign(k2, std::move(*slot2)) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Find(k2)->value == 200u && map.Find(k2)->payload == origPayloads[1]);

        // 2D) Self-insertion across successful rehash via lvalue key + rvalue *map.Find(2).
        slot2 = map.Find(k2);
        NOVA_CHECK(context, map.TryInsert(kNew, std::move(*slot2)) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Size() == 7 && map.Capacity() == 16 && map.RehashGeneration() == 2);
        NOVA_CHECK(context, map.Find(kNew)->value == 200u && map.Find(kNew)->payload == origPayloads[1] &&
                                *map.Find(kNew)->payload == 200u * 31u + 11u);
        NOVA_CHECK(context, map.Find(k2)->payload == nullptr);

        // 2E) Self-move-assignment and cross-allocator move-assignment + moved-from reuse.
        SelfMoveAssignMap(map, map);
        NOVA_CHECK(context, map.Size() == 7 && map.Find(kNew)->payload == origPayloads[1]);

        Map other(mapAllocB.Context());
        const uint64_t kOther = 500;
        NOVA_CHECK(context, other.TryInsert(kOther, NonNoexceptMoveOnlyVal(valAlloc.Context(), 5000u)) ==
                                Map::MapStatus::Ok);
        map = std::move(other);
        NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0 && mapAllocB.ActiveBlocks() == 1);
        NOVA_CHECK(context, map.Size() == 1 && map.Find(kOther)->value == 5000u && NonNoexceptMoveOnlyVal::live == 1);
        NOVA_CHECK(context, other.Size() == 0 && other.Capacity() == 0 && other.Find(kOther) == nullptr);
        // Moved-from map still holds its allocator and can be reused cleanly.
        NOVA_CHECK(context, other.TryInsert(kOther, NonNoexceptMoveOnlyVal(valAlloc.Context(), 9000u)) ==
                                Map::MapStatus::Ok);
        NOVA_CHECK(context, other.Size() == 1 && other.Find(kOther)->value == 9000u &&
                                NonNoexceptMoveOnlyVal::live == 2);
    }
    NOVA_CHECK(context, NonNoexceptMoveOnlyVal::live == 0 &&
                            NonNoexceptMoveOnlyVal::ctors == NonNoexceptMoveOnlyVal::dtors &&
                            mapAlloc.ActiveBlocks() == 0 && mapAllocB.ActiveBlocks() == 0 &&
                            valAlloc.ActiveBlocks() == 0);

    // 3) Self-insertion with BOTH key and value inside m_slots across rehash (copyable key+value)
    //    plus mixed rvalue-key + lvalue-val overload.
    Counted::ResetLive();
    {
        using Map = FlatHashMap<uint64_t, Counted>;
        Map map(mapAlloc.Context());
        NOVA_CHECK(context, map.Reserve(6) && map.Capacity() == 8);
        for (uint64_t i = 1; i <= 6; ++i) {
            NOVA_CHECK(context, map.TryInsert(i, Counted(static_cast<int>(i * 10))) == Map::MapStatus::Ok);
        }
        // ExportSorted gives const K* pointing inside m_slots; Find gives V* pointing inside m_slots.
        Map::ExportEntry entries[6];
        size_t outCount = 0;
        NOVA_CHECK(context, map.ExportSorted(entries, 6, outCount,
                                             [](uint64_t a, uint64_t b) noexcept { return a < b; }));
        NOVA_CHECK(context, outCount == 6);
        // Self-insert existing key+value from inside slots -> AlreadyExists (TryInsert) and Ok (TryInsertOrAssign).
        NOVA_CHECK(context, map.TryInsert(*entries[2].key, *entries[2].value) == Map::MapStatus::AlreadyExists);
        NOVA_CHECK(context, map.TryInsertOrAssign(*entries[2].key, *entries[2].value) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Find(3)->value == 30 && map.Size() == 6);
        // Insert new key with lvalue value inside slots across rehash (exercises TryInsert(K&&, const V&)).
        const Counted* insideVal = map.Find(4);
        NOVA_CHECK(context, map.TryInsert(uint64_t{400}, *insideVal) == Map::MapStatus::Ok);
        NOVA_CHECK(context, map.Size() == 7 && map.Capacity() == 16 && map.Find(400)->value == 40 &&
                                map.Find(4)->value == 40 && Counted::live == 7);
    }
    NOVA_CHECK(context, Counted::live == 0 && mapAlloc.ActiveBlocks() == 0);

    // 4) Capacity overflow (SIZE_MAX / UINT32_MAX / 0x60000001) & empty-map safety (default, valid, cleared, released).
    {
        using Map = FlatHashMap<uint64_t, uint64_t>;
        Map emptyDefault;
        NOVA_CHECK(context, emptyDefault.Size() == 0 && emptyDefault.Capacity() == 0);
        NOVA_CHECK(context, emptyDefault.Find(0) == nullptr && !emptyDefault.Contains(0));
        NOVA_CHECK(context, !emptyDefault.TryRemove(0, nullptr));
        emptyDefault.Clear();
        emptyDefault.Release();
        NOVA_CHECK(context, emptyDefault.Reserve(0) && !emptyDefault.Reserve(1) && !emptyDefault.Reserve(SIZE_MAX));
        size_t ec = 77;
        NOVA_CHECK(context, emptyDefault.ExportSorted(nullptr, 0, ec,
                                                      [](uint64_t a, uint64_t b) noexcept { return a < b; }) &&
                                ec == 0);

        Map map(mapAlloc.Context());
        NOVA_CHECK(context, map.Reserve(4) && map.Capacity() == 8);
        NOVA_CHECK(context, map.TryInsert(1, 10) == Map::MapStatus::Ok);
        const uint64_t attemptsBefore = mapAlloc.Attempts();
        NOVA_CHECK(context, !map.Reserve(SIZE_MAX));
        NOVA_CHECK(context, !map.Reserve(UINT32_MAX));
        NOVA_CHECK(context, !map.Reserve(static_cast<size_t>(UINT32_C(0x60000001))));
        NOVA_CHECK(context, mapAlloc.Attempts() == attemptsBefore && map.Size() == 1 && map.Capacity() == 8 &&
                                *map.Find(1) == 10);
        map.Clear();
        NOVA_CHECK(context, map.Size() == 0 && map.Find(1) == nullptr && !map.TryRemove(1, nullptr));
        ec = 88;
        NOVA_CHECK(context, map.ExportSorted(nullptr, 0, ec, [](uint64_t a, uint64_t b) noexcept { return a < b; }) &&
                                ec == 0);
        map.Release();
        NOVA_CHECK(context, map.Size() == 0 && map.Capacity() == 0 && map.Find(1) == nullptr &&
                                !map.TryRemove(1, nullptr));
    }
    NOVA_CHECK(context, mapAlloc.ActiveBlocks() == 0);
}

} // namespace

void RunHashTests(TestContext& context) {
    RunCase(context, "HASH deterministic 64-bit vectors", HashDeterministicVectors);
    RunCase(context, "HASH-01/02 collisions, lookup and backward-shift delete", FlatHashMapCollisionsAndLookup);
    RunCase(context, "HASH-03 rehash OOM fallback preserves old table", FlatHashMapRehashOOMFallback);
    RunCase(context, "HASH-04 sorted export rejects duplicate persistent keys", FlatHashMapExportSorted);
    RunCase(context, "HASH-03/02 move-only key rehash rollback and cross-tail delete",
            FlatHashMapMoveOnlyKeyRecoveryAndWrapDelete);
    RunCase(context, "HASH-03 self-referencing rvalue rehash safety and compact slots",
            FlatHashMapSelfReferencingRvalueAndCompactSlots);
    RunCase(context, "HASH CopyOnly, MoveConstructOnly and Optional<MoveOnly> key support",
            FlatHashMapSpecialValueSemantics);
    RunCase(context, "HASH Round 6 churn, non-noexcept move-only OOM rollback, self-insert & overflow",
            FlatHashMapHardeningRound6);
}

} // namespace nova::test
