#pragma once

#include <nova/resources.hpp>

#include "private/sha256.hpp"
#include "sequence/array.hpp"

namespace nova::resources::detail {
// All our entry counts fit uint32_t. Text points inside raw catalog bytes and preserves escaping.
struct Text {
    const uint8_t* data = nullptr;
    uint32_t size = 0;
};
struct Cursor {
    const uint8_t* data = nullptr;
    uint32_t size = 0;
    uint32_t pos = 0;
    bool Take(char) noexcept;
    bool Match(const char* literal) noexcept;
    bool Field(const char* name) noexcept; // consumes "name": only on a match
    bool String(Text&) noexcept;
    bool Number(uint64_t&) noexcept; // canonical unsigned decimal JSON integer
    bool Number32(uint32_t&) noexcept;
    bool Id(uint64_t&) noexcept;   // quoted canonical decimal string, including explicit 0
    bool Guid(uint64_t&) noexcept; // quoted 16 fixed lowercase hex digits, nonzero
    bool Hash(Digest&) noexcept;   // quoted 64 lowercase hex digits
};
// All cursor methods leave position and output unchanged on failure. No implicit whitespace.
bool Equal(Text, const char*) noexcept;
int Compare(Text, Text) noexcept; // raw, length-aware lexicographic
bool IsKey(Text) noexcept;
bool ParseDecimal(Text, uint64_t&) noexcept;
bool ParseDigest(Text, Digest&) noexcept;
struct Range {
    uint32_t first = 0;
    uint32_t count = 0;
};
struct Slice {
    uint64_t localId = 0;
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};
struct Node {
    uint64_t localId = 0;
    Range components{};
};
struct Component {
    uint64_t type = 0;
    Range fields{};
};
struct Entry {
    uint64_t guid = 0;
    Kind type = Kind::None;
    File pack = File::None;
    uint64_t offset = 0;
    uint32_t bytes = 0;
    Digest hash{};
    uint32_t width = 0;
    uint32_t height = 0;
    Range slices{};
    Range nodes{};
    Range dependencies{};
};
struct Alias {
    Text name{};
    uint32_t entry = 0;
};
struct Package {
    Digest hash{};
    uint64_t bytes = 0;
    Range order{};
};
// The owner supplies an exact size. Jobs transfer the buffer directly to
// residency without a second allocation or a copy of the block.
struct Buffer {
    uint8_t* data = nullptr;
    uint32_t size = 0;
    Buffer() noexcept = default;
    ~Buffer() noexcept {
        Reset();
    }
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    Buffer(Buffer&& other) noexcept {
        *this = std::move(other);
    }
    Buffer& operator=(Buffer&& other) noexcept {
        if (this != &other) {
            Reset();
            m_allocator = other.m_allocator;
            data = other.data;
            size = other.size;
            other.data = nullptr;
            other.size = 0;
        }
        return *this;
    }
    bool Allocate(AllocatorContext allocator, uint32_t bytes) noexcept {
        if (data || !bytes) {
            return false;
        }
        data = static_cast<uint8_t*>(allocator.AllocateRaw(bytes, alignof(uint64_t)));
        if (!data) {
            return false;
        }
        m_allocator = allocator;
        size = bytes;
        return true;
    }
    void Reset() noexcept {
        if (data) {
            m_allocator.DeallocateRaw(data, size, alignof(uint64_t));
            data = nullptr;
            size = 0;
        }
    }

private:
    AllocatorContext m_allocator{};
};
// Hold only committed directory and retained source. Entry metadata is immutable after parse.
struct Directory {
    explicit Directory(AllocatorContext alloc) noexcept
        : allocator(alloc), entries(alloc), names(alloc), slices(alloc), nodes(alloc), components(alloc), fields(alloc),
          references(alloc), dependencies(alloc), packed(alloc) {}
    AllocatorContext allocator{};
    MountInfo info{};
    Source source{};
    Buffer catalog{};
    Digest binding{};
    Package startup{};
    Package onDemand{};
    Array<Entry> entries; // GUID ascending
    Array<Alias> names;   // sorted, includes all public names and aliases
    Array<Slice> slices;
    Array<Node> nodes;
    Array<Component> components;
    Array<FieldSpec> fields;
    Array<Key> references;        // parallel to fields, empty for scalar, filled by graph
    Array<uint32_t> dependencies; // indexes into entries
    Array<uint32_t> packed;       // startup in pack order, followed by onDemand in pack order
    // Cache state kept in separate runtime-owned storage.
};
inline constexpr uint32_t kNone = UINT32_MAX;
inline constexpr uint64_t kTextureType = 0xb500000000000001ull;
inline constexpr uint64_t kPrefabType = 0xb500000000000002ull;
inline constexpr uint32_t kMaxAssets = 16384;
inline constexpr uint32_t kMaxManifest = 32u * 1024 * 1024;
inline constexpr uint32_t kMaxBlock = 128u * 1024 * 1024;
inline constexpr uint32_t kPackHeader = 80;
// Indices are uint32_t even on hosts with a wider size_t. Copy before growing
// so callers can append an element from this same array.
template <class T> bool Append(Array<T>& array, const T& value) noexcept {
    if (array.Size() < array.Capacity()) {
        return array.TryPushBack(value);
    }
    const size_t size = array.Size();
    if (size >= UINT32_MAX || size >= SIZE_MAX / sizeof(T)) {
        return false;
    }
    const size_t next = size < 8 ? 8 : (size > UINT32_MAX / 2u ? UINT32_MAX : size * 2u);
    const T copy = value;
    return array.Reserve(next) && array.TryPushBack(copy);
}
inline Result Fail(Status status, Fault fault, File file = File::None, uint64_t guid = 0, uint64_t offset = 0,
                   uint64_t shortage = 0) noexcept {
    return {status, fault, file, guid, offset, shortage};
}
uint32_t Find(const Directory&, uint64_t guid) noexcept; // kNone if missing
Result Lookup(const Directory&, const Key&, uint32_t& entry) noexcept;
const Slice* FindSlice(const Directory&, const Entry&, uint64_t localId) noexcept;
struct IoStats {
    uint64_t bytes = 0;
    uint64_t operations = 0;
};
Result Size(const Source&, File, uint64_t& actual) noexcept;
Result Fetch(const Source&, File, uint64_t job, uint64_t offset, uint8_t* dst, uint32_t count, IoStats&) noexcept;
class HashStream {
public:
    HashStream() noexcept {
        State().Reset();
    }
    void Update(const void* bytes, size_t size) noexcept {
        if (size) {
            State().Update(bytes, size);
        }
    }
    Digest Finish() noexcept {
        Digest digest{};
        State().Finalize(digest.bytes);
        return digest;
    }

private:
    asset::integrity::StateView State() noexcept {
        return {m_state, m_buffer, m_totalBytes, m_length};
    }
    uint32_t m_state[8]{};
    uint8_t m_buffer[64]{};
    uint64_t m_totalBytes = 0;
    uint32_t m_length = 0;
};
inline Digest Hash(const uint8_t* bytes, uint32_t size) noexcept {
    HashStream hash;
    hash.Update(bytes, size);
    return hash.Finish();
}
// Delivery reads delivery.json, validates pins, size, catalog/generation, pack equality and binding.
// ParseAssets and ParseGraph consume exactly the value after the corresponding top-level key.
Result LoadDirectory(Directory&, const MountInput&, const ServiceConfig&, IoStats&) noexcept;
Result ParseAssets(Cursor&, Directory&, const ServiceConfig&) noexcept;
Result ParseGraph(Cursor&, Directory&) noexcept;
// No stream allocation in block check. ParseAssets determines expected layout size for every asset.
Result ValidateBlock(const Directory&, uint32_t entry, const uint8_t* data, uint32_t bytes) noexcept;
// Stream even if selecting only one entry. On first read check whole pack hash and header.
// Output.data is preallocated per entry. Startup targets all; onDemand normally selects one.
// ValidateBlock checks each retained block. Re-reads can skip other regions only on a verified immutable source.
struct Output {
    uint32_t entry = 0;
    uint8_t* data = nullptr;
};
Result ReadPackage(const Directory&, File, uint64_t job, const Output*, uint32_t count, bool verified,
                   IoStats&) noexcept;

} // namespace nova::resources::detail
