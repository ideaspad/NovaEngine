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
uint64_t Le(const uint8_t* p, unsigned count) noexcept {
    uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) {
        value |= uint64_t(p[i]) << (8 * i);
    }
    return value;
}
uint16_t U16(const uint8_t* p) noexcept {
    return uint16_t(Le(p, 2));
}
uint32_t U32(const uint8_t* p) noexcept {
    return uint32_t(Le(p, 4));
}
uint64_t U64(const uint8_t* p) noexcept {
    return Le(p, 8);
}
bool Hex(StringView text, unsigned length) noexcept {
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
uint32_t Rotate(uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32 - n));
}
// SHA-256 compression over explicit big-endian words. One block of scratch,
// independent of artifact size. Check integrity against a trusted manifest.
bool Matches(Bytes bytes, StringView digest) noexcept {
    if (digest.Size() != 64u || !digest.Data() || bytes.Size() > (SIZE_MAX - 72u)) {
        return false;
    }
    if (bytes.Size() != 0u && !bytes.Data()) {
        return false;
    }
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

template <class T> bool PushGrow(Array<T>& arr, T value) noexcept {
    if (arr.Size() == arr.Capacity()) {
        if (arr.Capacity() > SIZE_MAX / 2u) {
            return false;
        }
        const size_t nextCap = arr.Capacity() ? arr.Capacity() * 2u : 16u;
        if (!arr.Reserve(nextCap)) {
            return false;
        }
    }
    return arr.TryPushBack(value);
}

// A narrow grammar for the baker's canonical JSON v1. No filesystem path
// comes from unvalidated text. Tree and object names are fixed-length hex.
struct Reader {
    static constexpr size_t kMaxTotalDeps = 1048576u;

    StringView text;
    size_t pos = 0;
    bool oom = false;

    bool Take(StringView token) noexcept {
        if (token.IsEmpty()) {
            return true;
        }
        if (!text.Data() || !token.Data() || token.Size() > text.Size() - pos ||
            memcmp(text.Data() + pos, token.Data(), token.Size()) != 0) {
            return false;
        }
        pos += token.Size();
        return true;
    }
    bool String(StringView& out) noexcept {
        if (!Take("\"")) {
            return false;
        }
        const size_t start = pos;
        while (pos < text.Size() && text[pos] != '"') {
            const uint8_t b = static_cast<uint8_t>(text[pos]);
            if (b < 0x20u || b == 0x7Fu || b == '\\') {
                return false;
            }
            ++pos;
        }
        out = {text.Data() + start, pos - start};
        return Take("\"");
    }
    bool Guid(uint64_t& guid) noexcept {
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
    bool Size(uint32_t& n) noexcept {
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
    bool Row(Entry& e, const FlatHashMap<uint64_t, uint32_t>& byGuid, Array<uint64_t>& depGuids,
             Array<uint32_t>& depIndices) noexcept {
        if (!Take("{\"dependencies\":[")) {
            return false;
        }
        e.dependencyOffset = uint32_t(depGuids.Size());
        e.count = 0;
        uint64_t prevDep = 0;
        if (!Take("]")) {
            do {
                uint64_t id = 0;
                if (e.count >= CookedBundle::kMaxDepsPerEntry || depGuids.Size() >= kMaxTotalDeps || !Guid(id)) {
                    return false;
                }
                const uint32_t* depIdx = byGuid.Find(id);
                if (!depIdx || (e.count && prevDep >= id)) {
                    return false;
                }
                if (!PushGrow(depGuids, id) || !PushGrow(depIndices, *depIdx)) {
                    oom = true;
                    return false;
                }
                prevDep = id;
                ++e.count;
            } while (Take(","));
            if (!Take("]")) {
                return false;
            }
        }
        StringView type;
        if (!Take(",\"format\":") || !String(e.format) || !Take(",\"guid\":") || !Guid(e.guid) ||
            byGuid.Find(e.guid) != nullptr || !Take(",\"key\":") || !String(e.key) || !Hex(e.key, 64) ||
            !Take(",\"sha256\":") || !String(e.sha256) || !Hex(e.sha256, 64) || !Take(",\"size\":") || !Size(e.size) ||
            !Take(",\"type\":") || !String(type) || !Take("}")) {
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
        } else if (type == "Font") {
            e.kind = Kind::Font;
        } else if (type == "UIDocument") {
            e.kind = Kind::UIDocument;
        } else if (type == "UIStyle") {
            e.kind = Kind::UIStyle;
        } else if (type == "Script") {
            e.kind = Kind::Script;
        } else if (type == "Blob") {
            e.kind = Kind::Blob;
        } else {
            return false;
        }
        return true;
    }
};

StringView ExpectedFormatForKind(Kind kind, StringView pixelFormat) noexcept {
    switch (kind) {
        case Kind::Texture:
        case Kind::Atlas:
            return pixelFormat;
        case Kind::Material:
        case Kind::Scene:
            return "JSON";
        case Kind::Prefab:
            return "NPF1";
        case Kind::Font:
            return "FONT";
        case Kind::UIDocument:
            return "RML";
        case Kind::UIStyle:
            return "RCSS";
        case Kind::Script:
            return "DAS";
        case Kind::Blob:
            return "RAW";
    }
    return {};
}
} // namespace

CookedBundle::CookedBundle(CookedBundle&& other) noexcept
    : m_entries(std::move(other.m_entries)), m_depGuids(std::move(other.m_depGuids)),
      m_depIndices(std::move(other.m_depIndices)), m_byGuid(std::move(other.m_byGuid)), m_profile(other.m_profile),
      m_tree(other.m_tree) {
    other.m_profile = {};
    other.m_tree = {};
}

CookedBundle& CookedBundle::operator=(CookedBundle&& other) noexcept {
    if (this != &other) {
        m_entries = std::move(other.m_entries);
        m_depGuids = std::move(other.m_depGuids);
        m_depIndices = std::move(other.m_depIndices);
        m_byGuid = std::move(other.m_byGuid);
        m_profile = other.m_profile;
        m_tree = other.m_tree;
        other.m_profile = {};
        other.m_tree = {};
    }
    return *this;
}

const Entry* CookedBundle::Find(uint64_t id) const {
    const auto* index = m_byGuid.Find(id);
    return (index && *index < m_entries.Size()) ? m_entries.Data() + *index : nullptr;
}

Result<CookedBundle> CookedBundle::Parse(AllocatorContext allocator, StringView text) {
    // v1 limits match nova_baker.registry. Reserve once, proportional to the
    // actual rows, without growing a second table during WASM startup.
    constexpr size_t kMaxAssets = 16384;
    constexpr size_t kMaxManifestBytes = 32u * 1024 * 1024;
    if (!allocator.IsValid() || !text.Data() || text.IsEmpty() || text.Size() > kMaxManifestBytes ||
        text.ContainsEmbeddedNul() || !ValidateUtf8(text.Data(), text.Size()).IsValid()) {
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
    bundle.m_depGuids = Array<uint64_t>(allocator);
    bundle.m_depIndices = Array<uint32_t>(allocator);
    bundle.m_byGuid = FlatHashMap<uint64_t, uint32_t>(allocator);
    if (!bundle.m_entries.Reserve(rows) || !bundle.m_byGuid.Reserve(rows)) {
        return Error{ErrorCode::OutOfMemory, "CookedBundle", "entries"};
    }
    uint64_t totalBytes = 0;
    do {
        Entry entry;
        if (!r.Row(entry, bundle.m_byGuid, bundle.m_depGuids, bundle.m_depIndices)) {
            if (r.oom) {
                return Error{ErrorCode::OutOfMemory, "CookedBundle", "dependencies"};
            }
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
    if (bundle.m_entries.Size() != rows || !r.Take("],\"profile\":") || !r.String(bundle.m_profile) ||
        !r.Take(",\"schema\":1,\"tree\":") || !r.String(bundle.m_tree) || !Hex(bundle.m_tree, 64) || !r.Take("}")) {
        return Bad("manifest footer", uint32_t(r.pos));
    }
    r.Take("\n");
    if (r.pos != text.Size()) {
        return Bad("trailing bytes");
    }
    StringView pixels;
    if (bundle.m_profile == "web_webgl2" || bundle.m_profile == "android_gles3" ||
        bundle.m_profile == "android_vulkan" || bundle.m_profile == "windows_d3d12" ||
        bundle.m_profile == "ios_metal") {
        pixels = "RGBA8";
    } else {
        return Bad("target profile");
    }
    for (size_t i = 0; i < bundle.Entries().Size(); ++i) {
        const auto& e = bundle.Entries()[i];
        const StringView expected = ExpectedFormatForKind(e.kind, pixels);
        if (e.format != expected) {
            return Bad("target format", uint32_t(i));
        }
    }
    return bundle;
}

Result<Nrg1View> Nrg1View::Parse(Bytes payload, uint32_t maxDimension) {
    if (!maxDimension || maxDimension > kMaxDimension) {
        return Bad("texture dimension limit");
    }
    if (!payload.Data() || payload.Size() < kHeaderBytes || memcmp(payload.Data(), "NRG1", 4u) != 0) {
        return Bad("texture header");
    }
    const uint16_t w = U16(payload.Data() + 4u);
    const uint16_t h = U16(payload.Data() + 6u);
    if (!w || !h || w > maxDimension || h > maxDimension) {
        return Bad("texture dimensions");
    }
    const uint64_t pixelBytes = 4ull * uint64_t(w) * uint64_t(h);
    if (pixelBytes != uint64_t(payload.Size() - kHeaderBytes)) {
        return Bad("texture dimensions");
    }
    Nrg1View view;
    view.m_width = w;
    view.m_height = h;
    view.m_pixels = {payload.Data() + kHeaderBytes, size_t(pixelBytes)};
    return view;
}

Result<Bytes> UnwrapNbl1(Bytes payload) {
    if (!payload.Data() || payload.Size() <= 4u || memcmp(payload.Data(), "NBL1", 4u) != 0) {
        return Bad("nbl1 envelope");
    }
    return Bytes{payload.Data() + 4u, payload.Size() - 4u};
}

Result<void> CookedBundle::Verify(uint64_t guid, Bytes bytes) const {
    auto* entry = Find(guid);
    if (!entry) {
        return Missing();
    }
    if (bytes.Size() != entry->size || !Matches(bytes, entry->sha256)) {
        return Bad("artifact size or SHA-256");
    }
    const auto deps = Dependencies(*entry);
    if (entry->kind == Kind::Texture) {
        auto tex = Nrg1View::Parse(bytes);
        if (!tex) {
            return tex.GetError();
        }
    } else if (entry->kind == Kind::Atlas) {
        auto atlas = AtlasView::Parse(bytes);
        if (!atlas || atlas.Value().Count() != deps.Size()) {
            return Bad("atlas metadata");
        }
        for (size_t i = 0; i < deps.Size(); ++i) {
            const uint64_t id = deps[i];
            const Entry* depEntry = Find(id);
            if (!depEntry || depEntry->kind != Kind::Texture || !atlas.Value().Find(id)) {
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
            for (size_t i = 0; i < deps.Size(); ++i) {
                if (deps[i] == base) {
                    linked = true;
                    break;
                }
            }
            const Entry* baseEntry = Find(base);
            if (!linked || !baseEntry || baseEntry->kind != Kind::Prefab) {
                return Bad("base dependency");
            }
        }
    } else if (entry->kind == Kind::Material || entry->kind == Kind::Scene) {
        if (!bytes.Data() || bytes.Size() < 2u ||
            !ValidateUtf8(reinterpret_cast<const char*>(bytes.Data()), bytes.Size()).IsValid()) {
            return Bad("utf8 json artifact");
        }
        for (size_t i = 0; i < bytes.Size(); ++i) {
            const uint8_t b = bytes[i];
            if ((b < 0x20u && b != '\t' && b != '\n' && b != '\r') || b == 0x7Fu) {
                return Bad("json control byte");
            }
        }
        size_t begin = 0u;
        size_t end = bytes.Size();
        if (end >= 3u && bytes[0] == 0xEFu && bytes[1] == 0xBBu && bytes[2] == 0xBFu) {
            begin = 3u;
        }
        while (begin < end &&
               (bytes[begin] == ' ' || bytes[begin] == '\t' || bytes[begin] == '\n' || bytes[begin] == '\r')) {
            ++begin;
        }
        while (end > begin && (bytes[end - 1u] == ' ' || bytes[end - 1u] == '\t' || bytes[end - 1u] == '\n' ||
                               bytes[end - 1u] == '\r')) {
            --end;
        }
        if (end - begin < 2u ||
            !((bytes[begin] == '{' && bytes[end - 1u] == '}') ||
              (bytes[begin] == '[' && bytes[end - 1u] == ']'))) {
            return Bad("json envelope");
        }
    } else if (entry->kind == Kind::Font) {
        if (!bytes.Data() || bytes.Size() < 12u) {
            return Bad("font artifact header");
        }
        const uint8_t* p = bytes.Data();
        const bool okMagic = (p[0] == 0x00u && p[1] == 0x01u && p[2] == 0x00u && p[3] == 0x00u) ||
                             memcmp(p, "OTTO", 4u) == 0 || memcmp(p, "true", 4u) == 0 ||
                             memcmp(p, "ttcf", 4u) == 0 || memcmp(p, "wOFF", 4u) == 0 ||
                             memcmp(p, "wOF2", 4u) == 0;
        if (!okMagic) {
            return Bad("font artifact header");
        }
    } else if (entry->kind == Kind::UIDocument || entry->kind == Kind::UIStyle || entry->kind == Kind::Script) {
        if (!bytes.Data() || bytes.Size() == 0u ||
            !ValidateUtf8(reinterpret_cast<const char*>(bytes.Data()), bytes.Size()).IsValid()) {
            return Bad("utf8 text artifact");
        }
        for (size_t i = 0; i < bytes.Size(); ++i) {
            const uint8_t b = bytes[i];
            if ((b < 0x20u && b != '\t' && b != '\n' && b != '\r') || b == 0x7Fu) {
                return Bad("text control byte");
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
        if (!idx || *idx >= total) {
            return Missing();
        }
        needed.Data()[*idx] = 1u;
    }
    // CookedBundle::Parse guarantees every dependency appears strictly earlier in m_entries.
    // CSR m_depIndices enables direct O(V + E) traversal with zero hash lookups.
    for (size_t i = total; i > 0; --i) {
        if (!needed.Data()[i - 1]) {
            continue;
        }
        const Entry& e = m_entries.Data()[i - 1];
        const auto depIdxSpan = DependencyIndices(e);
        for (size_t j = 0; j < depIdxSpan.Size(); ++j) {
            const uint32_t depIdx = depIdxSpan[j];
            if (depIdx >= total) {
                return Missing();
            }
            needed.Data()[depIdx] = 1u;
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

uint16_t AtlasView::PageWidth(uint32_t pageIndex) const noexcept {
    if (!m_isNat2) {
        return m_width;
    }
    return U16(m_pages.Data() + size_t(pageIndex) * 16u);
}

uint16_t AtlasView::PageHeight(uint32_t pageIndex) const noexcept {
    if (!m_isNat2) {
        return m_height;
    }
    return U16(m_pages.Data() + size_t(pageIndex) * 16u + 2u);
}

uint64_t AtlasView::GuidAt(uint32_t index) const noexcept {
    const size_t stride = m_isNat2 ? 20u : 16u;
    return Le(m_table.Data() + size_t(index) * stride, 8u);
}

Tile AtlasView::At(uint32_t index) const noexcept {
    if (!m_isNat2) {
        const uint8_t* p = m_table.Data() + size_t(index) * 16u;
        Tile t{Le(p, 8), U16(p + 8), U16(p + 10), U16(p + 12), U16(p + 14), 0u, {}};
        t.uv = {{float(t.x) / m_width, float(t.y) / m_height}, {float(t.width) / m_width, float(t.height) / m_height}};
        return t;
    }
    const uint8_t* p = m_table.Data() + size_t(index) * 20u;
    const uint16_t page = U16(p + 16);
    const uint16_t pw = PageWidth(page);
    const uint16_t ph = PageHeight(page);
    Tile t{Le(p, 8), U16(p + 8), U16(p + 10), U16(p + 12), U16(p + 14), page, {}};
    t.uv = {{float(t.x) / pw, float(t.y) / ph}, {float(t.width) / pw, float(t.height) / ph}};
    return t;
}

Result<AtlasPage> AtlasView::Page(uint32_t pageIndex) const {
    if (pageIndex >= m_pageCount) {
        return Bad("atlas page index", pageIndex);
    }
    if (!m_isNat2) {
        return AtlasPage{m_width, m_height, m_pixels};
    }
    const size_t descOff = size_t(pageIndex) * 16u;
    if (!m_pages.Data() || descOff > m_pages.Size() || m_pages.Size() - descOff < 16u) {
        return Bad("atlas page bounds", pageIndex);
    }
    const uint8_t* desc = m_pages.Data() + descOff;
    const uint16_t w = U16(desc + 0u);
    const uint16_t h = U16(desc + 2u);
    const uint32_t off = U32(desc + 4u);
    const uint32_t len = U32(desc + 8u);
    if (!m_raw.Data() || off > m_raw.Size() || len > m_raw.Size() - off) {
        return Bad("atlas page range", pageIndex);
    }
    return AtlasPage{w, h, {m_raw.Data() + off, len}};
}

Result<Tile> AtlasView::TileAt(uint32_t index) const {
    if (index >= m_count) {
        return Bad("tile index", index);
    }
    return At(index);
}

Result<AtlasView> AtlasView::Parse(Bytes bytes) {
    const auto* p = bytes.Data();
    if (!p || bytes.Size() < 16u) {
        return Bad("atlas header");
    }
    if (memcmp(p, "NAT1", 4u) == 0) {
        AtlasView atlas;
        atlas.m_raw = bytes;
        atlas.m_isNat2 = false;
        atlas.m_width = U16(p + 4);
        atlas.m_height = U16(p + 6);
        const uint32_t premul = U32(p + 8);
        atlas.m_premultiplied = premul != 0;
        atlas.m_extruded = false;
        atlas.m_pageCount = 1u;
        atlas.m_count = U32(p + 12);
        if (!atlas.m_count || atlas.m_count > kMaxTiles || premul > 1u || atlas.m_width < 3u || atlas.m_height < 3u ||
            atlas.m_width > 4096u || atlas.m_height > 4096u) {
            return Bad("atlas bounds");
        }
        const uint64_t offset = 16ull + uint64_t(atlas.m_count) * 16ull;
        const uint64_t pixelBytes = 4ull * uint64_t(atlas.m_width) * uint64_t(atlas.m_height);
        if (offset > bytes.Size() || pixelBytes != bytes.Size() - offset) {
            return Bad("atlas size");
        }
        atlas.m_table = {p + 16u, size_t(offset - 16u)};
        atlas.m_pixels = {p + size_t(offset), size_t(pixelBytes)};
        uint64_t previous = 0;
        const uint8_t* const tablePtr = atlas.m_table.Data();
        for (uint32_t i = 0; i < atlas.m_count; ++i) {
            const uint8_t* const ti = tablePtr + size_t(i) * 16u;
            const uint64_t guid = U64(ti);
            const uint32_t tx = U16(ti + 8u);
            const uint32_t ty = U16(ti + 10u);
            const uint32_t tw = U16(ti + 12u);
            const uint32_t th = U16(ti + 14u);
            if (guid <= previous || !tw || !th || !tx || !ty || tx + tw >= atlas.m_width ||
                ty + th >= atlas.m_height) {
                return Bad("tile bounds", i);
            }
            previous = guid;
            const uint32_t tx2 = tx + tw + 2u;
            const uint32_t ty2 = ty + th + 2u;
            for (uint32_t j = 0; j < i; ++j) {
                const uint8_t* const oj = tablePtr + size_t(j) * 16u;
                const uint32_t ox = U16(oj + 8u);
                const uint32_t ow = U16(oj + 12u);
                if (tx < ox + ow + 2u && ox < tx2) {
                    const uint32_t oy = U16(oj + 10u);
                    const uint32_t oh = U16(oj + 14u);
                    if (ty < oy + oh + 2u && oy < ty2) {
                        return Bad("tile padding", i);
                    }
                }
            }
        }
        return atlas;
    }
    if (bytes.Size() >= 20u && memcmp(p, "NAT2", 4u) == 0) {
        AtlasView atlas;
        atlas.m_raw = bytes;
        atlas.m_isNat2 = true;
        const uint32_t flags = U32(p + 4);
        atlas.m_pageCount = U32(p + 8);
        atlas.m_count = U32(p + 12);
        const uint32_t reserved = U32(p + 16);
        if ((flags & ~3u) != 0u || reserved != 0u || !atlas.m_pageCount || atlas.m_pageCount > kMaxPages ||
            !atlas.m_count || atlas.m_count > kMaxTiles) {
            return Bad("atlas bounds");
        }
        atlas.m_premultiplied = (flags & 1u) != 0u;
        atlas.m_extruded = (flags & 2u) != 0u;
        const uint64_t pageTableOff = 20ull;
        const uint64_t tileTableOff = pageTableOff + uint64_t(atlas.m_pageCount) * 16ull;
        const uint64_t pixelStart = tileTableOff + uint64_t(atlas.m_count) * 20ull;
        if (pixelStart > bytes.Size()) {
            return Bad("atlas size");
        }
        atlas.m_pages = {p + size_t(pageTableOff), size_t(atlas.m_pageCount) * 16u};
        atlas.m_table = {p + size_t(tileTableOff), size_t(atlas.m_count) * 20u};
        uint64_t cursor = pixelStart;
        for (uint32_t pg = 0; pg < atlas.m_pageCount; ++pg) {
            const uint8_t* desc = atlas.m_pages.Data() + size_t(pg) * 16u;
            const uint16_t pw = U16(desc + 0u);
            const uint16_t ph = U16(desc + 2u);
            const uint32_t pOff = U32(desc + 4u);
            const uint32_t pBytes = U32(desc + 8u);
            const uint32_t pRes = U32(desc + 12u);
            if (pRes != 0u || pw < 3u || ph < 3u || pw > 4096u || ph > 4096u) {
                return Bad("atlas page bounds", pg);
            }
            const uint64_t expectedBytes = 4ull * uint64_t(pw) * uint64_t(ph);
            if (uint64_t(pOff) != cursor || uint64_t(pBytes) != expectedBytes ||
                expectedBytes > bytes.Size() - cursor) {
                return Bad("atlas size", pg);
            }
            if (pg == 0u) {
                atlas.m_width = pw;
                atlas.m_height = ph;
                atlas.m_pixels = {p + pOff, pBytes};
            }
            cursor += expectedBytes;
        }
        if (cursor != bytes.Size()) {
            return Bad("atlas size");
        }
        uint64_t previous = 0;
        const uint8_t* const tablePtr = atlas.m_table.Data();
        for (uint32_t i = 0; i < atlas.m_count; ++i) {
            const uint8_t* const rawTile = tablePtr + size_t(i) * 20u;
            const uint64_t guid = U64(rawTile);
            const uint32_t tx = U16(rawTile + 8u);
            const uint32_t ty = U16(rawTile + 10u);
            const uint32_t tw = U16(rawTile + 12u);
            const uint32_t th = U16(rawTile + 14u);
            const uint16_t pageIdx = U16(rawTile + 16u);
            const uint16_t tileRes = U16(rawTile + 18u);
            if (tileRes != 0u || pageIdx >= atlas.m_pageCount) {
                return Bad("tile page", i);
            }
            const uint16_t pw = atlas.PageWidth(pageIdx);
            const uint16_t ph = atlas.PageHeight(pageIdx);
            if (guid <= previous || !tw || !th || !tx || !ty || tx + tw >= pw || ty + th >= ph) {
                return Bad("tile bounds", i);
            }
            previous = guid;
            const uint32_t tx2 = tx + tw + 2u;
            const uint32_t ty2 = ty + th + 2u;
            for (uint32_t j = 0; j < i; ++j) {
                const uint8_t* const oj = tablePtr + size_t(j) * 20u;
                if (U16(oj + 16u) != pageIdx) {
                    continue;
                }
                const uint32_t ox = U16(oj + 8u);
                const uint32_t ow = U16(oj + 12u);
                if (tx < ox + ow + 2u && ox < tx2) {
                    const uint32_t oy = U16(oj + 10u);
                    const uint32_t oh = U16(oj + 14u);
                    if (ty < oy + oh + 2u && oy < ty2) {
                        return Bad("tile padding", i);
                    }
                }
            }
        }
        return atlas;
    }
    return Bad("atlas header");
}

Result<Tile> AtlasView::Find(uint64_t id) const {
    uint32_t lo = 0;
    uint32_t hi = m_count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2u;
        const uint64_t midGuid = GuidAt(mid);
        if (midGuid == id) {
            return At(mid);
        }
        if (midGuid < id) {
            lo = mid + 1u;
        } else {
            hi = mid;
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
    if (((raw >> 52u) & 0x7FFu) == 0x7FFu) {
        return Bad("finite number");
    }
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
    const StringView text{reinterpret_cast<const char*>(value.Data()), value.Size()};
    if (text.ContainsEmbeddedNul()) {
        return Bad("text field nul");
    }
    return text;
}
namespace {
Field ReadField(const uint8_t* p) noexcept {
    return {Le(p, 8), FieldType(p[8]), p[9] != 0, {p + 14, U32(p + 10)}};
}
} // namespace
Result<PrefabView> PrefabView::Parse(Bytes bytes) {
    const auto* data = bytes.Data();
    if (!data || bytes.Size() < 20 || memcmp(data, "NPF1", 4)) {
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
    if (!m_count || !m_fields.Data()) {
        return Missing();
    }
    size_t offset = 0u;
    for (unsigned i = 0; i < m_count; ++i) {
        if (offset > m_fields.Size() || m_fields.Size() - offset < 14u) {
            return Bad("field bounds", i);
        }
        const uint8_t* p = m_fields.Data() + offset;
        const uint32_t len = U32(p + 10u);
        if (len > m_fields.Size() - offset - 14u) {
            return Bad("field bounds", i);
        }
        const auto field = ReadField(p);
        if (field.stableFieldId == id) {
            return field;
        }
        if (field.stableFieldId > id) {
            return Missing();
        }
        offset += 14u + size_t(len);
    }
    return Missing();
}
} // namespace nova::asset::cook
