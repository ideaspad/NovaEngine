#include "cooked_bundle.hpp"

#include <math.h>
#include <string.h>

namespace nova::asset::cook {
namespace {
Error Bad(const char* reason, uint32_t position = 0) {
    return {ErrorCode::IncompatibleContent, "CookedBundle", reason, position};
}
Error Missing() {
    return {ErrorCode::NotFound, "CookedBundle", "unknown identifier"};
}
uint64_t Le(const uint8_t* p, unsigned count) {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) {
        value |= uint64_t(p[i]) << (8 * i);
    }
    return value;
}
uint16_t U16(const uint8_t* p) {
    return uint16_t(Le(p, 2));
}
uint32_t U32(const uint8_t* p) {
    return uint32_t(Le(p, 4));
}
bool Hex(StringView text, unsigned length) {
    if (text.Size() != length) {
        return false;
    }
    for (unsigned i = 0; i < length; ++i) {
        char c = text[i];
        if (!(c >= 'a' && c <= 'f') && !(c >= '0' && c <= '9')) {
            return false;
        }
    }
    return true;
}
uint32_t Rotate(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32 - n));
}
// SHA-256 compression over explicit big-endian words. One block of scratch,
// independent of artifact size. Check integrity against a trusted manifest.
bool Matches(Bytes bytes, StringView digest) {
    constexpr uint32_t k[] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t state[] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint64_t bits = uint64_t(bytes.Size()) * 8;
    const size_t padded = (bytes.Size() + 72) & ~size_t(63);
    for (size_t block = 0; block < padded; block += 64) {
        uint32_t w[64]{};
        for (unsigned i = 0; i < 64; ++i) {
            const size_t at = block + i;
            uint8_t byte = 0;
            if (at < bytes.Size()) {
                byte = bytes[at];
            } else if (at == bytes.Size()) {
                byte = 0x80;
            } else if (at >= padded - 8) {
                byte = uint8_t(bits >> (8 * (padded - at - 1)));
            }
            w[i / 4] |= uint32_t(byte) << (24 - 8 * (i % 4));
        }
        for (unsigned i = 16; i < 64; ++i) {
            const auto x = w[i - 15], y = w[i - 2];
            w[i] = w[i - 16] + (Rotate(x, 7) ^ Rotate(x, 18) ^ (x >> 3)) + w[i - 7] +
                   (Rotate(y, 17) ^ Rotate(y, 19) ^ (y >> 10));
        }
        auto [a, b, c, d, e, f, g, h] = state;
        for (unsigned i = 0; i < 64; ++i) {
            uint32_t u = h + (Rotate(e, 6) ^ Rotate(e, 11) ^ Rotate(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t v = (Rotate(a, 2) ^ Rotate(a, 13) ^ Rotate(a, 22)) + ((a & b) ^ (b & c) ^ (a & c));
            h = g;
            g = f;
            f = e;
            e = d + u;
            d = c;
            c = b;
            b = a;
            a = u + v;
        }
        const uint32_t words[] = {a, b, c, d, e, f, g, h};
        for (unsigned i = 0; i < 8; ++i) {
            state[i] += words[i];
        }
    }
    constexpr char alphabet[] = "0123456789abcdef";
    for (unsigned i = 0; i < 64; ++i) {
        if (digest[i] != alphabet[(state[i / 8] >> (28 - 4 * (i % 8))) & 15]) {
            return false;
        }
    }
    return true;
}

// A narrow grammar for the baker's canonical JSON v1. No filesystem path
// comes from unvalidated text. Tree and object names are fixed-length hex.
struct Reader {
    StringView text;
    size_t pos = 0;
    bool Take(StringView token) {
        if (token.Size() > text.Size() - pos || memcmp(text.Data() + pos, token.Data(), token.Size())) {
            return false;
        }
        pos += token.Size();
        return true;
    }
    bool String(StringView& out) {
        if (!Take("\"")) {
            return false;
        }
        const size_t start = pos;
        while (pos < text.Size() && text[pos] != '"') {
            if (text[pos] < ' ' || text[pos] == '\\') {
                return false;
            }
            ++pos;
        }
        out = {text.Data() + start, pos - start};
        return Take("\"");
    }
    bool Guid(uint64_t& guid) {
        StringView v;
        if (!String(v) || !Hex(v, 16)) {
            return false;
        }
        guid = 0;
        for (unsigned i = 0; i < 16; ++i) {
            guid = guid * 16 + uint64_t(v[i] < 'a' ? v[i] - '0' : v[i] - 'a' + 10);
        }
        return guid != 0;
    }
    bool Size(uint32_t& n) {
        if (pos >= text.Size() || text[pos] < '1' || text[pos] > '9') {
            return false;
        }
        n = 0;
        while (pos < text.Size() && text[pos] >= '0' && text[pos] <= '9') {
            const auto digit = uint32_t(text[pos++] - '0');
            if (n > (UINT32_MAX - digit) / 10) {
                return false;
            }
            n = n * 10 + digit;
        }
        return n <= 128u * 1024 * 1024;
    }
    bool Row(Entry& e, const CookedBundle& seen) {
        if (!Take("{\"dependencies\":[")) {
            return false;
        }
        if (!Take("]")) {
            do {
                uint64_t id = 0;
                if (e.count == 64 || !Guid(id) || !seen.Find(id) || (e.count && e.dependencies[e.count - 1] >= id)) {
                    return false;
                }
                e.dependencies[e.count++] = id;
            } while (Take(","));
            if (!Take("]")) {
                return false;
            }
        }
        StringView type;
        if (!Take(",\"format\":") || !String(e.format) || !Take(",\"guid\":") || !Guid(e.guid) || seen.Find(e.guid) ||
            !Take(",\"key\":") || !String(e.key) || !Hex(e.key, 64) || !Take(",\"sha256\":") || !String(e.sha256) ||
            !Hex(e.sha256, 64) || !Take(",\"size\":") || !Size(e.size) || !Take(",\"type\":") || !String(type) ||
            !Take("}")) {
            return false;
        }
        if (type == "Texture") {
            e.kind = Kind::Texture;
        } else if (type == "Atlas") {
            e.kind = Kind::Atlas;
        } else if (type == "Material") {
            e.kind = Kind::Material;
        } else if (type == "Prefab") {
            e.kind = Kind::Prefab;
        } else if (type == "Scene") {
            e.kind = Kind::Scene;
        } else {
            return false;
        }
        return true;
    }
};
} // namespace

const Entry* CookedBundle::Find(uint64_t id) const {
    const auto* index = m_byGuid.Find(id);
    return index ? m_entries.Data() + *index : nullptr;
}
Result<CookedBundle> CookedBundle::Parse(AllocatorContext allocator, StringView text) {
    // v1 limits match nova_baker.registry. Reserve once, proportional to the
    // actual rows, without growing a second table during WASM startup.
    constexpr size_t kMaxAssets = 16384;
    constexpr size_t kMaxManifestBytes = 32u * 1024 * 1024;
    if (!allocator.IsValid() || text.Size() > kMaxManifestBytes) {
        return Bad("manifest bounds");
    }
    Reader r{text};
    if (!r.Take("{\"assets\":[")) {
        return Bad("manifest schema");
    }
    // Only rows are objects below the root in canonical v1. All legal string
    // fields exclude '{'. This pass sizes storage only; Row validates each field.
    size_t rows = 0;
    for (size_t i = r.pos; i < text.Size(); ++i) {
        if (text[i] == '{' && ++rows > kMaxAssets) {
            return Bad("asset limit", uint32_t(i));
        }
    }
    if (!rows || rows > text.Size() / 128u) {
        return Bad("asset count");
    }
    CookedBundle bundle;
    bundle.m_entries = Array<Entry>(allocator);
    bundle.m_byGuid = FlatHashMap<uint64_t, uint32_t>(allocator);
    if (!bundle.m_entries.Reserve(rows) || !bundle.m_byGuid.Reserve(rows)) {
        return Error{ErrorCode::OutOfMemory, "CookedBundle", "entries"};
    }
    uint64_t totalBytes = 0;
    do {
        Entry entry;
        if (!r.Row(entry, bundle)) {
            return Bad("asset row", uint32_t(r.pos));
        }
        totalBytes += entry.size;
        if (totalBytes > 1024ull * 1024 * 1024) {
            return Bad("artifact budget", uint32_t(r.pos));
        }
        const auto index = uint32_t(bundle.m_entries.Size());
        if (!bundle.m_entries.TryPushBack(entry) ||
            bundle.m_byGuid.TryInsert(entry.guid, index) != decltype(bundle.m_byGuid)::MapStatus::Ok) {
            return Error{ErrorCode::OutOfMemory, "CookedBundle", "index"};
        }
    } while (r.Take(","));
    if (!r.Take("],\"profile\":") || !r.String(bundle.m_profile) || !r.Take(",\"schema\":1,\"tree\":") ||
        !r.String(bundle.m_tree) || !Hex(bundle.m_tree, 64) || !r.Take("}")) {
        return Bad("manifest footer", uint32_t(r.pos));
    }
    r.Take("\n");
    if (r.pos != text.Size()) {
        return Bad("trailing bytes");
    }
    StringView pixels;
    if (bundle.m_profile == "web_webgl2") {
        pixels = "RGBA8";
    } else {
        return Bad("target profile");
    }
    for (size_t i = 0; i < bundle.Entries().Size(); ++i) {
        const auto& e = bundle.Entries()[i];
        StringView expected = e.kind == Kind::Texture || e.kind == Kind::Atlas
                                  ? pixels
                                  : StringView(e.kind == Kind::Prefab ? "NPF1" : "JSON");
        if (e.format != expected) {
            return Bad("target format", uint32_t(i));
        }
    }
    return bundle;
}
Result<void> CookedBundle::Verify(uint64_t guid, Bytes bytes) const {
    auto* entry = Find(guid);
    if (!entry) {
        return Missing();
    }
    if (bytes.Size() != entry->size || !Matches(bytes, entry->sha256)) {
        return Bad("artifact size or SHA-256");
    }
    if (entry->kind == Kind::Texture) {
        if (bytes.Size() < 8 || memcmp(bytes.Data(), "NRG1", 4)) {
            return Bad("texture header");
        }
        uint32_t w = U16(bytes.Data() + 4), h = U16(bytes.Data() + 6);
        if (!w || !h || w > 4096 || h > 4096 || bytes.Size() != 8 + 4 * w * h) {
            return Bad("texture dimensions");
        }
    } else if (entry->kind == Kind::Atlas) {
        auto atlas = AtlasView::Parse(bytes);
        if (!atlas || atlas.Value().Count() != entry->count) {
            return Bad("atlas metadata");
        }
        for (unsigned i = 0; i < entry->count; ++i) {
            auto id = entry->dependencies[i];
            if (Find(id)->kind != Kind::Texture || !atlas.Value().Find(id)) {
                return Bad("atlas tile dependency");
            }
        }
    } else if (entry->kind == Kind::Prefab) {
        auto prefab = PrefabView::Parse(bytes);
        if (!prefab) {
            return prefab.GetError();
        }
        const auto base = prefab.Value().Base();
        if (base) {
            bool linked = false;
            for (unsigned i = 0; i < entry->count; ++i) {
                if (entry->dependencies[i] == base) {
                    linked = true;
                }
            }
            if (!linked || Find(base)->kind != Kind::Prefab) {
                return Bad("base dependency");
            }
        }
    }
    return {};
}

Result<Array<uint32_t>> CookedBundle::CollectClosure(AllocatorContext allocator, Span<const uint64_t> roots,
                                                     size_t maxEntries) const {
    if (!allocator.IsValid() || !maxEntries) {
        return Error{ErrorCode::InvalidArgument, "CookedBundle", "closure bounds"};
    }
    const size_t total = m_entries.Size();
    Array<uint8_t> needed(allocator);
    if (!needed.Reserve(total)) {
        return Error{ErrorCode::OutOfMemory, "CookedBundle", "closure flags"};
    }
    for (size_t i = 0; i < total; ++i) {
        if (!needed.TryPushBack(0u)) {
            return Error{ErrorCode::OutOfCapacity, "CookedBundle", "closure flags"};
        }
    }
    for (size_t i = 0; i < roots.Size(); ++i) {
        const auto* idx = m_byGuid.Find(roots[i]);
        if (!idx) {
            return Missing();
        }
        needed.Data()[*idx] = 1u;
    }
    // CookedBundle::Parse guarantees every dependency appears strictly earlier in m_entries.
    for (size_t i = total; i > 0; --i) {
        if (!needed.Data()[i - 1]) {
            continue;
        }
        const Entry& e = m_entries.Data()[i - 1];
        for (uint32_t j = 0; j < e.count; ++j) {
            const auto* dep = m_byGuid.Find(e.dependencies[j]);
            if (!dep) {
                return Missing();
            }
            needed.Data()[*dep] = 1u;
        }
    }
    size_t closureCount = 0;
    for (size_t i = 0; i < total; ++i) {
        if (needed.Data()[i]) {
            ++closureCount;
        }
    }
    if (closureCount > maxEntries) {
        return Error{ErrorCode::OutOfCapacity, "CookedBundle", "runtime closure capacity", uint32_t(closureCount)};
    }
    Array<uint32_t> order(allocator);
    if (!order.Reserve(closureCount)) {
        return Error{ErrorCode::OutOfMemory, "CookedBundle", "closure order"};
    }
    for (size_t i = 0; i < total; ++i) {
        if (needed.Data()[i] && !order.TryPushBack(uint32_t(i))) {
            return Error{ErrorCode::OutOfCapacity, "CookedBundle", "closure order"};
        }
    }
    return order;
}

Tile AtlasView::At(unsigned index) const {
    const uint8_t* p = m_table.Data() + index * 16;
    Tile t{Le(p, 8), U16(p + 8), U16(p + 10), U16(p + 12), U16(p + 14)};
    t.uv = {{float(t.x) / m_width, float(t.y) / m_height}, {float(t.width) / m_width, float(t.height) / m_height}};
    return t;
}
Result<AtlasView> AtlasView::Parse(Bytes bytes) {
    const auto* p = bytes.Data();
    if (bytes.Size() < 16 || memcmp(p, "NAT1", 4)) {
        return Bad("atlas header");
    }
    AtlasView atlas;
    atlas.m_width = U16(p + 4);
    atlas.m_height = U16(p + 6);
    atlas.m_premultiplied = U32(p + 8) != 0;
    atlas.m_count = U32(p + 12);
    if (!atlas.m_count || atlas.m_count > 64 || U32(p + 8) > 1 || atlas.m_width < 3 || atlas.m_height < 3 ||
        atlas.m_width > 4096 || atlas.m_height > 4096) {
        return Bad("atlas bounds");
    }
    const size_t offset = 16 + atlas.m_count * 16;
    if (bytes.Size() != offset + 4u * atlas.m_width * atlas.m_height) {
        return Bad("atlas size");
    }
    atlas.m_table = {p + 16, offset - 16};
    atlas.m_pixels = {p + offset, bytes.Size() - offset};
    uint64_t previous = 0;
    for (unsigned i = 0; i < atlas.m_count; ++i) {
        const Tile t = atlas.At(i);
        if (t.guid <= previous || !t.width || !t.height || !t.x || !t.y || t.x + t.width >= atlas.m_width ||
            t.y + t.height >= atlas.m_height) {
            return Bad("tile bounds", i);
        }
        previous = t.guid;
        for (unsigned j = 0; j < i; ++j) {
            const Tile o = atlas.At(j);
            if (t.x < o.x + o.width + 2 && o.x < t.x + t.width + 2 && t.y < o.y + o.height + 2 &&
                o.y < t.y + t.height + 2) {
                return Bad("tile padding", i);
            }
        }
    }
    return atlas;
}
Result<Tile> AtlasView::Find(uint64_t id) const {
    for (unsigned i = 0; i < m_count; ++i) {
        Tile t = At(i);
        if (t.guid == id) {
            return t;
        }
    }
    return Missing();
}
Result<int64_t> Field::Integer() const {
    if (type != FieldType::Integer || value.Size() != 8) {
        return Bad("integer field");
    }
    return int64_t(Le(value.Data(), 8));
}
Result<bool> Field::Boolean() const {
    if (type != FieldType::Boolean || value.Size() != 1 || value[0] > 1) {
        return Bad("boolean field");
    }
    return value[0] != 0;
}
Result<double> Field::Number() const {
    if (type != FieldType::Number || value.Size() != 8) {
        return Bad("number field");
    }
    const uint64_t raw = Le(value.Data(), 8);
    double number;
    static_assert(sizeof(number) == sizeof(raw));
    memcpy(&number, &raw, sizeof(number));
    if (!isfinite(number)) {
        return Bad("finite number");
    }
    return number;
}
Result<StringView> Field::Text() const {
    if (type != FieldType::Text || !ValidateUtf8(value.Data(), value.Size()).IsValid()) {
        return Bad("text field");
    }
    return StringView{reinterpret_cast<const char*>(value.Data()), value.Size()};
}
namespace {
Field ReadField(const uint8_t* p) {
    return {Le(p, 8), FieldType(p[8]), p[9] != 0, {p + 14, U32(p + 10)}};
}
} // namespace
Result<PrefabView> PrefabView::Parse(Bytes bytes) {
    const auto* data = bytes.Data();
    if (bytes.Size() < 20 || memcmp(data, "NPF1", 4)) {
        return Bad("prefab header");
    }
    PrefabView view;
    view.m_base = Le(data + 4, 8);
    view.m_version = U32(data + 12);
    view.m_count = U32(data + 16);
    view.m_fields = {data + 20, bytes.Size() - 20};
    if (!view.m_version || view.m_count > 4096) {
        return Bad("prefab bounds");
    }
    uint64_t previous = 0;
    size_t offset = 20;
    for (unsigned i = 0; i < view.m_count; ++i) {
        const auto* p = data + offset;
        if (bytes.Size() - offset < 14 || U32(p + 10) > bytes.Size() - offset - 14 || p[9] > 1) {
            return Bad("field bounds", i);
        }
        const auto f = ReadField(p);
        if (f.stableFieldId <= previous || (!view.m_base && f.overridden)) {
            return Bad("field identity", i);
        }
        previous = f.stableFieldId;
        if (!f.Integer() && !f.Boolean() && !f.Number() && !f.Text()) {
            return Bad("field type", i);
        }
        offset += 14 + f.value.Size();
    }
    if (offset != bytes.Size()) {
        return Bad("trailing field bytes");
    }
    return view;
}
Result<Field> PrefabView::Find(uint64_t id) const {
    const auto* p = m_fields.Data();
    for (unsigned i = 0; i < m_count; ++i) {
        const auto field = ReadField(p);
        if (field.stableFieldId == id) {
            return field;
        }
        p += 14 + field.value.Size();
    }
    return Missing();
}
} // namespace nova::asset::cook
