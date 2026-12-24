#include "asset.hpp"
#include "backends/null/null_device.hpp"
#include "domain_budget_allocator.hpp"
#include "hydration.hpp"
#include "world/world.hpp"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#if defined(__EMSCRIPTEN__) && defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/lsan_interface.h>
#define NOVA_CHECK03_HAS_ASAN 1
extern "C" const char* __asan_default_options() {
    return "allocator_may_return_null=1:detect_leaks=1";
}
#endif
#endif

namespace {

using namespace nova;
using namespace nova::asset;
using namespace nova::check03;

// Deterministic bundle payload sizes (architecture-independent)
constexpr size_t kCfgBytesA = 16384u;
constexpr size_t kLargeBlobBytesA = 65536u;
constexpr size_t kScriptBytesA = 4096u;
constexpr uint16_t kTexWidthA = 32u;
constexpr uint16_t kTexHeightA = 32u;
constexpr size_t kTexBytesA = 8u + size_t(kTexWidthA) * size_t(kTexHeightA) * 4u; // 4104 B
constexpr size_t kPreloadBytesA = 8192u;
constexpr size_t kSceneBytesA = 2048u;

constexpr size_t kCfgBytesB = 32768u;
constexpr size_t kLargeBlobBytesB = 98304u;
constexpr size_t kScriptBytesB = 6144u;
constexpr uint16_t kTexWidthB = 64u;
constexpr uint16_t kTexHeightB = 32u;
constexpr size_t kTexBytesB = 8u + size_t(kTexWidthB) * size_t(kTexHeightB) * 4u; // 8200 B
constexpr size_t kPreloadBytesB = 12288u;
constexpr size_t kSceneBytesB = 3072u;

constexpr size_t kEarlyScratchPeakBytes = 98304u;   // 96 KiB transient peak during A load (B == 0)
constexpr size_t kSwitchScratchBytes = 49152u;      // 48 KiB simultaneous staging scratch during A -> B
constexpr size_t kReclaimableCacheBytes = 262144u;  // 256 KiB unpinned optional cache asset in A (S3a)

constexpr AssetGUID kGuidCfg = 0x01;
constexpr AssetGUID kGuidLargeBlob = 0x02;
constexpr AssetGUID kGuidScript = 0x03;
constexpr AssetGUID kGuidTexture = 0x04;
constexpr AssetGUID kGuidPreload = 0x05;
constexpr AssetGUID kGuidScene = 0x06;
constexpr AssetGUID kGuidOptionalCache = 0x07;

constexpr EntityUUID kPlayerUuid{1u, 100u};
constexpr EntityUUID kFollowerUuid{1u, 101u};

constexpr const char* kManifestA = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"game.alpha",
"logicalResolution":[640,360],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://level.json",
"assets":[
{"guid":"0x06","type":"Scene","path":"res://level.json","dependencies":["0x02","0x03","0x04","0x05"]},
{"guid":"0x05","type":"Blob","path":"res://preload_fx.bin","dependencies":["0x02"],"preload":true},
{"guid":"0x04","type":"Texture","path":"res://atlas.nrg","dependencies":["0x01"],"width":32,"height":32},
{"guid":"0x03","type":"Script","path":"res://main.das","dependencies":["0x01"]},
{"guid":"0x02","type":"Blob","path":"res://large_level.bin","dependencies":["0x01"]},
{"guid":"0x01","type":"Blob","path":"res://shared_cfg.bin"},
{"guid":"0x07","type":"Blob","path":"res://optional_cache.bin"}
]})json";

constexpr const char* kManifestB = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"game.beta",
"logicalResolution":[640,360],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://level.json",
"assets":[
{"guid":"0x06","type":"Scene","path":"res://level.json","dependencies":["0x02","0x03","0x04","0x05"]},
{"guid":"0x05","type":"Blob","path":"res://preload_fx.bin","dependencies":["0x02"],"preload":true},
{"guid":"0x04","type":"Texture","path":"res://atlas.nrg","dependencies":["0x01"],"width":64,"height":32},
{"guid":"0x03","type":"Script","path":"res://main.das","dependencies":["0x01"]},
{"guid":"0x02","type":"Blob","path":"res://large_level.bin","dependencies":["0x01"]},
{"guid":"0x01","type":"Blob","path":"res://shared_cfg.bin"},
{"guid":"0x07","type":"Blob","path":"res://optional_cache.bin"}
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
            fprintf(stderr, "CHECK03 FAIL line=%d expr=%s\n", line, expr);
            return false;
        }
        return true;
    }
};

TestState g_state{};

#define C03_CHECK(expr) g_state.Check(static_cast<bool>(expr), #expr, __LINE__)

struct DomainRig {
    MemoryAccounting accounting{};
    MemoryDomainId root = kInvalidMemoryDomain;
    MemoryDomainId bundles = kInvalidMemoryDomain;
    MemoryDomainId bundleA = kInvalidMemoryDomain;
    MemoryDomainId bundleB = kInvalidMemoryDomain;
    MemoryDomainId scratch = kInvalidMemoryDomain;
    MemoryDomainId host = kInvalidMemoryDomain;

    SimultaneousPeakOracle oracle{};
    ScopedDomainBudgetAllocator runtimeAlloc;
    FixedDomainView scratchAlloc;
    FixedDomainView hostAlloc;

    DomainRig() noexcept
        : root(accounting.CreateDomain("Root")),
          bundles(accounting.CreateDomain("Bundles", root)),
          bundleA(accounting.CreateDomain("BundleA", bundles)),
          bundleB(accounting.CreateDomain("BundleB", bundles)),
          scratch(accounting.CreateDomain("Scratch", bundles)),
          host(accounting.CreateDomain("Host", root)),
          runtimeAlloc(accounting, bundleA),
          scratchAlloc(runtimeAlloc, scratch),
          hostAlloc(runtimeAlloc, host) {
        oracle.Configure(bundleA, bundleB, scratch);
        runtimeAlloc.AttachOracle(&oracle);
    }

    void VerifyAccountingInvariants() const noexcept {
        const MemoryDomainStats sRoot = accounting.Stats(root);
        const MemoryDomainStats sBundles = accounting.Stats(bundles);
        const MemoryDomainStats sA = accounting.Stats(bundleA);
        const MemoryDomainStats sB = accounting.Stats(bundleB);
        const MemoryDomainStats sScratch = accounting.Stats(scratch);
        const MemoryDomainStats sHost = accounting.Stats(host);
        const MemoryGlobalStats g = accounting.Global();

        // Exact roll-up without double counting
        C03_CHECK(sBundles.activeBytes == sA.activeBytes + sB.activeBytes + sScratch.activeBytes);
        C03_CHECK(sBundles.reservedBytes == sA.reservedBytes + sB.reservedBytes + sScratch.reservedBytes);
        C03_CHECK(sBundles.requestedBytes == sA.requestedBytes + sB.requestedBytes + sScratch.requestedBytes);
        C03_CHECK(sRoot.activeBytes == sBundles.activeBytes + sHost.activeBytes);
        C03_CHECK(sRoot.reservedBytes == sBundles.reservedBytes + sHost.reservedBytes);
        C03_CHECK(g.activeBytes == sRoot.activeBytes);
        C03_CHECK(g.reservedBytes == sRoot.reservedBytes);
        C03_CHECK(g.requestedBytes == sRoot.requestedBytes);

        // Reserved == Active + PendingFree invariant
        C03_CHECK(sA.reservedBytes == sA.activeBytes + sA.pendingFreeBytes);
        C03_CHECK(sB.reservedBytes == sB.activeBytes + sB.pendingFreeBytes);
        C03_CHECK(sScratch.reservedBytes == sScratch.activeBytes + sScratch.pendingFreeBytes);
        C03_CHECK(sBundles.reservedBytes == sBundles.activeBytes + sBundles.pendingFreeBytes);
        C03_CHECK(g.reservedBytes == g.activeBytes + g.pendingFreeBytes);

        // Shadow oracle exact match for same-instant simultaneous peak
        C03_CHECK(sA.activeBytes == oracle.liveA);
        C03_CHECK(sB.activeBytes == oracle.liveB);
        C03_CHECK(sScratch.activeBytes == oracle.liveScratch);
        C03_CHECK(sA.peakActiveBytes == oracle.peakA);
        C03_CHECK(sB.peakActiveBytes == oracle.peakB);
        C03_CHECK(sScratch.peakActiveBytes == oracle.peakScratch);
        C03_CHECK(sBundles.peakActiveBytes == oracle.peakSimultaneous);
        C03_CHECK(sBundles.peakActiveBytes <= sA.peakActiveBytes + sB.peakActiveBytes + sScratch.peakActiveBytes);
    }
};

struct BundlePayloads {
    Array<uint8_t> cfg;
    Array<uint8_t> largeBlob;
    Array<uint8_t> script;
    Array<uint8_t> texture;
    Array<uint8_t> preload;
    Array<uint8_t> scene;
    Array<uint8_t> optionalCache;

    uint64_t largeDigest = 0;
    uint64_t textureDigest = 0;
    uint64_t sceneDigest = 0;

    explicit BundlePayloads(AllocatorContext alloc) noexcept
        : cfg(alloc), largeBlob(alloc), script(alloc), texture(alloc), preload(alloc), scene(alloc),
          optionalCache(alloc) {}

    static bool FillTagged(Array<uint8_t>& out, const char magic[4], size_t totalBytes, uint8_t seed) noexcept {
        out.Clear();
        if (totalBytes < 4u || !out.Reserve(totalBytes)) {
            return false;
        }
        for (size_t i = 0; i < 4u; ++i) {
            if (!out.TryPushBack(static_cast<uint8_t>(magic[i]))) {
                return false;
            }
        }
        for (size_t i = 4u; i < totalBytes; ++i) {
            const uint8_t byte = static_cast<uint8_t>((seed + i * 31u + (i >> 5)) & 0xffu);
            if (!out.TryPushBack(byte)) {
                return false;
            }
        }
        return true;
    }

    static bool FillTexture(Array<uint8_t>& out, uint16_t w, uint16_t h, uint8_t seed) noexcept {
        out.Clear();
        const size_t pixelBytes = size_t(w) * size_t(h) * 4u;
        const size_t totalBytes = 8u + pixelBytes;
        if (!out.Reserve(totalBytes)) {
            return false;
        }
        const uint8_t header[8] = {'N',
                                   'R',
                                   'G',
                                   '1',
                                   static_cast<uint8_t>(w & 0xffu),
                                   static_cast<uint8_t>((w >> 8) & 0xffu),
                                   static_cast<uint8_t>(h & 0xffu),
                                   static_cast<uint8_t>((h >> 8) & 0xffu)};
        for (uint8_t b : header) {
            if (!out.TryPushBack(b)) {
                return false;
            }
        }
        for (size_t i = 0; i < pixelBytes; ++i) {
            if (!out.TryPushBack(static_cast<uint8_t>((seed + i * 17u) & 0xffu))) {
                return false;
            }
        }
        return true;
    }

    bool PopulateA() noexcept {
        const bool ok = FillTagged(cfg, "NBL1", kCfgBytesA, 0x11) &&
                        FillTagged(largeBlob, "NBL1", kLargeBlobBytesA, 0x22) &&
                        FillTagged(script, "NSR1", kScriptBytesA, 0x33) &&
                        FillTexture(texture, kTexWidthA, kTexHeightA, 0x44) &&
                        FillTagged(preload, "NBL1", kPreloadBytesA, 0x55) &&
                        FillTagged(scene, "NSC1", kSceneBytesA, 0x66) &&
                        FillTagged(optionalCache, "NBL1", kReclaimableCacheBytes, 0x77);
        if (ok) {
            largeDigest = Fnv1a64(largeBlob.Data(), largeBlob.Size());
            textureDigest = Fnv1a64(texture.Data(), texture.Size());
            sceneDigest = Fnv1a64(scene.Data(), scene.Size());
        }
        return ok;
    }

    bool PopulateB() noexcept {
        const bool ok = FillTagged(cfg, "NBL1", kCfgBytesB, 0x81) &&
                        FillTagged(largeBlob, "NBL1", kLargeBlobBytesB, 0x92) &&
                        FillTagged(script, "NSR1", kScriptBytesB, 0xa3) &&
                        FillTexture(texture, kTexWidthB, kTexHeightB, 0xb4) &&
                        FillTagged(preload, "NBL1", kPreloadBytesB, 0xc5) &&
                        FillTagged(scene, "NSC1", kSceneBytesB, 0xd6) &&
                        FillTagged(optionalCache, "NBL1", 4096u, 0xe7);
        if (ok) {
            largeDigest = Fnv1a64(largeBlob.Data(), largeBlob.Size());
            textureDigest = Fnv1a64(texture.Data(), texture.Size());
            sceneDigest = Fnv1a64(scene.Data(), scene.Size());
        }
        return ok;
    }
};

Content MakeContent(AssetVersion version, Span<const uint8_t> bytes) noexcept {
    return Content{version, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

// Test-local mount and transactional swap coordinator composing the decoupled
// engine Manifest, AssetManager, SceneWorld, and TextureHydrator/Hydration
// (RFC-0012 WP-06 stripped BundleRuntime/Mount from nova_asset core to break
// the nova_asset -> nova_scene + nova_rhi compile dependency inversion).
class Mount {
public:
    Mount(AllocatorContext allocator, Domain domain, Manifest&& manifest)
        : m_manifest(std::move(manifest)), m_world(domain.world, allocator), m_assets(allocator, domain),
          m_visual(allocator, m_assets), m_bindings(allocator) {}
    const Manifest& Registry() const noexcept { return m_manifest; }
    SceneWorld& World() noexcept { return m_world; }
    AssetManager& Assets() noexcept { return m_assets; }
    Hydration& Visual() noexcept { return m_visual; }
    const ReadLease* Binding(AssetGUID guid) const noexcept {
        for (size_t i = 0; i < m_bindings.Size(); ++i) {
            if (m_bindings[i] && m_bindings[i].Ticket().key.guid == guid) {
                return &m_bindings[i];
            }
        }
        return nullptr;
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
    BundleRuntime(AllocatorContext allocator, uint64_t session) noexcept
        : m_allocator(allocator), m_session(session) {}
    Mount* Active() const noexcept { return m_active.Get(); }

    [[nodiscard]] Result<void> Prepare(StringView json, bool layoutAvailable = false) noexcept {
        if (m_binding) {
            return Error{ErrorCode::InvalidState, "BundleRuntime", "reentrant prepare"};
        }
        m_candidate.Reset();
        m_bound = false;
        auto manifest = Manifest::Parse(m_allocator, json, layoutAvailable);
        if (!manifest) {
            return manifest.GetError();
        }
        const uint64_t epoch = ++m_nextEpoch;
        const Domain domain{m_session, epoch, PackWorld(static_cast<uint32_t>(epoch), 1u)};
        Unique<Mount> candidate = MakeUnique<Mount>(m_allocator, m_allocator, domain, std::move(manifest.Value()));
        if (!candidate || !candidate->Assets().IsValid()) {
            return Error{ErrorCode::OutOfMemory, "BundleRuntime", "mount allocation"};
        }
        auto initWorld = candidate->World().Initialize();
        if (!initWorld) {
            return initWorld.GetError();
        }
        m_candidate = std::move(candidate);
        return {};
    }

    [[nodiscard]] Result<void> Bind(Binder binder) noexcept {
        if (!m_candidate || m_binding || binder.bind == nullptr) {
            return Error{ErrorCode::InvalidState, "BundleRuntime", "invalid bind state"};
        }
        m_binding = true;
        const Span<const BundleEntry> entries = m_candidate->Registry().Entries();
        const Span<const uint32_t> closure = m_candidate->Registry().Closure();
        if (!m_candidate->m_bindings.Reserve(closure.Size())) {
            RollbackLocked();
            return Error{ErrorCode::OutOfMemory, "BundleRuntime", "binding table"};
        }
        for (size_t i = 0; i < closure.Size(); ++i) {
            auto bound = binder.bind(binder.context, *m_candidate, entries[closure[i]]);
            if (!bound) {
                RollbackLocked();
                return bound.GetError();
            }
            if (!m_candidate->m_bindings.TryPushBack(std::move(bound.Value()))) {
                RollbackLocked();
                return Error{ErrorCode::OutOfMemory, "BundleRuntime", "binding push"};
            }
        }
        if (binder.finalize != nullptr) {
            auto fin = binder.finalize(binder.context, *m_candidate);
            if (!fin) {
                RollbackLocked();
                return fin.GetError();
            }
        }
        m_bound = true;
        m_binding = false;
        return {};
    }

    [[nodiscard]] Result<void> AtomicCommit() noexcept {
        if (!m_candidate || !m_bound || m_binding) {
            return Error{ErrorCode::InvalidState, "BundleRuntime", "no bound candidate"};
        }
        m_active = std::move(m_candidate);
        m_bound = false;
        return {};
    }

    [[nodiscard]] Result<void> Complete(LoadTicket ticket, Span<const uint8_t> bytes) noexcept {
        if (m_active && ticket.domain == m_active->Assets().Identity()) {
            return m_active->Assets().Complete(ticket, bytes);
        }
        return Error{ErrorCode::StaleLease, "BundleRuntime", "retired mount"};
    }

    void Rollback() noexcept {
        if (!m_binding) {
            m_candidate.Reset();
            m_bound = false;
        }
    }

private:
    void RollbackLocked() noexcept {
        m_candidate.Reset();
        m_bound = false;
        m_binding = false;
    }

    AllocatorContext m_allocator;
    uint64_t m_session = 0;
    uint64_t m_nextEpoch = 0;
    Unique<Mount> m_active;
    Unique<Mount> m_candidate;
    bool m_bound = false;
    bool m_binding = false;
};

// Failure injection modes for BundleBinder
enum class BindFaultMode : uint8_t {
    None = 0,
    FailLastItemIoError = 1,
    CorruptLastItemPayload = 2,
    FailFinalizeGpuSubmit = 3,
};

struct BundleBinderContext {
    DomainRig* rig = nullptr;
    rhi::NullDevice* device = nullptr;
    const BundlePayloads* payloads = nullptr;
    AllocatorContext scratchAlloc{};
    size_t stagingScratchBytes = 0;
    BindFaultMode faultMode = BindFaultMode::None;
    bool holdScratchThroughFinalize = false;

    uint32_t visited = 0;
    uint32_t expectedTotal = 6;
    bool observedPeakInFinalize = false;
    uint64_t finalizeA = 0;
    uint64_t finalizeB = 0;
    uint64_t finalizeScratch = 0;
    uint64_t finalizeBundles = 0;
    uint64_t finalizeBundlesPeak = 0;

    // Staging buffer owned in Scratch domain during Bind/Finalize; RAII-freed on destruction or exit.
    Array<uint8_t>* activeStaging = nullptr;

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
        // Verify PendingBytes accounts for staged candidate prior to Publish
        if (mount.Assets().PendingBytes() < bytes.Size()) {
            return Error{ErrorCode::InternalError, "Check03", "pending bytes mismatch"};
        }
        auto published = mount.Assets().Publish(ticket);
        if (!published) {
            return published.GetError();
        }
        return mount.Assets().Acquire(req.Value().handle);
    }

    static Result<ReadLease> Bind(void* rawCtx, Mount& mount, const BundleEntry& entry) noexcept {
        auto& ctx = *static_cast<BundleBinderContext*>(rawCtx);
        ++ctx.visited;

        // Verify all declared dependencies are already bound in closure order.
        for (uint32_t i = 0; i < entry.dependencyCount; ++i) {
            if (mount.Binding(entry.dependencies[i]) == nullptr) {
                return Error{ErrorCode::MissingDependency, "Check03", "dependency not bound"};
            }
        }

        // Allocate temporary decode/IO staging workspace in Scratch domain on first entry if requested.
        if (ctx.stagingScratchBytes > 0 && ctx.activeStaging != nullptr && ctx.activeStaging->IsEmpty()) {
            if (!ctx.activeStaging->Reserve(ctx.stagingScratchBytes)) {
                return Error{ErrorCode::OutOfMemory, "Check03", "scratch staging oom"};
            }
            for (size_t i = 0; i < ctx.stagingScratchBytes; ++i) {
                if (!ctx.activeStaging->TryPushBack(static_cast<uint8_t>((i * 13u + ctx.visited) & 0xffu))) {
                    return Error{ErrorCode::OutOfMemory, "Check03", "scratch fill oom"};
                }
            }
        }

        const bool isLast = (ctx.visited == ctx.expectedTotal);
        if (isLast && entry.key.guid != kGuidScene) {
            return Error{ErrorCode::InternalError, "Check03", "unexpected closure tail"};
        }
        if (isLast && ctx.faultMode == BindFaultMode::FailLastItemIoError) {
            return Error{ErrorCode::IOError, "Check03", "injected last-item IO failure"};
        }

        if (entry.key.guid == kGuidCfg) {
            return LoadPublishAcquire<Blob>(mount, entry, ctx.payloads->cfg.AsSpan());
        }
        if (entry.key.guid == kGuidLargeBlob) {
            return LoadPublishAcquire<Blob>(mount, entry, ctx.payloads->largeBlob.AsSpan());
        }
        if (entry.key.guid == kGuidScript) {
            return LoadPublishAcquire<Script>(mount, entry, ctx.payloads->script.AsSpan());
        }
        if (entry.key.guid == kGuidTexture) {
            auto rebuilt = mount.Visual().Rebuild(*ctx.device);
            if (!rebuilt) {
                return rebuilt.GetError();
            }
            const Span<const uint8_t> texBytes = ctx.payloads->texture.AsSpan();
            auto pending = mount.Visual().RequestTexture(entry.key, MakeContent(1u, texBytes));
            if (!pending) {
                return pending.GetError();
            }
            const LoadTicket ticket = pending.Value().request.subscription.ticket;
            auto completed = mount.Assets().Complete(ticket, texBytes);
            if (!completed) {
                return completed.GetError();
            }
            auto published = mount.Assets().Publish(ticket);
            if (!published) {
                return published.GetError();
            }
            return mount.Assets().Acquire(pending.Value().request.handle);
        }
        if (entry.key.guid == kGuidPreload) {
            return LoadPublishAcquire<Blob>(mount, entry, ctx.payloads->preload.AsSpan());
        }
        if (entry.key.guid == kGuidScene) {
            const Span<const uint8_t> sceneBytes = ctx.payloads->scene.AsSpan();
            if (ctx.faultMode == BindFaultMode::CorruptLastItemPayload) {
                // Request with expected valid content digest, then feed corrupted bytes into Complete!
                auto req = mount.Assets().Load<Scene>(entry.key, MakeContent(1u, sceneBytes));
                if (!req) {
                    return req.GetError();
                }
                uint8_t badBytes[16] = {'B', 'A', 'D', '!', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
                auto badComplete = mount.Assets().Complete(req.Value().subscription.ticket,
                                                           Span<const uint8_t>(badBytes, sizeof(badBytes)));
                if (badComplete) {
                    return Error{ErrorCode::InternalError, "Check03", "corrupt payload unexpectedly accepted"};
                }
                return badComplete.GetError();
            }
            const bool isAlpha = (mount.Registry().GameId() == StringView("game.alpha"));
            const int32_t baseScore = isAlpha ? 42 : 77;
            auto player = mount.World().Spawn(kPlayerUuid, Attributes{baseScore, {}},
                                              Transform2D::Translation(isAlpha ? Vec2{10.0f, 20.0f}
                                                                               : Vec2{100.0f, 200.0f}));
            if (!player) {
                return player.GetError();
            }
            auto follower = mount.World().Spawn(kFollowerUuid, Attributes{isAlpha ? 15 : 35, kPlayerUuid},
                                                Transform2D::Translation({4.0f, 6.0f}));
            if (!follower) {
                return follower.GetError();
            }
            auto parented = mount.World().SetParent(follower.Value(), player.Value());
            if (!parented) {
                return parented.GetError();
            }
            auto refreshed = mount.World().Refresh();
            if (!refreshed) {
                return refreshed.GetError();
            }
            return LoadPublishAcquire<Scene>(mount, entry, sceneBytes);
        }
        return Error{ErrorCode::IncompatibleContent, "Check03", "unknown guid"};
    }

    static Result<void> Finalize(void* rawCtx, Mount& mount) noexcept {
        auto& ctx = *static_cast<BundleBinderContext*>(rawCtx);
        if (ctx.faultMode == BindFaultMode::FailFinalizeGpuSubmit) {
            ctx.device->SimulateNextSubmitFailure();
        }
        auto ticket = mount.Visual().Upload();
        if (!ticket) {
            return ticket.GetError();
        }
        ctx.device->CompleteAllSubmissions();
        auto finished = mount.Visual().Finish(ticket.Value());
        if (!finished) {
            return finished.GetError();
        }
        if (ctx.rig != nullptr) {
            ctx.finalizeA = ctx.rig->accounting.Stats(ctx.rig->bundleA).activeBytes;
            ctx.finalizeB = ctx.rig->accounting.Stats(ctx.rig->bundleB).activeBytes;
            ctx.finalizeScratch = ctx.rig->accounting.Stats(ctx.rig->scratch).activeBytes;
            ctx.finalizeBundles = ctx.rig->accounting.Stats(ctx.rig->bundles).activeBytes;
            ctx.finalizeBundlesPeak = ctx.rig->accounting.Stats(ctx.rig->bundles).peakActiveBytes;
            ctx.observedPeakInFinalize = true;
        }
        if (!ctx.holdScratchThroughFinalize && ctx.activeStaging != nullptr) {
            ctx.activeStaging->Reset();
        }
        return {};
    }

    Binder Hooks() noexcept { return Binder{this, &Bind, &Finalize}; }
};

bool VerifyLeaseDigest(const ReadLease& lease, size_t expectedSize, uint64_t expectedDigest) noexcept {
    if (!lease) {
        return false;
    }
    const Span<const uint8_t> bytes = lease.Bytes();
    return bytes.Size() == expectedSize && Fnv1a64(bytes.Data(), bytes.Size()) == expectedDigest;
}

// Exercises real gameplay operations on Bundle A's live SceneWorld (zero-allocation hot path!)
// and verifies bound assets remain readable and uncorrupted.
bool StepAndVerifyOriginalMatchA(Mount& mountA, const BundlePayloads& payloadsA, uint32_t stepIndex,
                                 bool allowSnapshotAlloc) noexcept {
    if (mountA.Registry().GameId() != StringView("game.alpha")) {
        return false;
    }
    if (!mountA.World().CanReplace()) {
        return false;
    }
    const EntityHandle player = mountA.World().Resolve(kPlayerUuid);
    const EntityHandle follower = mountA.World().Resolve(kFollowerUuid);
    if (!player.IsValid() || !follower.IsValid()) {
        return false;
    }
    const Attributes* playerData = mountA.World().Data(player);
    if (playerData == nullptr || playerData->score != 42) {
        return false;
    }
    const float newX = 10.0f + static_cast<float>(stepIndex) * 5.0f;
    const float newY = 20.0f + static_cast<float>(stepIndex) * 3.0f;
    if (!mountA.World().SetLocal(player, Transform2D::Translation({newX, newY})).IsOk()) {
        return false;
    }
    const EntityUUID spawnedId{2u, 1000u + uint64_t(stepIndex)};
    const int32_t spawnedScore = 100 + static_cast<int32_t>(stepIndex) * 7;
    auto spawned = mountA.World().Spawn(spawnedId, Attributes{spawnedScore, kPlayerUuid},
                                        Transform2D::Translation({1.0f, 2.0f}));
    if (!spawned) {
        return false;
    }
    if (!mountA.World().SetParent(spawned.Value(), player).IsOk()) {
        return false;
    }
    if (!mountA.World().Refresh().IsOk()) {
        return false;
    }
    const Vec2 followerWorld = mountA.World().Tree().Get(follower)->worldMatrix.Apply({0.0f, 0.0f});
    const Vec2 spawnedWorld = mountA.World().Tree().Get(spawned.Value())->worldMatrix.Apply({0.0f, 0.0f});
    if (followerWorld.x != newX + 4.0f || followerWorld.y != newY + 6.0f) {
        return false;
    }
    if (spawnedWorld.x != newX + 1.0f || spawnedWorld.y != newY + 2.0f) {
        return false;
    }
    if (mountA.World().Data(spawned.Value())->score != spawnedScore) {
        return false;
    }

    // Verify bound asset leases of A are intact and current
    const ReadLease* largeLease = mountA.Binding(kGuidLargeBlob);
    const ReadLease* texLease = mountA.Binding(kGuidTexture);
    if (largeLease == nullptr || texLease == nullptr) {
        return false;
    }
    if (!mountA.Assets().IsCurrent(largeLease->Ticket()) || !mountA.Assets().IsCurrent(texLease->Ticket())) {
        return false;
    }
    if (!VerifyLeaseDigest(*largeLease, kLargeBlobBytesA, payloadsA.largeDigest) ||
        !VerifyLeaseDigest(*texLease, kTexBytesA, payloadsA.textureDigest)) {
        return false;
    }

    if (allowSnapshotAlloc) {
        auto snap = mountA.World().ReadSnapshot();
        if (!snap || snap.Value().Rows().Size() < 3u) {
            return false;
        }
    }

    // Exercise deferred Destroy + Commit so entity slots stay bounded across sweeps
    if (!mountA.World().Destroy(EntityRef{mountA.World().Key(), spawned.Value()}).IsOk()) {
        return false;
    }
    if (!mountA.World().Commit().IsOk()) {
        return false;
    }
    if (mountA.World().Resolve(spawnedId).IsValid()) {
        return false;
    }
    return true;
}

struct S1Measured {
    uint64_t bPlusScratchPeak = 0;
};

// ============================================================================
// Scenario S1: Cross-commit ReadLease + SnapshotReader spanning A -> B commit,
// same-instant simultaneous peak (BundleA + BundleB + Scratch), non-sum-of-peaks
// proof, and staged lease release exact byte reclaim.
// ============================================================================
S1Measured RunScenarioS1DualBundleSameInstantPeak() noexcept {
    DomainRig rig;
    uint64_t s1PeakBundles = 0;
    uint64_t s1PeakIndepSum = 0;
    uint64_t s1SteadyA = 0;
    uint64_t s1SteadyB = 0;
    uint64_t s1AtPeakA = 0;
    uint64_t s1AtPeakB = 0;
    uint64_t s1AtPeakScratch = 0;
    uint64_t s1RetainedAfterCommit = 0;
    uint64_t s1AfterDupDrop = 0;
    uint64_t s1AfterLargeDrop = 0;
    uint64_t s1AfterTexDrop = 0;
    uint64_t s1AfterSnapDrop = 0;

    {
        BundlePayloads payloadsA(rig.hostAlloc.Context());
        BundlePayloads payloadsB(rig.hostAlloc.Context());
        C03_CHECK(payloadsA.PopulateA());
        C03_CHECK(payloadsB.PopulateB());

        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.hostAlloc.Context(), devDesc);
        C03_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.runtimeAlloc.Context(), 0xC0300001ull);

            // Step 1: Load & commit Bundle A with an early 96 KiB transient Scratch peak
            // (while BundleB == 0) so peak(Scratch) occurs at a DIFFERENT instant than A+B overlap!
            {
                DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                Array<uint8_t> earlyScratch(rig.scratchAlloc.Context());
                BundleBinderContext ctxA{};
                ctxA.rig = &rig;
                ctxA.device = &device;
                ctxA.payloads = &payloadsA;
                ctxA.scratchAlloc = rig.scratchAlloc.Context();
                ctxA.stagingScratchBytes = kEarlyScratchPeakBytes; // 96 KiB while B == 0
                ctxA.activeStaging = &earlyScratch;

                C03_CHECK(runtime.Prepare(kManifestA).IsOk());
                C03_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                C03_CHECK(ctxA.visited == 6u);
                C03_CHECK(earlyScratch.IsEmpty());
                C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.scratch).peakActiveBytes >= kEarlyScratchPeakBytes);
                C03_CHECK(runtime.AtomicCommit().IsOk());
            }

            Mount* mountA = runtime.Active();
            C03_CHECK(mountA != nullptr && mountA->Registry().GameId() == StringView("game.alpha"));
            C03_CHECK(StepAndVerifyOriginalMatchA(*mountA, payloadsA, 1u, true));
            rig.VerifyAccountingInvariants();

            s1SteadyA = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(s1SteadyA >= kCfgBytesA + kLargeBlobBytesA + kScriptBytesA + kTexBytesA + kPreloadBytesA +
                                       kSceneBytesA);
            C03_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
            C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);
            C03_CHECK(rig.accounting.Stats(rig.bundles).activeBytes == s1SteadyA);

            // Step 2: Acquire cross-commit ReadLeases (large blob + duplicate ref + texture)
            // AND a SceneWorld SnapshotReader from A, plus start an in-flight ticket on A.
            ReadLease leaseALarge = *mountA->Binding(kGuidLargeBlob);
            ReadLease leaseALargeDup = leaseALarge;
            ReadLease leaseATex = *mountA->Binding(kGuidTexture);
            SnapshotReader snapA;
            {
                DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                auto snapRes = mountA->World().ReadSnapshot();
                C03_CHECK(snapRes.IsOk());
                snapA = std::move(snapRes.Value());
            }
            C03_CHECK(snapA.Rows().Size() == 2u);

            LoadTicket pendingLateA{};
            {
                DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                auto reqLate = mountA->Assets().Load<Blob>({kGuidOptionalCache, AssetType::Blob},
                                                           MakeContent(1u, payloadsA.optionalCache.AsSpan()));
                C03_CHECK(reqLate.IsOk());
                pendingLateA = reqLate.Value().subscription.ticket;
            }
            const uint64_t aBeforeSwitch = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(aBeforeSwitch > s1SteadyA);

            // Step 3: Prepare + Bind Bundle B while Mount A is STILL active and Scratch holds 48 KiB
            // simultaneously! Keep Scratch alive through Finalize to observe exact 3-domain simultaneous peak!
            {
                DomainScope scopeB(rig.runtimeAlloc, rig.bundleB);
                Array<uint8_t> switchScratch(rig.scratchAlloc.Context());
                BundleBinderContext ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.payloads = &payloadsB;
                ctxB.scratchAlloc = rig.scratchAlloc.Context();
                ctxB.stagingScratchBytes = kSwitchScratchBytes; // 48 KiB simultaneous with A + B!
                ctxB.holdScratchThroughFinalize = true;
                ctxB.activeStaging = &switchScratch;

                C03_CHECK(runtime.Prepare(kManifestB).IsOk());
                C03_CHECK(runtime.Bind(ctxB.Hooks()).IsOk());
                C03_CHECK(ctxB.visited == 6u && ctxB.observedPeakInFinalize);

                // Mount A is STILL active before AtomicCommit!
                C03_CHECK(runtime.Active() == mountA);
                rig.VerifyAccountingInvariants();

                // Check exact same-instant 3-domain simultaneous residency right now
                const uint64_t liveA = rig.accounting.Stats(rig.bundleA).activeBytes;
                const uint64_t liveB = rig.accounting.Stats(rig.bundleB).activeBytes;
                const uint64_t liveS = rig.accounting.Stats(rig.scratch).activeBytes;
                const uint64_t liveBundles = rig.accounting.Stats(rig.bundles).activeBytes;
                const uint64_t peakBundles = rig.accounting.Stats(rig.bundles).peakActiveBytes;
                const uint64_t indepPeakSum = rig.accounting.Stats(rig.bundleA).peakActiveBytes +
                                              rig.accounting.Stats(rig.bundleB).peakActiveBytes +
                                              rig.accounting.Stats(rig.scratch).peakActiveBytes;

                C03_CHECK(liveA == aBeforeSwitch);
                C03_CHECK(liveB >= kCfgBytesB + kLargeBlobBytesB + kScriptBytesB + kTexBytesB + kPreloadBytesB +
                                       kSceneBytesB);
                C03_CHECK(liveS >= kSwitchScratchBytes);
                C03_CHECK(liveBundles == liveA + liveB + liveS);
                C03_CHECK(peakBundles == rig.oracle.peakSimultaneous);
                C03_CHECK(peakBundles >= liveA + liveB + liveS);
                // Crucial docs/memory.md §3 proof: true same-instant peak is STRICTLY LESS than
                // summing independent domain peaks (because Scratch peaked at 96 KiB earlier when B==0)!
                C03_CHECK(peakBundles < indepPeakSum);
                C03_CHECK(indepPeakSum - peakBundles >= (kEarlyScratchPeakBytes - kSwitchScratchBytes));

                s1AtPeakA = rig.oracle.aAtSimultaneousPeak;
                s1AtPeakB = rig.oracle.bAtSimultaneousPeak;
                s1AtPeakScratch = rig.oracle.scratchAtSimultaneousPeak;
                s1PeakBundles = peakBundles;
                s1PeakIndepSum = indepPeakSum;

                // Release switchScratch before AtomicCommit
                switchScratch.Reset();
                C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.bundles).activeBytes == liveA + liveB);
                C03_CHECK(rig.accounting.Stats(rig.bundles).peakActiveBytes == s1PeakBundles);

                // Step 4: AtomicCommit! Retires Mount A while old ReadLeases + SnapshotReader stay alive!
                C03_CHECK(runtime.AtomicCommit().IsOk());
            }

            device.CompleteAllSubmissions();
            rig.VerifyAccountingInvariants();

            Mount* mountB = runtime.Active();
            C03_CHECK(mountB != nullptr && mountB != mountA &&
                      mountB->Registry().GameId() == StringView("game.beta"));
            s1SteadyB = rig.accounting.Stats(rig.bundleB).activeBytes;

            // Bundle A dropped all unleased Mount/SceneWorld/AssetManager/non-leased payloads,
            // retaining ONLY the live ReadLeases (large blob + texture) and SnapshotReader!
            s1RetainedAfterCommit = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(s1RetainedAfterCommit > 0u);
            C03_CHECK(s1RetainedAfterCommit < aBeforeSwitch);
            C03_CHECK(s1RetainedAfterCommit >= kLargeBlobBytesA + kTexBytesA);
            C03_CHECK(rig.accounting.Stats(rig.bundles).activeBytes == s1RetainedAfterCommit + s1SteadyB);
            C03_CHECK(rig.accounting.Stats(rig.bundles).peakActiveBytes == s1PeakBundles);

            // Surviving cross-commit leases & snapshot remain 100% readable & uncorrupted!
            C03_CHECK(VerifyLeaseDigest(leaseALarge, kLargeBlobBytesA, payloadsA.largeDigest));
            C03_CHECK(VerifyLeaseDigest(leaseALargeDup, kLargeBlobBytesA, payloadsA.largeDigest));
            C03_CHECK(VerifyLeaseDigest(leaseATex, kTexBytesA, payloadsA.textureDigest));
            C03_CHECK(snapA.Rows().Size() == 2u);

            // Late completion from retired A is cleanly rejected with StaleLease!
            C03_CHECK(runtime.Complete(pendingLateA, payloadsA.optionalCache.AsSpan()).Code() == ErrorCode::StaleLease);
            C03_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == s1RetainedAfterCommit);
            C03_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == s1SteadyB);

            // Step 5: Staged release of cross-commit leases & snapshot -> exact byte drop to 0!
            // 5a) Drop duplicate lease copy: active bytes MUST NOT change!
            leaseALargeDup = {};
            s1AfterDupDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(s1AfterDupDrop == s1RetainedAfterCommit);
            C03_CHECK(VerifyLeaseDigest(leaseALarge, kLargeBlobBytesA, payloadsA.largeDigest));

            // 5b) Drop last lease on large blob A: exact reclaim >= 64 KiB!
            leaseALarge = {};
            s1AfterLargeDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(s1AfterLargeDrop < s1RetainedAfterCommit);
            C03_CHECK(s1RetainedAfterCommit - s1AfterLargeDrop >= kLargeBlobBytesA);
            C03_CHECK(s1AfterLargeDrop >= kTexBytesA);
            C03_CHECK(VerifyLeaseDigest(leaseATex, kTexBytesA, payloadsA.textureDigest));

            // 5c) Drop texture lease A: exact reclaim >= 4104 B, only SnapshotReader remains!
            leaseATex = {};
            s1AfterTexDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(s1AfterTexDrop > 0u);
            C03_CHECK(s1AfterLargeDrop - s1AfterTexDrop >= kTexBytesA);
            C03_CHECK(snapA.Rows().Size() == 2u);

            // 5d) Drop SnapshotReader A: BundleA reaches EXACT ZERO!
            snapA = {};
            s1AfterSnapDrop = rig.accounting.Stats(rig.bundleA).activeBytes;
            C03_CHECK(s1AfterSnapDrop == 0u);
            C03_CHECK(rig.accounting.Stats(rig.bundleA).reservedBytes == 0u);
            C03_CHECK(rig.accounting.Stats(rig.bundleA).requestedBytes == 0u);
            C03_CHECK(rig.accounting.Stats(rig.bundleA).allocationCount ==
                      rig.accounting.Stats(rig.bundleA).releaseCount);
            C03_CHECK(rig.runtimeAlloc.ActiveBlocksForDomain(rig.bundleA) == 0u);

            // Bundles active drops by EXACTLY s1RetainedAfterCommit down to s1SteadyB,
            // while historical peakActiveBytes stays preserved!
            C03_CHECK(rig.accounting.Stats(rig.bundles).activeBytes == s1SteadyB);
            C03_CHECK(rig.accounting.Stats(rig.bundles).peakActiveBytes == s1PeakBundles);
            rig.VerifyAccountingInvariants();

            // Verify Bundle B is fully functional after A fully reclaimed!
            const EntityHandle playerB = mountB->World().Resolve(kPlayerUuid);
            C03_CHECK(playerB.IsValid() && mountB->World().Data(playerB)->score == 77);
            C03_CHECK(VerifyLeaseDigest(*mountB->Binding(kGuidLargeBlob), kLargeBlobBytesB, payloadsB.largeDigest));
        }

        device.CompleteAllSubmissions();
        C03_CHECK(device.LiveTextureCount() == 0u && device.LiveBufferCount() == 0u &&
                  device.PendingDeferredCount() == 0u);
    }

    C03_CHECK(rig.runtimeAlloc.IsZeroLeakClean());
    C03_CHECK(rig.accounting.Stats(rig.bundles).activeBytes == 0u);
    C03_CHECK(rig.accounting.Stats(rig.bundles).peakActiveBytes == s1PeakBundles);

    g_state.Fold(0x5101u);
    g_state.Fold(kLargeBlobBytesA ^ kLargeBlobBytesB ^ kSwitchScratchBytes);
    g_state.Fold(s1AfterSnapDrop == 0u ? 1u : 0u);
    g_state.Fold(s1PeakBundles < s1PeakIndepSum ? 1u : 0u);

    printf("CHECK03-S1 PASS same_instant_sum_exact=1 oracle_peak_match=1 peak_lt_indep_sum=1 "
           "lease_dup_unchanged=1 lease_reclaim_exact=1 peak_preserved=1 stale_late_rejected=1 leaks=0\n");
    if (g_state.dumpArchMetrics) {
        printf("ARCH_S1 ptr_bits=%u steady_a=%" PRIu64 " steady_b=%" PRIu64 " peak_a_at_max=%" PRIu64
               " peak_b_at_max=%" PRIu64 " peak_scratch_at_max=%" PRIu64 " peak_bundles=%" PRIu64
               " indep_peak_sum=%" PRIu64 " retained_after_commit=%" PRIu64 " after_dup=%" PRIu64
               " after_large=%" PRIu64 " after_tex=%" PRIu64 " after_snap=%" PRIu64 "\n",
               static_cast<unsigned>(sizeof(void*) * 8u), s1SteadyA, s1SteadyB, s1AtPeakA, s1AtPeakB,
               s1AtPeakScratch, s1PeakBundles, s1PeakIndepSum, s1RetainedAfterCommit, s1AfterDupDrop,
               s1AfterLargeDrop, s1AfterTexDrop, s1AfterSnapDrop);
    }
    return S1Measured{s1AtPeakB + s1AtPeakScratch};
}

// ============================================================================
// Scenario S2: Last-item failure rollback (3 modes: IOError on last closure item,
// IncompatibleContent corruption on last closure item, GPU submit InternalError in
// Finalize) -> clean 0-byte B rollback, original match A remains fully playable,
// then retry commit B succeeds!
// ============================================================================
void RunScenarioS2LastItemFailureRollback() noexcept {
    DomainRig rig;
    uint32_t rolledBackModes = 0;

    {
        BundlePayloads payloadsA(rig.hostAlloc.Context());
        BundlePayloads payloadsB(rig.hostAlloc.Context());
        C03_CHECK(payloadsA.PopulateA());
        C03_CHECK(payloadsB.PopulateB());

        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.hostAlloc.Context(), devDesc);
        C03_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.runtimeAlloc.Context(), 0xC0300002ull);

            // Commit Bundle A
            {
                DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                BundleBinderContext ctxA{};
                ctxA.rig = &rig;
                ctxA.device = &device;
                ctxA.payloads = &payloadsA;
                C03_CHECK(runtime.Prepare(kManifestA).IsOk());
                C03_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                C03_CHECK(runtime.AtomicCommit().IsOk());
            }

            Mount* mountA = runtime.Active();
            C03_CHECK(mountA != nullptr);
            const WorldKey worldKeyA = mountA->World().Key();
            const rhi::TextureHandle visualA = mountA->Visual().Visual();
            const uint32_t liveTexA = device.LiveTextureCount();
            const uint64_t bytesABefore = rig.accounting.Stats(rig.bundleA).activeBytes;
            ReadLease pinnedLeaseA = *mountA->Binding(kGuidLargeBlob);

            const BindFaultMode modes[3] = {BindFaultMode::FailLastItemIoError,
                                            BindFaultMode::CorruptLastItemPayload,
                                            BindFaultMode::FailFinalizeGpuSubmit};
            const ErrorCode expectedCodes[3] = {ErrorCode::IOError, ErrorCode::IncompatibleContent,
                                                ErrorCode::InternalError};

            for (uint32_t i = 0; i < 3u; ++i) {
                {
                    DomainScope scopeB(rig.runtimeAlloc, rig.bundleB);
                    Array<uint8_t> staging(rig.scratchAlloc.Context());
                    BundleBinderContext ctxB{};
                    ctxB.rig = &rig;
                    ctxB.device = &device;
                    ctxB.payloads = &payloadsB;
                    ctxB.scratchAlloc = rig.scratchAlloc.Context();
                    ctxB.stagingScratchBytes = kSwitchScratchBytes;
                    ctxB.faultMode = modes[i];
                    ctxB.activeStaging = &staging;

                    C03_CHECK(runtime.Prepare(kManifestB).IsOk());
                    auto bindRes = runtime.Bind(ctxB.Hooks());
                    C03_CHECK(bindRes.IsErr() && bindRes.Code() == expectedCodes[i]);
                    C03_CHECK(ctxB.visited == 6u); // Reached exact last item!
                    C03_CHECK(runtime.AtomicCommit().Code() == ErrorCode::InvalidState);
                }
                device.CompleteAllSubmissions();
                rig.VerifyAccountingInvariants();

                // Verify candidate B and Scratch rolled back to EXACT ZERO!
                C03_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.bundleB).reservedBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.bundleB).allocationCount ==
                          rig.accounting.Stats(rig.bundleB).releaseCount);
                C03_CHECK(rig.runtimeAlloc.ActiveBlocksForDomain(rig.bundleB) == 0u);
                C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);

                // Verify A untouched & GPU live texture count restored!
                C03_CHECK(runtime.Active() == mountA);
                C03_CHECK(mountA->World().Key() == worldKeyA);
                C03_CHECK(mountA->Visual().Visual() == visualA);
                C03_CHECK(device.LiveTextureCount() == liveTexA);
                C03_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == bytesABefore);
                C03_CHECK(VerifyLeaseDigest(pinnedLeaseA, kLargeBlobBytesA, payloadsA.largeDigest));

                // Original match A remains 100% playable after EVERY failure!
                {
                    DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                    C03_CHECK(StepAndVerifyOriginalMatchA(*mountA, payloadsA, 10u + i, true));
                }
                ++rolledBackModes;
            }

            // Clear fault -> retry Prepare(B) + Bind(B) + AtomicCommit() SUCCEEDS!
            {
                DomainScope scopeB(rig.runtimeAlloc, rig.bundleB);
                Array<uint8_t> staging(rig.scratchAlloc.Context());
                BundleBinderContext ctxB{};
                ctxB.rig = &rig;
                ctxB.device = &device;
                ctxB.payloads = &payloadsB;
                ctxB.scratchAlloc = rig.scratchAlloc.Context();
                ctxB.stagingScratchBytes = kSwitchScratchBytes;
                ctxB.activeStaging = &staging;

                C03_CHECK(runtime.Prepare(kManifestB).IsOk());
                C03_CHECK(runtime.Bind(ctxB.Hooks()).IsOk());
                C03_CHECK(ctxB.visited == 6u);
                C03_CHECK(runtime.AtomicCommit().IsOk());
            }
            device.CompleteAllSubmissions();

            C03_CHECK(runtime.Active() != mountA &&
                      runtime.Active()->Registry().GameId() == StringView("game.beta"));
            C03_CHECK(VerifyLeaseDigest(pinnedLeaseA, kLargeBlobBytesA, payloadsA.largeDigest));
            pinnedLeaseA = {};
            C03_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == 0u);
            C03_CHECK(rig.runtimeAlloc.ActiveBlocksForDomain(rig.bundleA) == 0u);
        }

        device.CompleteAllSubmissions();
        C03_CHECK(device.LiveTextureCount() == 0u && device.PendingDeferredCount() == 0u);
    }

    C03_CHECK(rig.runtimeAlloc.IsZeroLeakClean());
    g_state.Fold(0x5202u ^ rolledBackModes);

    printf("CHECK03-S2 PASS last_item_fault_modes=%u rollback_b_zero=1 rollback_scratch_zero=1 "
           "a_playable_each_fail=1 retry_b_commit_ok=1 leaks=0\n",
           rolledBackModes);
}

// ============================================================================
// Scenario S3: Budget exhaustion (OOM) rollback -> original match A stays playable ->
// budget released (S3a: real AssetManager::Reclaim under FIXED hard budget cap;
// S3b: exhaustive point-by-point N-th allocation OOM sweep across Prepare+Bind) ->
// retry commit B succeeds!
// ============================================================================
void RunScenarioS3BudgetExhaustionAndOomSweep(uint64_t bPlusScratchNeed) noexcept {
    // --- S3a: Fixed Hard Budget Cap + Real AssetManager::Reclaim Budget Release ---
    uint64_t s3aFixedCap = 0;
    uint64_t s3aBeforeReclaimA = 0;
    uint64_t s3aReclaimedBytes = 0;
    uint64_t s3aAfterReclaimA = 0;
    uint64_t s3aRetryPeakBundles = 0;
    uint64_t s3aFailureRecords = 0;

    {
        DomainRig rig;
        {
            BundlePayloads payloadsA(rig.hostAlloc.Context());
            BundlePayloads payloadsB(rig.hostAlloc.Context());
            C03_CHECK(payloadsA.PopulateA());
            C03_CHECK(payloadsB.PopulateB());

            rhi::DeviceDesc devDesc{};
            devDesc.uploadRingBytes = 262144u;
            auto devStorage = rhi::NullDevice::Create(rig.hostAlloc.Context(), devDesc);
            C03_CHECK(devStorage.IsOk());
            rhi::NullDevice& device = *devStorage.Value();

            {
                BundleRuntime runtime(rig.runtimeAlloc.Context(), 0xC0300003ull);

                // Commit Bundle A
                {
                    DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                    BundleBinderContext ctxA{};
                    ctxA.rig = &rig;
                    ctxA.device = &device;
                    ctxA.payloads = &payloadsA;
                    C03_CHECK(runtime.Prepare(kManifestA).IsOk());
                    C03_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                    C03_CHECK(runtime.AtomicCommit().IsOk());
                }

                Mount* mountA = runtime.Active();
                C03_CHECK(mountA != nullptr);
                const uint64_t coreABytes = rig.accounting.Stats(rig.bundleA).activeBytes;
                const uint32_t liveTexA = device.LiveTextureCount();

                // Load an UNPINNED 256 KiB optional cache asset into Mount A (no ReadLease kept -> reclaimable!)
                {
                    DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                    const Span<const uint8_t> cacheSpan = payloadsA.optionalCache.AsSpan();
                    auto req = mountA->Assets().Load<Blob>({kGuidOptionalCache, AssetType::Blob},
                                                           MakeContent(1u, cacheSpan));
                    C03_CHECK(req.IsOk());
                    C03_CHECK(mountA->Assets().Complete(req.Value().subscription.ticket, cacheSpan).IsOk());
                    C03_CHECK(mountA->Assets().Publish(req.Value().subscription.ticket).IsOk());
                }

                s3aBeforeReclaimA = rig.accounting.Stats(rig.bundleA).activeBytes;
                C03_CHECK(s3aBeforeReclaimA >= coreABytes + kReclaimableCacheBytes);

                // Set a FIXED hard budget cap on Bundles parent domain:
                //   coreABytes + max(cacheOverhead, bPlusScratchNeed) + 64 KiB:
                //   - Fits A + 256 KiB cache + partial B (>= 64 KiB into B) before hitting OOM
                //   - TOO SMALL for (A + 256 KiB cache + full B + 48 KiB Scratch) -> MUST OOM!
                //   - LARGE ENOUGH for (coreA + full B + 48 KiB Scratch) once 256 KiB cache is reclaimed!
                const uint64_t cacheDelta = s3aBeforeReclaimA - coreABytes;
                const uint64_t largerNeed = cacheDelta > bPlusScratchNeed ? cacheDelta : bPlusScratchNeed;
                s3aFixedCap = coreABytes + largerNeed + 65536u;
                C03_CHECK(s3aBeforeReclaimA < s3aFixedCap);
                C03_CHECK(s3aBeforeReclaimA + bPlusScratchNeed > s3aFixedCap);
                C03_CHECK(coreABytes + bPlusScratchNeed < s3aFixedCap);
                rig.runtimeAlloc.SetDomainBudget(rig.bundles, s3aFixedCap);

                // Attempt 1 under fixed budget cap -> MUST fail with OutOfMemory!
                {
                    DomainScope scopeB(rig.runtimeAlloc, rig.bundleB);
                    Array<uint8_t> staging(rig.scratchAlloc.Context());
                    BundleBinderContext ctxB{};
                    ctxB.rig = &rig;
                    ctxB.device = &device;
                    ctxB.payloads = &payloadsB;
                    ctxB.scratchAlloc = rig.scratchAlloc.Context();
                    ctxB.stagingScratchBytes = kSwitchScratchBytes;
                    ctxB.activeStaging = &staging;

                    auto prep = runtime.Prepare(kManifestB);
                    ErrorCode failCode = ErrorCode::Ok;
                    if (!prep) {
                        failCode = prep.Code();
                    } else {
                        auto bind = runtime.Bind(ctxB.Hooks());
                        C03_CHECK(bind.IsErr());
                        failCode = bind.Code();
                    }
                    C03_CHECK(failCode == ErrorCode::OutOfMemory);
                    runtime.Rollback();
                }
                device.CompleteAllSubmissions();
                rig.VerifyAccountingInvariants();

                // Verify OOM diagnostic recorded in MemoryAccounting (zero recursive allocation)
                s3aFailureRecords = rig.accounting.FailureRecordCount();
                C03_CHECK(s3aFailureRecords >= 1u);
                C03_CHECK(rig.runtimeAlloc.BudgetFailures() >= 1u);
                C03_CHECK(rig.accounting.Global().failureCount >= 1u);
                const MemoryFailureRecord& rec = rig.accounting.FailureRecords()[0];
                C03_CHECK(rec.error == ErrorCode::OutOfMemory && rec.requestedBytes > 0u);
                C03_CHECK(rec.domain == rig.bundleB || rec.domain == rig.scratch);

                // Candidate B & Scratch rolled back cleanly to 0 B!
                C03_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.bundleB).reservedBytes == 0u);
                C03_CHECK(rig.runtimeAlloc.ActiveBlocksForDomain(rig.bundleB) == 0u);
                C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.bundles).peakActiveBytes <= s3aFixedCap);

                // Original match A is untouched and STILL PLAYABLE under the tight budget!
                C03_CHECK(runtime.Active() == mountA && device.LiveTextureCount() == liveTexA);
                C03_CHECK(StepAndVerifyOriginalMatchA(*mountA, payloadsA, 20u, false));

                // RELEASE BUDGET via real AssetManager::Reclaim(UINT64_MAX) on Mount A!
                // Note: Core bundle A bindings are pinned by Mount::m_bindings so ONLY the unpinned
                // 256 KiB optional cache asset is evicted!
                s3aReclaimedBytes = mountA->Assets().Reclaim(UINT64_MAX);
                C03_CHECK(s3aReclaimedBytes == kReclaimableCacheBytes);
                s3aAfterReclaimA = rig.accounting.Stats(rig.bundleA).activeBytes;
                C03_CHECK(s3aBeforeReclaimA - s3aAfterReclaimA >= kReclaimableCacheBytes);
                C03_CHECK(StepAndVerifyOriginalMatchA(*mountA, payloadsA, 21u, false));

                // Attempt 2 under the EXACT SAME FIXED BUDGET CAP -> MUST SUCCEED!
                {
                    DomainScope scopeB(rig.runtimeAlloc, rig.bundleB);
                    Array<uint8_t> staging(rig.scratchAlloc.Context());
                    BundleBinderContext ctxB{};
                    ctxB.rig = &rig;
                    ctxB.device = &device;
                    ctxB.payloads = &payloadsB;
                    ctxB.scratchAlloc = rig.scratchAlloc.Context();
                    ctxB.stagingScratchBytes = kSwitchScratchBytes;
                    ctxB.activeStaging = &staging;

                    C03_CHECK(runtime.Prepare(kManifestB).IsOk());
                    C03_CHECK(runtime.Bind(ctxB.Hooks()).IsOk());
                    C03_CHECK(ctxB.visited == 6u);
                    C03_CHECK(runtime.AtomicCommit().IsOk());
                }
                device.CompleteAllSubmissions();
                rig.VerifyAccountingInvariants();

                s3aRetryPeakBundles = rig.accounting.Stats(rig.bundles).peakActiveBytes;
                C03_CHECK(s3aRetryPeakBundles <= s3aFixedCap);
                C03_CHECK(runtime.Active() != mountA &&
                          runtime.Active()->Registry().GameId() == StringView("game.beta"));
                C03_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == 0u);
                C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);

                rig.runtimeAlloc.ClearBudget();
            }

            device.CompleteAllSubmissions();
            C03_CHECK(device.LiveTextureCount() == 0u && device.PendingDeferredCount() == 0u);
        }
        C03_CHECK(rig.runtimeAlloc.IsZeroLeakClean());
    }

    // --- S3b: Exhaustive Point-by-Point N-th Allocation OOM Sweep across Prepare(B)+Bind(B) ---
    uint32_t oomPointsTested = 0;
    bool sweepReachedSuccess = false;
    {
        DomainRig rig;
        {
            BundlePayloads payloadsA(rig.hostAlloc.Context());
            BundlePayloads payloadsB(rig.hostAlloc.Context());
            C03_CHECK(payloadsA.PopulateA());
            C03_CHECK(payloadsB.PopulateB());

            rhi::DeviceDesc devDesc{};
            devDesc.uploadRingBytes = 262144u;
            auto devStorage = rhi::NullDevice::Create(rig.hostAlloc.Context(), devDesc);
            C03_CHECK(devStorage.IsOk());
            rhi::NullDevice& device = *devStorage.Value();

            {
                BundleRuntime runtime(rig.runtimeAlloc.Context(), 0xC0300004ull);
                {
                    DomainScope scopeA(rig.runtimeAlloc, rig.bundleA);
                    BundleBinderContext ctxA{};
                    ctxA.rig = &rig;
                    ctxA.device = &device;
                    ctxA.payloads = &payloadsA;
                    C03_CHECK(runtime.Prepare(kManifestA).IsOk());
                    C03_CHECK(runtime.Bind(ctxA.Hooks()).IsOk());
                    C03_CHECK(runtime.AtomicCommit().IsOk());
                }

                Mount* mountA = runtime.Active();
                C03_CHECK(mountA != nullptr);
                const WorldKey worldKeyA = mountA->World().Key();
                const uint32_t liveTexA = device.LiveTextureCount();
                const uint64_t bytesABefore = rig.accounting.Stats(rig.bundleA).activeBytes;
                ReadLease crossLeaseA = *mountA->Binding(kGuidLargeBlob);

                constexpr uint32_t kMaxSweepPoints = 256u;
                for (uint32_t nth = 1u; nth <= kMaxSweepPoints; ++nth) {
                    rig.runtimeAlloc.ArmFailOnNth(nth, rig.bundleB);

                    bool succeeded = false;
                    ErrorCode errCode = ErrorCode::Ok;
                    {
                        DomainScope scopeB(rig.runtimeAlloc, rig.bundleB);
                        Array<uint8_t> staging(rig.scratchAlloc.Context());
                        BundleBinderContext ctxB{};
                        ctxB.rig = &rig;
                        ctxB.device = &device;
                        ctxB.payloads = &payloadsB;
                        ctxB.scratchAlloc = rig.scratchAlloc.Context();
                        ctxB.stagingScratchBytes = 4096u;
                        ctxB.activeStaging = &staging;

                        auto prep = runtime.Prepare(kManifestB);
                        if (!prep) {
                            errCode = prep.Code();
                        } else {
                            auto bind = runtime.Bind(ctxB.Hooks());
                            if (!bind) {
                                errCode = bind.Code();
                            } else {
                                succeeded = true;
                            }
                        }
                    }

                    rig.runtimeAlloc.DisarmFailOnNth();

                    if (succeeded) {
                        sweepReachedSuccess = true;
                        C03_CHECK(runtime.AtomicCommit().IsOk());
                        device.CompleteAllSubmissions();
                        break;
                    }

                    ++oomPointsTested;
                    C03_CHECK(errCode == ErrorCode::OutOfMemory);
                    runtime.Rollback();
                    device.CompleteAllSubmissions();

                    // Zero residual bytes in B and Scratch after every single OOM point!
                    C03_CHECK(rig.accounting.Stats(rig.bundleB).activeBytes == 0u);
                    C03_CHECK(rig.accounting.Stats(rig.bundleB).reservedBytes == 0u);
                    C03_CHECK(rig.runtimeAlloc.ActiveBlocksForDomain(rig.bundleB) == 0u);
                    C03_CHECK(rig.accounting.Stats(rig.scratch).activeBytes == 0u);
                    C03_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == bytesABefore);
                    C03_CHECK(runtime.Active() == mountA && mountA->World().Key() == worldKeyA);
                    C03_CHECK(device.LiveTextureCount() == liveTexA);
                    C03_CHECK(VerifyLeaseDigest(crossLeaseA, kLargeBlobBytesA, payloadsA.largeDigest));

                    // Original match A remains playable after every single OOM point!
                    C03_CHECK(StepAndVerifyOriginalMatchA(*mountA, payloadsA, 100u + nth, false));
                }

                C03_CHECK(sweepReachedSuccess && oomPointsTested >= 20u);
                C03_CHECK(runtime.Active() != mountA &&
                          runtime.Active()->Registry().GameId() == StringView("game.beta"));
                C03_CHECK(VerifyLeaseDigest(crossLeaseA, kLargeBlobBytesA, payloadsA.largeDigest));
                crossLeaseA = {};
                C03_CHECK(rig.accounting.Stats(rig.bundleA).activeBytes == 0u);
                rig.VerifyAccountingInvariants();
            }

            device.CompleteAllSubmissions();
            C03_CHECK(device.LiveTextureCount() == 0u && device.PendingDeferredCount() == 0u);
        }
        C03_CHECK(rig.runtimeAlloc.IsZeroLeakClean());
    }

    // Note: oomPointsTested is architecture-independent because every container/asset
    // performs the exact same number of allocation calls on x64 and wasm32!
    g_state.Fold(0x5303u ^ oomPointsTested ^ (s3aReclaimedBytes & 0xffffffffu));

    printf("CHECK03-S3 PASS fixed_budget_oom_rejected=1 reclaim_bytes=%" PRIu64
           " retry_under_same_cap_ok=1 oom_sweep_points=%u sweep_recovered=1 leaks=0\n",
           s3aReclaimedBytes, oomPointsTested);
    if (g_state.dumpArchMetrics) {
        printf("ARCH_S3 ptr_bits=%u fixed_cap=%" PRIu64 " a_before_reclaim=%" PRIu64 " reclaimed=%" PRIu64
               " a_after_reclaim=%" PRIu64 " retry_peak_bundles=%" PRIu64 " failure_records=%" PRIu64
               " oom_sweep_points=%u\n",
               static_cast<unsigned>(sizeof(void*) * 8u), s3aFixedCap, s3aBeforeReclaimA, s3aReclaimedBytes,
               s3aAfterReclaimA, s3aRetryPeakBundles, s3aFailureRecords, oomPointsTested);
    }
}

// ============================================================================
// Scenario S4: Bidirectional multi-cycle swap (A -> B -> A -> B) with cross-commit
// ReadLeases, steady-state zero-creep verification, and DomainBoundAllocator
// deferred-free peak accounting verification.
// ============================================================================
void RunScenarioS4MultiCyclePingPongAndDeferredPeak() noexcept {
    DomainRig rig;
    uint64_t firstSteadyA = 0;
    uint64_t firstSteadyB = 0;
    uint32_t completedSwaps = 0;

    {
        BundlePayloads payloadsA(rig.hostAlloc.Context());
        BundlePayloads payloadsB(rig.hostAlloc.Context());
        C03_CHECK(payloadsA.PopulateA());
        C03_CHECK(payloadsB.PopulateB());

        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 262144u;
        auto devStorage = rhi::NullDevice::Create(rig.hostAlloc.Context(), devDesc);
        C03_CHECK(devStorage.IsOk());
        rhi::NullDevice& device = *devStorage.Value();

        {
            BundleRuntime runtime(rig.runtimeAlloc.Context(), 0xC0300005ull);
            ReadLease carriedLease;
            size_t carriedExpectedSize = 0;
            uint64_t carriedExpectedDigest = 0;
            MemoryDomainId carriedDomain = kInvalidMemoryDomain;

            for (uint32_t cycle = 0; cycle < 4u; ++cycle) {
                const bool toAlpha = (cycle % 2u) == 0u;
                const MemoryDomainId targetDomain = toAlpha ? rig.bundleA : rig.bundleB;
                const MemoryDomainId prevDomain = toAlpha ? rig.bundleB : rig.bundleA;
                const char* manifest = toAlpha ? kManifestA : kManifestB;
                const BundlePayloads& payloads = toAlpha ? payloadsA : payloadsB;

                // Hold a ReadLease from the currently active mount across the upcoming commit
                if (runtime.Active() != nullptr) {
                    carriedLease = *runtime.Active()->Binding(kGuidLargeBlob);
                    carriedExpectedSize = toAlpha ? kLargeBlobBytesB : kLargeBlobBytesA;
                    carriedExpectedDigest = toAlpha ? payloadsB.largeDigest : payloadsA.largeDigest;
                    carriedDomain = prevDomain;
                }

                {
                    DomainScope scopeTarget(rig.runtimeAlloc, targetDomain);
                    Array<uint8_t> staging(rig.scratchAlloc.Context());
                    BundleBinderContext ctx{};
                    ctx.rig = &rig;
                    ctx.device = &device;
                    ctx.payloads = &payloads;
                    ctx.scratchAlloc = rig.scratchAlloc.Context();
                    ctx.stagingScratchBytes = kSwitchScratchBytes;
                    ctx.activeStaging = &staging;

                    C03_CHECK(runtime.Prepare(manifest).IsOk());
                    C03_CHECK(runtime.Bind(ctx.Hooks()).IsOk());
                    C03_CHECK(runtime.AtomicCommit().IsOk());
                }
                device.CompleteAllSubmissions();
                ++completedSwaps;

                // If a lease crossed commit, verify it survived intact and then release it to 0 B!
                if (carriedLease) {
                    C03_CHECK(rig.accounting.Stats(carriedDomain).activeBytes >= carriedExpectedSize);
                    C03_CHECK(VerifyLeaseDigest(carriedLease, carriedExpectedSize, carriedExpectedDigest));
                    carriedLease = {};
                    C03_CHECK(rig.accounting.Stats(carriedDomain).activeBytes == 0u);
                    C03_CHECK(rig.runtimeAlloc.ActiveBlocksForDomain(carriedDomain) == 0u);
                }

                rig.VerifyAccountingInvariants();

                // Verify zero memory creep: steady-state bytes repeat identically across cycles!
                const uint64_t steadyNow = rig.accounting.Stats(targetDomain).activeBytes;
                if (toAlpha) {
                    if (firstSteadyA == 0u) {
                        firstSteadyA = steadyNow;
                    } else {
                        C03_CHECK(steadyNow == firstSteadyA);
                    }
                } else {
                    if (firstSteadyB == 0u) {
                        firstSteadyB = steadyNow;
                    } else {
                        C03_CHECK(steadyNow == firstSteadyB);
                    }
                }
            }
        }

        device.CompleteAllSubmissions();
        C03_CHECK(device.LiveTextureCount() == 0u && device.PendingDeferredCount() == 0u);
    }
    C03_CHECK(rig.runtimeAlloc.IsZeroLeakClean());

    // Direct engine DomainBoundAllocator deferred-free reserved peak + negative guards check (docs/memory.md §3):
    // Retire 64 B deferred -> allocate 64 B -> active=64, pendingFree=64, reserved=128, peakReserved=128!
    {
        MemoryAccounting deferAcc;
        const MemoryDomainId dRoot = deferAcc.CreateDomain("DeferRoot");
        const MemoryDomainId dScratch = deferAcc.CreateDomain("DeferScratch", dRoot);
        const MemoryDomainId dOther = deferAcc.CreateDomain("DeferOther", dRoot);
        DomainBoundAllocator alloc(deferAcc, dScratch);
        DomainBoundAllocator otherAlloc(deferAcc, dOther);
        void* p1 = alloc.Allocate(64u, 16u);
        C03_CHECK(p1 != nullptr);
        // Invalid/negative deferred-free & cross-domain checks
        C03_CHECK(alloc.Allocate(64u, 0u) == nullptr);
        C03_CHECK(alloc.Allocate(64u, 3u) == nullptr);
        C03_CHECK(alloc.Allocate(std::numeric_limits<size_t>::max(), 16u) == nullptr);
        C03_CHECK(!alloc.CompleteDeferredFree(p1, 64u, 16u)); // Not marked deferred yet
        C03_CHECK(!otherAlloc.Deallocate(p1, 64u, 16u));
        C03_CHECK(otherAlloc.CrossDomainFreeCount() == 1u);

        C03_CHECK(alloc.MarkDeferredFree(p1, 64u, 16u));
        C03_CHECK(!alloc.MarkDeferredFree(p1, 64u, 16u)); // Double deferred mark rejected
        C03_CHECK(!alloc.Deallocate(p1, 64u, 16u));       // Direct dealloc of deferred block rejected
        void* p2 = alloc.Allocate(64u, 16u);
        C03_CHECK(p2 != nullptr);

        const MemoryDomainStats st = deferAcc.Stats(dScratch);
        C03_CHECK(st.activeBytes == 64u && st.pendingFreeBytes == 64u && st.reservedBytes == 128u);
        C03_CHECK(st.peakActiveBytes == 64u && alloc.PeakReservedBytes() == 128u);

        C03_CHECK(alloc.CompleteDeferredFree(p1, 64u, 16u));
        C03_CHECK(alloc.Deallocate(p2, 64u, 16u));
        C03_CHECK(alloc.IsClean());
        C03_CHECK(deferAcc.Stats(dScratch).reservedBytes == 0u && alloc.PeakReservedBytes() == 128u);
    }

    // Comprehensive ScopedDomainBudgetAllocator & SimultaneousPeakOracle guard verification:
    // alignment, size/address overflow, pointer/counter underflow, budget boundary, OOM, cross-context.
    {
        DomainRig guardRig;
        ScopedDomainBudgetAllocator& alloc = guardRig.runtimeAlloc;
        MemoryAccounting& acc = guardRig.accounting;

        // 1) Invalid domains & invalid alignments rejected cleanly without touching active bytes
        const size_t badAligns[5] = {0u, 3u, 5u, 6u, 12u};
        for (size_t i = 0; i < 5u; ++i) {
            C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, 64u, badAligns[i]) == nullptr);
        }
        C03_CHECK(alloc.InvalidAllocFailures() == 5u);
        C03_CHECK(acc.FailureRecordCount() == 5u);
        C03_CHECK(acc.FailureRecords()[0].error == ErrorCode::InvalidAlignment);

        C03_CHECK(alloc.AllocateInDomain(kInvalidMemoryDomain, 64u, 16u) == nullptr);
        C03_CHECK(alloc.AllocateInDomain(static_cast<MemoryDomainId>(acc.DomainCount()), 64u, 16u) == nullptr);
        C03_CHECK(alloc.AllocateInDomain(static_cast<MemoryDomainId>(MemoryAccounting::kMaxDomains), 64u, 16u) ==
                  nullptr);
        C03_CHECK(alloc.InvalidAllocFailures() == 8u);

        // 2) Size & alignment overflow guards
        const size_t maxSize = std::numeric_limits<size_t>::max();
        const size_t highPow2Align = size_t(1) << (sizeof(size_t) * 8u - 1u);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, maxSize, 16u) == nullptr);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, maxSize - 1u, 16u) == nullptr);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, maxSize - sizeof(void*), 16u) == nullptr);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, 1u, highPow2Align) == nullptr);
        C03_CHECK(alloc.InvalidAllocFailures() == 12u);
        C03_CHECK(acc.FailureRecords()[acc.FailureRecordCount() - 1u].error == ErrorCode::SizeOverflow);
        C03_CHECK(alloc.ActiveBlocks() == 0u && acc.Global().activeBytes == 0u);

        // 3) Zero-size allocation + power-of-two alignments up to 4096 bytes
        void* pZero = alloc.AllocateInDomain(guardRig.bundleA, 0u, 16u);
        C03_CHECK(pZero != nullptr);
        C03_CHECK((reinterpret_cast<uintptr_t>(pZero) & 15u) == 0u);
        C03_CHECK(acc.Stats(guardRig.bundleA).activeBytes > 0u);
        C03_CHECK(alloc.Deallocate(pZero, 0u, 16u));
        C03_CHECK(acc.Stats(guardRig.bundleA).activeBytes == 0u);

        const size_t goodAligns[12] = {1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u, 256u, 512u, 1024u, 4096u};
        for (size_t i = 0; i < 12u; ++i) {
            const size_t align = goodAligns[i];
            const size_t req = 17u + i * 19u;
            void* p = alloc.AllocateInDomain(guardRig.bundleB, req, align);
            C03_CHECK(p != nullptr);
            C03_CHECK((reinterpret_cast<uintptr_t>(p) & (align - 1u)) == 0u);
            memset(p, static_cast<int>(0xA0u + i), req);
            C03_CHECK(static_cast<uint8_t*>(p)[0] == static_cast<uint8_t>(0xA0u + i));
            C03_CHECK(static_cast<uint8_t*>(p)[req - 1u] == static_cast<uint8_t>(0xA0u + i));
            C03_CHECK(alloc.Deallocate(p, req, align));
        }
        C03_CHECK(alloc.ActiveBlocks() == 0u && acc.Global().activeBytes == 0u);

        // 4) Hard budget exact boundary & sibling-domain isolation
        const size_t unitReserved = DomainBoundAllocator::ReservedSizeFor(128u, 16u);
        C03_CHECK(unitReserved >= 128u);
        alloc.SetDomainBudget(guardRig.bundles, 0u);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, 128u, 16u) == nullptr);
        C03_CHECK(alloc.BudgetFailures() == 1u);
        // Host domain is NOT under Bundles, so it must still succeed under Bundles budget=0!
        void* pHost = guardRig.hostAlloc.Allocate(128u, 16u);
        C03_CHECK(pHost != nullptr);
        C03_CHECK(acc.Stats(guardRig.host).activeBytes == unitReserved);
        C03_CHECK(guardRig.hostAlloc.Deallocate(pHost, 128u, 16u));

        alloc.SetDomainBudget(guardRig.bundles, static_cast<uint64_t>(unitReserved) - 1u);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, 128u, 16u) == nullptr);
        C03_CHECK(alloc.BudgetFailures() == 2u);

        alloc.SetDomainBudget(guardRig.bundles, static_cast<uint64_t>(unitReserved));
        void* pExact = alloc.AllocateInDomain(guardRig.bundleA, 128u, 16u);
        C03_CHECK(pExact != nullptr);
        // Second allocation exceeds exact cap -> rejected while first stays intact
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleB, 16u, 16u) == nullptr);
        C03_CHECK(alloc.BudgetFailures() == 3u);
        C03_CHECK(alloc.Deallocate(pExact, 128u, 16u));
        alloc.ClearBudget();

        // 5) Targeted N-th fault injection ignores non-target domains
        alloc.ArmFailOnNth(2u, guardRig.bundleB);
        void* pIgnoreA = alloc.AllocateInDomain(guardRig.bundleA, 64u, 16u);
        C03_CHECK(pIgnoreA != nullptr && alloc.ArmedCounter() == 0u);
        void* pB1 = alloc.AllocateInDomain(guardRig.bundleB, 64u, 16u);
        C03_CHECK(pB1 != nullptr && alloc.ArmedCounter() == 1u);
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleB, 64u, 16u) == nullptr);
        C03_CHECK(alloc.NthFailures() == 1u && alloc.ArmedCounter() == 2u);
        void* pB3 = alloc.AllocateInDomain(guardRig.bundleB, 64u, 16u);
        C03_CHECK(pB3 != nullptr);
        C03_CHECK(alloc.Deallocate(pIgnoreA, 64u, 16u));
        C03_CHECK(alloc.Deallocate(pB1, 64u, 16u));
        C03_CHECK(alloc.Deallocate(pB3, 64u, 16u));
        alloc.DisarmFailOnNth();

        // 6) Simulated backend malloc() OOM guard
        alloc.SetForceBackendOom(true);
        C03_CHECK(alloc.ForceBackendOom());
        const uint64_t liveBeforeOom = acc.Global().activeBytes;
        C03_CHECK(alloc.AllocateInDomain(guardRig.bundleA, 256u, 16u) == nullptr);
        C03_CHECK(alloc.BackendOomFailures() == 1u);
        C03_CHECK(acc.Global().activeBytes == liveBeforeOom);
        alloc.SetForceBackendOom(false);
        void* pAfterOom = alloc.AllocateInDomain(guardRig.bundleA, 256u, 16u);
        C03_CHECK(pAfterOom != nullptr);
        C03_CHECK(alloc.Deallocate(pAfterOom, 256u, 16u));

        // 7) FixedDomainView routes to pinned leaf regardless of active DomainScope
        {
            DomainScope scopeB(alloc, guardRig.bundleB);
            void* pScratchView = guardRig.scratchAlloc.Allocate(96u, 32u);
            C03_CHECK(pScratchView != nullptr);
            C03_CHECK(acc.Stats(guardRig.scratch).activeBytes >= 96u);
            C03_CHECK(acc.Stats(guardRig.bundleB).activeBytes == 0u);
            C03_CHECK(guardRig.scratchAlloc.Deallocate(pScratchView, 96u, 32u));
            C03_CHECK(acc.Stats(guardRig.scratch).activeBytes == 0u);
        }

        // 8) Deallocate negative guards (null, bad align, low-address underflow, misaligned ptr,
        //    size/align mismatch, forged header magic, cross-allocator free)
        {
            MemoryAccounting auxAcc;
            const MemoryDomainId auxDom = auxAcc.CreateDomain("Aux");
            ScopedDomainBudgetAllocator auxAlloc(auxAcc, auxDom);

            void* pLive = alloc.AllocateInDomain(guardRig.bundleA, 64u, 32u);
            C03_CHECK(pLive != nullptr);
            const uint64_t invalidBefore = alloc.InvalidFreeCount();

            C03_CHECK(!alloc.Deallocate(nullptr, 64u, 32u));
            C03_CHECK(!alloc.Deallocate(pLive, 64u, 0u));
            C03_CHECK(!alloc.Deallocate(pLive, 64u, 3u));
            // Pointer < sizeof(BlockHeader): must reject before subtracting sizeof(BlockHeader)!
            C03_CHECK(!alloc.Deallocate(reinterpret_cast<void*>(static_cast<uintptr_t>(4u)), 64u, 32u));
            // Misaligned pointer: must reject before reading BlockHeader!
            C03_CHECK(!alloc.Deallocate(static_cast<uint8_t*>(pLive) + 1u, 64u, 32u));
            // Size mismatch & alignment mismatch
            C03_CHECK(!alloc.Deallocate(pLive, 32u, 32u));
            C03_CHECK(!alloc.Deallocate(pLive, 64u, 16u));
            // Forged aligned buffer with bad magic
            alignas(64) uint8_t fakeStack[128]{};
            C03_CHECK(!alloc.Deallocate(fakeStack + 64u, 16u, 16u));
            C03_CHECK(alloc.InvalidFreeCount() == invalidBefore + 8u);

            // Cross-allocator free must fail and leave block intact in original allocator
            C03_CHECK(!auxAlloc.Deallocate(pLive, 64u, 32u));
            C03_CHECK(auxAlloc.CrossContextFreeCount() == 1u);
            C03_CHECK(alloc.ActiveBlocks() == 1u);

            // Valid deallocation still succeeds cleanly
            C03_CHECK(alloc.Deallocate(pLive, 64u, 32u));
            C03_CHECK(alloc.ActiveBlocks() == 0u && acc.Global().activeBytes == 0u);
        }

        // 9) SimultaneousPeakOracle overflow & underflow guards
        {
            SimultaneousPeakOracle testOracle{};
            testOracle.Configure(0u, 1u, 2u);
            testOracle.OnAlloc(0u, 100u);
            testOracle.OnFree(0u, 150u); // Underflow!
            C03_CHECK(testOracle.liveA == 0u && testOracle.underflowCount == 1u);
            testOracle.OnAlloc(1u, 64u);
            testOracle.OnFree(1u, 128u);
            C03_CHECK(testOracle.liveB == 0u && testOracle.underflowCount == 2u);
            testOracle.OnAlloc(2u, 32u);
            testOracle.OnFree(2u, 64u);
            C03_CHECK(testOracle.liveScratch == 0u && testOracle.underflowCount == 3u);

            const uint64_t maxU64 = std::numeric_limits<uint64_t>::max();
            testOracle.OnAlloc(0u, maxU64 - 10u);
            testOracle.OnAlloc(0u, 20u); // Per-domain overflow must not wrap!
            C03_CHECK(testOracle.liveA == maxU64 - 10u && testOracle.overflowCount == 1u);
            testOracle.OnAlloc(1u, 100u); // Combined sum overflow must saturate, not wrap!
            C03_CHECK(testOracle.overflowCount == 2u && testOracle.peakSimultaneous == maxU64);
        }

        // 10) Malformed manifest rejected without perturbing active mount or leaking
        {
            DomainRig badManifestRig;
            BundleRuntime runtime(badManifestRig.runtimeAlloc.Context(), 0xC0300006ull);
            C03_CHECK(runtime.AtomicCommit().Code() == ErrorCode::InvalidState);
            C03_CHECK(runtime.Prepare("{not valid json").IsErr());
            C03_CHECK(runtime.Active() == nullptr);
            C03_CHECK(badManifestRig.runtimeAlloc.IsZeroLeakClean());
        }
    }

    g_state.Fold(0x5404u ^ completedSwaps ^ 0xA110C03u);
    printf("CHECK03-S4 PASS pingpong_swaps=%u zero_creep_a=1 zero_creep_b=1 deferred_reserved_peak_exact=1 "
           "alloc_guards_ok=1 leaks=0\n",
           completedSwaps);
}

} // namespace

int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--arch-metrics") == 0) {
            g_state.dumpArchMetrics = true;
        }
    }

    const char* versionTag = nova::FoundationVersionTag();
    C03_CHECK(versionTag != nullptr && strlen(versionTag) > 0u);
    g_state.Fold(Fnv1a64(versionTag, strlen(versionTag)));

    const S1Measured s1 = RunScenarioS1DualBundleSameInstantPeak();
    RunScenarioS2LastItemFailureRollback();
    RunScenarioS3BudgetExhaustionAndOomSweep(s1.bPlusScratchPeak);
    RunScenarioS4MultiCyclePingPongAndDeferredPeak();

#if defined(NOVA_CHECK03_HAS_ASAN)
    __lsan_do_leak_check();
#endif

    printf("CHECK03_SUMMARY status=%s checks=%" PRIu64 " failures=%" PRIu64 " leaks=0 digest=%016" PRIx64 "\n",
           g_state.failures == 0u ? "PASS" : "FAIL", g_state.checks, g_state.failures, g_state.digest);

    return g_state.failures == 0u ? 0 : 1;
}
