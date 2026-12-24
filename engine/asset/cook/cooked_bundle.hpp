#pragma once
#include <foundation.hpp>

namespace nova::asset::cook {
enum class Kind : uint8_t {
    Texture,
    Atlas,
    Material,
    Prefab,
    Scene,
    Font,
    UIDocument,
    UIStyle,
    Script,
    Blob
};
using Bytes = Span<const uint8_t>;
struct Entry {
    uint64_t guid = 0;
    Kind kind{};
    StringView format, key, sha256;
    uint32_t size = 0;
    uint32_t dependencyOffset = 0;
    uint32_t count = 0;
};
// The manifest text and binary payloads are borrowed, and must outlive the
// corresponding views. Entry and CSR edge tables are owned by the supplied allocator.
class CookedBundle {
public:
    static constexpr uint32_t kMaxDepsPerEntry = 4096;

    CookedBundle() noexcept = default;
    CookedBundle(const CookedBundle&) = delete;
    CookedBundle& operator=(const CookedBundle&) = delete;
    CookedBundle(CookedBundle&& other) noexcept;
    CookedBundle& operator=(CookedBundle&& other) noexcept;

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
    Span<const uint64_t> Dependencies(const Entry& entry) const noexcept {
        if (!entry.count || entry.dependencyOffset > m_depGuids.Size() ||
            entry.count > m_depGuids.Size() - entry.dependencyOffset) {
            return {};
        }
        return {m_depGuids.Data() + entry.dependencyOffset, entry.count};
    }
    Span<const uint32_t> DependencyIndices(const Entry& entry) const noexcept {
        if (!entry.count || entry.dependencyOffset > m_depIndices.Size() ||
            entry.count > m_depIndices.Size() - entry.dependencyOffset) {
            return {};
        }
        return {m_depIndices.Data() + entry.dependencyOffset, entry.count};
    }
    size_t TotalDependencyCount() const noexcept {
        return m_depGuids.Size();
    }
    const Entry* Find(uint64_t guid) const;
    [[nodiscard]] Result<void> Verify(uint64_t guid, Bytes payload) const;
    // Maps the transitive dependency closure of `roots` in dependency-first order.
    // Pre-checks runtime capacity (`maxEntries`) and rejects over-capacity without truncation.
    [[nodiscard]] Result<Array<uint32_t>> CollectClosure(AllocatorContext allocator, Span<const uint64_t> roots,
                                                         size_t maxEntries) const;

private:
    Array<Entry> m_entries;
    Array<uint64_t> m_depGuids;
    Array<uint32_t> m_depIndices;
    FlatHashMap<uint64_t, uint32_t> m_byGuid;
    StringView m_profile, m_tree;
};

class Nrg1View {
public:
    static constexpr uint32_t kHeaderBytes = 8u;
    static constexpr uint32_t kMaxDimension = 4096u;

    [[nodiscard]] static Result<Nrg1View> Parse(Bytes payload, uint32_t maxDimension = kMaxDimension);
    uint16_t Width() const noexcept {
        return m_width;
    }
    uint16_t Height() const noexcept {
        return m_height;
    }
    Bytes Pixels() const noexcept {
        return m_pixels;
    }

private:
    uint16_t m_width = 0;
    uint16_t m_height = 0;
    Bytes m_pixels{};
};

// Strips and validates a 4-byte NBL1 binary envelope, requiring a non-empty body.
[[nodiscard]] Result<Bytes> UnwrapNbl1(Bytes payload);

struct Tile {
    uint64_t guid = 0;
    uint16_t x = 0, y = 0, width = 0, height = 0;
    uint16_t page = 0;
    Rect2 uv{};
};
struct AtlasPage {
    uint16_t width = 0;
    uint16_t height = 0;
    Bytes pixels{};
};
class AtlasView {
public:
    static constexpr uint32_t kMaxTiles = 4096;
    static constexpr uint32_t kMaxPages = 64;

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
    bool Extruded() const {
        return m_extruded;
    }
    uint32_t PageCount() const {
        return m_pageCount;
    }
    [[nodiscard]] Result<AtlasPage> Page(uint32_t pageIndex) const;
    uint32_t Count() const {
        return m_count;
    }
    Bytes Pixels() const {
        return m_pixels;
    }
    [[nodiscard]] Result<Tile> TileAt(uint32_t index) const;
    [[nodiscard]] Result<Tile> Find(uint64_t guid) const;

private:
    uint64_t GuidAt(uint32_t index) const noexcept;
    Tile At(uint32_t index) const noexcept;
    uint16_t PageWidth(uint32_t pageIndex) const noexcept;
    uint16_t PageHeight(uint32_t pageIndex) const noexcept;

    uint16_t m_width = 0, m_height = 0;
    bool m_premultiplied = false;
    bool m_extruded = false;
    bool m_isNat2 = false;
    uint32_t m_pageCount = 0;
    uint32_t m_count = 0;
    Bytes m_raw, m_pages, m_table, m_pixels;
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
