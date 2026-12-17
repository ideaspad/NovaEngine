#pragma once
#include <foundation.hpp>

namespace nova::asset::cook {
enum class Kind : uint8_t { Texture, Atlas, Material, Prefab, Scene };
using Bytes = Span<const uint8_t>;
struct Entry {
    uint64_t guid = 0;
    Kind kind{};
    StringView format, key, sha256;
    uint32_t size = 0, count = 0;
    uint64_t dependencies[64]{};
};
// The manifest text and binary payloads are borrowed, and must outlive the
// corresponding views. The entry table itself is owned by the supplied allocator.
class CookedBundle {
public:
    [[nodiscard]] static Result<CookedBundle> Parse(AllocatorContext allocator, StringView canonicalJson);
    StringView Profile() const {
        return m_profile;
    }
    StringView Tree() const {
        return m_tree;
    }
    Span<const Entry> Entries() const {
        return m_entries.AsSpan();
    }
    const Entry* Find(uint64_t guid) const;
    [[nodiscard]] Result<void> Verify(uint64_t guid, Bytes payload) const;
    // Maps the transitive dependency closure of `roots` in dependency-first order.
    // Pre-checks runtime capacity (`maxEntries`) and rejects over-capacity without truncation.
    [[nodiscard]] Result<Array<uint32_t>> CollectClosure(AllocatorContext allocator, Span<const uint64_t> roots,
                                                         size_t maxEntries) const;

private:
    Array<Entry> m_entries;
    FlatHashMap<uint64_t, uint32_t> m_byGuid;
    StringView m_profile, m_tree;
};
struct Tile {
    uint64_t guid = 0;
    uint16_t x = 0, y = 0, width = 0, height = 0;
    Rect2 uv{};
};
class AtlasView {
public:
    [[nodiscard]] static Result<AtlasView> Parse(Bytes payload);
    uint16_t Width() const {
        return m_width;
    }
    uint16_t Height() const {
        return m_height;
    }
    bool Premultiplied() const {
        return m_premultiplied;
    }
    uint32_t Count() const {
        return m_count;
    }
    Bytes Pixels() const {
        return m_pixels;
    }
    [[nodiscard]] Result<Tile> Find(uint64_t guid) const;

private:
    Tile At(unsigned index) const;
    uint16_t m_width = 0, m_height = 0;
    bool m_premultiplied = false;
    uint32_t m_count = 0;
    Bytes m_table, m_pixels;
};
enum class FieldType : uint8_t { Boolean = 1, Integer = 2, Number = 3, Text = 4 };
struct Field {
    uint64_t stableFieldId = 0;
    FieldType type{};
    bool overridden = false;
    Bytes value;
    [[nodiscard]] Result<int64_t> Integer() const;
    [[nodiscard]] Result<double> Number() const;
    [[nodiscard]] Result<bool> Boolean() const;
    [[nodiscard]] Result<StringView> Text() const;
};
class PrefabView {
public:
    [[nodiscard]] static Result<PrefabView> Parse(Bytes payload);
    uint64_t Base() const {
        return m_base;
    }
    uint32_t Version() const {
        return m_version;
    }
    uint32_t Count() const {
        return m_count;
    }
    [[nodiscard]] Result<Field> Find(uint64_t stableFieldId) const;

private:
    uint64_t m_base = 0;
    uint32_t m_version = 0, m_count = 0;
    Bytes m_fields;
};
} // namespace nova::asset::cook
