#include "allocation_gate.hpp"
#include "asset.hpp"
#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "cooked_bundle.hpp"
#include "hydration.hpp"
#include "presentation_catalog.hpp"
#include "world/world.hpp"

#include <atomic>

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#if defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define NOVA_DATA01_HAS_ASAN 1
extern "C" const char* __asan_default_options() {
    return "allocator_may_return_null=1:detect_leaks=1";
}
#endif
#endif

namespace {

using namespace nova;
using namespace nova::asset;
using namespace nova::asset::cook;
using namespace nova::data01;

// Test-local mount/bundle coordinator composing pure engine modules
// (Manifest + SceneWorld + AssetManager + Hydration) without engine dependency inversion.
class Mount {
public:
    Mount(AllocatorContext allocator, Domain domain, Manifest&& manifest)
        : m_manifest(std::move(manifest)), m_world(domain.world, allocator), m_assets(allocator, domain),
          m_visual(allocator, m_assets), m_bindings(allocator) {}
    const Manifest& Registry() const {
        return m_manifest;
    }
    SceneWorld& World() {
        return m_world;
    }
    AssetManager& Assets() {
        return m_assets;
    }
    Hydration& Visual() {
        return m_visual;
    }
    [[nodiscard]] Result<String> SaveKey(AllocatorContext allocator, StringView key) const {
        return m_manifest.SaveKey(allocator, key);
    }
    const ReadLease* Binding(AssetGUID guid) const {
        const auto* entry = m_manifest.Find(guid);
        if (!entry) {
            return nullptr;
        }
        const auto* lease = m_bindings.TryGet(size_t(entry - m_manifest.Entries().Data()));
        return lease && *lease ? lease : nullptr;
    }

private:
    friend class BundleRuntime;
    Manifest m_manifest;
    SceneWorld m_world;
    AssetManager m_assets;
    Hydration m_visual;
    Array<ReadLease> m_bindings;
};

struct Binder {
    void* context = nullptr;
    Result<ReadLease> (*bind)(void*, Mount&, const BundleEntry&) = nullptr;
    Result<void> (*finalize)(void*, Mount&) = nullptr;
};

class BundleRuntime {
public:
    BundleRuntime(AllocatorContext allocator, uint64_t session) : m_allocator(allocator), m_session(session) {}
    Mount* Active() const {
        return m_active.Get();
    }
    [[nodiscard]] Result<void> Prepare(StringView json, bool layoutAvailable = false) {
        if (!m_session || m_candidate) {
            return Error{ErrorCode::InvalidState, "Bundle", "bundle already prepared or invalid session"};
        }
        auto manifest = Manifest::Parse(m_allocator, json, layoutAvailable);
        if (!manifest) {
            return manifest.GetError();
        }
        static std::atomic<uint64_t> epoch{0};
        const uint64_t next = epoch.fetch_add(1) + 1;
        if (!next || next > kMaxWorldGeneration) {
            return Error{ErrorCode::OutOfCapacity, "Bundle", "world generation"};
        }
        Domain domain{m_session, next, PackWorld(1, next)};
        auto mount = MakeUnique<Mount>(m_allocator, m_allocator, domain, std::move(manifest.Value()));
        if (!mount || !mount->Assets().IsValid()) {
            return Error{ErrorCode::OutOfMemory, "Bundle", "candidate"};
        }
        const auto count = mount->Registry().Entries().Size();
        if (!mount->m_bindings.Reserve(count)) {
            return Error{ErrorCode::OutOfMemory, "Bundle", "binding table"};
        }
        for (size_t i = 0; i < count; ++i) {
            if (!mount->m_bindings.TryEmplaceBack()) {
                return Error{ErrorCode::OutOfCapacity, "Bundle", "binding table"};
            }
        }
        auto init = mount->World().Initialize();
        if (!init) {
            return init;
        }
        m_candidate = std::move(mount);
        return {};
    }
    [[nodiscard]] Result<void> Bind(Binder binder) {
        if (!m_candidate || m_bound || m_binding || !binder.bind) {
            return Error{ErrorCode::InvalidState, "Bundle", "bind phase"};
        }
        m_binding = true;
        auto& mount = *m_candidate;
        const auto& manifest = mount.Registry();
        const auto order = manifest.Closure();
        for (size_t n = 0; n < order.Size(); ++n) {
            const auto index = order[n];
            const auto& entry = manifest.Entries()[index];
            auto lease = binder.bind(binder.context, mount, entry);
            if (!lease || lease.Value().Ticket().key != entry.key || !mount.Assets().IsCurrent(lease.Value().Ticket())) {
                m_binding = false;
                Rollback();
                return lease ? Error{ErrorCode::IncompatibleContent, "Bundle", "unbound dependency", uint32_t(n)}
                             : lease.GetError();
            }
            if (entry.width) {
                const auto bytes = lease.Value().Bytes();
                if (bytes.Size() < 8 || bytes[4] + 256u * bytes[5] != entry.width ||
                    bytes[6] + 256u * bytes[7] != entry.height) {
                    m_binding = false;
                    Rollback();
                    return Error{ErrorCode::IncompatibleContent, "Bundle", "texture dimensions", uint32_t(n)};
                }
            }
            mount.m_bindings.Data()[index] = std::move(lease.Value());
        }
        auto result = binder.finalize ? binder.finalize(binder.context, mount) : Result<void>{};
        m_binding = false;
        if (!result) {
            Rollback();
            return result;
        }
        m_bound = true;
        return {};
    }
    [[nodiscard]] Result<void> AtomicCommit() {
        if (!m_bound || !m_candidate || m_binding || !m_candidate->World().CanReplace() ||
            (m_active && !m_active->World().CanReplace())) {
            return Error{ErrorCode::InvalidState, "Bundle", "unsafe switch"};
        }
        auto order = m_candidate->Registry().Closure();
        for (size_t i = 0; i < order.Size(); ++i) {
            if (!m_candidate->Assets().IsCurrent(m_candidate->m_bindings.Data()[order[i]].Ticket())) {
                Rollback();
                return Error{ErrorCode::StaleLease, "Bundle", "candidate changed"};
            }
        }
        auto retired = std::move(m_active);
        m_active = std::move(m_candidate);
        m_bound = false;
        return {};
    }
    void Rollback() {
        if (!m_binding) {
            m_candidate.Reset();
            m_bound = false;
        }
    }

private:
    AllocatorContext m_allocator;
    uint64_t m_session = 0;
    Unique<Mount> m_active;
    Unique<Mount> m_candidate;
    bool m_bound = false;
    bool m_binding = false;
};

constexpr AssetGUID kGuidHeroTex = 0x01;       // bunny.png (A) -> bunny_saturated.png (B) [MIT]
constexpr AssetGUID kGuidBadgeTex = 0x02;      // circle.png [MIT] (unaffected)
constexpr AssetGUID kGuidSpritesAtlas = 0x03;  // sprites.atlas (deps: 1, 2)
constexpr AssetGUID kGuidHeroMaterial = 0x04;  // hero.material (deps: 3)
constexpr AssetGUID kGuidHeroBasePrefab = 0x05;// hero_base.prefab (deps: 3)
constexpr AssetGUID kGuidHeroVarPrefab = 0x06; // hero_variant.prefab (deps: 5)
constexpr AssetGUID kGuidBackgroundTex = 0x07;  // generated background.png (unaffected)
constexpr AssetGUID kGuidArenaScene = 0x08;    // arena.scene (deps: 4, 6)
constexpr AssetGUID kGuidBgMaterial = 0x09;    // bg_props.material (deps: 7) (unaffected)
constexpr AssetGUID kGuidEntryScript = 0x0a;   // runtime entry script

constexpr uint32_t kCookedAssetCount = 9u;
constexpr uint16_t kHeroWidth = 26u;
constexpr uint16_t kHeroHeight = 37u;
constexpr size_t kHeroNrgBytes = 8u + size_t(kHeroWidth) * size_t(kHeroHeight) * 4u; // 3856 B
constexpr uint16_t kBadgeWidth = 17u;
constexpr uint16_t kBadgeHeight = 17u;
constexpr size_t kBadgeNrgBytes = 8u + size_t(kBadgeWidth) * size_t(kBadgeHeight) * 4u; // 1164 B
constexpr uint16_t kBackgroundWidth = 108u;
constexpr uint16_t kBackgroundHeight = 135u;
constexpr size_t kBackgroundNrgBytes = 8u + size_t(kBackgroundWidth) * size_t(kBackgroundHeight) * 4u; // 58328 B
constexpr uint32_t kExpectedHeroDiffPixels = 748u; // bunny.png vs bunny_saturated.png

constexpr EntityUUID kPlayerUuid{1u, 1001u};
constexpr EntityUUID kCompanionUuid{1u, 1002u};

constexpr const char* kRuntimeManifestA = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"data01.bundle.a",
"logicalResolution":[640,360],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://arena.scene",
"assets":[
{"guid":"0x01","type":"Texture","path":"res://hero.nrg","width":26,"height":37},
{"guid":"0x02","type":"Texture","path":"res://badge.nrg","width":17,"height":17},
{"guid":"0x03","type":"Blob","path":"res://sprites.atlas","dependencies":["0x01","0x02"]},
{"guid":"0x04","type":"Blob","path":"res://hero.material","dependencies":["0x03"]},
{"guid":"0x05","type":"Blob","path":"res://hero_base.prefab","dependencies":["0x03"]},
{"guid":"0x06","type":"Blob","path":"res://hero_variant.prefab","dependencies":["0x05"]},
{"guid":"0x07","type":"Texture","path":"res://background.nrg","width":108,"height":135},
{"guid":"0x09","type":"Blob","path":"res://bg_props.material","dependencies":["0x07"]},
{"guid":"0x08","type":"Scene","path":"res://arena.scene","dependencies":["0x04","0x06","0x09"]},
{"guid":"0x0a","type":"Script","path":"res://main.das","dependencies":["0x01"]}
]})json";

constexpr const char* kRuntimeManifestB = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"data01.bundle.b",
"logicalResolution":[640,360],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://arena.scene",
"assets":[
{"guid":"0x01","type":"Texture","path":"res://hero.nrg","width":26,"height":37},
{"guid":"0x02","type":"Texture","path":"res://badge.nrg","width":17,"height":17},
{"guid":"0x03","type":"Blob","path":"res://sprites.atlas","dependencies":["0x01","0x02"]},
{"guid":"0x04","type":"Blob","path":"res://hero.material","dependencies":["0x03"]},
{"guid":"0x05","type":"Blob","path":"res://hero_base.prefab","dependencies":["0x03"]},
{"guid":"0x06","type":"Blob","path":"res://hero_variant.prefab","dependencies":["0x05"]},
{"guid":"0x07","type":"Texture","path":"res://background.nrg","width":108,"height":135},
{"guid":"0x09","type":"Blob","path":"res://bg_props.material","dependencies":["0x07"]},
{"guid":"0x08","type":"Scene","path":"res://arena.scene","dependencies":["0x04","0x06","0x09"]},
{"guid":"0x0a","type":"Script","path":"res://main.das","dependencies":["0x01"]}
]})json";

struct TestState {
    uint64_t checks = 0;
    uint64_t failures = 0;
    uint64_t digest = UINT64_C(0xcbf29ce484222325);
    bool dumpArchMetrics = false;

    void Fold(uint64_t v) noexcept { digest = Mix64(digest ^ v); }

    bool Check(bool cond, const char* expr, int line) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            fprintf(stderr, "DATA01 FAIL line=%d expr=%s\n", line, expr);
            return false;
        }
        return true;
    }
};

TestState g_state{};

#define D01_CHECK(expr) g_state.Check(static_cast<bool>(expr), #expr, __LINE__)

bool ReadFileBytes(const char* path, Array<uint8_t>& out) noexcept {
    out.Clear();
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "DATA01 IO ERROR: cannot open %s\n", path);
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        (void)fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz <= 0 || sz > 32 * 1024 * 1024 || fseek(f, 0, SEEK_SET) != 0) {
        (void)fclose(f);
        return false;
    }
    if (!out.Reserve(static_cast<size_t>(sz))) {
        (void)fclose(f);
        return false;
    }
    for (long i = 0; i < sz; ++i) {
        if (!out.TryEmplaceBack()) {
            (void)fclose(f);
            return false;
        }
    }
    const size_t got = fread(out.Data(), 1, static_cast<size_t>(sz), f);
    const int closed = fclose(f);
    return got == static_cast<size_t>(sz) && closed == 0;
}

bool WrapWithTag(Array<uint8_t>& dst, const char tag[4], Span<const uint8_t> payload) noexcept {
    dst.Clear();
    if (!dst.Reserve(4u + payload.Size())) {
        return false;
    }
    for (size_t i = 0; i < 4u; ++i) {
        if (!dst.TryPushBack(static_cast<uint8_t>(tag[i]))) {
            return false;
        }
    }
    for (size_t i = 0; i < payload.Size(); ++i) {
        if (!dst.TryPushBack(payload[i])) {
            return false;
        }
    }
    return true;
}

bool AppendLe16(Array<uint8_t>& out, uint16_t v) noexcept {
    return out.TryPushBack(static_cast<uint8_t>(v & 0xFFu)) &&
           out.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

bool AppendLe32(Array<uint8_t>& out, uint32_t v) noexcept {
    return AppendLe16(out, static_cast<uint16_t>(v & 0xFFFFu)) &&
           AppendLe16(out, static_cast<uint16_t>((v >> 16u) & 0xFFFFu));
}

bool AppendLe64(Array<uint8_t>& out, uint64_t v) noexcept {
    return AppendLe32(out, static_cast<uint32_t>(v & 0xFFFFFFFFu)) &&
           AppendLe32(out, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
}

void PatchLe16(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void PatchLe32(uint8_t* dst, uint32_t v) noexcept {
    PatchLe16(dst, static_cast<uint16_t>(v & 0xFFFFu));
    PatchLe16(dst + 2u, static_cast<uint16_t>((v >> 16u) & 0xFFFFu));
}

void PatchLe64(uint8_t* dst, uint64_t v) noexcept {
    PatchLe32(dst, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    PatchLe32(dst + 4u, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
}

bool AppendBytes(Array<uint8_t>& out, const void* src, size_t len) noexcept {
    const auto* p = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < len; ++i) {
        if (!out.TryPushBack(p[i])) {
            return false;
        }
    }
    return true;
}

bool CopyBytesTo(Array<uint8_t>& dst, Span<const uint8_t> src) noexcept {
    dst.Clear();
    if (!dst.Reserve(src.Size())) {
        return false;
    }
    return AppendBytes(dst, src.Data(), src.Size());
}

bool BuildValidNrg1(Array<uint8_t>& out, uint16_t w, uint16_t h, uint8_t seed) noexcept {
    out.Clear();
    const size_t pixelBytes = 4u * size_t(w) * size_t(h);
    if (!out.Reserve(8u + pixelBytes)) {
        return false;
    }
    if (!AppendBytes(out, "NRG1", 4u) || !AppendLe16(out, w) || !AppendLe16(out, h)) {
        return false;
    }
    for (size_t i = 0; i < pixelBytes; ++i) {
        if (!out.TryPushBack(static_cast<uint8_t>((seed + i * 17u) & 0xFFu))) {
            return false;
        }
    }
    return true;
}

// Build a valid 2-page NAT2 atlas:
//   page 0: 16x16 with 2 tiles (guidBase+1 at (1,1,4,4), guidBase+2 at (7,1,4,4) -> 2px gutter)
//   page 1: 12x12 with 1 tile  (guidBase+3 at (2,2,4,4))
bool BuildValidNat2TwoPage(Array<uint8_t>& out, uint64_t guidBase, uint8_t seed) noexcept {
    out.Clear();
    constexpr uint32_t kPageCount = 2u;
    constexpr uint32_t kTileCount = 3u;
    constexpr uint16_t kP0W = 16u, kP0H = 16u;
    constexpr uint16_t kP1W = 12u, kP1H = 12u;
    constexpr uint32_t kP0Bytes = 4u * kP0W * kP0H;
    constexpr uint32_t kP1Bytes = 4u * kP1W * kP1H;
    constexpr uint32_t kPixelStart = 20u + kPageCount * 16u + kTileCount * 20u;
    const size_t total = kPixelStart + kP0Bytes + kP1Bytes;
    if (!out.Reserve(total)) {
        return false;
    }
    // Header (20B)
    if (!AppendBytes(out, "NAT2", 4u) || !AppendLe32(out, 3u) || !AppendLe32(out, kPageCount) ||
        !AppendLe32(out, kTileCount) || !AppendLe32(out, 0u)) {
        return false;
    }
    // Page descriptors (16B each)
    if (!AppendLe16(out, kP0W) || !AppendLe16(out, kP0H) || !AppendLe32(out, kPixelStart) ||
        !AppendLe32(out, kP0Bytes) || !AppendLe32(out, 0u)) {
        return false;
    }
    if (!AppendLe16(out, kP1W) || !AppendLe16(out, kP1H) || !AppendLe32(out, kPixelStart + kP0Bytes) ||
        !AppendLe32(out, kP1Bytes) || !AppendLe32(out, 0u)) {
        return false;
    }
    // Tile descriptors (20B each, strictly ascending GUIDs)
    struct TileSpec {
        uint64_t guid;
        uint16_t x, y, w, h, page;
    };
    const TileSpec tiles[3] = {
        {guidBase + 1u, 1u, 1u, 4u, 4u, 0u},
        {guidBase + 2u, 7u, 1u, 4u, 4u, 0u},
        {guidBase + 3u, 2u, 2u, 4u, 4u, 1u},
    };
    for (const auto& t : tiles) {
        if (!AppendLe64(out, t.guid) || !AppendLe16(out, t.x) || !AppendLe16(out, t.y) || !AppendLe16(out, t.w) ||
            !AppendLe16(out, t.h) || !AppendLe16(out, t.page) || !AppendLe16(out, 0u)) {
            return false;
        }
    }
    for (size_t i = 0; i < kP0Bytes + kP1Bytes; ++i) {
        if (!out.TryPushBack(static_cast<uint8_t>((seed + i * 29u) & 0xFFu))) {
            return false;
        }
    }
    return true;
}

// Build a valid NBL1 + minimal NMT1 v1 tagged module body (4B NBL1 + 12B NMT1 header).
bool BuildValidNbl1Material(Array<uint8_t>& out, uint8_t tagByte) noexcept {
    out.Clear();
    if (!out.Reserve(20u)) {
        return false;
    }
    // NBL1 (4) + NMT1 (4) + ver=1 (2) + hdrOrRes=12 (2) + totalBytes=16 (4) + 4 payload bytes
    return AppendBytes(out, "NBL1", 4u) && AppendBytes(out, "NMT1", 4u) && AppendLe16(out, 1u) &&
           AppendLe16(out, 12u) && AppendLe32(out, 16u) && out.TryPushBack(tagByte) && out.TryPushBack(0x11u) &&
           out.TryPushBack(0x22u) && out.TryPushBack(0x33u);
}

struct NpacBuildRecord {
    AssetGUID guid = 0u;
    uint32_t variant = 0u;
    CatalogKind kind = CatalogKind::TextureNrg1;
    uint16_t bodyVersion = 1u;
    AssetVersion contentVersion = 1u;
    Span<const uint8_t> payload{};
    uint32_t edgeStart = 0u;
    uint32_t edgeCount = 0u;
};

bool BuildNpacCatalog(Array<uint8_t>& outCatalog, Array<uint8_t>& outPayload, Span<const NpacBuildRecord> recs,
                      Span<const uint32_t> edges, Span<const uint32_t> roots) noexcept {
    outCatalog.Clear();
    outPayload.Clear();
    const size_t catBytes = PresentationCatalog::kHeaderBytes + recs.Size() * PresentationCatalog::kRecordBytes +
                            edges.Size() * 4u + roots.Size() * 4u;
    size_t totalPayload = 0u;
    for (size_t i = 0; i < recs.Size(); ++i) {
        totalPayload += recs[i].payload.Size();
    }
    if (!outCatalog.Reserve(catBytes) || !outPayload.Reserve(totalPayload)) {
        return false;
    }
    // Header (32B)
    if (!AppendBytes(outCatalog, "NPAC", 4u) || !AppendLe16(outCatalog, PresentationCatalog::kMajorVersion) ||
        !AppendLe16(outCatalog, PresentationCatalog::kMinorVersion) || !AppendLe32(outCatalog, 0u) ||
        !AppendLe32(outCatalog, static_cast<uint32_t>(recs.Size())) ||
        !AppendLe32(outCatalog, static_cast<uint32_t>(edges.Size())) ||
        !AppendLe32(outCatalog, static_cast<uint32_t>(roots.Size())) || !AppendLe32(outCatalog, 0u) ||
        !AppendLe32(outCatalog, 0u)) {
        return false;
    }
    uint64_t payloadOffset = 0u;
    for (size_t i = 0; i < recs.Size(); ++i) {
        const NpacBuildRecord& r = recs[i];
        const Sha256Digest sha = ComputeSha256(r.payload);
        if (!AppendLe64(outCatalog, r.guid) || !AppendLe32(outCatalog, r.variant) ||
            !AppendLe16(outCatalog, static_cast<uint16_t>(r.kind)) || !AppendLe16(outCatalog, r.bodyVersion) ||
            !AppendLe64(outCatalog, r.contentVersion) || !AppendLe64(outCatalog, payloadOffset) ||
            !AppendLe32(outCatalog, static_cast<uint32_t>(r.payload.Size())) || !AppendLe32(outCatalog, r.edgeStart) ||
            !AppendLe32(outCatalog, r.edgeCount) || !AppendLe32(outCatalog, 0u) ||
            !AppendBytes(outCatalog, sha.bytes, 32u)) {
            return false;
        }
        if (!AppendBytes(outPayload, r.payload.Data(), r.payload.Size())) {
            return false;
        }
        payloadOffset += r.payload.Size();
    }
    for (size_t i = 0; i < edges.Size(); ++i) {
        if (!AppendLe32(outCatalog, edges[i])) {
            return false;
        }
    }
    for (size_t i = 0; i < roots.Size(); ++i) {
        if (!AppendLe32(outCatalog, roots[i])) {
            return false;
        }
    }
    return true;
}

struct CookedSet {
    Array<uint8_t> manifestBytes;
    CookedBundle bundle{};
    Array<uint8_t> raw[kCookedAssetCount];
    Array<uint8_t> wrapped[kCookedAssetCount];
    Array<uint8_t> entryScript;
    uint64_t heroDigest = 0;
    uint64_t badgeDigest = 0;
    uint64_t backgroundDigest = 0;
    uint64_t atlasDigest = 0;

    explicit CookedSet(AllocatorContext alloc) noexcept
        : manifestBytes(alloc),
          raw{Array<uint8_t>(alloc), Array<uint8_t>(alloc), Array<uint8_t>(alloc),
              Array<uint8_t>(alloc), Array<uint8_t>(alloc), Array<uint8_t>(alloc),
              Array<uint8_t>(alloc), Array<uint8_t>(alloc), Array<uint8_t>(alloc)},
          wrapped{Array<uint8_t>(alloc), Array<uint8_t>(alloc), Array<uint8_t>(alloc),
                  Array<uint8_t>(alloc), Array<uint8_t>(alloc), Array<uint8_t>(alloc),
                  Array<uint8_t>(alloc), Array<uint8_t>(alloc), Array<uint8_t>(alloc)},
          entryScript(alloc) {}

    bool LoadFromDir(AllocatorContext alloc, const char* dir, StringView expectedProfile) noexcept {
        char pathBuf[1024];
        const int mLen = snprintf(pathBuf, sizeof(pathBuf), "%s/cooked_manifest.json", dir);
        if (mLen <= 0 || static_cast<size_t>(mLen) >= sizeof(pathBuf)) {
            return false;
        }
        if (!ReadFileBytes(pathBuf, manifestBytes)) {
            return false;
        }
        const StringView json{reinterpret_cast<const char*>(manifestBytes.Data()), manifestBytes.Size()};
        auto parsed = CookedBundle::Parse(alloc, json);
        if (!parsed) {
            return false;
        }
        bundle = std::move(parsed.Value());
        if (bundle.Profile() != expectedProfile || bundle.Entries().Size() != kCookedAssetCount) {
            return false;
        }
        for (uint32_t guidIdx = 1; guidIdx <= kCookedAssetCount; ++guidIdx) {
            const Entry* e = bundle.Find(guidIdx);
            if (e == nullptr) {
                return false;
            }
            const int fLen = snprintf(pathBuf, sizeof(pathBuf), "%s/versions/%.*s/%016llx.bin", dir,
                                      int(bundle.Tree().Size()), bundle.Tree().Data(),
                                      static_cast<unsigned long long>(guidIdx));
            if (fLen <= 0 || static_cast<size_t>(fLen) >= sizeof(pathBuf)) {
                return false;
            }
            if (!ReadFileBytes(pathBuf, raw[guidIdx - 1])) {
                return false;
            }
            if (!bundle.Verify(guidIdx, raw[guidIdx - 1].AsSpan()).IsOk()) {
                return false;
            }
            if (guidIdx == kGuidArenaScene) {
                if (!WrapWithTag(wrapped[guidIdx - 1], "NSC1", raw[guidIdx - 1].AsSpan())) {
                    return false;
                }
            } else if (guidIdx == kGuidHeroTex || guidIdx == kGuidBadgeTex || guidIdx == kGuidBackgroundTex) {
                // Native NRG1 textures pass directly without wrapper!
            } else {
                if (!WrapWithTag(wrapped[guidIdx - 1], "NBL1", raw[guidIdx - 1].AsSpan())) {
                    return false;
                }
            }
        }
        const uint8_t scriptBody[] = {'N', 'S', 'R', '1', 'D', '0', '1', 1};
        entryScript.Clear();
        if (!entryScript.Reserve(sizeof(scriptBody))) {
            return false;
        }
        for (uint8_t b : scriptBody) {
            if (!entryScript.TryPushBack(b)) {
                return false;
            }
        }
        heroDigest = Fnv1a64(raw[kGuidHeroTex - 1].Data(), raw[kGuidHeroTex - 1].Size());
        badgeDigest = Fnv1a64(raw[kGuidBadgeTex - 1].Data(), raw[kGuidBadgeTex - 1].Size());
        backgroundDigest = Fnv1a64(raw[kGuidBackgroundTex - 1].Data(), raw[kGuidBackgroundTex - 1].Size());
        atlasDigest = Fnv1a64(wrapped[kGuidSpritesAtlas - 1].Data(), wrapped[kGuidSpritesAtlas - 1].Size());
        return true;
    }

    Span<const uint8_t> RuntimePayloadFor(AssetGUID guid) const noexcept {
        if (guid == kGuidEntryScript) {
            return entryScript.AsSpan();
        }
        if (guid < 1 || guid > kCookedAssetCount) {
            return {};
        }
        if (guid == kGuidHeroTex || guid == kGuidBadgeTex || guid == kGuidBackgroundTex) {
            return raw[guid - 1].AsSpan();
        }
        return wrapped[guid - 1].AsSpan();
    }
};

struct DomainRig {
    MemoryAccounting accounting{};
    MemoryDomainId root = kInvalidMemoryDomain;
    MemoryDomainId bundles = kInvalidMemoryDomain;
    MemoryDomainId bundleA = kInvalidMemoryDomain;
    MemoryDomainId bundleB = kInvalidMemoryDomain;
    MemoryDomainId texUpload = kInvalidMemoryDomain;
    MemoryDomainId host = kInvalidMemoryDomain;

    AllocationGate gate;
    FixedDomainView hostAlloc;
    FixedDomainView deviceAlloc;

    DomainRig() noexcept
        : root(accounting.CreateDomain("Root")),
          bundles(accounting.CreateDomain("Bundles", root)),
          bundleA(accounting.CreateDomain("BundleA", bundles)),
          bundleB(accounting.CreateDomain("BundleB", bundles)),
          texUpload(accounting.CreateDomain("TextureUpload", bundles)),
          host(accounting.CreateDomain("Host", root)),
          gate(accounting, bundleA),
          hostAlloc(gate, host),
          deviceAlloc(gate, texUpload) {}

    void VerifyLedgerInvariants() const noexcept {
        const MemoryDomainStats sRoot = accounting.Stats(root);
        const MemoryDomainStats sBundles = accounting.Stats(bundles);
        const MemoryDomainStats sA = accounting.Stats(bundleA);
        const MemoryDomainStats sB = accounting.Stats(bundleB);
        const MemoryDomainStats sTex = accounting.Stats(texUpload);
        const MemoryDomainStats sHost = accounting.Stats(host);
        const MemoryGlobalStats g = accounting.Global();

        D01_CHECK(sBundles.activeBytes == sA.activeBytes + sB.activeBytes + sTex.activeBytes);
        D01_CHECK(sBundles.reservedBytes == sA.reservedBytes + sB.reservedBytes + sTex.reservedBytes);
        D01_CHECK(sRoot.activeBytes == sBundles.activeBytes + sHost.activeBytes);
        D01_CHECK(g.activeBytes == sRoot.activeBytes);
        D01_CHECK(g.reservedBytes == sRoot.reservedBytes);
        D01_CHECK(sA.reservedBytes == sA.activeBytes + sA.pendingFreeBytes);
        D01_CHECK(sB.reservedBytes == sB.activeBytes + sB.pendingFreeBytes);
        D01_CHECK(sTex.reservedBytes == sTex.activeBytes + sTex.pendingFreeBytes);
    }
};

Content MakeContent(AssetVersion version, Span<const uint8_t> bytes) noexcept {
    return Content{version, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

enum class FaultInjection : uint8_t {
    None = 0,
    FeedTruncatedPngToHero = 1,
    FeedTruncatedNrgToHero = 2,
    FeedFlippedBitNrgToHero = 3,
    ArmGateOomBeforeUpload = 4,
    FeedCorruptLastDependency = 5,
};

struct CookedBinderCtx {
    DomainRig* rig = nullptr;
    rhi::NullDevice* device = nullptr;
    const CookedSet* set = nullptr;
    Span<const uint8_t> truncatedPng{};
    FaultInjection fault = FaultInjection::None;
    bool verifyUploadFenceGate = true;
    uint32_t visited = 0;
    bool uploadFenceBlockedEarlyFinish = false;
    bool observedPrefabScore42 = false;
    rhi::TextureHandle boundHeroTexture{};

    template <class T>
    static Result<ReadLease> LoadPublishAcquire(Mount& mount, const BundleEntry& entry,
                                                Span<const uint8_t> bytes) noexcept {
        auto req = mount.Assets().Load<T>(entry.key, MakeContent(1u, bytes));
        if (!req) {
            return req.GetError();
        }
        const LoadTicket ticket = req.Value().subscription.ticket;
        auto completed = mount.Assets().Complete(ticket, bytes);
        if (!completed) {
            return completed.GetError();
        }
        auto published = mount.Assets().Publish(ticket);
        if (!published) {
            return published.GetError();
        }
        return mount.Assets().Acquire(req.Value().handle);
    }

    static Result<ReadLease> Bind(void* rawCtx, Mount& mount, const BundleEntry& entry) noexcept {
        auto& ctx = *static_cast<CookedBinderCtx*>(rawCtx);
        ++ctx.visited;

        for (uint32_t i = 0; i < entry.dependencyCount; ++i) {
            if (mount.Binding(entry.dependencies[i]) == nullptr) {
                return Error{ErrorCode::MissingDependency, "Data01", "dependency not bound"};
            }
        }

        if (entry.key.guid == kGuidHeroTex) {
            auto rebuilt = mount.Visual().Rebuild(*ctx.device);
            if (!rebuilt) {
                return rebuilt.GetError();
            }
            const Span<const uint8_t> validBytes = ctx.set->RuntimePayloadFor(kGuidHeroTex);
            if (ctx.fault == FaultInjection::FeedTruncatedPngToHero) {
                auto pending = mount.Visual().RequestTexture(entry.key, MakeContent(1u, ctx.truncatedPng));
                if (!pending) {
                    return pending.GetError();
                }
                auto comp = mount.Assets().Complete(pending.Value().request.subscription.ticket, ctx.truncatedPng);
                if (comp) {
                    return Error{ErrorCode::InternalError, "Data01", "truncated png unexpectedly accepted"};
                }
                return comp.GetError();
            }
            if (ctx.fault == FaultInjection::FeedTruncatedNrgToHero) {
                const Span<const uint8_t> shortNrg{validBytes.Data(), validBytes.Size() - 16u};
                auto pending = mount.Visual().RequestTexture(entry.key, MakeContent(1u, shortNrg));
                if (!pending) {
                    return pending.GetError();
                }
                auto comp = mount.Assets().Complete(pending.Value().request.subscription.ticket, shortNrg);
                if (comp) {
                    return Error{ErrorCode::InternalError, "Data01", "truncated nrg1 unexpectedly accepted"};
                }
                return comp.GetError();
            }
            if (ctx.fault == FaultInjection::FeedFlippedBitNrgToHero) {
                auto pending = mount.Visual().RequestTexture(entry.key, MakeContent(1u, validBytes));
                if (!pending) {
                    return pending.GetError();
                }
                Array<uint8_t> mutated(ctx.rig->hostAlloc.Context());
                if (!mutated.Reserve(validBytes.Size())) {
                    return Error{ErrorCode::OutOfMemory, "Data01", "mutated buffer"};
                }
                for (size_t i = 0; i < validBytes.Size(); ++i) {
                    (void)mutated.TryPushBack(validBytes[i]);
                }
                mutated.Data()[mutated.Size() - 1u] ^= 0x01u;
                auto comp = mount.Assets().Complete(pending.Value().request.subscription.ticket, mutated.AsSpan());
                if (comp) {
                    return Error{ErrorCode::InternalError, "Data01", "flipped nrg1 unexpectedly accepted"};
                }
                return comp.GetError();
            }
            auto pending = mount.Visual().RequestTexture(entry.key, MakeContent(1u, validBytes));
            if (!pending) {
                return pending.GetError();
            }
            const LoadTicket ticket = pending.Value().request.subscription.ticket;
            auto completed = mount.Assets().Complete(ticket, validBytes);
            if (!completed) {
                return completed.GetError();
            }
            auto published = mount.Assets().Publish(ticket);
            if (!published) {
                return published.GetError();
            }
            return mount.Assets().Acquire(pending.Value().request.handle);
        }

        const Span<const uint8_t> payload = ctx.set->RuntimePayloadFor(entry.key.guid);
        if (entry.key.type == AssetType::Texture) {
            return LoadPublishAcquire<Texture>(mount, entry, payload);
        }
        if (entry.key.type == AssetType::Script) {
            if (ctx.fault == FaultInjection::FeedCorruptLastDependency) {
                // Corrupt the final entry in the closure after all 9 prior entries bound cleanly.
                auto req = mount.Assets().Load<Script>(entry.key, MakeContent(1u, payload));
                if (!req) {
                    return req.GetError();
                }
                Array<uint8_t> badScript(ctx.rig->hostAlloc.Context());
                if (!badScript.Reserve(payload.Size())) {
                    return Error{ErrorCode::OutOfMemory, "Data01", "mutated script"};
                }
                for (size_t i = 0; i < payload.Size(); ++i) {
                    (void)badScript.TryPushBack(payload[i]);
                }
                badScript.Data()[badScript.Size() - 1u] ^= 0xFFu;
                auto comp = mount.Assets().Complete(req.Value().subscription.ticket, badScript.AsSpan());
                if (comp) {
                    return Error{ErrorCode::InternalError, "Data01", "corrupt last dependency accepted"};
                }
                return comp.GetError();
            }
            return LoadPublishAcquire<Script>(mount, entry, payload);
        }
        if (entry.key.type == AssetType::Scene) {
            // Decode real cooked PrefabView from bound GUID 6 lease to drive SceneWorld attributes!
            const ReadLease* prefabLease = mount.Binding(kGuidHeroVarPrefab);
            if (prefabLease == nullptr || prefabLease->Bytes().Size() <= 4u) {
                return Error{ErrorCode::MissingDependency, "Data01", "missing prefab lease"};
            }
            const Span<const uint8_t> rawPrefab{prefabLease->Bytes().Data() + 4u, prefabLease->Bytes().Size() - 4u};
            auto pview = PrefabView::Parse(rawPrefab);
            if (!pview) {
                return pview.GetError();
            }
            auto f101 = pview.Value().Find(101u);
            if (!f101) {
                return f101.GetError();
            }
            auto scoreRes = f101.Value().Integer();
            if (!scoreRes) {
                return scoreRes.GetError();
            }
            const int32_t prefabScore = static_cast<int32_t>(scoreRes.Value());
            ctx.observedPrefabScore42 = (prefabScore == 42);
            const bool isBundleA = (mount.Registry().GameId() == StringView("data01.bundle.a"));
            const int32_t entityScore = isBundleA ? prefabScore : (prefabScore + 100);

            auto player = mount.World().Spawn(kPlayerUuid, Attributes{entityScore, {}},
                                              Transform2D::Translation(isBundleA ? Vec2{12.0f, 24.0f}
                                                                                 : Vec2{48.0f, 96.0f}));
            if (!player) {
                return player.GetError();
            }
            auto comp = mount.World().Spawn(kCompanionUuid, Attributes{isBundleA ? 7 : 19, kPlayerUuid},
                                            Transform2D::Translation({3.0f, 5.0f}));
            if (!comp) {
                return comp.GetError();
            }
            auto parented = mount.World().SetParent(comp.Value(), player.Value());
            if (!parented) {
                return parented.GetError();
            }
            auto refreshed = mount.World().Refresh();
            if (!refreshed) {
                return refreshed.GetError();
            }
            return LoadPublishAcquire<Scene>(mount, entry, payload);
        }
        return LoadPublishAcquire<Blob>(mount, entry, payload);
    }

    static Result<void> Finalize(void* rawCtx, Mount& mount) noexcept {
        auto& ctx = *static_cast<CookedBinderCtx*>(rawCtx);
        if (ctx.fault == FaultInjection::ArmGateOomBeforeUpload && ctx.rig != nullptr) {
            ctx.rig->gate.ArmFailOnNth(1u, ctx.rig->bundleB);
        }
        auto ticket = mount.Visual().Upload();
        if (!ticket) {
            return ticket.GetError();
        }
        if (ctx.verifyUploadFenceGate) {
            // Before GPU fence completes, Hydration::Finish MUST reject early swap!
            auto early = mount.Visual().Finish(ticket.Value());
            if (early.IsOk() || early.Code() != ErrorCode::InvalidState) {
                return Error{ErrorCode::InternalError, "Data01", "hydration finish succeeded before gpu fence"};
            }
            ctx.uploadFenceBlockedEarlyFinish = true;
        }
        ctx.device->CompleteSubmissionsUpTo(ticket.Value().gpu.value);
        auto finished = mount.Visual().Finish(ticket.Value());
        if (!finished) {
            return finished.GetError();
        }
        ctx.boundHeroTexture = mount.Visual().Visual();
        return {};
    }

    Binder Hooks() noexcept { return Binder{this, &Bind, &Finalize}; }
};

uint32_t CountDifferentRgbaPixels(Span<const uint8_t> nrgA, Span<const uint8_t> nrgB) noexcept {
    if (nrgA.Size() != nrgB.Size() || nrgA.Size() < 8u) {
        return UINT32_MAX;
    }
    const size_t pixelCount = (nrgA.Size() - 8u) / 4u;
    uint32_t diff = 0;
    for (size_t i = 0; i < pixelCount; ++i) {
        const size_t off = 8u + i * 4u;
        if (nrgA[off] != nrgB[off] || nrgA[off + 1] != nrgB[off + 1] || nrgA[off + 2] != nrgB[off + 2] ||
            nrgA[off + 3] != nrgB[off + 3]) {
            ++diff;
        }
    }
    return diff;
}

bool VerifyLeaseDigest(const ReadLease& lease, size_t expectedSize, uint64_t expectedDigest) noexcept {
    if (!lease) {
        return false;
    }
    const Span<const uint8_t> b = lease.Bytes();
    return b.Size() == expectedSize && Fnv1a64(b.Data(), b.Size()) == expectedDigest;
}

bool StepAndVerifyActiveBundleA(Mount& mountA, const CookedSet& setA, rhi::NullDevice& device,
                                rhi::TextureHandle expectedTexA, uint32_t stepIdx) noexcept {
    if (mountA.Registry().GameId() != StringView("data01.bundle.a")) {
        return false;
    }
    if (mountA.Visual().Visual() != expectedTexA) {
        return false;
    }
    auto descRes = device.GetTextureDesc(expectedTexA);
    if (!descRes || descRes.Value().extent.width != kHeroWidth || descRes.Value().extent.height != kHeroHeight) {
        return false;
    }
    const ReadLease* heroLease = mountA.Binding(kGuidHeroTex);
    const ReadLease* backgroundLease = mountA.Binding(kGuidBackgroundTex);
    if (heroLease == nullptr || backgroundLease == nullptr) {
        return false;
    }
    if (!VerifyLeaseDigest(*heroLease, kHeroNrgBytes, setA.heroDigest) ||
        !VerifyLeaseDigest(*backgroundLease, kBackgroundNrgBytes, setA.backgroundDigest)) {
        return false;
    }
    const EntityHandle player = mountA.World().Resolve(kPlayerUuid);
    const EntityHandle companion = mountA.World().Resolve(kCompanionUuid);
    if (!player.IsValid() || !companion.IsValid()) {
        return false;
    }
    if (mountA.World().Data(player)->score != 42) {
        return false;
    }
    const float nx = 12.0f + static_cast<float>(stepIdx) * 4.0f;
    const float ny = 24.0f + static_cast<float>(stepIdx) * 2.0f;
    if (!mountA.World().SetLocal(player, Transform2D::Translation({nx, ny})).IsOk()) {
        return false;
    }
    if (!mountA.World().Refresh().IsOk()) {
        return false;
    }
    const Vec2 compWorld = mountA.World().Tree().Get(companion)->worldMatrix.Apply({0.0f, 0.0f});
    return compWorld.x == nx + 3.0f && compWorld.y == ny + 5.0f;
}

bool HasAuditDestroyForHandle(const rhi::NullDevice& device, uint64_t handleRaw) noexcept {
    const Span<const rhi::NullAuditEvent> log = device.AuditLog();
    for (size_t i = 0; i < log.Size(); ++i) {
        if (log[i].op == rhi::NullAuditOp::ResourceDestroyed && log[i].kind == rhi::ResourceKind::Texture &&
            log[i].handle == handleRaw) {
            return true;
        }
    }
    return false;
}

// ============================================================================
// Stage R1: Real Cooked Artifact Verification (CookedBundle + AtlasView +
// PrefabView), Incremental Dependency Closure Diff, & Bundle A Mount
// ============================================================================
void RunStage1CookedParityAndMountA(const CookedSet& setA, const CookedSet& setB) noexcept {
    // 1. Verify exact incremental closure diff between Bundle A and Bundle B
    D01_CHECK(setA.bundle.Tree() != setB.bundle.Tree());
    const AssetGUID rebuiltClosure[] = {kGuidHeroTex,       kGuidSpritesAtlas,  kGuidHeroMaterial,
                                        kGuidHeroBasePrefab, kGuidHeroVarPrefab, kGuidArenaScene};
    const AssetGUID unaffectedHits[] = {kGuidBadgeTex, kGuidBackgroundTex, kGuidBgMaterial};
    uint32_t closureKeysChanged = 0;
    uint32_t hitKeysIdentical = 0;
    uint32_t hitBytesIdentical = 0;

    for (AssetGUID id : rebuiltClosure) {
        const Entry* a = setA.bundle.Find(id);
        const Entry* b = setB.bundle.Find(id);
        D01_CHECK(a != nullptr && b != nullptr);
        if (a && b && a->key != b->key) {
            ++closureKeysChanged;
        }
    }
    for (AssetGUID id : unaffectedHits) {
        const Entry* a = setA.bundle.Find(id);
        const Entry* b = setB.bundle.Find(id);
        D01_CHECK(a != nullptr && b != nullptr);
        if (a && b && a->key == b->key && a->sha256 == b->sha256 && a->size == b->size) {
            ++hitKeysIdentical;
        }
        const Span<const uint8_t> ba = setA.raw[id - 1].AsSpan();
        const Span<const uint8_t> bb = setB.raw[id - 1].AsSpan();
        if (ba.Size() == bb.Size() && memcmp(ba.Data(), bb.Data(), ba.Size()) == 0) {
            ++hitBytesIdentical;
        }
    }
    D01_CHECK(closureKeysChanged == 6u);
    D01_CHECK(hitKeysIdentical == 3u);
    D01_CHECK(hitBytesIdentical == 3u);

    // 2. Verify MIT and generated texture dimensions & pixel diff (bunny vs bunny_saturated = 748 px)
    D01_CHECK(setA.raw[kGuidHeroTex - 1].Size() == kHeroNrgBytes);
    D01_CHECK(setB.raw[kGuidHeroTex - 1].Size() == kHeroNrgBytes);
    D01_CHECK(setA.raw[kGuidBadgeTex - 1].Size() == kBadgeNrgBytes);
    const auto& background = setA.raw[kGuidBackgroundTex - 1];
    constexpr uint8_t kStraightRgba[] = {90u, 60u, 30u, 128u};
    D01_CHECK(background.Size() == kBackgroundNrgBytes &&
              memcmp(background.Data() + 8, kStraightRgba, sizeof(kStraightRgba)) == 0 &&
              memcmp(background.Data() + kBackgroundNrgBytes - 4, kStraightRgba, sizeof(kStraightRgba)) == 0);
    const uint32_t diffPixels = CountDifferentRgbaPixels(setA.raw[kGuidHeroTex - 1].AsSpan(),
                                                         setB.raw[kGuidHeroTex - 1].AsSpan());
    D01_CHECK(diffPixels == kExpectedHeroDiffPixels);

    // 3. Verify AtlasView & PrefabView on both Bundle A and Bundle B
    auto atlasA = AtlasView::Parse(setA.raw[kGuidSpritesAtlas - 1].AsSpan());
    auto atlasB = AtlasView::Parse(setB.raw[kGuidSpritesAtlas - 1].AsSpan());
    D01_CHECK(atlasA.IsOk() && atlasB.IsOk());
    if (atlasA && atlasB) {
        D01_CHECK(atlasA.Value().Count() == 2u && atlasA.Value().Premultiplied());
        D01_CHECK(atlasB.Value().Count() == 2u && atlasB.Value().Premultiplied());
        auto tileHeroA = atlasA.Value().Find(kGuidHeroTex);
        auto tileBadgeA = atlasA.Value().Find(kGuidBadgeTex);
        D01_CHECK(tileHeroA.IsOk() && tileHeroA.Value().width == kHeroWidth && tileHeroA.Value().height == kHeroHeight);
        D01_CHECK(tileBadgeA.IsOk() && tileBadgeA.Value().width == kBadgeWidth &&
                  tileBadgeA.Value().height == kBadgeHeight);
        // Atlas pixel payload changed when hero.png changed
        D01_CHECK(atlasA.Value().Pixels().Size() == atlasB.Value().Pixels().Size());
        D01_CHECK(memcmp(atlasA.Value().Pixels().Data(), atlasB.Value().Pixels().Data(),
                         atlasA.Value().Pixels().Size()) != 0);
    }

    auto prefabA = PrefabView::Parse(setA.raw[kGuidHeroVarPrefab - 1].AsSpan());
    D01_CHECK(prefabA.IsOk());
    if (prefabA) {
        D01_CHECK(prefabA.Value().Base() == kGuidHeroBasePrefab && prefabA.Value().Version() == 1u &&
                  prefabA.Value().Count() == 4u);
        auto f101 = prefabA.Value().Find(101u);
        auto f102 = prefabA.Value().Find(102u);
        auto f103 = prefabA.Value().Find(103u);
        auto f104 = prefabA.Value().Find(104u);
        D01_CHECK(f101.IsOk() && f101.Value().overridden && f101.Value().Integer().Value() == 42);
        D01_CHECK(f102.IsOk() && !f102.Value().overridden && f102.Value().Text().Value() == "bunny_v1");
        D01_CHECK(f103.IsOk() && f103.Value().Number().Value() == 1.5);
        D01_CHECK(f104.IsOk() && f104.Value().Boolean().Value());
    }

    // 4. Mount Bundle A into real BundleRuntime + AssetManager + Hydration + NullDevice
    DomainRig rig;
    {
        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.deviceAlloc.Context(), devDesc);
        D01_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.gate.Context(), 0xD0100001ull);
            DomainScope scopeA(rig.gate, rig.bundleA);
            CookedBinderCtx ctxA{};
            ctxA.rig = &rig;
            ctxA.device = &device;
            ctxA.set = &setA;

            D01_CHECK(runtime.Prepare(kRuntimeManifestA).IsOk());
            D01_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
            D01_CHECK(ctxA.visited == 10u);
            D01_CHECK(ctxA.uploadFenceBlockedEarlyFinish);
            D01_CHECK(ctxA.observedPrefabScore42);
            D01_CHECK(runtime.AtomicCommit().IsOk());

            Mount* mountA = runtime.Active();
            D01_CHECK(mountA != nullptr);
            D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, ctxA.boundHeroTexture, 1u));
            rig.VerifyLedgerInvariants();
        }
        device.CompleteAllSubmissions();
        D01_CHECK(device.LiveTextureCount() == 0u && device.LiveBufferCount() == 0u &&
                  device.PendingDeferredCount() == 0u);
    }
    D01_CHECK(rig.gate.IsZeroLeakClean());

    g_state.Fold(closureKeysChanged);
    g_state.Fold(hitKeysIdentical);
    g_state.Fold(diffPixels);
    g_state.Fold(setA.heroDigest ^ setB.heroDigest);

    printf("DATA01-R1 PASS cooked_assets=%u closure_rebuilt=%u unaffected_hits=%u hero_diff_px=%u "
           "atlas_ok=1 prefab_ok=1 gpu_fence_gate_ok=1 leaks=0\n",
           kCookedAssetCount, closureKeysChanged, hitKeysIdentical, diffPixels);
}

// ============================================================================
// Stage R2: Dual-Bundle A -> B Switch, Cross-Commit ReadLeases + SnapshotReader,
// and GPU Fence-Gated Deferred Deletion (no premature reclaim, exact 0-leak)
// ============================================================================
void RunStage2DualBundleLeaseAndFenceReclaim(const CookedSet& setA, const CookedSet& setB) noexcept {
    DomainRig rig;
    uint64_t steadyABytes = 0;
    uint64_t retainedAfterCommit = 0;
    uint64_t afterDupDrop = 0;
    uint64_t afterHeroDrop = 0;
    uint64_t afterBackgroundDrop = 0;
    uint64_t afterAtlasDrop = 0;
    uint64_t afterSnapDrop = 0;
    uint64_t steadyBBytes = 0;
    uint64_t peakSwitchBundles = 0;
    size_t deferredWhileFencePending = 0;
    bool fenceBlockedPoll = false;
    bool fenceBlockedPriorValue = false;
    bool fenceReclaimedExact = false;

    {
        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.deviceAlloc.Context(), devDesc);
        D01_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.gate.Context(), 0xD0100002ull);
            rhi::TextureHandle texA{};
            rhi::TextureHandle texB{};

            // 1. Mount Bundle A
            {
                DomainScope scopeA(rig.gate, rig.bundleA);
                CookedBinderCtx ctxA{};
                ctxA.rig = &rig;
                ctxA.device = &device;
                ctxA.set = &setA;
                D01_CHECK(runtime.Prepare(kRuntimeManifestA).IsOk());
                D01_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                D01_CHECK(runtime.AtomicCommit().IsOk());
                texA = ctxA.boundHeroTexture;
            }
            Mount* mountA = runtime.Active();
            D01_CHECK(mountA != nullptr && texA.IsValid());
            D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 1u));
            steadyABytes = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(steadyABytes >= kHeroNrgBytes + kBadgeNrgBytes + kBackgroundNrgBytes);

            // 2. Acquire cross-commit CPU ReadLeases + SceneWorld SnapshotReader on Bundle A
            ReadLease leaseAHero = *mountA->Binding(kGuidHeroTex);
            ReadLease leaseAHeroDup = leaseAHero;
            ReadLease leaseABackground = *mountA->Binding(kGuidBackgroundTex);
            ReadLease leaseAAtlas = *mountA->Binding(kGuidSpritesAtlas);
            SnapshotReader snapA;
            {
                DomainScope scopeA(rig.gate, rig.bundleA);
                auto snapRes = mountA->World().ReadSnapshot();
                D01_CHECK(snapRes.IsOk());
                snapA = std::move(snapRes.Value());
            }
            D01_CHECK(snapA.Rows().Size() == 2u);

            // 3. Prepare & Bind Bundle B while Bundle A is STILL active (dual-bundle residency!)
            {
                DomainScope scopeB(rig.gate, rig.bundleB);
                CookedBinderCtx ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.set = &setB;
                D01_CHECK(runtime.Prepare(kRuntimeManifestB).IsOk());
                D01_CHECK(runtime.Bind(ctxB.Hooks()).IsOk());
                texB = ctxB.boundHeroTexture;
                D01_CHECK(texB.IsValid() && texB != texA);
                D01_CHECK(runtime.Active() == mountA);
                D01_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes > 0u);
                D01_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes > 0u);
                peakSwitchBundles = rig.accounting.Stats(rig.bundles).peakActiveBytes;
                D01_CHECK(peakSwitchBundles >=
                          rig.accounting.Stats(rig.bundleA).activeBytes + rig.accounting.Stats(rig.bundleB).activeBytes);
                rig.VerifyLedgerInvariants();
            }

            // 4. Submit an in-flight GPU frame command buffer BEFORE AtomicCommit so
            //    texA's destruction upon retiring Mount A MUST wait for frameFenceA!
            rhi::SubmissionToken frameFenceA{};
            {
                rhi::CommandEncoder enc;
                D01_CHECK(enc.Initialize(device, rig.hostAlloc.Context()).IsOk());
                auto cmdRes = enc.Finish();
                D01_CHECK(cmdRes.IsOk());
                auto subRes = device.Submit(cmdRes.Value());
                D01_CHECK(subRes.IsOk());
                frameFenceA = subRes.Value();
            }
            D01_CHECK(frameFenceA.IsValid() && !device.IsComplete(frameFenceA));
            D01_CHECK(!HasAuditDestroyForHandle(device, texA.value));

            // 5. AtomicCommit switches active bundle from A to B while frameFenceA is IN FLIGHT!
            D01_CHECK(runtime.AtomicCommit().IsOk());
            Mount* mountB = runtime.Active();
            D01_CHECK(mountB != nullptr && mountB != mountA &&
                      mountB->Registry().GameId() == StringView("data01.bundle.b"));

            // 6. GPU Fence Gate Verification: texA MUST remain pending in DeferredDeletionQueue
            //    until frameFenceA completes — NEVER prematurely destroyed!
            deferredWhileFencePending = device.PendingDeferredCount();
            D01_CHECK(deferredWhileFencePending >= 2u); // texA + placeholderA
            D01_CHECK(device.GetDeferredDeletionQueue().IsPending(texA.value));
            D01_CHECK(!HasAuditDestroyForHandle(device, texA.value));

            const uint64_t destroyedBeforePoll = device.Stats().resourcesDestroyed;
            device.Poll();
            device.CollectGarbage();
            fenceBlockedPoll = device.GetDeferredDeletionQueue().IsPending(texA.value) &&
                               (device.Stats().resourcesDestroyed == destroyedBeforePoll) &&
                               !HasAuditDestroyForHandle(device, texA.value);
            D01_CHECK(fenceBlockedPoll);

            // Completing an earlier submission value (frameFenceA.value - 1) MUST still hold texA!
            D01_CHECK(frameFenceA.value > 1u);
            device.CompleteSubmissionsUpTo(frameFenceA.value - 1u);
            fenceBlockedPriorValue = device.GetDeferredDeletionQueue().IsPending(texA.value) &&
                                     !HasAuditDestroyForHandle(device, texA.value);
            D01_CHECK(fenceBlockedPriorValue);

            // Now complete frameFenceA -> texA & placeholderA MUST be reclaimed immediately!
            device.CompleteSubmissionsUpTo(frameFenceA.value);
            fenceReclaimedExact = !device.GetDeferredDeletionQueue().IsPending(texA.value) &&
                                  (device.PendingDeferredCount() == 0u) &&
                                  HasAuditDestroyForHandle(device, texA.value);
            D01_CHECK(fenceReclaimedExact);

            // 7. CPU ReadLease & SnapshotReader staged reclamation verification
            steadyBBytes = rig.accounting.Stats(rig.bundleB).activeBytes;
            retainedAfterCommit = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(retainedAfterCommit > 0u && retainedAfterCommit < steadyABytes);
            D01_CHECK(retainedAfterCommit >= kHeroNrgBytes + kBackgroundNrgBytes);

            // Surviving leases remain 100% readable & bit-exact!
            D01_CHECK(VerifyLeaseDigest(leaseAHero, kHeroNrgBytes, setA.heroDigest));
            D01_CHECK(VerifyLeaseDigest(leaseAHeroDup, kHeroNrgBytes, setA.heroDigest));
            D01_CHECK(VerifyLeaseDigest(leaseABackground, kBackgroundNrgBytes, setA.backgroundDigest));
            D01_CHECK(VerifyLeaseDigest(leaseAAtlas, setA.wrapped[kGuidSpritesAtlas - 1].Size(), setA.atlasDigest));
            D01_CHECK(snapA.Rows().Size() == 2u);

            // 7a) Drop duplicate lease copy: active bytes MUST NOT change!
            leaseAHeroDup = {};
            afterDupDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(afterDupDrop == retainedAfterCommit);
            D01_CHECK(VerifyLeaseDigest(leaseAHero, kHeroNrgBytes, setA.heroDigest));

            // 7b) Drop last lease on hero.png (bunny.png): exact drop >= 3856 B
            leaseAHero = {};
            afterHeroDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(afterHeroDrop < retainedAfterCommit);
            D01_CHECK(retainedAfterCommit - afterHeroDrop >= kHeroNrgBytes);

            // 7c) Drop lease on background.png: exact drop >= 58328 B
            leaseABackground = {};
            afterBackgroundDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(afterBackgroundDrop < afterHeroDrop);
            D01_CHECK(afterHeroDrop - afterBackgroundDrop >= kBackgroundNrgBytes);

            // 7d) Drop lease on sprites.atlas
            leaseAAtlas = {};
            afterAtlasDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(afterAtlasDrop > 0u && afterAtlasDrop < afterBackgroundDrop);

            // 7e) Drop SnapshotReader: BundleA MUST hit EXACT ZERO!
            snapA = {};
            afterSnapDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(afterSnapDrop == 0u);
            D01_CHECK(rig.accounting.Stats(rig.bundleA).reservedBytes == 0u);
            D01_CHECK(rig.gate.ActiveBlocksForDomain(rig.bundleA) == 0u);
            D01_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == steadyBBytes);
            rig.VerifyLedgerInvariants();

            // 8. Verify Bundle B active content (bunny_saturated.png, 748 different RGBA pixels from A)
            const ReadLease* bHero = mountB->Binding(kGuidHeroTex);
            const ReadLease* bBackground = mountB->Binding(kGuidBackgroundTex);
            D01_CHECK(bHero != nullptr && VerifyLeaseDigest(*bHero, kHeroNrgBytes, setB.heroDigest));
            D01_CHECK(bBackground != nullptr && VerifyLeaseDigest(*bBackground, kBackgroundNrgBytes, setB.backgroundDigest));
            D01_CHECK(CountDifferentRgbaPixels(setA.raw[kGuidHeroTex - 1].AsSpan(), bHero->Bytes()) ==
                      kExpectedHeroDiffPixels);
            D01_CHECK(mountB->Visual().Visual() == texB);
            const EntityHandle playerB = mountB->World().Resolve(kPlayerUuid);
            D01_CHECK(playerB.IsValid() && mountB->World().Data(playerB)->score == 142);
        }

        device.CompleteAllSubmissions();
        D01_CHECK(device.LiveTextureCount() == 0u && device.LiveBufferCount() == 0u &&
                  device.PendingDeferredCount() == 0u);
    }

    D01_CHECK(rig.gate.IsZeroLeakClean());

    g_state.Fold(fenceBlockedPoll ? 1u : 0u);
    g_state.Fold(fenceBlockedPriorValue ? 1u : 0u);
    g_state.Fold(fenceReclaimedExact ? 1u : 0u);
    g_state.Fold(afterSnapDrop == 0u ? 1u : 0u);

    if (g_state.dumpArchMetrics) {
        printf("ARCH_R2 steady_a=%" PRIu64 " retained=%" PRIu64 " after_dup=%" PRIu64 " after_hero=%" PRIu64
               " after_background=%" PRIu64 " after_atlas=%" PRIu64 " after_snap=%" PRIu64 " steady_b=%" PRIu64
               " peak_switch=%" PRIu64 "\n",
               steadyABytes, retainedAfterCommit, afterDupDrop, afterHeroDrop, afterBackgroundDrop, afterAtlasDrop,
               afterSnapDrop, steadyBBytes, peakSwitchBundles);
    }
    printf("DATA01-R2 PASS dual_switch_ok=1 fence_held_poll=%u fence_held_prior=%u fence_reclaimed=%u "
           "lease_dup_unchanged=1 lease_reclaim_zero=1 leaks=0\n",
           fenceBlockedPoll ? 1u : 0u, fenceBlockedPriorValue ? 1u : 0u, fenceReclaimedExact ? 1u : 0u);
}

// ============================================================================
// Stage R3: REC-07 Runtime Rejection of Missing-IEND PNG, Truncated/Bit-Flipped
// NRG1, and Truncated Cooked Manifest — Bundle A Preserved, Retry B Succeeds
// ============================================================================
void RunStage3Rec07CorruptAndTruncatedRecovery(const CookedSet& setA, const CookedSet& setB,
                                              Span<const uint8_t> truncatedPng) noexcept {
    // Verify truncatedPng really is a PNG header with missing IEND chunk
    D01_CHECK(truncatedPng.Size() > 32u);
    const uint8_t pngSig[8] = {0x89u, 'P', 'N', 'G', 0x0du, 0x0au, 0x1au, 0x0au};
    D01_CHECK(memcmp(truncatedPng.Data(), pngSig, 8u) == 0);
    bool hasIend = false;
    for (size_t i = 0; i + 4u <= truncatedPng.Size(); ++i) {
        if (truncatedPng[i] == 'I' && truncatedPng[i + 1] == 'E' && truncatedPng[i + 2] == 'N' &&
            truncatedPng[i + 3] == 'D') {
            hasIend = true;
            break;
        }
    }
    D01_CHECK(!hasIend);

    // 1. CookedBundle::Verify & CookedBundle::Parse negative checks
    D01_CHECK(!setB.bundle.Verify(kGuidHeroTex, truncatedPng).IsOk());
    const Span<const uint8_t> shortNrg{setB.raw[kGuidHeroTex - 1].Data(), setB.raw[kGuidHeroTex - 1].Size() - 16u};
    D01_CHECK(!setB.bundle.Verify(kGuidHeroTex, shortNrg).IsOk());
    {
        DomainRig parseRig;
        const StringView truncManifest{reinterpret_cast<const char*>(setB.manifestBytes.Data()),
                                       setB.manifestBytes.Size() - 12u};
        D01_CHECK(!CookedBundle::Parse(parseRig.hostAlloc.Context(), truncManifest).IsOk());

        const AllocatorContext alloc = parseRig.hostAlloc.Context();

        // 1a. Corrupt NRG1 rejection (both cook::Nrg1View and asset::Nrg1TextureView)
        {
            Array<uint8_t> nrg(alloc);
            D01_CHECK(BuildValidNrg1(nrg, 4u, 4u, 0x10u));
            D01_CHECK(cook::Nrg1View::Parse(nrg.AsSpan()).IsOk());
            D01_CHECK(Nrg1TextureView::Parse(nrg.AsSpan()).IsOk());

            auto checkBadNrg = [&](Span<const uint8_t> bad, uint32_t maxDim = 4096u) noexcept {
                D01_CHECK(cook::Nrg1View::Parse(bad, maxDim).Code() == ErrorCode::IncompatibleContent);
                D01_CHECK(Nrg1TextureView::Parse(bad, maxDim).Code() == ErrorCode::IncompatibleContent);
            };
            checkBadNrg(Span<const uint8_t>(nrg.Data(), 7u));                // truncated header
            checkBadNrg(Span<const uint8_t>(nrg.Data(), nrg.Size() - 1u));   // truncated pixels
            checkBadNrg(nrg.AsSpan(), 0u);                                   // invalid maxDimension=0
            checkBadNrg(nrg.AsSpan(), 2u);                                   // width/height > maxDimension

            Array<uint8_t> mut(alloc);
            D01_CHECK(CopyBytesTo(mut, nrg.AsSpan()));
            mut.Data()[3] = '2';                                             // bad magic "NRG2"
            checkBadNrg(mut.AsSpan());

            D01_CHECK(CopyBytesTo(mut, nrg.AsSpan()));
            PatchLe16(mut.Data() + 4u, 0u);                                  // zero width
            checkBadNrg(mut.AsSpan());

            D01_CHECK(CopyBytesTo(mut, nrg.AsSpan()));
            PatchLe16(mut.Data() + 6u, 0u);                                  // zero height
            checkBadNrg(mut.AsSpan());

            D01_CHECK(CopyBytesTo(mut, nrg.AsSpan()));
            PatchLe16(mut.Data() + 4u, 4097u);                               // width > 4096
            checkBadNrg(mut.AsSpan());

            D01_CHECK(CopyBytesTo(mut, nrg.AsSpan()));
            D01_CHECK(mut.Reserve(mut.Size() + 1u) && mut.TryPushBack(0u));  // trailing extra byte
            checkBadNrg(mut.AsSpan());
        }

        // 1b. Corrupt NBL1 envelope rejection (both cook::UnwrapNbl1 and asset::UnwrapNbl1Envelope)
        {
            const uint8_t goodNbl[] = {'N', 'B', 'L', '1', 0x5Au};
            auto uw1 = UnwrapNbl1({goodNbl, sizeof(goodNbl)});
            auto uw2 = UnwrapNbl1Envelope({goodNbl, sizeof(goodNbl)});
            D01_CHECK(uw1.IsOk() && uw1.Value().Size() == 1u && uw1.Value()[0] == 0x5Au);
            D01_CHECK(uw2.IsOk() && uw2.Value().Size() == 1u && uw2.Value()[0] == 0x5Au);

            const uint8_t emptyBody[] = {'N', 'B', 'L', '1'};
            const uint8_t badMagic[] = {'N', 'B', 'L', '2', 0x5Au};
            const uint8_t shortMagic[] = {'N', 'B', 'L'};
            auto checkBadNbl = [&](Span<const uint8_t> bad) noexcept {
                D01_CHECK(UnwrapNbl1(bad).Code() == ErrorCode::IncompatibleContent);
                D01_CHECK(UnwrapNbl1Envelope(bad).Code() == ErrorCode::IncompatibleContent);
            };
            checkBadNbl({});
            checkBadNbl({shortMagic, sizeof(shortMagic)});
            checkBadNbl({emptyBody, sizeof(emptyBody)});
            checkBadNbl({badMagic, sizeof(badMagic)});
        }

        // 1c. Corrupt NAT2 multi-page atlas rejection (both cook::AtlasView and asset::Nat2AtlasView)
        {
            Array<uint8_t> nat2(alloc);
            D01_CHECK(BuildValidNat2TwoPage(nat2, 0x5000ULL, 0x33u));
            auto av = AtlasView::Parse(nat2.AsSpan());
            auto nv = Nat2AtlasView::Parse(nat2.AsSpan());
            D01_CHECK(av.IsOk() && av.Value().PageCount() == 2u && av.Value().Count() == 3u &&
                      av.Value().Premultiplied() && av.Value().Extruded() && av.Value().Find(0x5003ULL).IsOk());
            D01_CHECK(nv.IsOk() && nv.Value().PageCount() == 2u && nv.Value().TileCount() == 3u &&
                      nv.Value().FindTile(0x5003ULL).IsOk());

            auto checkBadNat2 = [&](Span<const uint8_t> bad) noexcept {
                D01_CHECK(AtlasView::Parse(bad).Code() == ErrorCode::IncompatibleContent);
                D01_CHECK(Nat2AtlasView::Parse(bad).Code() == ErrorCode::IncompatibleContent);
            };
            checkBadNat2(Span<const uint8_t>(nat2.Data(), 19u));                 // truncated header
            checkBadNat2(Span<const uint8_t>(nat2.Data(), nat2.Size() - 1u));    // truncated pixels

            Array<uint8_t> mut(alloc);
            // Trailing extra byte
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()) && mut.Reserve(mut.Size() + 1u) && mut.TryPushBack(0u));
            checkBadNat2(mut.AsSpan());
            // Bad magic "NAT3"
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            mut.Data()[3] = '3';
            checkBadNat2(mut.AsSpan());
            // Unknown flags bit
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 4u, 4u);
            checkBadNat2(mut.AsSpan());
            // Nonzero header reserved
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 16u, 1u);
            checkBadNat2(mut.AsSpan());
            // Zero pages / >64 pages / zero tiles
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 8u, 0u);
            checkBadNat2(mut.AsSpan());
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 8u, 65u);
            checkBadNat2(mut.AsSpan());
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 12u, 0u);
            checkBadNat2(mut.AsSpan());
            // Page 0 width < 3 & page 0 reserved nonzero & page 0 pixel offset mismatch
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe16(mut.Data() + 20u, 2u);
            checkBadNat2(mut.AsSpan());
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 32u, 1u);
            checkBadNat2(mut.AsSpan());
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe32(mut.Data() + 24u, 20u + 32u + 60u + 4u);
            checkBadNat2(mut.AsSpan());
            // Tile table starts at offset 20 + 2*16 = 52; tile 1 is at 52 + 20 = 72
            // Tile page index out of range (>= 2)
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe16(mut.Data() + 52u + 16u, 2u);
            checkBadNat2(mut.AsSpan());
            // Tile reserved nonzero
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe16(mut.Data() + 52u + 18u, 1u);
            checkBadNat2(mut.AsSpan());
            // Duplicate/unsorted tile GUID
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe64(mut.Data() + 72u, 0x5001ULL);
            checkBadNat2(mut.AsSpan());
            // Tile x == 0 (missing 1px border) & tile overlapping (<2px gutter)
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe16(mut.Data() + 52u + 8u, 0u);
            checkBadNat2(mut.AsSpan());
            D01_CHECK(CopyBytesTo(mut, nat2.AsSpan()));
            PatchLe16(mut.Data() + 72u + 8u, 6u); // tile 0 is [1..5), tile 1 at x=6 has only 1px gutter (<2px)!
            checkBadNat2(mut.AsSpan());
        }

        // 1d. Corrupt NPF1 rejection (PrefabView::Parse)
        {
            const Span<const uint8_t> goodNpf = setA.raw[kGuidHeroVarPrefab - 1].AsSpan();
            D01_CHECK(PrefabView::Parse(goodNpf).IsOk());
            D01_CHECK(PrefabView::Parse(Span<const uint8_t>(goodNpf.Data(), 19u)).Code() ==
                      ErrorCode::IncompatibleContent);
            D01_CHECK(PrefabView::Parse(Span<const uint8_t>(goodNpf.Data(), goodNpf.Size() - 1u)).Code() ==
                      ErrorCode::IncompatibleContent);

            Array<uint8_t> mut(alloc);
            // Bad magic "NPF2"
            D01_CHECK(CopyBytesTo(mut, goodNpf));
            mut.Data()[3] = '2';
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            // Version == 0
            D01_CHECK(CopyBytesTo(mut, goodNpf));
            PatchLe32(mut.Data() + 12u, 0u);
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            // Count > 4096
            D01_CHECK(CopyBytesTo(mut, goodNpf));
            PatchLe32(mut.Data() + 16u, 4097u);
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            // Overridden == 1 when base == 0
            D01_CHECK(CopyBytesTo(mut, goodNpf));
            PatchLe64(mut.Data() + 4u, 0ULL);
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            // Invalid overridden byte (> 1) on field 0 (offset 20 + 9)
            D01_CHECK(CopyBytesTo(mut, goodNpf));
            mut.Data()[29u] = 2u;
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            // Unknown FieldType (5) on field 0 (offset 20 + 8)
            D01_CHECK(CopyBytesTo(mut, goodNpf));
            mut.Data()[28u] = 5u;
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            // Trailing extra byte
            D01_CHECK(CopyBytesTo(mut, goodNpf) && mut.Reserve(mut.Size() + 1u) && mut.TryPushBack(0u));
            D01_CHECK(PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);

            // Synthetic NPF1 with NaN double, +Inf double, bad bool=2, embedded NUL text, unsorted field IDs.
            auto makeSingleFieldNpf = [&](Array<uint8_t>& dst, uint64_t fieldId, uint8_t ftype,
                                          Span<const uint8_t> val) noexcept -> bool {
                dst.Clear();
                if (!dst.Reserve(20u + 14u + val.Size())) {
                    return false;
                }
                return AppendBytes(dst, "NPF1", 4u) && AppendLe64(dst, 0ULL) && AppendLe32(dst, 1u) &&
                       AppendLe32(dst, 1u) && AppendLe64(dst, fieldId) && dst.TryPushBack(ftype) &&
                       dst.TryPushBack(0u) && AppendLe32(dst, static_cast<uint32_t>(val.Size())) &&
                       AppendBytes(dst, val.Data(), val.Size());
            };
            const uint8_t nanBytes[8] = {0, 0, 0, 0, 0, 0, 0xF8u, 0x7Fu};
            const uint8_t infBytes[8] = {0, 0, 0, 0, 0, 0, 0xF0u, 0x7Fu};
            const uint8_t badBool[1] = {2u};
            const uint8_t nulText[4] = {'a', '\0', 'b', 'c'};
            const uint8_t badUtf8Text[2] = {0xFFu, 0xFEu};
            D01_CHECK(makeSingleFieldNpf(mut, 1u, 3u, {nanBytes, 8u}) &&
                      PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            D01_CHECK(makeSingleFieldNpf(mut, 1u, 3u, {infBytes, 8u}) &&
                      PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            D01_CHECK(makeSingleFieldNpf(mut, 1u, 1u, {badBool, 1u}) &&
                      PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            D01_CHECK(makeSingleFieldNpf(mut, 1u, 4u, {nulText, 4u}) &&
                      PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
            D01_CHECK(makeSingleFieldNpf(mut, 1u, 4u, {badUtf8Text, 2u}) &&
                      PrefabView::Parse(mut.AsSpan()).Code() == ErrorCode::IncompatibleContent);
        }

        // 1e. Corrupt CookedBundle JSON & NPAC v1 PresentationCatalog rejection
        {
            D01_CHECK(CookedBundle::Parse(alloc, StringView("")).Code() == ErrorCode::IncompatibleContent);
            D01_CHECK(CookedBundle::Parse(alloc, StringView("{\"assets\":[],\"profile\":\"web_webgl2\",\"schema\":1,"
                                                            "\"tree\":\"0000000000000000000000000000000000000000000000000000000000000000\"}"))
                          .Code() == ErrorCode::IncompatibleContent);
            const char nulMan[] = "{\"assets\":[{\0}]}";
            D01_CHECK(CookedBundle::Parse(alloc, StringView(nulMan, sizeof(nulMan) - 1u)).Code() ==
                      ErrorCode::IncompatibleContent);
            // Unknown profile & wrong format in CookedBundle
            D01_CHECK(CookedBundle::Parse(
                          alloc,
                          StringView("{\"assets\":[{\"dependencies\":[],\"format\":\"RGBA8\",\"guid\":\"0000000000000001\","
                                     "\"key\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\","
                                     "\"sha256\":\"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\","
                                     "\"size\":8,\"type\":\"Texture\"}],\"profile\":\"unknown_gpu\",\"schema\":1,"
                                     "\"tree\":\"cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc\"}"))
                          .Code() == ErrorCode::IncompatibleContent);

            // Build valid 2-record NPAC v1 catalog (rec 0 = NRG1 tex, rec 1 = NBL1+NMT1 material -> edge 0; root = 1)
            Array<uint8_t> texP(alloc);
            Array<uint8_t> matP(alloc);
            D01_CHECK(BuildValidNrg1(texP, 4u, 4u, 0x21u));
            D01_CHECK(BuildValidNbl1Material(matP, 0x42u));
            const NpacBuildRecord goodRecs[2] = {
                {0x101ULL, 0u, CatalogKind::TextureNrg1, 1u, 1u, texP.AsSpan(), 0u, 0u},
                {0x102ULL, 0u, CatalogKind::Material, 1u, 1u, matP.AsSpan(), 0u, 1u},
            };
            const uint32_t goodEdges[1] = {0u};
            const uint32_t goodRoots[1] = {1u};
            Array<uint8_t> npacCat(alloc);
            Array<uint8_t> npacBlob(alloc);
            D01_CHECK(BuildNpacCatalog(npacCat, npacBlob, {goodRecs, 2u}, {goodEdges, 1u}, {goodRoots, 1u}));

            CatalogDiagnostic diag{};
            auto parsedCat =
                PresentationCatalog::Parse(alloc, npacCat.AsSpan(), true, npacBlob.Size(), {}, &diag);
            D01_CHECK(parsedCat.IsOk() && parsedCat.Value().Records().Size() == 2u &&
                      parsedCat.Value().TopologicalOrder().Size() == 2u &&
                      parsedCat.Value().TopologicalOrder()[0] == 0u &&
                      parsedCat.Value().TopologicalOrder()[1] == 1u);
            D01_CHECK(VerifyCatalogRecordPayload(parsedCat.Value(), 0u, texP.AsSpan(), {}, &diag).IsOk());
            D01_CHECK(VerifyCatalogRecordPayload(parsedCat.Value(), 1u, matP.AsSpan(), {}, &diag).IsOk());

            // Bit-flip payload -> PayloadDigest rejection
            Array<uint8_t> badTex(alloc);
            D01_CHECK(CopyBytesTo(badTex, texP.AsSpan()));
            badTex.Data()[badTex.Size() - 1u] ^= 0x01u;
            D01_CHECK(VerifyCatalogRecordPayload(parsedCat.Value(), 0u, badTex.AsSpan(), {}, &diag).Code() ==
                          ErrorCode::IncompatibleContent &&
                      diag.layer == CatalogErrorLayer::PayloadDigest);

            Array<uint8_t> mutCat(alloc);
            // Bad magic
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            mutCat.Data()[3] = 'X';
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::IncompatibleContent &&
                      diag.layer == CatalogErrorLayer::Header);
            // Unsupported version
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe16(mutCat.Data() + 4u, 2u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::VersionMismatch &&
                      diag.layer == CatalogErrorLayer::Header);
            // Nonzero feature flags
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe32(mutCat.Data() + 8u, 1u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::IncompatibleContent &&
                      diag.layer == CatalogErrorLayer::Header);
            // Truncated catalog & trailing byte
            D01_CHECK(PresentationCatalog::Parse(alloc, Span<const uint8_t>(npacCat.Data(), npacCat.Size() - 1u),
                                                 true, npacBlob.Size(), {}, &diag)
                          .Code() == ErrorCode::IncompatibleContent);
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()) && mutCat.Reserve(mutCat.Size() + 1u) &&
                      mutCat.TryPushBack(0u));
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                      ErrorCode::IncompatibleContent);
            // Zero GUID in record 0 (offset 32)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe64(mutCat.Data() + 32u, 0ULL);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::InvalidArgument &&
                      diag.layer == CatalogErrorLayer::RecordTable);
            // Duplicate (guid, variant) in record 1 (offset 32 + 80 = 112)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe64(mutCat.Data() + 112u, 0x101ULL);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::DuplicateKey &&
                      diag.layer == CatalogErrorLayer::RecordTable);
            // Unknown CatalogKind (9) in record 0 (offset 32 + 12 = 44)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe16(mutCat.Data() + 44u, 9u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::IncompatibleContent &&
                      diag.layer == CatalogErrorLayer::RecordTable);
            // Mismatched bodyVersion (99) in record 0 (offset 32 + 14 = 46)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe16(mutCat.Data() + 46u, 99u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::VersionMismatch &&
                      diag.layer == CatalogErrorLayer::RecordTable);
            // Payload size mismatch vs blob total
            D01_CHECK(PresentationCatalog::Parse(alloc, npacCat.AsSpan(), true, npacBlob.Size() - 1u, {}, &diag)
                          .Code() == ErrorCode::IncompatibleContent &&
                      diag.layer == CatalogErrorLayer::PayloadBounds);
            // Dangling edge target index (offset 32 + 160 = 192)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe32(mutCat.Data() + 192u, 99u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::MissingDependency &&
                      diag.layer == CatalogErrorLayer::EdgeTable);
            // Self-loop edge (record 1 -> record 1)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe32(mutCat.Data() + 192u, 1u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::CyclicDependency &&
                      diag.layer == CatalogErrorLayer::DependencyGraph && diag.cycleCount == 2u);
            // 2-node cycle (rec 0 -> rec 1, rec 1 -> rec 0)
            {
                const NpacBuildRecord cycRecs[2] = {
                    {0x201ULL, 0u, CatalogKind::Material, 1u, 1u, matP.AsSpan(), 0u, 1u},
                    {0x202ULL, 0u, CatalogKind::Material, 1u, 1u, matP.AsSpan(), 1u, 1u},
                };
                const uint32_t cycEdges[2] = {1u, 0u};
                const uint32_t cycRoots[1] = {0u};
                Array<uint8_t> cycCat(alloc);
                Array<uint8_t> cycBlob(alloc);
                D01_CHECK(BuildNpacCatalog(cycCat, cycBlob, {cycRecs, 2u}, {cycEdges, 2u}, {cycRoots, 1u}));
                D01_CHECK(PresentationCatalog::Parse(alloc, cycCat.AsSpan(), true, cycBlob.Size(), {}, &diag).Code() ==
                              ErrorCode::CyclicDependency &&
                          diag.layer == CatalogErrorLayer::DependencyGraph && diag.cycleCount >= 3u);
            }
            // Unreachable record (root = 0 only -> record 1 unreachable)
            D01_CHECK(CopyBytesTo(mutCat, npacCat.AsSpan()));
            PatchLe32(mutCat.Data() + 196u, 0u);
            D01_CHECK(PresentationCatalog::Parse(alloc, mutCat.AsSpan(), true, npacBlob.Size(), {}, &diag).Code() ==
                          ErrorCode::IncompatibleContent &&
                      diag.layer == CatalogErrorLayer::RootTable);

            // 1f. Moved-from catalog fail-closed (both CookedBundle and PresentationCatalog)
            {
                const StringView manJson{reinterpret_cast<const char*>(setA.manifestBytes.Data()),
                                         setA.manifestBytes.Size()};
                auto cbRes = CookedBundle::Parse(alloc, manJson);
                D01_CHECK(cbRes.IsOk());
                CookedBundle srcCb = std::move(cbRes.Value());
                CookedBundle movedCtorCb(std::move(srcCb));
                // Verify moved-from srcCb is fail-closed
                D01_CHECK(srcCb.Profile().IsEmpty() && srcCb.Tree().IsEmpty() && srcCb.Entries().IsEmpty() &&
                          srcCb.TotalDependencyCount() == 0u && srcCb.Find(kGuidHeroTex) == nullptr);
                D01_CHECK(srcCb.Verify(kGuidHeroTex, setA.raw[kGuidHeroTex - 1].AsSpan()).Code() == ErrorCode::NotFound);
                const uint64_t heroRoot[1] = {kGuidHeroTex};
                D01_CHECK(srcCb.CollectClosure(alloc, {heroRoot, 1u}, 16u).Code() == ErrorCode::NotFound);
                // Verify destination works, then test move-assignment fail-closed
                D01_CHECK(movedCtorCb.Entries().Size() == kCookedAssetCount &&
                          movedCtorCb.Verify(kGuidHeroTex, setA.raw[kGuidHeroTex - 1].AsSpan()).IsOk());
                CookedBundle movedAssignCb;
                movedAssignCb = std::move(movedCtorCb);
                D01_CHECK(movedCtorCb.Profile().IsEmpty() && movedCtorCb.Tree().IsEmpty() &&
                          movedCtorCb.Entries().IsEmpty() && movedCtorCb.Find(kGuidHeroTex) == nullptr &&
                          movedCtorCb.Verify(kGuidHeroTex, setA.raw[kGuidHeroTex - 1].AsSpan()).Code() ==
                              ErrorCode::NotFound);
                D01_CHECK(movedAssignCb.Entries().Size() == kCookedAssetCount);

                // PresentationCatalog move-construction & move-assignment fail-closed
                PresentationCatalog srcPc = std::move(parsedCat.Value());
                PresentationCatalog dstPc(std::move(srcPc));
                const PresentationCatalog::RootRequest reqs[1] = {{0x102ULL, 0u}};
                D01_CHECK(srcPc.MajorVersion() == 0u && srcPc.MinorVersion() == 0u &&
                          srcPc.TotalPayloadBytes() == 0u && srcPc.CatalogDigest().IsZero() &&
                          srcPc.Records().IsEmpty() && srcPc.Roots().IsEmpty() && srcPc.TopologicalOrder().IsEmpty() &&
                          srcPc.FindRecord(0x101ULL) == nullptr && srcPc.FindRecordIndex(0x101ULL) == UINT32_MAX);
                D01_CHECK(srcPc.SlicePayload(0u, npacBlob.AsSpan()).IsErr());
                D01_CHECK(srcPc.CollectRootClosure(alloc, {reqs, 1u}, 16u).IsErr());
                D01_CHECK(dstPc.MajorVersion() == 1u && dstPc.Records().Size() == 2u &&
                          dstPc.SlicePayload(0u, npacBlob.AsSpan()).IsOk() &&
                          dstPc.CollectRootClosure(alloc, {reqs, 1u}, 16u).IsOk());

                PresentationCatalog dstPc2;
                dstPc2 = std::move(dstPc);
                D01_CHECK(dstPc.MajorVersion() == 0u && dstPc.Records().IsEmpty() && dstPc.CatalogDigest().IsZero() &&
                          dstPc.FindRecord(0x102ULL) == nullptr && dstPc.SlicePayload(0u, npacBlob.AsSpan()).IsErr() &&
                          dstPc.CollectRootClosure(alloc, {reqs, 1u}, 16u).IsErr());
                D01_CHECK(dstPc2.MajorVersion() == 1u && dstPc2.Records().Size() == 2u);
            }
        }

        D01_CHECK(parseRig.gate.IsZeroLeakClean());
    }

    // 2. Runtime BundleSwitch negative tests preserving live Bundle A
    DomainRig rig;
    uint32_t rec07ModesRejected = 0;
    {
        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.deviceAlloc.Context(), devDesc);
        D01_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.gate.Context(), 0xD0100003ull);
            rhi::TextureHandle texA{};
            {
                DomainScope scopeA(rig.gate, rig.bundleA);
                CookedBinderCtx ctxA{};
                ctxA.rig = &rig;
                ctxA.device = &device;
                ctxA.set = &setA;
                D01_CHECK(runtime.Prepare(kRuntimeManifestA).IsOk());
                D01_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                D01_CHECK(runtime.AtomicCommit().IsOk());
                texA = ctxA.boundHeroTexture;
            }
            Mount* mountA = runtime.Active();
            const size_t baselineLiveTex = device.LiveTextureCount();
            D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 1u));

            const FaultInjection modes[4] = {
                FaultInjection::FeedTruncatedPngToHero,
                FaultInjection::FeedTruncatedNrgToHero,
                FaultInjection::FeedFlippedBitNrgToHero,
                FaultInjection::FeedCorruptLastDependency,
            };
            for (uint32_t i = 0; i < 4u; ++i) {
                {
                    DomainScope scopeB(rig.gate, rig.bundleB);
                    CookedBinderCtx ctxBad{};
                    ctxBad.rig = &rig;
                    ctxBad.device = &device;
                    ctxBad.set = &setB;
                    ctxBad.truncatedPng = truncatedPng;
                    ctxBad.fault = modes[i];

                    D01_CHECK(runtime.Prepare(kRuntimeManifestB).IsOk());
                    auto bindRes = runtime.Bind(ctxBad.Hooks());
                    D01_CHECK(!bindRes.IsOk() && bindRes.Code() == ErrorCode::IncompatibleContent);
                    if (modes[i] == FaultInjection::FeedCorruptLastDependency) {
                        D01_CHECK(ctxBad.visited == 10u);
                    }
                    D01_CHECK(!runtime.AtomicCommit().IsOk());
                }
                device.CompleteAllSubmissions();
                D01_CHECK(runtime.Active() == mountA);
                D01_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
                D01_CHECK(rig.gate.ActiveBlocksForDomain(rig.bundleB) == 0u);
                D01_CHECK(device.LiveTextureCount() == baselineLiveTex);
                D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 2u + i));
                rig.VerifyLedgerInvariants();
                ++rec07ModesRejected;
            }

            // 3. Retry with clean fixed Bundle B -> 100% PASS!
            {
                DomainScope scopeB(rig.gate, rig.bundleB);
                CookedBinderCtx ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.set = &setB;
                D01_CHECK(runtime.Prepare(kRuntimeManifestB).IsOk());
                D01_CHECK(runtime.Bind(ctxB.Hooks()).IsOk());
                D01_CHECK(runtime.AtomicCommit().IsOk());
            }
            device.CompleteAllSubmissions();
            Mount* mountB = runtime.Active();
            D01_CHECK(mountB != nullptr && mountB->Registry().GameId() == StringView("data01.bundle.b"));
            D01_CHECK(VerifyLeaseDigest(*mountB->Binding(kGuidHeroTex), kHeroNrgBytes, setB.heroDigest));
            D01_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == 0u);
            D01_CHECK(rig.gate.ActiveBlocksForDomain(rig.bundleA) == 0u);

            // 4. Round-trip switch B -> A after recovery -> Bundle A works cleanly and Bundle B drains to 0!
            rhi::TextureHandle texA2{};
            {
                DomainScope scopeA(rig.gate, rig.bundleA);
                CookedBinderCtx ctxA2{};
                ctxA2.rig = &rig;
                ctxA2.device = &device;
                ctxA2.set = &setA;
                D01_CHECK(runtime.Prepare(kRuntimeManifestA).IsOk());
                D01_CHECK(runtime.Bind(ctxA2.Hooks()).IsOk());
                D01_CHECK(runtime.AtomicCommit().IsOk());
                texA2 = ctxA2.boundHeroTexture;
            }
            device.CompleteAllSubmissions();
            Mount* mountA2 = runtime.Active();
            D01_CHECK(mountA2 != nullptr && StepAndVerifyActiveBundleA(*mountA2, setA, device, texA2, 10u));
            D01_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
            D01_CHECK(rig.gate.ActiveBlocksForDomain(rig.bundleB) == 0u);
        }

        device.CompleteAllSubmissions();
        D01_CHECK(device.LiveTextureCount() == 0u && device.LiveBufferCount() == 0u &&
                  device.PendingDeferredCount() == 0u);
    }
    D01_CHECK(rig.gate.IsZeroLeakClean());

    g_state.Fold(rec07ModesRejected);
    printf("DATA01-R3 PASS rec07_missing_iend_rejected=1 rec07_modes_rejected=%u old_bundle_a_intact=1 "
           "retry_bundle_b_ok=1 leaks=0\n",
           rec07ModesRejected);
}

// ============================================================================
// Stage R4: REC-08 AllocationGate OOM Injection During Texture Load & Hydration
// (Targeted Payload OOM + Upload OOM + Budget Cap OOM + Exhaustive N-th Sweep)
// with Exact Zero-Leak Rollback, Bundle A Preservation & 100% Retry Success
// ============================================================================
void RunStage4Rec08AllocationGateOomAndRetry(const CookedSet& setA, const CookedSet& setB) noexcept {
    DomainRig rig;
    uint32_t oomSweepPoints = 0;
    uint64_t oomFailRecords = 0;
    bool targetedTexPayloadOomOk = false;
    bool targetedUploadOomOk = false;
    bool budgetCapOomOk = false;
    bool retryCommitOk = false;

    {
        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.deviceAlloc.Context(), devDesc);
        D01_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.gate.Context(), 0xD0100004ull);
            rhi::TextureHandle texA{};
            {
                DomainScope scopeA(rig.gate, rig.bundleA);
                CookedBinderCtx ctxA{};
                ctxA.rig = &rig;
                ctxA.device = &device;
                ctxA.set = &setA;
                D01_CHECK(runtime.Prepare(kRuntimeManifestA).IsOk());
                D01_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                D01_CHECK(runtime.AtomicCommit().IsOk());
                texA = ctxA.boundHeroTexture;
            }
            Mount* mountA = runtime.Active();
            const size_t baselineLiveTex = device.LiveTextureCount();
            const uint64_t baselineABytes = rig.accounting.Stats(rig.bundleA).activeBytes;
            D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 1u));

            // 4a) Targeted Texture Payload OOM via AllocationGate::ArmFailOnMinSize(kHeroNrgBytes, bundleB)
            {
                DomainScope scopeB(rig.gate, rig.bundleB);
                CookedBinderCtx ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.set = &setB;
                ctxB.verifyUploadFenceGate = false;

                D01_CHECK(runtime.Prepare(kRuntimeManifestB).IsOk());
                rig.gate.ArmFailOnMinSize(kHeroNrgBytes, rig.bundleB);
                auto bindRes = runtime.Bind(ctxB.Hooks());
                D01_CHECK(!bindRes.IsOk() && bindRes.Code() == ErrorCode::OutOfMemory);
                D01_CHECK(rig.gate.MinSizeTriggered());
                rig.gate.DisarmAll();
            }
            device.CompleteAllSubmissions();
            targetedTexPayloadOomOk = (runtime.Active() == mountA) &&
                                      (rig.accounting.Stats(rig.bundleB).activeBytes == 0u) &&
                                      (rig.accounting.Stats(rig.bundleB).reservedBytes == 0u) &&
                                      (rig.gate.ActiveBlocksForDomain(rig.bundleB) == 0u) &&
                                      (rig.accounting.Stats(rig.bundleA).activeBytes == baselineABytes) &&
                                      (device.LiveTextureCount() == baselineLiveTex) &&
                                      StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 2u);
            D01_CHECK(targetedTexPayloadOomOk);
            rig.VerifyLedgerInvariants();

            // 4b) Targeted Hydration::Upload CommandEncoder OOM via AllocationGate
            {
                DomainScope scopeB(rig.gate, rig.bundleB);
                CookedBinderCtx ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.set = &setB;
                ctxB.fault = FaultInjection::ArmGateOomBeforeUpload;
                ctxB.verifyUploadFenceGate = false;

                D01_CHECK(runtime.Prepare(kRuntimeManifestB).IsOk());
                auto bindRes = runtime.Bind(ctxB.Hooks());
                D01_CHECK(!bindRes.IsOk() && bindRes.Code() == ErrorCode::OutOfMemory);
                rig.gate.DisarmAll();
            }
            device.CompleteAllSubmissions();
            targetedUploadOomOk = (runtime.Active() == mountA) &&
                                  (rig.accounting.Stats(rig.bundleB).activeBytes == 0u) &&
                                  (rig.gate.ActiveBlocksForDomain(rig.bundleB) == 0u) &&
                                  (device.LiveTextureCount() == baselineLiveTex) &&
                                  (device.LiveBufferCount() == 0u) &&
                                  StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 3u);
            D01_CHECK(targetedUploadOomOk);
            rig.VerifyLedgerInvariants();

            // 4c) Hard Budget Cap OOM on BundleB domain (allows hero 3.8 KiB + badge 1.1 KiB, rejects background 58 KiB!)
            {
                DomainScope scopeB(rig.gate, rig.bundleB);
                CookedBinderCtx ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.set = &setB;
                ctxB.verifyUploadFenceGate = false;

                auto prepRes = runtime.Prepare(kRuntimeManifestB);
                D01_CHECK(prepRes.IsOk());
                const uint64_t prepBBytes = rig.accounting.Stats(rig.bundleB).reservedBytes;
                rig.gate.SetDomainBudget(rig.bundleB, prepBBytes + 25000u);
                auto bindRes = runtime.Bind(ctxB.Hooks());
                D01_CHECK(!bindRes.IsOk() && bindRes.Code() == ErrorCode::OutOfMemory);
                rig.gate.DisarmAll();
            }
            device.CompleteAllSubmissions();
            budgetCapOomOk = (runtime.Active() == mountA) &&
                             (rig.accounting.Stats(rig.bundleB).activeBytes == 0u) &&
                             (rig.accounting.Stats(rig.bundleB).reservedBytes == 0u) &&
                             (rig.gate.ActiveBlocksForDomain(rig.bundleB) == 0u) &&
                             (device.LiveTextureCount() == baselineLiveTex) &&
                             StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 4u);
            D01_CHECK(budgetCapOomOk);
            rig.VerifyLedgerInvariants();

            // 4d) Exhaustive N-th Allocation OOM Sweep across EVERY allocation in Prepare(B) + Bind(B)
            for (uint64_t nth = 1u; nth <= 512u; ++nth) {
                bool succeeded = false;
                {
                    DomainScope scopeB(rig.gate, rig.bundleB);
                    rig.gate.ArmFailOnNth(nth, rig.bundleB);
                    CookedBinderCtx ctxB{};
                    ctxB.rig = &rig;
                    ctxB.device = &device;
                    ctxB.set = &setB;
                    ctxB.verifyUploadFenceGate = false;

                    auto prepRes = runtime.Prepare(kRuntimeManifestB);
                    if (!prepRes) {
                        D01_CHECK(prepRes.Code() == ErrorCode::OutOfMemory);
                        runtime.Rollback();
                    } else {
                        auto bindRes = runtime.Bind(ctxB.Hooks());
                        if (!bindRes) {
                            D01_CHECK(bindRes.Code() == ErrorCode::OutOfMemory);
                        } else {
                            succeeded = true;
                            runtime.Rollback();
                        }
                    }
                    rig.gate.DisarmAll();
                }
                device.CompleteAllSubmissions();
                D01_CHECK(runtime.Active() == mountA);
                D01_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
                D01_CHECK(rig.accounting.Stats(rig.bundleB).reservedBytes == 0u);
                D01_CHECK(rig.gate.ActiveBlocksForDomain(rig.bundleB) == 0u);
                D01_CHECK(device.LiveTextureCount() == baselineLiveTex);
                D01_CHECK(device.LiveBufferCount() == 0u);
                if (succeeded) {
                    break;
                }
                ++oomSweepPoints;
                if ((nth % 10u) == 0u) {
                    D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 5u + static_cast<uint32_t>(nth)));
                }
            }
            D01_CHECK(oomSweepPoints >= 40u);
            D01_CHECK(StepAndVerifyActiveBundleA(*mountA, setA, device, texA, 99u));
            oomFailRecords = rig.accounting.FailureRecordCount() + rig.accounting.DroppedFailureRecordCount();
            D01_CHECK(rig.accounting.FailureRecordCount() == MemoryAccounting::kMaxFailureRecords);
            D01_CHECK(oomFailRecords >= oomSweepPoints + 3u);

            // 4e) Lift AllocationGate faults -> Retry Prepare(B) + Bind(B) + AtomicCommit() -> 100% PASS!
            {
                DomainScope scopeB(rig.gate, rig.bundleB);
                rig.gate.DisarmAll();
                CookedBinderCtx ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.set = &setB;
                D01_CHECK(runtime.Prepare(kRuntimeManifestB).IsOk());
                D01_CHECK(runtime.Bind(ctxB.Hooks()).IsOk());
                D01_CHECK(runtime.AtomicCommit().IsOk());
            }
            device.CompleteAllSubmissions();
            Mount* mountB = runtime.Active();
            retryCommitOk = (mountB != nullptr) &&
                            (mountB->Registry().GameId() == StringView("data01.bundle.b")) &&
                            VerifyLeaseDigest(*mountB->Binding(kGuidHeroTex), kHeroNrgBytes, setB.heroDigest) &&
                            VerifyLeaseDigest(*mountB->Binding(kGuidBackgroundTex), kBackgroundNrgBytes, setB.backgroundDigest) &&
                            (rig.accounting.Stats(rig.bundleA).activeBytes == 0u) &&
                            (rig.gate.ActiveBlocksForDomain(rig.bundleA) == 0u);
            D01_CHECK(retryCommitOk);
            rig.VerifyLedgerInvariants();
        }

        device.CompleteAllSubmissions();
        D01_CHECK(device.LiveTextureCount() == 0u && device.LiveBufferCount() == 0u &&
                  device.PendingDeferredCount() == 0u);
    }

    D01_CHECK(rig.gate.IsZeroLeakClean());
    D01_CHECK(rig.accounting.Stats(rig.bundles).activeBytes == 0u);

    // 4f) PresentationCatalogMount OOM mount rollback preserving prior committed catalog (0 leaks)
    uint32_t catalogOomSweepPoints = 0u;
    {
        DomainRig catRig;
        const AllocatorContext hostAlloc = catRig.hostAlloc.Context();

        Array<uint8_t> texA(hostAlloc);
        Array<uint8_t> nat2A(hostAlloc);
        Array<uint8_t> matA(hostAlloc);
        D01_CHECK(BuildValidNrg1(texA, 8u, 8u, 0x11u));
        D01_CHECK(BuildValidNat2TwoPage(nat2A, 0x6000ULL, 0x22u));
        D01_CHECK(BuildValidNbl1Material(matA, 0xAAu));
        const NpacBuildRecord recsA[3] = {
            {0x301ULL, 0u, CatalogKind::TextureNrg1, 1u, 1u, texA.AsSpan(), 0u, 0u},
            {0x302ULL, 0u, CatalogKind::AtlasNat2, 2u, 1u, nat2A.AsSpan(), 0u, 0u},
            {0x303ULL, 0u, CatalogKind::Material, 1u, 1u, matA.AsSpan(), 0u, 2u},
        };
        const uint32_t edgesA[2] = {0u, 1u};
        const uint32_t rootsA[1] = {2u};
        Array<uint8_t> catABytes(hostAlloc);
        Array<uint8_t> blobA(hostAlloc);
        D01_CHECK(BuildNpacCatalog(catABytes, blobA, {recsA, 3u}, {edgesA, 2u}, {rootsA, 1u}));
        const Sha256Digest catADigest = ComputeSha256(catABytes.AsSpan());

        Array<uint8_t> texB(hostAlloc);
        Array<uint8_t> nat2B(hostAlloc);
        Array<uint8_t> matB(hostAlloc);
        D01_CHECK(BuildValidNrg1(texB, 16u, 16u, 0x77u));
        D01_CHECK(BuildValidNat2TwoPage(nat2B, 0x7000ULL, 0x88u));
        D01_CHECK(BuildValidNbl1Material(matB, 0xBBu));
        const NpacBuildRecord recsB[3] = {
            {0x401ULL, 0u, CatalogKind::TextureNrg1, 1u, 2u, texB.AsSpan(), 0u, 0u},
            {0x402ULL, 0u, CatalogKind::AtlasNat2, 2u, 2u, nat2B.AsSpan(), 0u, 0u},
            {0x403ULL, 0u, CatalogKind::Material, 1u, 2u, matB.AsSpan(), 0u, 2u},
        };
        const uint32_t edgesB[2] = {0u, 1u};
        const uint32_t rootsB[1] = {2u};
        Array<uint8_t> catBBytes(hostAlloc);
        Array<uint8_t> blobB(hostAlloc);
        D01_CHECK(BuildNpacCatalog(catBBytes, blobB, {recsB, 3u}, {edgesB, 2u}, {rootsB, 1u}));
        const Sha256Digest catBDigest = ComputeSha256(catBBytes.AsSpan());

        const PresentationCatalog::RootRequest reqA[1] = {{0x303ULL, 0u}};
        const PresentationCatalog::RootRequest reqB[1] = {{0x403ULL, 0u}};

        {
            PresentationCatalogMount mount(catRig.gate.Context(), 0xD0100099ULL, PackWorld(1u, 1u), 1u);
            CatalogDiagnostic diag{};

            // Commit Catalog A into bundleA domain
            {
                DomainScope scopeA(catRig.gate, catRig.bundleA);
                D01_CHECK(mount.PrepareCandidate(catABytes.AsSpan(), blobA.AsSpan(), {reqA, 1u}, {},
                                                 AssetManager::kCapacity, {}, {}, &diag)
                              .IsOk());
                D01_CHECK(mount.CommitCandidate().IsOk());
            }
            D01_CHECK(mount.HasActive() && !mount.HasCandidate() && mount.ActiveEpoch() == 1u &&
                      mount.ActiveLeaseCount() == 3u && mount.ActiveCatalog() != nullptr &&
                      mount.ActiveCatalog()->CatalogDigest() == catADigest);
            const uint64_t catABytesActive = catRig.accounting.Stats(catRig.bundleA).activeBytes;
            D01_CHECK(catABytesActive > 0u);

            auto verifyCatalogAIntact = [&]() noexcept {
                D01_CHECK(mount.HasActive() && !mount.HasCandidate());
                D01_CHECK(mount.ActiveEpoch() == 1u && mount.ActiveLeaseCount() == 3u);
                D01_CHECK(mount.ActiveCatalog() != nullptr && mount.ActiveCatalog()->CatalogDigest() == catADigest);
                D01_CHECK(catRig.accounting.Stats(catRig.bundleA).activeBytes == catABytesActive);
                D01_CHECK(catRig.accounting.Stats(catRig.bundleB).activeBytes == 0u);
                D01_CHECK(catRig.accounting.Stats(catRig.bundleB).reservedBytes == 0u);
                D01_CHECK(catRig.gate.ActiveBlocksForDomain(catRig.bundleB) == 0u);
                auto lTex = mount.AcquireActiveLease(0x301ULL);
                auto lNat = mount.AcquireActiveLease(0x302ULL);
                auto lMat = mount.AcquireActiveLease(0x303ULL);
                D01_CHECK(lTex.IsOk() && lTex.Value().Bytes().Size() == texA.Size() &&
                          memcmp(lTex.Value().Bytes().Data(), texA.Data(), texA.Size()) == 0);
                D01_CHECK(lNat.IsOk() && lNat.Value().Bytes().Size() == nat2A.Size() &&
                          memcmp(lNat.Value().Bytes().Data(), nat2A.Data(), nat2A.Size()) == 0);
                D01_CHECK(lMat.IsOk() && lMat.Value().Bytes().Size() == matA.Size() &&
                          memcmp(lMat.Value().Bytes().Data(), matA.Data(), matA.Size()) == 0);
            };

            // Exhaustive N-th allocation OOM sweep across PrepareCandidate(Catalog B)
            for (uint64_t nth = 1u; nth <= 256u; ++nth) {
                bool succeeded = false;
                {
                    DomainScope scopeB(catRig.gate, catRig.bundleB);
                    catRig.gate.ArmFailOnNth(nth, catRig.bundleB);
                    auto prep = mount.PrepareCandidate(catBBytes.AsSpan(), blobB.AsSpan(), {reqB, 1u}, {},
                                                       AssetManager::kCapacity, {}, {}, &diag);
                    catRig.gate.DisarmAll();
                    if (!prep) {
                        D01_CHECK(prep.Code() == ErrorCode::OutOfMemory);
                        D01_CHECK(diag.activeEpoch == 1u && diag.activeLeaseCount == 3u);
                    } else {
                        succeeded = true;
                        mount.RollbackCandidate();
                    }
                }
                verifyCatalogAIntact();
                if (succeeded) {
                    break;
                }
                ++catalogOomSweepPoints;
            }
            D01_CHECK(catalogOomSweepPoints >= 10u);

            // Mid-mount fault hook failure on final record preserves Catalog A & leaks 0 bytes
            {
                CatalogValidationHooks faultHooks{};
                faultHooks.faultHook = {
                    nullptr,
                    [](void*, uint32_t recIdx, const CatalogRecord&) noexcept -> ErrorCode {
                        return recIdx == 2u ? ErrorCode::OutOfMemory : ErrorCode::Ok;
                    },
                };
                DomainScope scopeB(catRig.gate, catRig.bundleB);
                auto prep = mount.PrepareCandidate(catBBytes.AsSpan(), blobB.AsSpan(), {reqB, 1u}, faultHooks,
                                                   AssetManager::kCapacity, {}, {}, &diag);
                D01_CHECK(prep.Code() == ErrorCode::OutOfMemory && diag.recordIndex == 2u);
            }
            verifyCatalogAIntact();

            // Lift OOM -> PrepareCandidate(Catalog B) + CommitCandidate() succeeds and retires Catalog A to 0 bytes!
            {
                DomainScope scopeB(catRig.gate, catRig.bundleB);
                D01_CHECK(mount.PrepareCandidate(catBBytes.AsSpan(), blobB.AsSpan(), {reqB, 1u}, {},
                                                 AssetManager::kCapacity, {}, {}, &diag)
                              .IsOk());
                D01_CHECK(mount.CommitCandidate().IsOk());
            }
            D01_CHECK(mount.HasActive() && !mount.HasCandidate() && mount.ActiveEpoch() > 1u &&
                      mount.ActiveLeaseCount() == 3u && mount.ActiveCatalog()->CatalogDigest() == catBDigest);
            D01_CHECK(catRig.accounting.Stats(catRig.bundleA).activeBytes == 0u &&
                      catRig.gate.ActiveBlocksForDomain(catRig.bundleA) == 0u);
            auto lTexB = mount.AcquireActiveLease(0x401ULL);
            D01_CHECK(lTexB.IsOk() && lTexB.Value().Bytes().Size() == texB.Size() &&
                      memcmp(lTexB.Value().Bytes().Data(), texB.Data(), texB.Size()) == 0);
        }

        // Destroy temporary host arrays before checking zero-leak clean
        texA.Reset();
        nat2A.Reset();
        matA.Reset();
        catABytes.Reset();
        blobA.Reset();
        texB.Reset();
        nat2B.Reset();
        matB.Reset();
        catBBytes.Reset();
        blobB.Reset();
        D01_CHECK(catRig.gate.IsZeroLeakClean());
    }

    g_state.Fold(oomSweepPoints);
    g_state.Fold(catalogOomSweepPoints);
    g_state.Fold(targetedTexPayloadOomOk ? 1u : 0u);
    g_state.Fold(targetedUploadOomOk ? 1u : 0u);
    g_state.Fold(budgetCapOomOk ? 1u : 0u);
    g_state.Fold(retryCommitOk ? 1u : 0u);

    if (g_state.dumpArchMetrics) {
        printf("ARCH_R4 oom_sweep_points=%u failure_records=%" PRIu64 " peak_bundles=%" PRIu64 "\n", oomSweepPoints,
               oomFailRecords, rig.accounting.Stats(rig.bundles).peakActiveBytes);
    }
    printf("DATA01-R4 PASS rec08_tex_payload_oom=%u rec08_upload_oom=%u rec08_budget_oom=%u "
           "oom_sweep_points=%u retry_after_lift_ok=%u leaks=0\n",
           targetedTexPayloadOomOk ? 1u : 0u, targetedUploadOomOk ? 1u : 0u, budgetCapOomOk ? 1u : 0u, oomSweepPoints,
           retryCommitOk ? 1u : 0u);
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 5 || argc > 6) {
        fprintf(stderr, "Usage: %s <bundle_a_dir> <bundle_b_dir> <truncated_png> <profile> [--arch-metrics]\n",
                argc > 0 ? argv[0] : "data01_cook_runtime");
        return 2;
    }
    const char* bundleADir = argv[1];
    const char* bundleBDir = argv[2];
    const char* truncPngPath = argv[3];
    const StringView profile{argv[4]};
    if (argc == 6 && strcmp(argv[5], "--arch-metrics") == 0) {
        g_state.dumpArchMetrics = true;
    }

    {
        MemoryAccounting hostAcct{};
        const MemoryDomainId hostDom = hostAcct.CreateDomain("FixtureHost");
        AllocationGate hostGate(hostAcct, hostDom);

        {
            CookedSet setA(hostGate.Context());
            CookedSet setB(hostGate.Context());
            Array<uint8_t> truncatedPng(hostGate.Context());

            D01_CHECK(setA.LoadFromDir(hostGate.Context(), bundleADir, profile));
            D01_CHECK(setB.LoadFromDir(hostGate.Context(), bundleBDir, profile));
            D01_CHECK(ReadFileBytes(truncPngPath, truncatedPng));

            if (g_state.failures == 0u) {
                RunStage1CookedParityAndMountA(setA, setB);
                RunStage2DualBundleLeaseAndFenceReclaim(setA, setB);
                RunStage3Rec07CorruptAndTruncatedRecovery(setA, setB, truncatedPng.AsSpan());
                RunStage4Rec08AllocationGateOomAndRetry(setA, setB);
            }
        }
        D01_CHECK(hostGate.IsZeroLeakClean());
    }

#if defined(NOVA_DATA01_HAS_ASAN)
    __lsan_do_leak_check();
#endif

    printf("DATA01_SUMMARY status=%s checks=%" PRIu64 " failures=%" PRIu64 " leaks=0 digest=%016" PRIx64 "\n",
           g_state.failures == 0u ? "PASS" : "FAIL", g_state.checks, g_state.failures, g_state.digest);
    return g_state.failures == 0u ? 0 : 1;
}
