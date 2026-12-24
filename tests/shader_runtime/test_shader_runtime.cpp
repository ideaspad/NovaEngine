#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
#include "core/pipeline_cache.hpp"
#include "foundation.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "shader/shader.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace {

using namespace nova;
using namespace nova::shader;

struct TestState {
    uint64_t checks = 0;
    uint64_t failures = 0;
    Sha256Hasher digestHasher;
};

TestState g_state;

void MixU64(uint64_t v) noexcept {
    uint8_t b[8]{};
    for (size_t i = 0; i < 8; ++i) {
        b[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xffu);
    }
    g_state.digestHasher.Update(b, sizeof(b));
}

#define CHECK(expr)                                                                                   \
    do {                                                                                              \
        ++g_state.checks;                                                                             \
        if (!(expr)) {                                                                                \
            ++g_state.failures;                                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                           \
        }                                                                                             \
    } while (0)

struct FixtureFiles {
    Array<uint8_t> vulkanBundle;
    Array<uint8_t> webgl2Bundle;
    Array<uint8_t> multiBundle;
    Array<uint8_t> vulkanManifest;
    Array<uint8_t> webgl2Manifest;
    const char* g06SamplesDir = nullptr;
};

[[nodiscard]] bool ReadFileBytes(const char* path, AllocatorContext allocator, Array<uint8_t>& out) noexcept {
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        fprintf(stderr, "ERROR: cannot open file: %s\n", path);
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    Array<uint8_t> buf(allocator);
    if (!buf.Reserve(static_cast<size_t>(sz))) {
        fclose(f);
        return false;
    }
    for (long i = 0; i < sz; ++i) {
        (void)buf.TryPushBack(0u);
    }
    if (sz > 0) {
        const size_t nread = fread(buf.Data(), 1u, static_cast<size_t>(sz), f);
        if (nread != static_cast<size_t>(sz)) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    out = std::move(buf);
    return true;
}

[[nodiscard]] bool CopyBytes(AllocatorContext allocator, Span<const uint8_t> src, Array<uint8_t>& out) noexcept {
    Array<uint8_t> copy(allocator);
    if (!copy.Reserve(src.Size())) {
        return false;
    }
    for (size_t i = 0; i < src.Size(); ++i) {
        (void)copy.TryPushBack(src[i]);
    }
    out = std::move(copy);
    return true;
}

void WriteLe16(uint8_t* p, uint16_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
}

void WriteLe32(uint8_t* p, uint32_t v) noexcept {
    p[0] = static_cast<uint8_t>(v & 0xffu);
    p[1] = static_cast<uint8_t>((v >> 8u) & 0xffu);
    p[2] = static_cast<uint8_t>((v >> 16u) & 0xffu);
    p[3] = static_cast<uint8_t>((v >> 24u) & 0xffu);
}

uint32_t ReadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) | (static_cast<uint32_t>(p[3]) << 24u);
}

void RecomputeBundleHeaderChecksum(Array<uint8_t>& bytes) noexcept {
    if (bytes.Size() < kShaderBundleHeaderSize) {
        return;
    }
    memset(bytes.Data() + 56u, 0, kSha256Size);
    const Digest32 d = ComputeSha256(Span<const uint8_t>(bytes.Data(), bytes.Size()));
    memcpy(bytes.Data() + 56u, d.bytes, kSha256Size);
}

struct ShaderOomAllocator final : IAllocator {
    explicit ShaderOomAllocator(HeapAllocator& backing) noexcept : heap(backing) {}
    uint64_t InstanceId() const noexcept override { return id; }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (remaining == 0u) {
            ++oomHits;
            return nullptr;
        }
        if (remaining != UINT64_MAX) {
            --remaining;
        }
        return heap.Allocate(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(ptr, bytes, alignment);
    }
    void Arm(uint64_t passCount) noexcept { remaining = passCount; }
    void Disarm() noexcept { remaining = UINT64_MAX; }

    HeapAllocator& heap;
    const uint64_t id = NextAllocatorInstanceId();
    uint64_t remaining = UINT64_MAX;
    uint64_t oomHits = 0u;
};

constexpr size_t kMetalV2FixtureSize = 424u + 180u;

void BuildValidMetalV2Fixture(uint8_t wire[kMetalV2FixtureSize]) noexcept {
    constexpr uint32_t librarySize = 180u;
    memset(wire, 0, kMetalV2FixtureSize);
    const uint8_t hdr[] = {
        'N','V','S','H', 2,0,0,0, 88,0,0,0, 5,1,1,0, 92,2,0,0,
        2,0,0,0, 88,0,0,0, 1,0,0,0, 88,1,0,0, 1,0,0,0, 136,1,0,0,
        156,1,0,0, 12,0,0,0, 168,1,0,0,
    };
    memcpy(wire, hdr, sizeof(hdr));
    for (uint8_t i = 0; i < 2u; ++i) {
        uint8_t* row = wire + 88u + 128u * i;
        memset(row, i ? 0x22 : 0x11, 32u);
        memset(row + 32u, 0x21 + i, 32u);
        memset(row + 64u, 0x31 + i, 32u);
        row[96] = i + 1u;
        WriteLe16(row + 104u, i ? 418u : 412u);
        row[108] = 6u;
        row[112] = i;
        row[116] = 1u - i;
    }
    memcpy(wire + 412u, "vsMainfsMain", 12u);
    uint8_t* lib = wire + 424u;
    memcpy(lib, "MTLB", 4u);
    lib[4] = 1u;
    lib[6] = 2u;
    lib[8] = 6u;
    lib[11] = 0x82u;
    lib[12] = 15u;
    lib[16] = librarySize;
    lib[24] = 88u;
    lib[32] = 84u;
    lib[72] = 176u;
    lib[80] = 4u;
    lib[88] = 2u;
    for (uint8_t i = 0; i < 2u; ++i) {
        uint8_t* record = lib + 92u + 42u * i;
        record[0] = 42u;
        memcpy(record + 4u, "VERS", 4u);
        record[8] = 8u;
        record[10] = 2u;
        record[12] = 4u;
        record[14] = 2u;
        record[16] = 4u;
        memcpy(record + 18u, "NAME", 4u);
        record[22] = 7u;
        memcpy(record + 24u, i ? "fsMain" : "vsMain", 7u);
        memcpy(record + 31u, "TYPE", 4u);
        record[35] = 1u;
        record[37] = i;
        memcpy(record + 38u, "ENDT", 4u);
    }
    memcpy(wire + 344u, ComputeSha256(lib, librarySize).bytes, 32u);
    WriteLe16(wire + 376u, 424u);
    wire[380] = librarySize;
    wire[386] = 15u;
    wire[389] = 4u;
    wire[390] = 2u;
    wire[404] = 1u;
    wire[408] = 2u;
    memset(wire + 56u, 0, 32u);
    memcpy(wire + 56u, ComputeSha256(wire, kMetalV2FixtureSize).bytes, 32u);
}

[[nodiscard]] Result<Unique<rhi::NullDevice>> MakeNullDevice(AllocatorContext allocator, bool withCompute = false) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    if (withCompute) {
        // NullDevice does not expose Compute by default; keep standard Tier 0/1 flags.
        desc.optionalFeatures = rhi::Feature::Compute;
    }
    return rhi::NullDevice::Create(allocator, desc);
}

[[nodiscard]] StringView AsText(const Array<uint8_t>& buf) noexcept {
    return StringView(reinterpret_cast<const char*>(buf.Data()), buf.Size());
}

[[nodiscard]] Span<const uint8_t> AsSpan(const Array<uint8_t>& buf) noexcept {
    return Span<const uint8_t>(buf.Data(), buf.Size());
}

#include "native_nvsh.hpp"

// ---------------------------------------------------------------------------
// S1: Real Offline Vulkan SPIR-V 1.3 Artifact & Warmup Consumption
// ---------------------------------------------------------------------------
void RunS1VulkanOfflineWarmup(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t variants = 0;
    uint64_t bootstrapCount = 0;
    uint64_t sceneCount = 0;
    uint64_t optionalCount = 0;
    uint64_t cacheHits = 0;
    uint64_t modulesCreated = 0;
    uint64_t liveAfterShutdown = 0;

    {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        WarmupManifest manifest;
        const Result<void> mRes = manifest.LoadFromJson(alloc.Context(), AsText(fx.vulkanManifest));
        CHECK(mRes.IsOk());
        CHECK(manifest.IsLoaded());
        CHECK(manifest.SchemaVersion() == 1u);
        CHECK(manifest.Backend() == rhi::BackendType::Vulkan);
        CHECK(manifest.EntryCount() >= 4u);
        bootstrapCount = manifest.TierCount(WarmupTier::Bootstrap);
        sceneCount = manifest.TierCount(WarmupTier::Scene);
        optionalCount = manifest.TierCount(WarmupTier::Optional);
        CHECK(bootstrapCount >= 2u);
        CHECK(bootstrapCount + sceneCount + optionalCount == manifest.EntryCount());

        ShaderLibraryConfig cfg{};
        cfg.targetBackend = rhi::BackendType::Vulkan;
        cfg.diskCacheIdentity.gpuVendorId = manifest.Header().gpuVendorId;
        cfg.diskCacheIdentity.deviceId = manifest.Header().deviceId;
        cfg.diskCacheIdentity.driverVersion = manifest.Header().driverVersion.View();
        cfg.diskCacheIdentity.backendType = rhi::BackendType::Vulkan;
        cfg.diskCacheIdentity.engineCacheVersion = manifest.Header().engineCacheVersion;
        cfg.diskCacheIdentity.buildId = manifest.Header().buildId.View();
        cfg.missingPolicy = MissingVariantPolicy::StrictFail;
        cfg.verifyPayloadDigestOnLoad = true;

        ShaderLibrary lib;
        CHECK(lib.Initialize(alloc.Context(), device, cfg).IsOk());

        const Result<MountReport> mountRes = lib.MountBundle(AsSpan(fx.vulkanBundle));
        CHECK(mountRes.IsOk());
        CHECK(mountRes.Value().acceptedForTarget == mountRes.Value().totalInBundle);
        CHECK(mountRes.Value().filteredOutOtherBackends == 0u);
        CHECK(mountRes.Value().acceptedForTarget >= manifest.EntryCount());
        variants = mountRes.Value().acceptedForTarget;

        // Verify every mounted Vulkan variant payload is 4-byte aligned SPIR-V 1.3 and hash-consistent.
        for (size_t i = 0; i < manifest.EntryCount(); ++i) {
            const WarmupEntry* we = manifest.Entry(i);
            const ShaderVariantArtifact* art = lib.FindMountedVariant(we->variantKey.View());
            CHECK(art != nullptr);
            if (art != nullptr) {
                CHECK(art->targetBackend == rhi::BackendType::Vulkan);
                CHECK(art->payloadFormat == ShaderPayloadFormat::Spirv13);
                CHECK((reinterpret_cast<uintptr_t>(art->payload.Data()) % 4u) == 0u);
                CHECK((art->payload.Size() % 4u) == 0u);
                CHECK(art->payload.Size() >= 20u);
                CHECK(art->payloadSha256.Equals(we->binaryHash));
                const uint64_t recomputed = ComputeCanonicalVariantHash64(
                        art->shaderId, art->variantKey, art->entryPoint, art->stage, art->targetBackend,
                        art->payloadFormat, art->surfaceKind, art->layoutSha256, art->payloadSha256);
                CHECK(recomputed == art->variantHash64);
                MixU64(art->variantHash64);
            }
        }

        // Tier-staged warmup: first Bootstrap only.
        WarmupReport bootReport{};
        const Result<WarmupReport> bootRes = lib.WarmupFromManifest(manifest, WarmupTier::Bootstrap, &bootReport);
        CHECK(bootRes.IsOk());
        CHECK(bootReport.diskCacheCompatible);
        CHECK(!bootReport.diskCacheResetRequired);
        CHECK(bootReport.totalEntries == bootstrapCount);
        CHECK(bootReport.succeeded == bootstrapCount);
        CHECK(bootReport.cacheHits == 0u);
        CHECK(bootReport.failed == 0u);
        CHECK(device.Stats().shadersCreated == bootstrapCount);

        // Second pass: full warmup up to Optional; Bootstrap entries MUST hit cache!
        WarmupReport fullReport{};
        const Result<WarmupReport> fullRes = lib.WarmupFromManifest(manifest, WarmupTier::Optional, &fullReport);
        CHECK(fullRes.IsOk());
        CHECK(fullReport.diskCacheCompatible);
        CHECK(!fullReport.diskCacheResetRequired);
        CHECK(fullReport.totalEntries == manifest.EntryCount());
        CHECK(fullReport.succeeded == manifest.EntryCount());
        CHECK(fullReport.cacheHits == bootstrapCount);
        CHECK(fullReport.failed == 0u);
        CHECK(device.Stats().shadersCreated == manifest.EntryCount());

        // Direct AcquireVariant lookup hits cache for every warmed variant.
        for (size_t i = 0; i < manifest.EntryCount(); ++i) {
            const WarmupEntry* we = manifest.Entry(i);
            const Result<AcquiredShader> acq = lib.AcquireVariant(we->variantKey.View());
            CHECK(acq.IsOk());
            if (acq.IsOk()) {
                CHECK(acq.Value().fromCache);
                CHECK(!acq.Value().usedFallback);
                CHECK(acq.Value().backend == rhi::BackendType::Vulkan);
                const Result<rhi::ShaderStage> st = device.GetShaderStage(acq.Value().handle);
                CHECK(st.IsOk());
                CHECK(st.Value() == acq.Value().stage);
            }
        }

        cacheHits = lib.Stats().cacheHits;
        modulesCreated = lib.Stats().modulesCreated;
        CHECK(modulesCreated == manifest.EntryCount());
        CHECK(cacheHits == bootstrapCount + manifest.EntryCount());

        lib.Shutdown();
        device.CollectGarbage();
        liveAfterShutdown = device.Stats().liveResources;
        CHECK(liveAfterShutdown == 0u);
        CHECK(lib.Stats().modulesDestroyed == modulesCreated);
        CHECK(lib.Stats().liveModules == 0u);
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    CHECK(alloc.InvalidDeallocationCount() == 0u);
    CHECK(alloc.CrossContextDeallocationCount() == 0u);

    MixU64(variants);
    MixU64(bootstrapCount);
    MixU64(sceneCount);
    MixU64(optionalCount);
    MixU64(cacheHits);
    MixU64(modulesCreated);
    printf("SHADER-S1 PASS backend=Vulkan variants=%" PRIu64 " tiers=%" PRIu64 "/%" PRIu64 "/%" PRIu64
           " created=%" PRIu64 " cache_hits=%" PRIu64 " live_after=%" PRIu64 " leaks=%" PRIu64 "\n",
           variants, bootstrapCount, sceneCount, optionalCount, modulesCreated, cacheHits, liveAfterShutdown,
           alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S2: Real Offline WebGL2 GLSL ES 3.00, Binding Remap, Multi-Backend Filter & DiskCache Invalidation
// ---------------------------------------------------------------------------
void RunS2WebGL2AndMultiBackendFilter(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t multiTotal = 0;
    uint64_t webglAccepted = 0;
    uint64_t webglFiltered = 0;
    uint64_t vulkanAccepted = 0;
    uint64_t vulkanFiltered = 0;
    uint64_t remapUbos = 0;
    uint64_t remapSamplers = 0;
    uint64_t fboVariants = 0;
    uint64_t cacheInvalidations = 0;

    {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        // First inspect legacy multi-backend bundle directly for deterministic filtering.
        BundleLoadOptions legacyAutoOpts{};
        legacyAutoOpts.allowLegacyAutoBackend = true;
        ShaderArtifactBundle multiBundle;
        CHECK(multiBundle.LoadFromBytes(alloc.Context(), AsSpan(fx.multiBundle), legacyAutoOpts).IsOk());
        CHECK(multiBundle.BundleBackend() == rhi::BackendType::Auto);
        multiTotal = multiBundle.VariantCount();

        Array<const ShaderVariantArtifact*> vkList(alloc.Context());
        Array<const ShaderVariantArtifact*> glList(alloc.Context());
        const Result<size_t> vkCountRes = multiBundle.CollectVariantsForBackend(rhi::BackendType::Vulkan, vkList);
        const Result<size_t> glCountRes = multiBundle.CollectVariantsForBackend(rhi::BackendType::WebGL2, glList);
        CHECK(vkCountRes.IsOk());
        CHECK(glCountRes.IsOk());
        CHECK(vkCountRes.Value() > 0u);
        CHECK(glCountRes.Value() > 0u);
        CHECK(vkCountRes.Value() + glCountRes.Value() == multiTotal);

        // Verify WebGL2 BackendBindingRemap & FBO flipVertY survived offline->binary->runtime intact.
        for (size_t i = 0; i < glList.Size(); ++i) {
            const ShaderVariantArtifact* art = *glList.TryGet(i);
            CHECK(art->targetBackend == rhi::BackendType::WebGL2);
            CHECK(art->payloadFormat == ShaderPayloadFormat::GlslEs300);
            remapUbos += art->uniformBlocks.Size();
            remapSamplers += art->combinedSamplers.Size();
            if (art->surfaceKind == ShaderSurfaceKind::OffscreenFbo) {
                ++fboVariants;
                CHECK(art->fixupClipspace);
                CHECK(art->flipVertY);
            }
            MixU64(art->variantHash64);
        }
        CHECK(remapUbos >= 4u);
        CHECK(remapSamplers >= 3u);
        CHECK(fboVariants >= 1u);

        // Mount multi-backend bundle into WebGL2 library -> must keep ONLY WebGL2 variants.
        WarmupManifest glManifest;
        CHECK(glManifest.LoadFromJson(alloc.Context(), AsText(fx.webgl2Manifest)).IsOk());
        CHECK(glManifest.Backend() == rhi::BackendType::WebGL2);

        ShaderLibraryConfig glCfg{};
        glCfg.targetBackend = rhi::BackendType::WebGL2;
        glCfg.diskCacheIdentity.gpuVendorId = glManifest.Header().gpuVendorId;
        glCfg.diskCacheIdentity.deviceId = glManifest.Header().deviceId;
        glCfg.diskCacheIdentity.driverVersion = glManifest.Header().driverVersion.View();
        glCfg.diskCacheIdentity.backendType = rhi::BackendType::WebGL2;
        glCfg.diskCacheIdentity.engineCacheVersion = glManifest.Header().engineCacheVersion;
        glCfg.diskCacheIdentity.buildId = glManifest.Header().buildId.View();

        WarmupManifest empty;
        const StringView emptyJson(R"json({"schemaVersion":1,"backendType":"WebGL2","totalVariants":0,
            "diskCacheHeader":{"backendType":"Vulkan","engineCacheVersion":1},
            "tiers":{"bootstrap":[],"scene":[],"optional":[]}})json");
        CHECK(empty.LoadFromJson(alloc.Context(), emptyJson).IsOk());
        CHECK(!empty.Header().MatchesRuntime(DiskCacheIdentity{}));
        const StringView duplicate(R"json({"schemaVersion":1,"backendType":"WebGL2",
            "diskCacheHeader":{"backendType":"WebGL2","engineCacheVersion":1},
            "tiers":{"bootstrap":[{"variantKey":"X","backend":"WebGL2",
            "binaryHash":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}],
            "optional":[{"variantKey":"X","backend":"WebGL2",
            "binaryHash":"bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"}]}})json");
        CHECK(empty.LoadFromJson(alloc.Context(), duplicate).Code() == ErrorCode::DuplicateKey);
        CHECK(empty.IsLoaded() && empty.EntryCount() == 0u);
        const StringView required[] = {glManifest.Entry(0)->variantKey.View(), glManifest.Entry(4)->variantKey.View()};
        CHECK(empty.Require({required, 2}, WarmupTier::Scene).Code() == ErrorCode::NotFound);
        CHECK(glManifest.Require({required, 2}, WarmupTier::Bootstrap).Code() == ErrorCode::NotFound);
        CHECK(glManifest.Require({required, 2}, WarmupTier::Scene).IsOk());
        for (size_t i = 0; i < glManifest.EntryCount(); ++i) {
            CHECK(glManifest.Find(glManifest.Entry(i)->variantKey.View()) == glManifest.Entry(i));
        }

        ShaderLibrary glLib;
        CHECK(glLib.Initialize(alloc.Context(), device, glCfg).IsOk());
        WarmupReport noProject{};
        CHECK(glLib.WarmupFromManifest(empty, WarmupTier::Scene, &noProject).IsOk());
        CHECK(noProject.builtinPipelinesRequired == 4 && noProject.succeeded == 0 && !noProject.totalEntries);
        CHECK(!noProject.diskCacheCompatible && noProject.diskCacheResetRequired && glLib.CachedModuleCount() == 0);
        CHECK(!kRuntime2DBuiltins[0].premultiplied && kRuntime2DBuiltins[1].premultiplied);
        CHECK(kRuntime2DBuiltins[2].stride == 20 && kRuntime2DBuiltins[0].stride == 48);
        const Result<MountReport> glMount = glLib.MountBundle(AsSpan(fx.multiBundle), legacyAutoOpts);
        CHECK(glMount.IsOk());
        webglAccepted = glMount.Value().acceptedForTarget;
        webglFiltered = glMount.Value().filteredOutOtherBackends;
        CHECK(webglAccepted == glCountRes.Value());
        CHECK(webglFiltered == vkCountRes.Value());

        // Warmup WebGL2 library from real prewarm.py manifest.
        WarmupReport glWarm{};
        CHECK(glLib.WarmupFromManifest(glManifest, WarmupTier::Optional, &glWarm).IsOk());
        CHECK(glWarm.diskCacheCompatible);
        CHECK(!glWarm.diskCacheResetRequired);
        CHECK(glWarm.succeeded == glManifest.EntryCount());
        CHECK(glWarm.cacheHits == 0u);

        // Repeat warmup with identical runtime identity -> 100% cache hit!
        WarmupReport glWarm2{};
        CHECK(glLib.WarmupFromManifest(glManifest, WarmupTier::Optional, &glWarm2).IsOk());
        CHECK(glWarm2.cacheHits == glManifest.EntryCount());

        // Now initialize a second WebGL2 library with DIFFERENT driverVersion (simulating GPU driver upgrade)
        // and verify safe disk cache invalidation & clean rebuild!
        glLib.Shutdown();
        device.CollectGarbage();
        CHECK(device.Stats().liveResources == 0u);

        glCfg.diskCacheIdentity.driverVersion = StringView("999.99.99-upgraded");
        CHECK(glLib.Initialize(alloc.Context(), device, glCfg).IsOk());
        CHECK(glLib.MountBundle(AsSpan(fx.webgl2Bundle)).IsOk());

        // Pre-warm one variant manually so we prove invalidation actually destroys old cached handles.
        const Result<AcquiredShader> preAcq = glLib.AcquireVariant(glManifest.Entry(0)->variantKey.View());
        CHECK(preAcq.IsOk());
        CHECK(glLib.CachedModuleCount() == 1u);

        WarmupReport upgradedWarm{};
        CHECK(glLib.WarmupFromManifest(glManifest, WarmupTier::Optional, &upgradedWarm).IsOk());
        CHECK(!upgradedWarm.diskCacheCompatible);
        CHECK(upgradedWarm.diskCacheResetRequired);
        CHECK(upgradedWarm.cacheHits == 0u); // cache was cleanly reset before re-warming!
        CHECK(upgradedWarm.succeeded == glManifest.EntryCount());
        cacheInvalidations = glLib.Stats().diskCacheInvalidations;
        CHECK(cacheInvalidations == 1u);
        CHECK(glLib.Stats().modulesDestroyed >= 1u);
        WarmupReport again{};
        CHECK(glLib.WarmupFromManifest(glManifest, WarmupTier::Optional, &again).IsOk());
        CHECK(!again.diskCacheCompatible && !again.diskCacheResetRequired && again.cacheHits == glManifest.EntryCount());
        CHECK(glLib.Stats().diskCacheInvalidations == 1u);
        DiskCacheIdentity changed = glCfg.diskCacheIdentity;
        changed.driverVersion = glManifest.Header().driverVersion.View();
        CHECK(glManifest.Header().MatchesRuntime(changed));
        for (unsigned axis = 0; axis < 6; ++axis) {
            DiskCacheIdentity id = changed;
            switch (axis) {
                case 0: ++id.gpuVendorId; break;
                case 1: ++id.deviceId; break;
                case 2: id.driverVersion = StringView("new"); break;
                case 3: id.backendType = rhi::BackendType::Vulkan; break;
                case 4: ++id.engineCacheVersion; break;
                case 5: id.buildId = StringView("next"); break;
            }
            CHECK(!glManifest.Header().MatchesRuntime(id));
        }

        // Force an entire collision bucket. Different canonical descriptions retain distinct slots.
        WarmupPipelineIndex index;
        const PipelineLookup rows[] = {{7, 9, StringView("premul")}, {7, 9, StringView("alpha")}};
        CHECK(index.Build(alloc.Context(), {rows, 2}, 11).IsOk());
        CHECK(index.Find(rows[0], 11).Value() == 0 && index.Find(rows[1], 11).Value() == 1);
        CHECK(index.Find(rows[0], 12).Code() == ErrorCode::InvalidState);
        CHECK(index.Find({7, 9, StringView("fbo")}, 11).Code() == ErrorCode::NotFound);
        const PipelineLookup broken[] = {rows[0], rows[1], rows[1]};
        CHECK(index.Build(alloc.Context(), {broken, 3}, 12).Code() == ErrorCode::DuplicateKey);
        CHECK(index.Find(rows[1], 11).Value() == 1);
        Array<PipelineLookup> large(alloc.Context());
        CHECK(large.Reserve(4096));
        for (uint32_t i = 4096; i > 0; --i) {
            CHECK(large.TryPushBack(PipelineLookup{i, 0, StringView("fixed")}));
        }
        CHECK(index.Build(alloc.Context(), {large.Data(), large.Size()}, 12).IsOk());
        CHECK(index.IndexBytes() == 4096u * sizeof(uint32_t));
        for (uint32_t i = 0; i < large.Size(); ++i) {
            const Result<uint32_t> found = index.Find(large.Data()[i], 12);
            CHECK(found.IsOk() && found.Value() == i);
        }
        index.Reset();

        glLib.Shutdown();
        device.CollectGarbage();
        CHECK(device.Stats().liveResources == 0u);

        // Also mount multi-backend bundle into Vulkan library -> must keep ONLY Vulkan variants.
        ShaderLibraryConfig vkCfg{};
        vkCfg.targetBackend = rhi::BackendType::Vulkan;
        ShaderLibrary vkLib;
        CHECK(vkLib.Initialize(alloc.Context(), device, vkCfg).IsOk());
        const Result<MountReport> vkMount = vkLib.MountBundle(AsSpan(fx.multiBundle), legacyAutoOpts);
        CHECK(vkMount.IsOk());
        vulkanAccepted = vkMount.Value().acceptedForTarget;
        vulkanFiltered = vkMount.Value().filteredOutOtherBackends;
        CHECK(vulkanAccepted == vkCountRes.Value());
        CHECK(vulkanFiltered == glCountRes.Value());
        vkLib.Shutdown();
        device.CollectGarbage();
        CHECK(device.Stats().liveResources == 0u);
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    MixU64(multiTotal);
    MixU64(webglAccepted);
    MixU64(webglFiltered);
    MixU64(vulkanAccepted);
    MixU64(vulkanFiltered);
    MixU64(remapUbos);
    MixU64(remapSamplers);
    MixU64(fboVariants);
    printf("SHADER-S2 PASS multi=%" PRIu64 " gl_acc=%" PRIu64 " gl_filt=%" PRIu64
           " vk_acc=%" PRIu64 " vk_filt=%" PRIu64 " remap_ubos=%" PRIu64 " remap_samplers=%" PRIu64
           " fbo=%" PRIu64 " cache_inval=%" PRIu64 " leaks=%" PRIu64 "\n",
           multiTotal, webglAccepted, webglFiltered, vulkanAccepted, vulkanFiltered, remapUbos,
           remapSamplers, fboVariants, cacheInvalidations, alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S3: Negative Integrity, Corruption, Truncation & Uncompiled Variant Interception
// ---------------------------------------------------------------------------
void RunS3CorruptionAndUncompiledNegatives(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t rejectedCases = 0;

    {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        ShaderLibraryConfig vkCfg{};
        vkCfg.targetBackend = rhi::BackendType::Vulkan;
        ShaderLibrary vkLib;
        CHECK(vkLib.Initialize(alloc.Context(), device, vkCfg).IsOk());

        // 1. Corrupted magic
        {
            Array<uint8_t> bad;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
            bad.Data()[3] = 'X';
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(bad));
            CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;
        }

        // 2. Unsupported version
        {
            Array<uint8_t> bad;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
            WriteLe16(bad.Data() + 4u, 99u);
            RecomputeBundleHeaderChecksum(bad);
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(bad));
            CHECK(r.IsErr() && r.Code() == ErrorCode::VersionMismatch);
            ++rejectedCases;
        }

        // 3. Corrupted whole-bundle SHA-256 checksum
        {
            Array<uint8_t> bad;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
            bad.Data()[56u] ^= 0x01u;
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(bad));
            CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;
        }

        // 4. Corrupted payload byte with recomputed bundle checksum -> per-entry payloadSha256 MUST fail!
        {
            Array<uint8_t> bad;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
            bad.Data()[bad.Size() - 1u] ^= 0x80u;
            RecomputeBundleHeaderChecksum(bad);
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(bad));
            CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;
        }

        // 5. Corrupted variantHash64 with recomputed bundle checksum -> canonical hash MUST fail!
        {
            Array<uint8_t> bad;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
            bad.Data()[kShaderBundleHeaderSize + 72u] ^= 0xffu;
            RecomputeBundleHeaderChecksum(bad);
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(bad));
            CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;
        }

        // 6. Truncated header (< 88 B) and truncated tail
        {
            const Result<MountReport> r1 = vkLib.MountBundle(Span<const uint8_t>(fx.vulkanBundle.Data(), 32u));
            CHECK(r1.IsErr() && r1.Code() == ErrorCode::IncompatibleContent);
            const Result<MountReport> r2 =
                    vkLib.MountBundle(Span<const uint8_t>(fx.vulkanBundle.Data(), fx.vulkanBundle.Size() - 7u));
            CHECK(r2.IsErr() && r2.Code() == ErrorCode::IncompatibleContent);
            rejectedCases += 2u;
        }

        // ADR-0028: the Spirv13 header must be readable on baseline Vulkan 1.1.
        {
            uint8_t header[20] = {0x03u, 0x02u, 0x23u, 0x07u, 0u, 0u, 1u, 0u, 0u, 0u, 0u, 0u, 1u};
            const auto validate = [&]() {
                return ValidatePayloadForTarget(rhi::BackendType::Vulkan, ShaderPayloadFormat::Spirv13,
                                                rhi::ShaderStage::Vertex, Span<const uint8_t>(header, sizeof(header)),
                                                StringView("main"));
            };
            for (uint8_t minor = 0u; minor <= 6u; ++minor) {
                header[5] = minor;
                const Result<void> result = validate();
                if (minor <= 3u) {
                    CHECK(result.IsOk());
                } else {
                    CHECK(result.IsErr() && result.Code() == ErrorCode::VersionMismatch);
                }
            }
            header[5] = 2u;
            header[4] = 1u;  // Reserved byte in the version word.
            const Result<void> malformed = validate();
            CHECK(malformed.IsErr() && malformed.Code() == ErrorCode::VersionMismatch);
        }

        // 7. Truncated SPIR-V payload (18 bytes, non-4-byte-aligned) packed via SerializeShaderBundle
        {
            const uint8_t shortSpv[18] = {0x03u, 0x02u, 0x23u, 0x07u, 0x00u, 0x03u, 0x01u, 0x00u};
            ShaderVariantInput in{};
            in.shaderId = StringView("bad_spv");
            in.variantKey = StringView("bad_spv_v0");
            in.entryPoint = StringView("main");
            in.stage = rhi::ShaderStage::Fragment;
            in.targetBackend = rhi::BackendType::Vulkan;
            in.payloadFormat = ShaderPayloadFormat::Spirv13;
            in.compiled = true;
            in.payload = Span<const uint8_t>(shortSpv, sizeof(shortSpv));
            Array<uint8_t> wire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                        Span<const ShaderVariantInput>(&in, 1u), wire)
                          .IsOk());
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(wire));
            CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;
        }

        // 8. Uncompiled variant flag in NVSH bundle -> ErrorCode::CompileFailed
        {
            ShaderVariantInput in{};
            in.shaderId = StringView("uncompiled_fx");
            in.variantKey = StringView("uncompiled_v0");
            in.entryPoint = StringView("fragmentMain");
            in.stage = rhi::ShaderStage::Fragment;
            in.targetBackend = rhi::BackendType::Vulkan;
            in.payloadFormat = ShaderPayloadFormat::Spirv13;
            in.compiled = false;
            Array<uint8_t> wire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                        Span<const ShaderVariantInput>(&in, 1u), wire)
                          .IsOk());
            const Result<MountReport> r = vkLib.MountBundle(AsSpan(wire));
            CHECK(r.IsErr() && r.Code() == ErrorCode::CompileFailed);
            CHECK(vkLib.Stats().rejectedUncompiled == 1u);
            ++rejectedCases;

            // Also verify uncompiled variant inspected with rejectUncompiled=false is still intercepted at AcquireVariant!
            BundleLoadOptions inspectOpts{};
            inspectOpts.rejectUncompiled = false;
            CHECK(vkLib.MountBundle(AsSpan(wire), inspectOpts).IsOk());
            const Result<AcquiredShader> acq = vkLib.AcquireVariant(StringView("uncompiled_v0"));
            CHECK(acq.IsErr() && acq.Code() == ErrorCode::CompileFailed);
            CHECK(vkLib.Stats().rejectedUncompiled == 2u);
            ++rejectedCases;
        }

        vkLib.Shutdown();
        device.CollectGarbage();

        // 9. Malformed / uncompiled / wrong-schema JSON warmup manifests
        {
            WarmupManifest wm;
            CHECK(wm.LoadFromJson(alloc.Context(), StringView("{broken")).Code() == ErrorCode::InvalidEncoding);
            CHECK(wm.LoadFromJson(alloc.Context(),
                                  StringView("{\"schemaVersion\":2,\"backendType\":\"Vulkan\","
                                             "\"diskCacheHeader\":{\"backendType\":\"Vulkan\",\"engineCacheVersion\":1},"
                                             "\"tiers\":{\"bootstrap\":[],\"scene\":[],\"optional\":[]}}"))
                          .Code() == ErrorCode::VersionMismatch);
            CHECK(wm.LoadFromJson(alloc.Context(),
                                  StringView("{\"schemaVersion\":1,\"backendType\":\"Vulkan\","
                                             "\"diskCacheHeader\":{\"backendType\":\"Vulkan\",\"engineCacheVersion\":1},"
                                             "\"tiers\":{\"bootstrap\":[{\"variantKey\":\"v_uncomp\","
                                             "\"backend\":\"Vulkan\",\"binaryHash\":\"\"}],\"scene\":[],\"optional\":[]}}"))
                          .Code() == ErrorCode::CompileFailed);
            CHECK(wm.LoadFromJson(alloc.Context(),
                                  StringView("{\"schemaVersion\":1,\"backendType\":\"Vulkan\","
                                             "\"diskCacheHeader\":{\"backendType\":\"Vulkan\",\"engineCacheVersion\":1},"
                                             "\"tiers\":{\"bootstrap\":[{\"variantKey\":\"v_badhex\","
                                             "\"backend\":\"Vulkan\",\"binaryHash\":\"zzzz\"}],\"scene\":[],\"optional\":[]}}"))
                          .Code() == ErrorCode::InvalidEncoding);
            CHECK(!wm.IsLoaded());
            rejectedCases += 4u;
        }

        // 10. Tampered binaryHash in warmup manifest vs mounted real Vulkan bundle
        {
            CHECK(vkLib.Initialize(alloc.Context(), device, vkCfg).IsOk());
            CHECK(vkLib.MountBundle(AsSpan(fx.vulkanBundle)).IsOk());

            // Take real vulkanManifest and flip one hex character of the first binaryHash.
            Array<uint8_t> tamperedJson;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanManifest), tamperedJson));
            const char* needle = "\"binaryHash\"";
            const size_t needleLen = strlen(needle);
            bool mutated = false;
            for (size_t i = 0; i + needleLen + 70u < tamperedJson.Size(); ++i) {
                if (memcmp(tamperedJson.Data() + i, needle, needleLen) == 0) {
                    // Find opening quote of 64-hex value
                    size_t p = i + needleLen;
                    while (p < tamperedJson.Size() && tamperedJson.Data()[p] != '"') {
                        ++p;
                    }
                    if (p + 1u < tamperedJson.Size() && tamperedJson.Data()[p] == '"') {
                        ++p;
                        tamperedJson.Data()[p] = (tamperedJson.Data()[p] == 'a') ? 'b' : 'a';
                        mutated = true;
                        break;
                    }
                }
            }
            CHECK(mutated);
            WarmupManifest tamperedManifest;
            CHECK(tamperedManifest.LoadFromJson(alloc.Context(), AsText(tamperedJson)).IsOk());

            WarmupReport rep{};
            const Result<WarmupReport> wRes = vkLib.WarmupFromManifest(tamperedManifest, WarmupTier::Optional, &rep);
            CHECK(wRes.IsErr() && wRes.Code() == ErrorCode::IncompatibleContent);
            CHECK(rep.failed == 1u);
            CHECK(vkLib.Stats().rejectedCorrupted >= 1u);
            ++rejectedCases;

            vkLib.Shutdown();
            device.CollectGarbage();
            CHECK(device.Stats().liveResources == 0u);
        }

        // 11. Fail-closed NVSH v1 rejection of BackendType::Auto, BackendType::Metal, and version != 1
        {
            ShaderArtifactBundle strictBundle;
            CHECK(strictBundle.LoadFromBytes(alloc.Context(), AsSpan(fx.multiBundle)).IsErr());
            ++rejectedCases;

            Array<uint8_t> metalHeader;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), metalHeader));
            metalHeader.Data()[12u] = static_cast<uint8_t>(rhi::BackendType::Metal);
            RecomputeBundleHeaderChecksum(metalHeader);
            CHECK(strictBundle.LoadFromBytes(alloc.Context(), AsSpan(metalHeader)).Code() ==
                  ErrorCode::UnsupportedPlatform);
            ++rejectedCases;

            Array<uint8_t> v2Header;
            CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), v2Header));
            WriteLe16(v2Header.Data() + 4u, 2u);
            RecomputeBundleHeaderChecksum(v2Header);
            CHECK(strictBundle.LoadFromBytes(alloc.Context(), AsSpan(v2Header)).Code() == ErrorCode::VersionMismatch);
            ++rejectedCases;
        }

        // 12. Windows DX12 / DXIL NVSH v1 positive + negative validation (DXBC header, odd byte length, 0 ESSL remaps)
        {
            // Structural sample, not a signed program. DXBC parts may start at odd offsets.
            constexpr uint8_t goodDxil[] = {
                'D','X','B','C', 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,
                1,0,0,0, 85,0,0,0, 2,0,0,0, 40,0,0,0, 49,0,0,0,
                'P','R','I','V', 1,0,0,0, 'x',
                'D','X','I','L', 28,0,0,0, 0x60,0,1,0, 7,0,0,0,
                'D','X','I','L', 0,1,0,0, 16,0,0,0, 4,0,0,0, 0x42,0x43,0xc0,0xde,
            };
            ShaderVariantInput dxIn{};
            dxIn.shaderId = StringView("dx12_quad");
            dxIn.variantKey = StringView("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
            dxIn.entryPoint = StringView("vertexMain");
            dxIn.stage = rhi::ShaderStage::Vertex;
            dxIn.targetBackend = rhi::BackendType::D3D12;
            dxIn.payloadFormat = ShaderPayloadFormat::Dxil;
            dxIn.compiled = true;
            dxIn.payload = Span<const uint8_t>(goodDxil, sizeof(goodDxil));
            Array<uint8_t> dxWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::D3D12,
                                        Span<const ShaderVariantInput>(&dxIn, 1u), dxWire)
                          .IsOk());
            ShaderArtifactBundle dxBundle;
            CHECK(dxBundle.LoadFromBytes(alloc.Context(), AsSpan(dxWire)).IsOk());
            CHECK(dxBundle.BundleBackend() == rhi::BackendType::D3D12);
            CheckNativeDigest(AsSpan(dxWire), "fd1391b6dfb6f350472ec852e3924396bcdc9029a351607de5264fc1dba5cd51");
            CHECK(dxBundle.Version() == 1u && dxBundle.MetalLibraryCount() == 0u);
            CHECK(dxBundle.Entry(0) && reinterpret_cast<uintptr_t>(dxBundle.Entry(0)->payload.Data()) % 4u == 0u);
            CheckDxilModule(alloc.Context(), AsSpan(dxWire), dxIn);

            // Preserve the old header-only fixture as a negative. It has no DXIL part.
            uint8_t hollow[37]{};
            memcpy(hollow, "DXBC", 4u);
            hollow[20] = 1u;
            hollow[24] = 37u;
            hollow[28] = 1u;
            dxIn.payload = Span<const uint8_t>(hollow, sizeof(hollow));
            Array<uint8_t> invalid(alloc.Context());
            const auto rejectDx = [&]() noexcept {
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::D3D12,
                                            Span<const ShaderVariantInput>(&dxIn, 1u), invalid).IsOk());
                CHECK(dxBundle.LoadFromBytes(alloc.Context(), AsSpan(invalid)).IsErr());
                CHECK(dxBundle.VariantCount() == 1u && dxBundle.Entry(0)->payload.Size() == sizeof(goodDxil));
                ++rejectedCases;
            };
            rejectDx();
            // Part overlap, size, tag, SM version, shader kind, bitcode offset/size and magic.
            constexpr uint8_t offsets[] = {36, 44, 49, 53, 57, 59, 61, 65, 70, 73, 77, 81};
            for (uint8_t offset : offsets) {
                uint8_t damaged[sizeof(goodDxil)];
                memcpy(damaged, goodDxil, sizeof(damaged));
                damaged[offset] ^= 0x80u;
                dxIn.payload = Span<const uint8_t>(damaged, sizeof(damaged));
                rejectDx();
            }

            // Bad DXBC magic rejected
            uint8_t badMagicDxil[37]{};
            badMagicDxil[0] = 'N';
            badMagicDxil[1] = 'O';
            badMagicDxil[2] = 'P';
            badMagicDxil[3] = 'E';
            badMagicDxil[20] = 1u;
            badMagicDxil[24] = 37u;
            badMagicDxil[28] = 1u;
            dxIn.payload = Span<const uint8_t>(badMagicDxil, sizeof(badMagicDxil));
            Array<uint8_t> badDxWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::D3D12,
                                        Span<const ShaderVariantInput>(&dxIn, 1u), badDxWire)
                          .IsOk());
            CHECK(dxBundle.LoadFromBytes(alloc.Context(), AsSpan(badDxWire)).Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;

            // Malformed DXBC header (declaredSize mismatch / partCount=0) rejected
            uint8_t badHdrDxil[36]{};
            badHdrDxil[0] = 'D';
            badHdrDxil[1] = 'X';
            badHdrDxil[2] = 'B';
            badHdrDxil[3] = 'C';
            badHdrDxil[20] = 1u;
            badHdrDxil[24] = 99u;
            badHdrDxil[28] = 0u;
            dxIn.payload = Span<const uint8_t>(badHdrDxil, sizeof(badHdrDxil));
            Array<uint8_t> badHdrWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::D3D12,
                                        Span<const ShaderVariantInput>(&dxIn, 1u), badHdrWire)
                          .IsOk());
            CHECK(dxBundle.LoadFromBytes(alloc.Context(), AsSpan(badHdrWire)).Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;

            // D3D12 with non-empty ESSL remap table rejected
            dxIn.payload = Span<const uint8_t>(goodDxil, sizeof(goodDxil));
            const UniformBlockRemap badRemap{0u, 0u, 0u, StringView("Frame")};
            dxIn.uniformBlocks = Span<const UniformBlockRemap>(&badRemap, 1u);
            Array<uint8_t> remapDxWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::D3D12,
                                        Span<const ShaderVariantInput>(&dxIn, 1u), remapDxWire)
                          .IsOk());
            CHECK(dxBundle.LoadFromBytes(alloc.Context(), AsSpan(remapDxWire)).Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;
        }

        rejectedCases += CheckMetalWire(alloc.Context());

        // 13. NV-9 (S1): NVSH v1 strict remap validation (Vulkan non-empty remap, WebGL2 dup unit/name/cross-kind/range/len)
        {
            ShaderArtifactBundle realVk;
            CHECK(realVk.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
            const ShaderVariantArtifact* vkSrc = realVk.Entry(0);
            CHECK(vkSrc != nullptr);

            // Vulkan non-empty remap rejected
            ShaderVariantInput vkBad{};
            vkBad.shaderId = vkSrc->shaderId;
            vkBad.variantKey = vkSrc->variantKey;
            vkBad.entryPoint = vkSrc->entryPoint;
            vkBad.stage = vkSrc->stage;
            vkBad.targetBackend = rhi::BackendType::Vulkan;
            vkBad.payloadFormat = ShaderPayloadFormat::Spirv13;
            vkBad.compiled = true;
            vkBad.payload = vkSrc->payload;
            const UniformBlockRemap vkRemap{0u, 0u, 0u, StringView("uFrame")};
            vkBad.uniformBlocks = Span<const UniformBlockRemap>(&vkRemap, 1u);
            Array<uint8_t> wire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                        Span<const ShaderVariantInput>(&vkBad, 1u), wire).IsOk());
            ShaderArtifactBundle probe;
            CHECK(probe.LoadFromBytes(alloc.Context(), AsSpan(wire)).Code() == ErrorCode::IncompatibleContent);
            ++rejectedCases;

            const char* esSrc = "#version 300 es\nprecision mediump float;\nout vec4 o; void main(){ o = vec4(1.0); }\n";
            ShaderVariantInput glBase{};
            glBase.shaderId = StringView("nv9_gl");
            glBase.variantKey = StringView("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
            glBase.entryPoint = StringView("main");
            glBase.stage = rhi::ShaderStage::Fragment;
            glBase.targetBackend = rhi::BackendType::WebGL2;
            glBase.payloadFormat = ShaderPayloadFormat::GlslEs300;
            glBase.compiled = true;
            glBase.payload = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(esSrc), strlen(esSrc));

            // Duplicate textureUnit rejected
            {
                ShaderVariantInput in = glBase;
                const CombinedSamplerRemap dupUnit[2] = {
                        {2u, 0u, 2u, 1u, 0u, StringView("uTex0")},
                        {2u, 2u, 2u, 3u, 0u, StringView("uTex1")},
                };
                in.samplerSlotCount = 2u;
                in.combinedSamplers = Span<const CombinedSamplerRemap>(dupUnit, 2u);
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::WebGL2,
                                            Span<const ShaderVariantInput>(&in, 1u), wire).IsOk());
                CHECK(probe.LoadFromBytes(alloc.Context(), AsSpan(wire)).Code() == ErrorCode::IncompatibleContent);
                ++rejectedCases;
            }
            // Duplicate uniformName rejected
            {
                ShaderVariantInput in = glBase;
                const CombinedSamplerRemap dupName[2] = {
                        {2u, 0u, 2u, 1u, 0u, StringView("uSame")},
                        {2u, 2u, 2u, 3u, 1u, StringView("uSame")},
                };
                in.samplerSlotCount = 2u;
                in.combinedSamplers = Span<const CombinedSamplerRemap>(dupName, 2u);
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::WebGL2,
                                            Span<const ShaderVariantInput>(&in, 1u), wire).IsOk());
                CHECK(probe.LoadFromBytes(alloc.Context(), AsSpan(wire)).Code() == ErrorCode::IncompatibleContent);
                ++rejectedCases;
            }
            // Cross-kind UBO + sampler name collision rejected
            {
                ShaderVariantInput in = glBase;
                const UniformBlockRemap ubo{0u, 0u, 0u, StringView("uCollide")};
                const CombinedSamplerRemap smp{2u, 0u, 2u, 1u, 0u, StringView("uCollide")};
                in.uniformBlockCount = 1u;
                in.samplerSlotCount = 1u;
                in.uniformBlocks = Span<const UniformBlockRemap>(&ubo, 1u);
                in.combinedSamplers = Span<const CombinedSamplerRemap>(&smp, 1u);
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::WebGL2,
                                            Span<const ShaderVariantInput>(&in, 1u), wire).IsOk());
                CHECK(probe.LoadFromBytes(alloc.Context(), AsSpan(wire)).Code() == ErrorCode::IncompatibleContent);
                ++rejectedCases;
            }
            // Out-of-range group rejected
            {
                ShaderVariantInput in = glBase;
                const UniformBlockRemap badGrp{4u, 0u, 0u, StringView("uBadGrp")};
                in.uniformBlockCount = 1u;
                in.uniformBlocks = Span<const UniformBlockRemap>(&badGrp, 1u);
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::WebGL2,
                                            Span<const ShaderVariantInput>(&in, 1u), wire).IsOk());
                CHECK(probe.LoadFromBytes(alloc.Context(), AsSpan(wire)).Code() == ErrorCode::IncompatibleContent);
                ++rejectedCases;
            }
        }

        // 14. Exhaustive NVSH v1 truncation/structural corruption, invalid stage/profile/alignment,
        //     and NVSH v2 (Metal) truncation/padding/target rejections with atomic preservation.
        {
            ShaderArtifactBundle intactVk;
            CHECK(intactVk.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
            const Digest32 origVkSha = intactVk.BundleSha256();
            const size_t origVkCount = intactVk.VariantCount();

            auto checkV1Rejected = [&](Span<const uint8_t> badBytes, ErrorCode expectedCode) noexcept {
                const Result<void> r = intactVk.LoadFromBytes(alloc.Context(), badBytes);
                CHECK(r.IsErr() && r.Code() == expectedCode);
                CHECK(intactVk.IsLoaded() && intactVk.BundleSha256() == origVkSha &&
                      intactVk.VariantCount() == origVkCount);
                ++rejectedCases;
            };

            // 14a) NVSH v1 truncation sweep + trailing extra byte
            const size_t v1Truncs[] = {0u, 4u, 7u, 8u, 55u, 87u, 88u, kShaderBundleHeaderSize + 1u,
                                       fx.vulkanBundle.Size() - 1u};
            for (size_t tl : v1Truncs) {
                checkV1Rejected(Span<const uint8_t>(fx.vulkanBundle.Data(), tl), ErrorCode::IncompatibleContent);
            }
            {
                Array<uint8_t> extra;
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), extra));
                CHECK(extra.Reserve(extra.Size() + 1u) && extra.TryPushBack(0u));
                checkV1Rejected(AsSpan(extra), ErrorCode::IncompatibleContent);
            }

            // 14b) NVSH v1 corrupt header/table fields with recomputed whole-bundle checksum
            {
                Array<uint8_t> bad;
                // Wrong headerSize (84)
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + 8u, 84u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::IncompatibleContent);

                // Nonzero reserved uint16 at offset 6 -> VersionMismatch
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe16(bad.Data() + 6u, 1u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::VersionMismatch);

                // variantCount > kMaxBundleVariants -> OutOfCapacity
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + 20u, kMaxBundleVariants + 1u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::OutOfCapacity);

                // entryTableOffset < 88 -> IncompatibleContent
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + 24u, 80u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::IncompatibleContent);

                // OOB stringTableOffset -> IncompatibleContent
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + 44u, static_cast<uint32_t>(bad.Size()) + 16u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::IncompatibleContent);

                // Empty shaderIdLen (entry 0 offset +4) -> InvalidEncoding
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + kShaderBundleHeaderSize + 4u, 0u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::InvalidEncoding);

                // Embedded NUL inside entry 0 shaderId in string table -> InvalidEncoding
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                const uint32_t strOff = ReadLe32(bad.Data() + 44u);
                const uint32_t sidOff = ReadLe32(bad.Data() + kShaderBundleHeaderSize + 0u);
                bad.Data()[strOff + sidOff] = 0u;
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::InvalidEncoding);

                // Invalid stage (0 and 99) in entry 0 -> InvalidArgument
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + kShaderBundleHeaderSize + 24u, 0u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::InvalidArgument);

                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                WriteLe32(bad.Data() + kShaderBundleHeaderSize + 24u, 99u);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::InvalidArgument);

                // Entry targetBackend disagreeing with single-backend bundle header -> IncompatibleContent
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                bad.Data()[kShaderBundleHeaderSize + 28u] = static_cast<uint8_t>(rhi::BackendType::WebGL2);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::IncompatibleContent);

                // Zero payloadSha256 on compiled entry -> IncompatibleContent
                CHECK(CopyBytes(alloc.Context(), AsSpan(fx.vulkanBundle), bad));
                memset(bad.Data() + kShaderBundleHeaderSize + 80u, 0, kSha256Size);
                RecomputeBundleHeaderChecksum(bad);
                checkV1Rejected(AsSpan(bad), ErrorCode::IncompatibleContent);
            }

            // 14c) Duplicate variantKey within a single NVSH v1 bundle -> DuplicateKey
            {
                const ShaderVariantArtifact* vk0 = intactVk.Entry(0);
                CHECK(vk0 != nullptr);
                ShaderVariantInput dupPair[2]{};
                for (int k = 0; k < 2; ++k) {
                    dupPair[k].shaderId = vk0->shaderId;
                    dupPair[k].variantKey = vk0->variantKey;
                    dupPair[k].entryPoint = vk0->entryPoint;
                    dupPair[k].stage = vk0->stage;
                    dupPair[k].targetBackend = rhi::BackendType::Vulkan;
                    dupPair[k].payloadFormat = ShaderPayloadFormat::Spirv13;
                    dupPair[k].compiled = true;
                    dupPair[k].payload = vk0->payload;
                    dupPair[k].layoutSha256 = vk0->layoutSha256;
                    dupPair[k].reflectionSha256 = vk0->reflectionSha256;
                }
                Array<uint8_t> dupWire(alloc.Context());
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                            Span<const ShaderVariantInput>(dupPair, 2u), dupWire).IsOk());
                checkV1Rejected(AsSpan(dupWire), ErrorCode::DuplicateKey);
            }

            // 14d) Unaligned payloadOffset (non-4-byte-aligned) for SPIR-V & DXIL -> ErrorCode::InvalidAlignment!
            {
                const ShaderVariantArtifact* vk0 = intactVk.Entry(0);
                ShaderVariantInput single{};
                single.shaderId = vk0->shaderId;
                single.variantKey = vk0->variantKey;
                single.entryPoint = vk0->entryPoint;
                single.stage = vk0->stage;
                single.targetBackend = rhi::BackendType::Vulkan;
                single.payloadFormat = ShaderPayloadFormat::Spirv13;
                single.compiled = true;
                single.payload = vk0->payload;
                single.layoutSha256 = vk0->layoutSha256;
                single.reflectionSha256 = vk0->reflectionSha256;
                Array<uint8_t> wire(alloc.Context());
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                            Span<const ShaderVariantInput>(&single, 1u), wire).IsOk());
                const uint32_t oldOff = ReadLe32(wire.Data() + kShaderBundleHeaderSize + 44u);
                const uint32_t paySize = ReadLe32(wire.Data() + kShaderBundleHeaderSize + 48u);
                CHECK(wire.Reserve(wire.Size() + 1u) && wire.TryPushBack(0u));
                memmove(wire.Data() + oldOff + 1u, wire.Data() + oldOff, paySize);
                wire.Data()[oldOff] = 0u;
                WriteLe32(wire.Data() + 16u, static_cast<uint32_t>(wire.Size()));
                WriteLe32(wire.Data() + kShaderBundleHeaderSize + 44u, oldOff + 1u);
                RecomputeBundleHeaderChecksum(wire);
                checkV1Rejected(AsSpan(wire), ErrorCode::InvalidAlignment);

                // Same unaligned payloadOffset check for D3D12/DXIL
                constexpr uint8_t goodDxil2[] = {
                    'D','X','B','C', 1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,
                    1,0,0,0, 85,0,0,0, 2,0,0,0, 40,0,0,0, 49,0,0,0,
                    'P','R','I','V', 1,0,0,0, 'x',
                    'D','X','I','L', 28,0,0,0, 0x60,0,1,0, 7,0,0,0,
                    'D','X','I','L', 0,1,0,0, 16,0,0,0, 4,0,0,0, 0x42,0x43,0xc0,0xde,
                };
                ShaderVariantInput dxSingle{};
                dxSingle.shaderId = StringView("dx_align");
                dxSingle.variantKey = StringView("cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc");
                dxSingle.entryPoint = StringView("vertexMain");
                dxSingle.stage = rhi::ShaderStage::Vertex;
                dxSingle.targetBackend = rhi::BackendType::D3D12;
                dxSingle.payloadFormat = ShaderPayloadFormat::Dxil;
                dxSingle.compiled = true;
                dxSingle.payload = Span<const uint8_t>(goodDxil2, sizeof(goodDxil2));
                Array<uint8_t> dxWire(alloc.Context());
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::D3D12,
                                            Span<const ShaderVariantInput>(&dxSingle, 1u), dxWire).IsOk());
                const uint32_t dxOff = ReadLe32(dxWire.Data() + kShaderBundleHeaderSize + 44u);
                const uint32_t dxSize = ReadLe32(dxWire.Data() + kShaderBundleHeaderSize + 48u);
                CHECK(dxWire.Reserve(dxWire.Size() + 1u) && dxWire.TryPushBack(0u));
                memmove(dxWire.Data() + dxOff + 1u, dxWire.Data() + dxOff, dxSize);
                dxWire.Data()[dxOff] = 0u;
                WriteLe32(dxWire.Data() + 16u, static_cast<uint32_t>(dxWire.Size()));
                WriteLe32(dxWire.Data() + kShaderBundleHeaderSize + 44u, dxOff + 1u);
                RecomputeBundleHeaderChecksum(dxWire);
                checkV1Rejected(AsSpan(dxWire), ErrorCode::InvalidAlignment);
            }

            // 14e) Invalid stage, SPIR-V header/alignment, GLSL ES 3.00 profile directives, and compute flags
            {
                const uint8_t validSpv20[20] = {0x03u, 0x02u, 0x23u, 0x07u, 0u, 3u, 1u, 0u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
                const uint8_t unalignedSpv21[21] = {0x03u, 0x02u, 0x23u, 0x07u, 0u, 3u, 1u, 0u, 0u, 0u, 0u, 0u, 1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
                uint8_t zeroBoundSpv[20]{};
                memcpy(zeroBoundSpv, validSpv20, 20u);
                zeroBoundSpv[12] = 0u;
                uint8_t badSchemaSpv[20]{};
                memcpy(badSchemaSpv, validSpv20, 20u);
                badSchemaSpv[16] = 1u;

                CHECK(ValidatePayloadForTarget(rhi::BackendType::Vulkan, ShaderPayloadFormat::Spirv13,
                                               rhi::ShaderStage::None, {validSpv20, 20u}, StringView("main")).Code() ==
                      ErrorCode::InvalidArgument);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::Vulkan, ShaderPayloadFormat::Spirv13,
                                               static_cast<rhi::ShaderStage>(0x7Fu), {validSpv20, 20u}, StringView("main")).Code() ==
                      ErrorCode::InvalidArgument);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::Vulkan, ShaderPayloadFormat::Spirv13,
                                               rhi::ShaderStage::Vertex, {unalignedSpv21, 21u}, StringView("main")).Code() ==
                      ErrorCode::IncompatibleContent);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::Vulkan, ShaderPayloadFormat::Spirv13,
                                               rhi::ShaderStage::Vertex, {zeroBoundSpv, 20u}, StringView("main")).Code() ==
                      ErrorCode::IncompatibleContent);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::Vulkan, ShaderPayloadFormat::Spirv13,
                                               rhi::ShaderStage::Vertex, {badSchemaSpv, 20u}, StringView("main")).Code() ==
                      ErrorCode::IncompatibleContent);

                // GLSL ES 3.00 profile violations: missing #version, embedded NUL, #extension, layout(binding=0)
                const char* noVer = "precision mediump float; void main(){}";
                const char nulGlsl[] = "#version 300 es\n\0void main(){}";
                const char* extGlsl = "#version 300 es\n#extension GL_OES_standard_derivatives : enable\nvoid main(){}";
                const char* bindGlsl = "#version 300 es\nlayout(binding = 0) uniform Frame { vec4 c; };\nvoid main(){}";
                CHECK(ValidatePayloadForTarget(rhi::BackendType::WebGL2, ShaderPayloadFormat::GlslEs300,
                                               rhi::ShaderStage::Fragment,
                                               {reinterpret_cast<const uint8_t*>(noVer), strlen(noVer)},
                                               StringView("main")).Code() == ErrorCode::IncompatibleContent);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::WebGL2, ShaderPayloadFormat::GlslEs300,
                                               rhi::ShaderStage::Fragment,
                                               {reinterpret_cast<const uint8_t*>(nulGlsl), sizeof(nulGlsl) - 1u},
                                               StringView("main")).Code() == ErrorCode::InvalidEncoding);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::WebGL2, ShaderPayloadFormat::GlslEs300,
                                               rhi::ShaderStage::Fragment,
                                               {reinterpret_cast<const uint8_t*>(extGlsl), strlen(extGlsl)},
                                               StringView("main")).Code() == ErrorCode::IncompatibleContent);
                CHECK(ValidatePayloadForTarget(rhi::BackendType::WebGL2, ShaderPayloadFormat::GlslEs300,
                                               rhi::ShaderStage::Fragment,
                                               {reinterpret_cast<const uint8_t*>(bindGlsl), strlen(bindGlsl)},
                                               StringView("main")).Code() == ErrorCode::IncompatibleContent);

                // Compute stage with OffscreenFbo orientation rejected
                ShaderVariantInput badComp{};
                badComp.shaderId = StringView("bad_comp");
                badComp.variantKey = StringView("dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd");
                badComp.entryPoint = StringView("computeMain");
                badComp.stage = rhi::ShaderStage::Compute;
                badComp.targetBackend = rhi::BackendType::Vulkan;
                badComp.payloadFormat = ShaderPayloadFormat::Spirv13;
                badComp.surfaceKind = ShaderSurfaceKind::OffscreenFbo;
                badComp.compiled = true;
                badComp.payload = {validSpv20, 20u};
                Array<uint8_t> compWire(alloc.Context());
                CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                            Span<const ShaderVariantInput>(&badComp, 1u), compWire).IsOk());
                checkV1Rejected(AsSpan(compWire), ErrorCode::IncompatibleContent);

                // Invalid ShaderLibraryConfig backend / graphicsProfile combinations
                ShaderLibrary probeLib;
                ShaderLibraryConfig badCfg{};
                badCfg.targetBackend = rhi::BackendType::Null;
                CHECK(probeLib.Initialize(alloc.Context(), device, badCfg).Code() == ErrorCode::UnsupportedPlatform);
                badCfg.targetBackend = rhi::BackendType::Auto;
                CHECK(probeLib.Initialize(alloc.Context(), device, badCfg).Code() == ErrorCode::UnsupportedPlatform);
                badCfg.targetBackend = rhi::BackendType::Vulkan;
                badCfg.graphicsProfile = rhi::GraphicsProfile::WebWebGL2;
                CHECK(probeLib.Initialize(alloc.Context(), device, badCfg).Code() == ErrorCode::IncompatibleContent);
                badCfg.targetBackend = rhi::BackendType::WebGL2;
                badCfg.graphicsProfile = rhi::GraphicsProfile::AndroidVulkan;
                CHECK(probeLib.Initialize(alloc.Context(), device, badCfg).Code() == ErrorCode::IncompatibleContent);
                badCfg.targetBackend = rhi::BackendType::WebGL2;
                badCfg.graphicsProfile = rhi::GraphicsProfile::WebWebGL2;
                badCfg.missingPolicy = MissingVariantPolicy::FallbackToVerified;
                badCfg.fallbackVariantKey = StringView("");
                CHECK(probeLib.Initialize(alloc.Context(), device, badCfg).Code() == ErrorCode::InvalidArgument);

                TargetBackendProfile prof{};
                CHECK(!ResolveTargetBackendProfile(StringView("ios"), StringView("Vulkan"), prof));
                CHECK(!ResolveTargetBackendProfile(StringView("android"), StringView("D3D12"), prof));
                CHECK(!ResolveTargetBackendProfile(StringView("windows"), StringView("Metal"), prof));
                CHECK(!ResolveTargetBackendProfile(StringView("web"), StringView("GLES3"), prof));
                CHECK(!ResolveTargetBackendProfile(StringView(""), StringView(""), prof));
                rejectedCases += 18u;
            }

            // 14f) NVSH v2 (Metal) truncation sweep, trailing byte, 8-byte alignment violation, and invalid targets
            {
                uint8_t metalWire[kMetalV2FixtureSize]{};
                BuildValidMetalV2Fixture(metalWire);
                BundleLoadOptions metalOpts{};
                metalOpts.expectedBackend = rhi::BackendType::Metal;
                metalOpts.metalMinIosVersion = 0x000f0000u;
                metalOpts.metalMslVersion = 0x00020400u;

                ShaderArtifactBundle intactMetal;
                CHECK(intactMetal.LoadFromBytes(alloc.Context(), {metalWire, kMetalV2FixtureSize}, metalOpts).IsOk());
                const Digest32 origMetalSha = intactMetal.BundleSha256();

                auto checkV2Rejected = [&](Span<const uint8_t> badBytes, const BundleLoadOptions& opts) noexcept {
                    CHECK(intactMetal.LoadFromBytes(alloc.Context(), badBytes, opts).IsErr());
                    CHECK(intactMetal.IsLoaded() && intactMetal.Version() == 2u &&
                          intactMetal.BundleSha256() == origMetalSha && intactMetal.VariantCount() == 2u);
                    ++rejectedCases;
                };

                const size_t v2Truncs[] = {0u, 4u, 8u, 56u, 87u, 88u, 152u, 368u, 416u, 515u, kMetalV2FixtureSize - 1u};
                for (size_t tl : v2Truncs) {
                    checkV2Rejected(Span<const uint8_t>(metalWire, tl), metalOpts);
                }
                // Trailing extra byte after MTLB
                {
                    uint8_t extra[kMetalV2FixtureSize + 1u]{};
                    memcpy(extra, metalWire, kMetalV2FixtureSize);
                    checkV2Rejected({extra, sizeof(extra)}, metalOpts);
                }
                // Unaligned Metal payloadOffset (425 not 8-byte aligned)
                {
                    uint8_t unaligned[kMetalV2FixtureSize + 1u]{};
                    memcpy(unaligned, metalWire, 424u);
                    memcpy(unaligned + 425u, metalWire + 424u, 180u);
                    WriteLe32(unaligned + 16u, static_cast<uint32_t>(sizeof(unaligned)));
                    WriteLe32(unaligned + 52u, 425u);
                    WriteLe32(unaligned + 376u, 425u);
                    memset(unaligned + 56u, 0, 32u);
                    memcpy(unaligned + 56u, ComputeSha256(unaligned, sizeof(unaligned)).bytes, 32u);
                    checkV2Rejected({unaligned, sizeof(unaligned)}, metalOpts);
                }
                // Invalid Metal iOS / MSL target versions in options
                {
                    BundleLoadOptions badOpt = metalOpts;
                    badOpt.metalMinIosVersion = 0x000e0000u; // iOS 14 < 15.0
                    checkV2Rejected({metalWire, kMetalV2FixtureSize}, badOpt);
                    badOpt = metalOpts;
                    badOpt.metalMslVersion = 0x00020401u;    // nonzero patch
                    checkV2Rejected({metalWire, kMetalV2FixtureSize}, badOpt);
                    badOpt = metalOpts;
                    badOpt.metalMslVersion = 0x00026400u;    // minor=100 > 99
                    checkV2Rejected({metalWire, kMetalV2FixtureSize}, badOpt);
                }
            }
        }
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    MixU64(rejectedCases);
    printf("SHADER-S3 PASS integrity_negatives=%" PRIu64 " leaks=%" PRIu64 "\n", rejectedCases, alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S4: Cross-Backend Misfeed, Missing Variant & Fallback Policy
// ---------------------------------------------------------------------------
void RunS4CrossBackendAndFallback(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t crossBackendRejected = 0;
    uint64_t missingStrictRejected = 0;
    uint64_t fallbackRecovered = 0;

    {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        WarmupManifest vkManifest;
        WarmupManifest glManifest;
        CHECK(vkManifest.LoadFromJson(alloc.Context(), AsText(fx.vulkanManifest)).IsOk());
        CHECK(glManifest.LoadFromJson(alloc.Context(), AsText(fx.webgl2Manifest)).IsOk());

        // 1. Feed Vulkan bundle and Vulkan warmup manifest into WebGL2 library -> MUST reject!
        {
            ShaderLibraryConfig glCfg{};
            glCfg.targetBackend = rhi::BackendType::WebGL2;
            ShaderLibrary glLib;
            CHECK(glLib.Initialize(alloc.Context(), device, glCfg).IsOk());

            const Result<MountReport> r1 = glLib.MountBundle(AsSpan(fx.vulkanBundle));
            CHECK(r1.IsErr() && r1.Code() == ErrorCode::IncompatibleContent);
            CHECK(glLib.MountedBundleCount() == 0u);

            const Result<WarmupReport> r2 = glLib.WarmupFromManifest(vkManifest);
            CHECK(r2.IsErr() && r2.Code() == ErrorCode::IncompatibleContent);
            CHECK(device.Stats().shadersCreated == 0u);
            CHECK(glLib.Stats().rejectedCrossBackend == 2u);
            crossBackendRejected += 2u;

            // 2. Feed SPIR-V binary bytes disguised as WebGL2/GlslEs300 -> MUST reject!
            ShaderArtifactBundle realVk;
            CHECK(realVk.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
            const ShaderVariantArtifact* vkArt = realVk.Entry(0);
            CHECK(vkArt != nullptr);

            ShaderVariantInput fakeGl{};
            fakeGl.shaderId = StringView("disguised");
            fakeGl.variantKey = StringView("spv_as_es300");
            fakeGl.entryPoint = StringView("main");
            fakeGl.stage = rhi::ShaderStage::Fragment;
            fakeGl.targetBackend = rhi::BackendType::WebGL2;
            fakeGl.payloadFormat = ShaderPayloadFormat::GlslEs300;
            fakeGl.compiled = true;
            fakeGl.payload = vkArt->payload;
            Array<uint8_t> fakeGlWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::WebGL2,
                                        Span<const ShaderVariantInput>(&fakeGl, 1u), fakeGlWire)
                          .IsOk());
            CHECK(glLib.MountBundle(AsSpan(fakeGlWire)).Code() == ErrorCode::IncompatibleContent);
            ++crossBackendRejected;

            // 3. Feed Compute stage into WebGL2 -> MUST reject (Tier 0 red line)!
            const char* computeEs = "#version 300 es\nvoid main() {}\n";
            ShaderVariantInput fakeCompute{};
            fakeCompute.shaderId = StringView("compute_bad");
            fakeCompute.variantKey = StringView("compute_on_gl");
            fakeCompute.entryPoint = StringView("main");
            fakeCompute.stage = rhi::ShaderStage::Compute;
            fakeCompute.targetBackend = rhi::BackendType::WebGL2;
            fakeCompute.payloadFormat = ShaderPayloadFormat::GlslEs300;
            fakeCompute.compiled = true;
            fakeCompute.payload = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(computeEs), strlen(computeEs));
            Array<uint8_t> fakeComputeWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::WebGL2,
                                        Span<const ShaderVariantInput>(&fakeCompute, 1u), fakeComputeWire)
                          .IsOk());
            CHECK(glLib.MountBundle(AsSpan(fakeComputeWire)).Code() == ErrorCode::UnsupportedPlatform);
            ++crossBackendRejected;

            // 4. Manifest with Vulkan entry embedded inside WebGL2 manifest -> MUST reject!
            WarmupManifest mixedManifest;
            const StringView mixedJson(
                    "{\"schemaVersion\":1,\"target\":\"web\",\"backendType\":\"WebGL2\","
                    "\"diskCacheHeader\":{\"backendType\":\"WebGL2\",\"engineCacheVersion\":1},"
                    "\"tiers\":{\"bootstrap\":[{\"variantKey\":\"cross_leak\",\"backend\":\"Vulkan\","
                    "\"binaryHash\":\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}],"
                    "\"scene\":[],\"optional\":[]},\"totalVariants\":1}");
            CHECK(mixedManifest.LoadFromJson(alloc.Context(), mixedJson).Code() == ErrorCode::IncompatibleContent);
            ++crossBackendRejected;

            glLib.Shutdown();
        }

        // 5. Feed WebGL2 bundle and WebGL2 manifest into Vulkan library -> MUST reject!
        {
            ShaderLibraryConfig vkCfg{};
            vkCfg.targetBackend = rhi::BackendType::Vulkan;
            ShaderLibrary vkLib;
            CHECK(vkLib.Initialize(alloc.Context(), device, vkCfg).IsOk());
            CHECK(vkLib.MountBundle(AsSpan(fx.webgl2Bundle)).Code() == ErrorCode::IncompatibleContent);
            CHECK(vkLib.WarmupFromManifest(glManifest).Code() == ErrorCode::IncompatibleContent);
            CHECK(vkLib.Stats().rejectedCrossBackend == 2u);
            crossBackendRejected += 2u;

            // Feed GLSL ES 3.00 text disguised as Vulkan/Spirv13 -> MUST reject!
            ShaderArtifactBundle realGl;
            CHECK(realGl.LoadFromBytes(alloc.Context(), AsSpan(fx.webgl2Bundle)).IsOk());
            ShaderVariantInput fakeVk{};
            fakeVk.shaderId = StringView("disguised_vk");
            fakeVk.variantKey = StringView("es300_as_spv");
            fakeVk.entryPoint = StringView("main");
            fakeVk.stage = rhi::ShaderStage::Fragment;
            fakeVk.targetBackend = rhi::BackendType::Vulkan;
            fakeVk.payloadFormat = ShaderPayloadFormat::Spirv13;
            fakeVk.compiled = true;
            fakeVk.payload = realGl.Entry(0)->payload;
            Array<uint8_t> fakeVkWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                        Span<const ShaderVariantInput>(&fakeVk, 1u), fakeVkWire)
                          .IsOk());
            CHECK(vkLib.MountBundle(AsSpan(fakeVkWire)).Code() == ErrorCode::IncompatibleContent);
            ++crossBackendRejected;

            // Missing variant under StrictFail
            CHECK(vkLib.MountBundle(AsSpan(fx.vulkanBundle)).IsOk());
            const Result<AcquiredShader> miss = vkLib.AcquireVariant(StringView("missing_variant_xyz"));
            CHECK(miss.IsErr() && miss.Code() == ErrorCode::NotFound);
            CHECK(vkLib.Stats().variantMisses == 1u);
            CHECK(vkLib.Stats().fallbackHits == 0u);
            ++missingStrictRejected;

            vkLib.Shutdown();
            device.CollectGarbage();
            CHECK(device.Stats().liveResources == 0u);
        }

        // 6. Missing variant under Shipping FallbackToVerified policy
        {
            const StringView fallbackKey = glManifest.Entry(0)->variantKey.View();
            ShaderLibraryConfig fbCfg{};
            fbCfg.targetBackend = rhi::BackendType::WebGL2;
            fbCfg.missingPolicy = MissingVariantPolicy::FallbackToVerified;
            fbCfg.fallbackVariantKey = fallbackKey;
            ShaderLibrary fbLib;
            CHECK(fbLib.Initialize(alloc.Context(), device, fbCfg).IsOk());
            CHECK(fbLib.MountBundle(AsSpan(fx.webgl2Bundle)).IsOk());

            const Result<AcquiredShader> acq = fbLib.AcquireVariant(StringView("missing_shipping_variant"));
            CHECK(acq.IsOk());
            if (acq.IsOk()) {
                CHECK(acq.Value().usedFallback);
                CHECK(acq.Value().backend == rhi::BackendType::WebGL2);
            }
            CHECK(fbLib.Stats().variantMisses == 1u);
            CHECK(fbLib.Stats().fallbackHits == 1u);
            ++fallbackRecovered;

            // Missing variant inside a warmup manifest also falls back cleanly and records fallbackUsed=1.
            WarmupManifest missingMan;
            const StringView missingJson(
                    "{\"schemaVersion\":1,\"target\":\"web\",\"backendType\":\"WebGL2\","
                    "\"diskCacheHeader\":{\"backendType\":\"WebGL2\",\"engineCacheVersion\":1,\"driverVersion\":\"0.0.0\",\"buildId\":\"\"},"
                    "\"tiers\":{\"bootstrap\":[{\"variantKey\":\"missing_in_warmup\",\"backend\":\"WebGL2\","
                    "\"binaryHash\":\"1111111111111111111111111111111111111111111111111111111111111111\"}],"
                    "\"scene\":[],\"optional\":[]},\"totalVariants\":1}");
            CHECK(missingMan.LoadFromJson(alloc.Context(), missingJson).IsOk());
            WarmupReport fbRep{};
            CHECK(fbLib.WarmupFromManifest(missingMan, WarmupTier::Optional, &fbRep).IsOk());
            CHECK(fbRep.succeeded == 1u);
            CHECK(fbRep.fallbackUsed == 1u);
            CHECK(fbRep.failed == 0u);
            ++fallbackRecovered;

            fbLib.Shutdown();
            device.CollectGarbage();
            CHECK(device.Stats().liveResources == 0u);
        }
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    MixU64(crossBackendRejected);
    MixU64(missingStrictRejected);
    MixU64(fallbackRecovered);
    printf("SHADER-S4 PASS cross_backend_rejected=%" PRIu64 " missing_strict=%" PRIu64
           " fallback_recovered=%" PRIu64 " leaks=%" PRIu64 "\n",
           crossBackendRejected, missingStrictRejected, fallbackRecovered, alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S5: Duplicate Loading, Device Lost, Roundtrip Serialization & 25-Cycle Zero-Leak Stress
// ---------------------------------------------------------------------------
void RunS5DuplicatesDeviceLostAndStress(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t dupBundleRejected = 0;
    uint64_t dupAcquireHits = 0;
    uint64_t stressCycles = 25u;
    uint64_t totalCreated = 0;
    uint64_t totalDestroyed = 0;

    {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        WarmupManifest vkManifest;
        WarmupManifest glManifest;
        CHECK(vkManifest.LoadFromJson(alloc.Context(), AsText(fx.vulkanManifest)).IsOk());
        CHECK(glManifest.LoadFromJson(alloc.Context(), AsText(fx.webgl2Manifest)).IsOk());

        // 1. Duplicate bundle mount & repeated AcquireVariant deduplication
        {
            ShaderLibraryConfig cfg{};
            cfg.targetBackend = rhi::BackendType::Vulkan;
            ShaderLibrary lib;
            CHECK(lib.Initialize(alloc.Context(), device, cfg).IsOk());
            CHECK(lib.MountBundle(AsSpan(fx.vulkanBundle)).IsOk());
            const Result<MountReport> dup = lib.MountBundle(AsSpan(fx.vulkanBundle));
            CHECK(dup.IsErr() && dup.Code() == ErrorCode::AlreadyExists);
            CHECK(lib.MountedBundleCount() == 1u);
            CHECK(lib.Stats().rejectedDuplicates == 1u);
            ++dupBundleRejected;

            // Duplicate variantKey in a second distinct bundle -> DuplicateKey!
            ShaderArtifactBundle parsed;
            CHECK(parsed.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
            const ShaderVariantArtifact* first = parsed.Entry(0);
            ShaderVariantInput collide{};
            collide.shaderId = first->shaderId;
            collide.variantKey = first->variantKey;
            collide.entryPoint = first->entryPoint;
            collide.stage = first->stage;
            collide.targetBackend = first->targetBackend;
            collide.payloadFormat = first->payloadFormat;
            collide.surfaceKind = first->surfaceKind;
            collide.compiled = true;
            collide.payload = first->payload;
            collide.layoutSha256 = first->layoutSha256;
            collide.reflectionSha256 = first->reflectionSha256;
            Array<uint8_t> collideWire(alloc.Context());
            CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                        Span<const ShaderVariantInput>(&collide, 1u), collideWire)
                          .IsOk());
            CHECK(lib.MountBundle(AsSpan(collideWire)).Code() == ErrorCode::DuplicateKey);
            CHECK(lib.MountedBundleCount() == 1u);
            ++dupBundleRejected;

            // Acquire same variant 20 times -> 1 creation + 19 cache hits, identical handle.
            const Result<AcquiredShader> a0 = lib.AcquireVariant(first->variantKey);
            CHECK(a0.IsOk() && !a0.Value().fromCache);
            for (int k = 0; k < 19; ++k) {
                const Result<AcquiredShader> ak = lib.AcquireVariant(first->variantKey);
                CHECK(ak.IsOk() && ak.Value().fromCache);
                CHECK(ak.Value().handle == a0.Value().handle);
                CHECK(ak.Value().variantHash64 == a0.Value().variantHash64);
                ++dupAcquireHits;
            }
            CHECK(lib.Stats().modulesCreated == 1u);

            lib.Shutdown();
            device.CollectGarbage();
            CHECK(device.Stats().liveResources == 0u);
        }

        // 2. 25 full mount -> warmup -> acquire -> clear -> reload -> shutdown cycles across Vulkan & WebGL2
        for (uint64_t cycle = 0; cycle < stressCycles; ++cycle) {
            const bool useVulkan = (cycle % 2u) == 0u;
            const WarmupManifest& man = useVulkan ? vkManifest : glManifest;
            const Array<uint8_t>& bun = useVulkan ? fx.vulkanBundle : fx.webgl2Bundle;

            ShaderLibraryConfig cfg{};
            cfg.targetBackend = useVulkan ? rhi::BackendType::Vulkan : rhi::BackendType::WebGL2;
            cfg.diskCacheIdentity.gpuVendorId = man.Header().gpuVendorId;
            cfg.diskCacheIdentity.deviceId = man.Header().deviceId;
            cfg.diskCacheIdentity.driverVersion = man.Header().driverVersion.View();
            cfg.diskCacheIdentity.backendType = cfg.targetBackend;
            cfg.diskCacheIdentity.engineCacheVersion = man.Header().engineCacheVersion;
            cfg.diskCacheIdentity.buildId = man.Header().buildId.View();

            ShaderLibrary lib;
            CHECK(lib.Initialize(alloc.Context(), device, cfg).IsOk());
            CHECK(lib.MountBundle(AsSpan(bun)).IsOk());
            CHECK(lib.WarmupFromManifest(man).IsOk());
            // Second warmup hits cache 100%
            WarmupReport rep2{};
            CHECK(lib.WarmupFromManifest(man, WarmupTier::Optional, &rep2).IsOk());
            CHECK(rep2.cacheHits == man.EntryCount());
            // Clear cache and re-warm once
            lib.ClearModuleCache();
            device.CollectGarbage();
            CHECK(device.Stats().liveResources == 0u);
            CHECK(lib.WarmupFromManifest(man).IsOk());

            totalCreated += lib.Stats().modulesCreated;
            lib.Shutdown();
            totalDestroyed += lib.Stats().modulesDestroyed;
            device.CollectGarbage();
            CHECK(device.Stats().liveResources == 0u);
        }
        CHECK(totalCreated == totalDestroyed);

        // 3. DeviceLost rejection & clean Shutdown
        {
            auto lostDevRes = MakeNullDevice(alloc.Context());
            CHECK(lostDevRes.IsOk());
            rhi::NullDevice& lostDev = *lostDevRes.Value();

            ShaderLibraryConfig cfg{};
            cfg.targetBackend = rhi::BackendType::Vulkan;
            ShaderLibrary lib;
            CHECK(lib.Initialize(alloc.Context(), lostDev, cfg).IsOk());
            CHECK(lib.MountBundle(AsSpan(fx.vulkanBundle)).IsOk());
            CHECK(lib.WarmupFromManifest(vkManifest).IsOk());

            lostDev.SimulateDeviceLost(ErrorCode::DeviceLost);
            CHECK(lib.AcquireVariant(vkManifest.Entry(0)->variantKey.View()).Code() == ErrorCode::DeviceLost);
            CHECK(lib.WarmupFromManifest(vkManifest).Code() == ErrorCode::DeviceLost);
            lib.Shutdown();
        }

        // 4. Exhaustive OOM rollback sweeps across ShaderArtifactBundle (v1/v2), ShaderLibrary::MountBundle,
        //    ShaderLibrary::MountPackageV2, and render::PipelineCache — preserving prior state with 0 leaks!
        {
            HeapAllocator oomHeap;
            ShaderOomAllocator oomAlloc(oomHeap);
            const AllocatorContext oomCtx = MakeAllocatorContext(oomAlloc);

            // 4a) ShaderArtifactBundle::LoadFromBytes (v1) fresh + replacement OOM sweep
            {
                uint32_t v1OomSteps = 0u;
                for (uint64_t step = 0u; step < 64u; ++step) {
                    ShaderArtifactBundle b;
                    oomAlloc.Arm(step);
                    const Result<void> r = b.LoadFromBytes(oomCtx, AsSpan(fx.vulkanBundle));
                    oomAlloc.Disarm();
                    if (r.IsOk()) {
                        break;
                    }
                    CHECK(r.Code() == ErrorCode::OutOfMemory && !b.IsLoaded());
                    CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);
                    ++v1OomSteps;
                }
                CHECK(v1OomSteps >= 2u);

                // Replacement OOM sweep preserves already-loaded bundle intact!
                ShaderArtifactBundle loaded;
                CHECK(loaded.LoadFromBytes(oomCtx, AsSpan(fx.vulkanBundle)).IsOk());
                const Digest32 origSha = loaded.BundleSha256();
                const size_t origCount = loaded.VariantCount();
                const uint64_t baseBytes = oomHeap.ActiveBytes();
                for (uint64_t step = 0u; step < 64u; ++step) {
                    oomAlloc.Arm(step);
                    const Result<void> r = loaded.LoadFromBytes(oomCtx, AsSpan(fx.webgl2Bundle));
                    oomAlloc.Disarm();
                    if (r.IsOk()) {
                        break;
                    }
                    CHECK(r.Code() == ErrorCode::OutOfMemory && loaded.IsLoaded() &&
                          loaded.BundleSha256() == origSha && loaded.VariantCount() == origCount);
                    CHECK(oomHeap.ActiveBytes() == baseBytes);
                }
            }
            CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);

            // 4b) ShaderArtifactBundle::LoadFromBytes (v2 Metal) OOM sweep
            {
                uint8_t metalWire[kMetalV2FixtureSize]{};
                BuildValidMetalV2Fixture(metalWire);
                BundleLoadOptions metalOpts{};
                metalOpts.expectedBackend = rhi::BackendType::Metal;
                metalOpts.metalMinIosVersion = 0x000f0000u;
                metalOpts.metalMslVersion = 0x00020400u;

                uint32_t v2OomSteps = 0u;
                for (uint64_t step = 0u; step < 64u; ++step) {
                    ShaderArtifactBundle b;
                    oomAlloc.Arm(step);
                    const Result<void> r = b.LoadFromBytes(oomCtx, {metalWire, kMetalV2FixtureSize}, metalOpts);
                    oomAlloc.Disarm();
                    if (r.IsOk()) {
                        break;
                    }
                    CHECK(r.Code() == ErrorCode::OutOfMemory && !b.IsLoaded());
                    CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);
                    ++v2OomSteps;
                }
                CHECK(v2OomSteps >= 2u);
            }
            CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);

            // 4c) ShaderLibrary::MountBundle OOM rollback preserving prior mounted bundle & cached handle
            {
                ShaderArtifactBundle parsedVk;
                CHECK(parsedVk.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
                const ShaderVariantArtifact* e0 = parsedVk.Entry(0);
                const ShaderVariantArtifact* e1 = parsedVk.Entry(1);
                CHECK(e0 != nullptr && e1 != nullptr);

                auto makeOneBundle = [&](const ShaderVariantArtifact* src, StringView keyOverride,
                                         Array<uint8_t>& outWire) noexcept {
                    ShaderVariantInput in{};
                    in.shaderId = src->shaderId;
                    in.variantKey = keyOverride;
                    in.entryPoint = src->entryPoint;
                    in.stage = src->stage;
                    in.targetBackend = rhi::BackendType::Vulkan;
                    in.payloadFormat = ShaderPayloadFormat::Spirv13;
                    in.compiled = true;
                    in.payload = src->payload;
                    in.layoutSha256 = src->layoutSha256;
                    in.reflectionSha256 = src->reflectionSha256;
                    CHECK(SerializeShaderBundle(alloc.Context(), rhi::BackendType::Vulkan,
                                                Span<const ShaderVariantInput>(&in, 1u), outWire).IsOk());
                };
                Array<uint8_t> bun1(alloc.Context());
                Array<uint8_t> bun2(alloc.Context());
                makeOneBundle(e0, StringView("oom_keep_v1"), bun1);
                makeOneBundle(e1, StringView("oom_cand_v2"), bun2);

                ShaderLibrary lib;
                ShaderLibraryConfig cfg{};
                cfg.targetBackend = rhi::BackendType::Vulkan;
                CHECK(lib.Initialize(oomCtx, device, cfg).IsOk());
                CHECK(lib.MountBundle(AsSpan(bun1)).IsOk());
                auto acq1 = lib.AcquireVariant(StringView("oom_keep_v1"));
                CHECK(acq1.IsOk());
                const rhi::ShaderModuleHandle keptHandle = acq1.Value().handle;
                const rhi::ShaderStage wrongStage =
                    (e0->stage == rhi::ShaderStage::Vertex) ? rhi::ShaderStage::Fragment : rhi::ShaderStage::Vertex;
                CHECK(lib.AcquireVariant(StringView("oom_keep_v1"), wrongStage).Code() == ErrorCode::NotFound);

                const uint64_t baseBytes = oomHeap.ActiveBytes();
                uint32_t mountOomSteps = 0u;
                for (uint64_t step = 0u; step < 64u; ++step) {
                    oomAlloc.Arm(step);
                    const Result<MountReport> mr = lib.MountBundle(AsSpan(bun2));
                    oomAlloc.Disarm();
                    if (mr.IsOk()) {
                        break;
                    }
                    CHECK(mr.Code() == ErrorCode::OutOfMemory);
                    CHECK(lib.MountedBundleCount() == 1u && lib.CachedModuleCount() == 1u);
                    CHECK(lib.FindMountedVariant(StringView("oom_keep_v1")) != nullptr);
                    CHECK(lib.FindMountedVariant(StringView("oom_cand_v2")) == nullptr);
                    auto stillCached = lib.AcquireVariant(StringView("oom_keep_v1"));
                    CHECK(stillCached.IsOk() && stillCached.Value().fromCache &&
                          stillCached.Value().handle == keptHandle);
                    CHECK(oomHeap.ActiveBytes() == baseBytes);
                    ++mountOomSteps;
                }
                CHECK(mountOomSteps >= 2u);
                CHECK(lib.MountedBundleCount() == 2u && lib.FindMountedVariant(StringView("oom_cand_v2")) != nullptr);
                lib.Shutdown();
                device.CollectGarbage();
                CHECK(device.Stats().liveResources == 0u);
            }
            CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);

            // 4d) render::PipelineCache Initialize & entry-growth OOM rollback (0 GPU/CPU leaks)
            {
                render::PipelineCache cache;
                oomAlloc.Arm(0u);
                CHECK(cache.Initialize(oomCtx, device).Code() == ErrorCode::OutOfMemory);
                oomAlloc.Disarm();
                CHECK(!cache.IsInitialized() && oomHeap.ActiveBytes() == 0u);

                CHECK(cache.Initialize(oomCtx, device).IsOk());
                ShaderLibrary vkLib;
                ShaderLibraryConfig cfg{};
                cfg.targetBackend = rhi::BackendType::Vulkan;
                CHECK(vkLib.Initialize(alloc.Context(), device, cfg).IsOk());
                CHECK(vkLib.MountBundle(AsSpan(fx.vulkanBundle)).IsOk());
                ShaderArtifactBundle parsedVk;
                CHECK(parsedVk.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
                rhi::ShaderModuleHandle vsH{};
                rhi::ShaderModuleHandle fsH{};
                for (size_t i = 0; i < parsedVk.VariantCount(); ++i) {
                    const ShaderVariantArtifact* a = parsedVk.Entry(i);
                    if (!vsH && a->stage == rhi::ShaderStage::Vertex) vsH = vkLib.AcquireVariant(a->variantKey).Value().handle;
                    if (!fsH && a->stage == rhi::ShaderStage::Fragment) fsH = vkLib.AcquireVariant(a->variantKey).Value().handle;
                }
                auto bglR = device.CreateBindGroupLayout({StringView("OOM.BGL"), 0u, {}});
                CHECK(bglR.IsOk());
                const rhi::BindGroupLayoutHandle bgls[1] = {bglR.Value()};
                auto plR = device.CreatePipelineLayout({StringView("OOM.PL"), {bgls, 1u}});
                CHECK(plR.IsOk());

                // Fill initial 32 reserved PipelineCache slots (16 writeMasks x 2 blends = 32 distinct PSOs)
                for (uint32_t i = 0u; i < 32u; ++i) {
                    rhi::ColorTargetState ct = MakeColorTargetState(
                        rhi::Format::RGBA8Unorm, (i & 16u) ? BlendPreset::Alpha : BlendPreset::Opaque,
                        static_cast<uint8_t>(i & 0x0Fu));
                    rhi::RenderPipelineDesc d{};
                    d.layout = plR.Value();
                    d.vertexShader = vsH;
                    d.fragmentShader = fsH;
                    d.colorTargets = Span<const rhi::ColorTargetState>(&ct, 1u);
                    d.sampleCount = 1u;
                    CHECK(cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, d).IsOk());
                }
                CHECK(cache.Size() == 32u);
                const uint64_t liveBefore33 = device.Stats().liveResources;
                // 33rd PSO forces m_entries growth -> arm OOM, verify OutOfMemory + transient PSO destroyed!
                {
                    rhi::ColorTargetState ct33 = MakeColorTargetState(rhi::Format::RGBA8Unorm, BlendPreset::Premul, 0x0Fu);
                    rhi::RenderPipelineDesc d33{};
                    d33.layout = plR.Value();
                    d33.vertexShader = vsH;
                    d33.fragmentShader = fsH;
                    d33.colorTargets = Span<const rhi::ColorTargetState>(&ct33, 1u);
                    d33.sampleCount = 1u;
                    oomAlloc.Arm(0u);
                    auto r33 = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, d33);
                    oomAlloc.Disarm();
                    CHECK(r33.IsErr() && r33.Code() == ErrorCode::OutOfMemory);
                    CHECK(cache.Size() == 32u);
                    device.CollectGarbage();
                    CHECK(device.Stats().liveResources == liveBefore33);
                    // Lift OOM -> 33rd PSO succeeds cleanly!
                    CHECK(cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, d33).IsOk());
                    CHECK(cache.Size() == 33u);
                }
                cache.DestroyAllPipelines();
                (void)device.DestroyPipelineLayout(plR.Value());
                (void)device.DestroyBindGroupLayout(bglR.Value());
                vkLib.Shutdown();
                device.CollectGarbage();
                CHECK(device.Stats().liveResources == 0u);
            }
            CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);

            // 4e) ShaderLibrary::MountPackageV2 OOM rollback preserving prior active v2 package & lease
            if (fx.g06SamplesDir != nullptr) {
                Array<uint8_t> manBytes(alloc.Context());
                Array<uint8_t> bunBytes(alloc.Context());
                String manPath(alloc.Context());
                String bunPath(alloc.Context());
                CHECK(manPath.TryAssign(StringView(fx.g06SamplesDir)) &&
                      manPath.TryAppend(StringView("/positive/shaders/web/WebGL2/pso_prewarm.json")));
                CHECK(bunPath.TryAssign(StringView(fx.g06SamplesDir)) &&
                      bunPath.TryAppend(StringView("/positive/shaders/web/WebGL2/shaders.nvsh")));
                CHECK(ReadFileBytes(manPath.Data(), alloc.Context(), manBytes));
                CHECK(ReadFileBytes(bunPath.Data(), alloc.Context(), bunBytes));

                ShaderPackageManifest v2Man;
                CHECK(v2Man.LoadFromCanonicalJson(alloc.Context(), AsText(manBytes)).IsOk());
                const NamedBundleBytes named[1] = {
                    {StringView("shaders/web/WebGL2/shaders.nvsh"), AsSpan(bunBytes)},
                };

                ShaderLibrary lib;
                ShaderLibraryConfig glCfg{};
                glCfg.targetBackend = rhi::BackendType::WebGL2;
                CHECK(lib.Initialize(oomCtx, device, glCfg).IsOk());
                PackageLeaseToken lease1{};
                CHECK(lib.MountPackageV2(v2Man, {named, 1u}, &lease1).IsOk());
                CHECK(lease1.IsValid() && lib.IsLeaseLive(lease1));
                const StringView firstKey = v2Man.Stage(0)->variantKey.View();
                auto acq = lib.AcquireVariant(firstKey);
                CHECK(acq.IsOk());
                const rhi::ShaderModuleHandle keptMod = acq.Value().handle;
                const uint64_t baseBytes = oomHeap.ActiveBytes();

                uint32_t v2MountOomSteps = 0u;
                for (uint64_t step = 0u; step < 64u; ++step) {
                    PackageLeaseToken candLease{};
                    oomAlloc.Arm(step);
                    const Result<MountReport> mr = lib.MountPackageV2(v2Man, {named, 1u}, &candLease);
                    oomAlloc.Disarm();
                    if (mr.IsOk()) {
                        CHECK(candLease.IsValid() && lib.ReleasePackageLease(candLease).IsOk());
                        break;
                    }
                    CHECK(mr.Code() == ErrorCode::OutOfMemory && !candLease.IsValid());
                    CHECK(lib.IsLeaseLive(lease1) && lib.MountedBundleCount() == 1u && lib.CachedModuleCount() == 1u);
                    auto stillHit = lib.AcquireVariant(firstKey);
                    CHECK(stillHit.IsOk() && stillHit.Value().fromCache && stillHit.Value().handle == keptMod);
                    CHECK(oomHeap.ActiveBytes() == baseBytes);
                    ++v2MountOomSteps;
                }
                CHECK(v2MountOomSteps >= 2u);
                CHECK(lib.ReleasePackageLease(lease1).IsOk());
                lib.Shutdown();
                device.CollectGarbage();
                CHECK(device.Stats().liveResources == 0u);
            }
            CHECK(oomHeap.ActiveCount() == 0u && oomHeap.ActiveBytes() == 0u);
        }
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    CHECK(alloc.InvalidDeallocationCount() == 0u);
    CHECK(alloc.CrossContextDeallocationCount() == 0u);
    MixU64(dupBundleRejected);
    MixU64(dupAcquireHits);
    MixU64(stressCycles);
    MixU64(totalCreated);
    MixU64(totalDestroyed);
    printf("SHADER-S5 PASS dup_rejected=%" PRIu64 " dup_hits=%" PRIu64 " cycles=%" PRIu64
           " created=%" PRIu64 " destroyed=%" PRIu64 " leaks=%" PRIu64 "\n",
           dupBundleRejected, dupAcquireHits, stressCycles, totalCreated, totalDestroyed, alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S6: v2 Canonical Manifest, Cross-Impl SHA-256 Vectors, DX12 Profile & G06 Samples
// ---------------------------------------------------------------------------
[[nodiscard]] bool ReadRelativeFile(const char* rootDir, const char* relPath, AllocatorContext alloc,
                                    Array<uint8_t>& out) noexcept {
    if (rootDir == nullptr || relPath == nullptr) {
        return false;
    }
    String full(alloc);
    if (!full.TryAssign(StringView(rootDir)) || !full.TryAppend(StringView("/")) ||
        !full.TryAppend(StringView(relPath))) {
        return false;
    }
    return ReadFileBytes(full.Data(), alloc, out);
}

void RunS6V2ManifestAndCrossImplVectors(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t vectorsPassed = 0;
    uint64_t g06PosTargets = 0;
    uint64_t g06NegRejected = 0;
    uint64_t schemaNegRejected = 0;

    {
        // 1. Exact SHADER_PACKAGE.md §6 single-image dual-sampler SHA-256 vector
        //    zNearest -> unit 0, aLinear -> unit 1 (lexicographic name order opposite to logical pair order!)
        {
            StageReflection vs{};
            StageReflection fs{};
            fs.resources = Array<StageReflectionResource>(alloc.Context());
            fs.pairs = Array<StageReflectionPair>(alloc.Context());

            StageReflectionResource rTex{};
            rTex.group = 2u; rTex.binding = 0u; rTex.kind = ReflectionResourceKind::Texture;
            StageReflectionResource rSmp0{};
            rSmp0.group = 2u; rSmp0.binding = 1u; rSmp0.kind = ReflectionResourceKind::Sampler;
            StageReflectionResource rSmp1{};
            rSmp1.group = 2u; rSmp1.binding = 2u; rSmp1.kind = ReflectionResourceKind::Sampler;
            CHECK(fs.resources.Reserve(3u));
            CHECK(fs.resources.TryPushBack(std::move(rTex)));
            CHECK(fs.resources.TryPushBack(std::move(rSmp0)));
            CHECK(fs.resources.TryPushBack(std::move(rSmp1)));

            StageReflectionPair p0{};
            p0.imageGroup = 2u; p0.imageBinding = 0u; p0.samplerGroup = 2u; p0.samplerBinding = 1u;
            p0.name = String(alloc.Context());
            CHECK(p0.name.TryAssign(StringView("zNearest")));
            p0.mayOptimize = false;
            StageReflectionPair p1{};
            p1.imageGroup = 2u; p1.imageBinding = 0u; p1.samplerGroup = 2u; p1.samplerBinding = 2u;
            p1.name = String(alloc.Context());
            CHECK(p1.name.TryAssign(StringView("aLinear")));
            p1.mayOptimize = false;
            CHECK(fs.pairs.Reserve(2u));
            CHECK(fs.pairs.TryPushBack(std::move(p0)));
            CHECK(fs.pairs.TryPushBack(std::move(p1)));

            Array<ProgramResourceEntry> mergedLayout(alloc.Context());
            ProgramMapping mergedMapping{};
            Digest32 mergedSha{};
            ShaderPackageDiagnostic diag{};
            CHECK(MergeStageReflections(alloc.Context(), vs, fs, true, false,
                                        mergedLayout, mergedMapping, mergedSha, &diag).IsOk());
            String canonical(alloc.Context());
            Digest32 serSha{};
            CHECK(SerializeProgramMappingCanonical(alloc.Context(), mergedMapping, canonical, serSha).IsOk());
            CHECK(canonical.View() ==
                  StringView("{\"blocks\":[],\"metalBindings\":[],\"pairs\":[[2,0,2,1,0,[[2,\"zNearest\",false]]],[2,0,2,2,1,[[2,\"aLinear\",false]]]]}"));
            char hex[65]{};
            FormatDigestHex(mergedSha, hex);
            CHECK(StringView(hex, 64u) ==
                  StringView("3ffc3487868a0d16ce8ac70637982751aa7af263aebdef2dbfbe5dccae409fc5"));
            CHECK(serSha == mergedSha);
            ++vectorsPassed;
        }

        // 2. Exact SHADER_PACKAGE.md §6 empty mapping SHA-256 vector
        {
            StageReflection vs{};
            StageReflection fs{};
            Array<ProgramResourceEntry> mergedLayout(alloc.Context());
            ProgramMapping mergedMapping{};
            Digest32 mergedSha{};
            CHECK(MergeStageReflections(alloc.Context(), vs, fs, true, false,
                                        mergedLayout, mergedMapping, mergedSha, nullptr).IsOk());
            char hex[65]{};
            FormatDigestHex(mergedSha, hex);
            CHECK(StringView(hex, 64u) ==
                  StringView("a16b51a2a4563ccc94897ae8fbd38dc1be4175aecbf75746b0335bcee8771132"));
            ++vectorsPassed;
        }

        // 2b. NV-9 (S2): ESSL cross-kind UBO + combined sampler name collision MUST fail DuplicateKey / Program
        {
            StageReflection vs{};
            StageReflection fs{};
            vs.blocks = Array<StageReflectionBlock>(alloc.Context());
            fs.pairs = Array<StageReflectionPair>(alloc.Context());
            StageReflectionBlock blk{};
            blk.group = 0u; blk.binding = 0u;
            blk.name = String(alloc.Context());
            CHECK(blk.name.TryAssign(StringView("uSharedAlias")));
            CHECK(vs.blocks.Reserve(1u) && vs.blocks.TryPushBack(std::move(blk)));
            StageReflectionPair pr{};
            pr.imageGroup = 2u; pr.imageBinding = 0u; pr.samplerGroup = 2u; pr.samplerBinding = 1u;
            pr.name = String(alloc.Context());
            CHECK(pr.name.TryAssign(StringView("uSharedAlias")));
            CHECK(fs.pairs.Reserve(1u) && fs.pairs.TryPushBack(std::move(pr)));

            Array<ProgramResourceEntry> ml(alloc.Context());
            ProgramMapping mm{};
            Digest32 sha{};
            ShaderPackageDiagnostic diag{};
            const Result<void> res = MergeStageReflections(alloc.Context(), vs, fs, true, false, ml, mm, sha, &diag);
            CHECK(res.IsErr() && res.Code() == ErrorCode::DuplicateKey);
            CHECK(diag.code == ShaderPackageErrorCode::Program);
            ++schemaNegRejected;
        }

        // 3. RFC-0014 §6 Metal VS buffer slot >= 2 check
        {
            StageReflection vs{};
            StageReflection fs{};
            vs.metalBindings = Array<StageMetalBinding>(alloc.Context());
            CHECK(vs.metalBindings.Reserve(1u));
            CHECK(vs.metalBindings.TryPushBack(StageMetalBinding{0u, 0u, 0u, ReflectionResourceKind::Buffer, 1u}));
            Array<ProgramResourceEntry> ml(alloc.Context());
            ProgramMapping mm{};
            Digest32 sha{};
            ShaderPackageDiagnostic diag{};
            CHECK(MergeStageReflections(alloc.Context(), vs, fs, false, true, ml, mm, sha, &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Program);

            vs.metalBindings.Data()[0].index = 2u;
            CHECK(MergeStageReflections(alloc.Context(), vs, fs, false, true, ml, mm, sha, &diag).IsOk());
            ++vectorsPassed;
        }

        // 4. Frozen target/backend profiles (windows/D3D12 accepted, windows/Vulkan rejected!)
        {
            TargetBackendProfile prof{};
            CHECK(ResolveTargetBackendProfile(StringView("web"), StringView("WebGL2"), prof) && prof.nvshVersion == 1u && prof.isEssl);
            CHECK(ResolveTargetBackendProfile(StringView("android"), StringView("GLES3"), prof) && prof.nvshVersion == 1u && prof.isEssl);
            CHECK(ResolveTargetBackendProfile(StringView("android"), StringView("Vulkan"), prof) && prof.nvshVersion == 1u && !prof.isEssl);
            CHECK(ResolveTargetBackendProfile(StringView("windows"), StringView("D3D12"), prof) &&
                  prof.nvshVersion == 1u && prof.nvshBackend == rhi::BackendType::D3D12 &&
                  prof.payloadFormat == ShaderPayloadFormat::Dxil);
            CHECK(ResolveTargetBackendProfile(StringView("ios"), StringView("Metal"), prof) && prof.nvshVersion == 2u && prof.isMetal);
            CHECK(!ResolveTargetBackendProfile(StringView("windows"), StringView("Vulkan"), prof));
            CHECK(!ResolveTargetBackendProfile(StringView("web"), StringView("Auto"), prof));
            ++vectorsPassed;
        }

        // 5. Empty, corrupt, BOM, whitespace, and v1-on-v2 manifest rejections
        {
            ShaderPackageManifest m;
            ShaderPackageDiagnostic diag{};
            CHECK(m.LoadFromCanonicalJson(alloc.Context(), StringView(""), &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Artifact);
            ++schemaNegRejected;

            CHECK(m.LoadFromCanonicalJson(alloc.Context(), StringView("{corrupt"), &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Schema);
            ++schemaNegRejected;

            const char bomJson[] = "\xEF\xBB\xBF{}";
            CHECK(m.LoadFromCanonicalJson(alloc.Context(), StringView(bomJson, sizeof(bomJson) - 1u), &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Schema);
            ++schemaNegRejected;

            CHECK(m.LoadFromCanonicalJson(alloc.Context(), StringView("{ \"schemaVersion\": 2 }"), &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Schema);
            ++schemaNegRejected;

            CHECK(m.LoadFromCanonicalJson(alloc.Context(), AsText(fx.webgl2Manifest), &diag).IsErr());
            CHECK(diag.code == ShaderPackageErrorCode::Schema);
            CHECK(!m.IsLoaded());
            ++schemaNegRejected;
        }

        // 6. Real G06 positive & negative v2 samples cross-check (if --g06-samples-dir provided)
        if (fx.g06SamplesDir != nullptr) {
            const char* targets[3] = {"web/WebGL2", "android/GLES3", "android/Vulkan"};
            String webFirstVar(alloc.Context());
            String glesFirstVar(alloc.Context());

            for (size_t ti = 0; ti < 3u; ++ti) {
                String relMan(alloc.Context());
                String relBun(alloc.Context());
                CHECK(relMan.TryAssign(StringView("positive/shaders/")) && relMan.TryAppend(StringView(targets[ti])) &&
                      relMan.TryAppend(StringView("/pso_prewarm.json")));
                CHECK(relBun.TryAssign(StringView("positive/shaders/")) && relBun.TryAppend(StringView(targets[ti])) &&
                      relBun.TryAppend(StringView("/shaders.nvsh")));

                Array<uint8_t> manBytes(alloc.Context());
                Array<uint8_t> bunBytes(alloc.Context());
                CHECK(ReadRelativeFile(fx.g06SamplesDir, relMan.Data(), alloc.Context(), manBytes));
                CHECK(ReadRelativeFile(fx.g06SamplesDir, relBun.Data(), alloc.Context(), bunBytes));

                ShaderPackageManifest manifest;
                ShaderPackageDiagnostic diag{};
                const Result<void> loadRes = manifest.LoadFromCanonicalJson(alloc.Context(), AsText(manBytes), &diag);
                if (loadRes.IsErr()) {
                    fprintf(stderr, "G06 pos %s failed: code=%s msg=%s field=%s\n", targets[ti],
                            ShaderPackageErrorCodeName(diag.code), diag.message.Data(), diag.fieldPath.Data());
                }
                CHECK(loadRes.IsOk());
                CHECK(manifest.IsLoaded());
                CHECK(manifest.StageCount() >= 10u);
                CHECK(manifest.ProgramCount() >= 4u);
                CHECK(manifest.PipelineCount() >= 4u);
                CHECK(manifest.UseCount() >= 4u);

                if (ti == 0u && manifest.StageCount() > 0u) {
                    CHECK(webFirstVar.TryAssign(manifest.Stage(0)->variantKey.View()));
                } else if (ti == 1u && manifest.StageCount() > 0u) {
                    CHECK(glesFirstVar.TryAssign(manifest.Stage(0)->variantKey.View()));
                }

                ShaderArtifactBundle bundle;
                CHECK(bundle.LoadFromBytes(alloc.Context(), AsSpan(bunBytes)).IsOk());
                String pkgBundlePath(alloc.Context());
                CHECK(pkgBundlePath.TryAssign(StringView("shaders/")) &&
                      pkgBundlePath.TryAppend(StringView(targets[ti])) &&
                      pkgBundlePath.TryAppend(StringView("/shaders.nvsh")));
                const Result<size_t> valRes = manifest.ValidateBundleForPath(bundle, pkgBundlePath.View(), &diag);
                if (valRes.IsErr()) {
                    fprintf(stderr, "G06 validate %s failed: code=%s msg=%s\n", targets[ti],
                            ShaderPackageErrorCodeName(diag.code), diag.message.Data());
                }
                CHECK(valRes.IsOk() && valRes.Value() == manifest.StageCount());
                if (ti < 2u) {
                    // Both ESSL profiles share NVSH backend 2. Profile identity must still agree.
                    auto dev = MakeNullDevice(alloc.Context());
                    CHECK(dev.IsOk());
                    if (dev.IsErr()) return;
                    ShaderLibrary lib;
                    ShaderLibraryConfig cfg{};
                    cfg.targetBackend = rhi::BackendType::WebGL2;
                    cfg.graphicsProfile = ti == 0u ? rhi::GraphicsProfile::AndroidGLES3 : rhi::GraphicsProfile::WebWebGL2;
                    CHECK(lib.Initialize(alloc.Context(), *dev.Value(), cfg).IsOk());
                    const NamedBundleBytes input{pkgBundlePath.View(), AsSpan(bunBytes)};
                    CHECK(lib.MountPackageV2(manifest, {&input, 1u}, nullptr, &diag).IsErr());
                    CHECK(diag.code == ShaderPackageErrorCode::Target && lib.MountedBundleCount() == 0u);
                    cfg.graphicsProfile = manifest.Profile().graphicsProfile;
                    CHECK(lib.Initialize(alloc.Context(), *dev.Value(), cfg).IsOk());
                    PackageLeaseToken lease{};
                    CHECK(lib.MountPackageV2(manifest, {&input, 1u}, &lease, &diag).IsOk());
                    CHECK(lib.ReleasePackageLease(lease).IsOk());
                }

                // Build RHI PipelineProgramDesc for every pipeline and verify Unorm8x4/Uint32 present.
                bool sawUnorm8x4 = false;
                bool sawUint32 = false;
                for (size_t pi = 0; pi < manifest.PipelineCount(); ++pi) {
                    PreparedPipelineProgramDesc prep{};
                    CHECK(manifest.BuildRhiPipelineProgramDesc(alloc.Context(), pi, prep, &diag).IsOk());
                    CHECK(prep.programDesc.version == rhi::kPipelineProgramDescVersion1);
                    for (size_t ai = 0; ai < prep.vertexAttributes.Size(); ++ai) {
                        if (prep.vertexAttributes[ai].format == rhi::VertexFormat::Unorm8x4) sawUnorm8x4 = true;
                        if (prep.vertexAttributes[ai].format == rhi::VertexFormat::Uint32) sawUint32 = true;
                    }
                }
                CHECK(sawUnorm8x4 && sawUint32);
                ++g06PosTargets;

                // Failed load MUST NOT clobber previously loaded valid manifest!
                if (ti == 0u) {
                    const Digest32 prevSha = manifest.ManifestSha256();
                    CHECK(manifest.LoadFromCanonicalJson(alloc.Context(), StringView("{broken"), &diag).IsErr());
                    CHECK(manifest.IsLoaded() && manifest.ManifestSha256() == prevSha);
                }
            }
            CHECK(webFirstVar.View() != glesFirstVar.View());

            // G06 negative manifest samples -> verify ordered §5 diagnostic codes
            struct NegSpec {
                const char* relPath;
                ShaderPackageErrorCode expectedCode;
            };
            const NegSpec negManifests[] = {
                {"negative/neg_shader_schema_duplicate_key/pso_prewarm.json", ShaderPackageErrorCode::Schema},
                {"negative/neg_shader_schema_non_canonical/pso_prewarm.json", ShaderPackageErrorCode::Schema},
                {"negative/neg_shader_schema_v1_manifest/pso_prewarm.json", ShaderPackageErrorCode::Schema},
                {"negative/neg_shader_target_windows_vulkan_rejected/pso_prewarm.json", ShaderPackageErrorCode::Target},
                {"negative/neg_shader_target_metal_in_v1/pso_prewarm.json", ShaderPackageErrorCode::Target},
                {"negative/neg_shader_stage_fs_offscreen/pso_prewarm.json", ShaderPackageErrorCode::Stage},
                {"negative/neg_shader_program_swapped_dual_sampler_units/pso_prewarm.json", ShaderPackageErrorCode::Program},
                {"negative/neg_shader_program_cross_stage_conflict/pso_prewarm.json", ShaderPackageErrorCode::Program},
                {"negative/neg_shader_pipeline_flags_float_mismatch/pso_prewarm.json", ShaderPackageErrorCode::Pipeline},
                {"negative/neg_shader_pipeline_disabled_blend_non_identity/pso_prewarm.json", ShaderPackageErrorCode::Pipeline},
                {"negative/neg_shader_coverage_missing_required_variant/pso_prewarm.json", ShaderPackageErrorCode::Coverage},
                {"negative/neg_shader_coverage_slot_count/pso_prewarm.json", ShaderPackageErrorCode::Coverage},
                {"negative/neg_shader_coverage_unreachable_pipeline/pso_prewarm.json", ShaderPackageErrorCode::Coverage},
            };
            for (size_t ni = 0; ni < sizeof(negManifests) / sizeof(negManifests[0]); ++ni) {
                Array<uint8_t> negBytes(alloc.Context());
                CHECK(ReadRelativeFile(fx.g06SamplesDir, negManifests[ni].relPath, alloc.Context(), negBytes));
                if (!negBytes.IsEmpty()) {
                    ShaderPackageManifest badMan;
                    ShaderPackageDiagnostic diag{};
                    const Result<void> r = badMan.LoadFromCanonicalJson(alloc.Context(), AsText(negBytes), &diag);
                    if (diag.code != negManifests[ni].expectedCode) {
                        fprintf(stderr, "%s: unexpected %s (%s)\n", negManifests[ni].relPath,
                                ShaderPackageErrorCodeName(diag.code), diag.message.Data());
                    }
                    CHECK(r.IsErr());
                    CHECK(diag.code == negManifests[ni].expectedCode);
                    CHECK(!badMan.IsLoaded());
                    ++g06NegRejected;
                }
            }
            // G06 negative NVSH bundles (Auto backend, NVSH version 2)
            const char* negBundles[] = {
                "negative/neg_nvsh_auto_backend/bad.nvsh",
                "negative/neg_nvsh_version_2_rejected_by_v1/bad.nvsh",
            };
            for (size_t ni = 0; ni < 2u; ++ni) {
                Array<uint8_t> negBytes(alloc.Context());
                CHECK(ReadRelativeFile(fx.g06SamplesDir, negBundles[ni], alloc.Context(), negBytes));
                if (!negBytes.IsEmpty()) {
                    ShaderArtifactBundle badBun;
                    CHECK(badBun.LoadFromBytes(alloc.Context(), AsSpan(negBytes)).IsErr());
                    ++g06NegRejected;
                }
            }
        }
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    MixU64(vectorsPassed);
    MixU64(g06PosTargets);
    MixU64(g06NegRejected);
    MixU64(schemaNegRejected);
    printf("SHADER-S6 PASS vectors=%" PRIu64 " g06_pos=%" PRIu64 " g06_neg=%" PRIu64
           " schema_neg=%" PRIu64 " leaks=%" PRIu64 "\n",
           vectorsPassed, g06PosTargets, g06NegRejected, schemaNegRejected, alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S7: Single-Entry RenderCore PipelineCache & MaterialBindingCache
// ---------------------------------------------------------------------------
double g_syntheticClockUs = 0.0;
double SyntheticNowUs() noexcept {
    g_syntheticClockUs += 10.0;
    return g_syntheticClockUs;
}

bool LeaseCheckAdapter(void* ctx, render::PipelineLeaseTag tag, rhi::u32 epoch) noexcept {
    const auto* reg = static_cast<const LeaseRegistry*>(ctx);
    return reg != nullptr && reg->IsLive(PackageLeaseToken{tag.id, tag.generation}, epoch);
}

void RunS7PipelineCacheAndMaterialBindings(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t blendPsos = 0;
    uint64_t collisionPsos = 0;
    uint64_t leaseRejects = 0;
    uint64_t bindingDedupHits = 0;

    {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        // 1. Verify all 5 unified BlendPresets produce distinct valid states.
        const BlendPreset presets[5] = {
            BlendPreset::Opaque, BlendPreset::Alpha, BlendPreset::Premul,
            BlendPreset::Additive, BlendPreset::Multiply,
        };
        for (size_t i = 0; i < 5u; ++i) {
            const BlendPresetSpec& sp = GetBlendPresetSpec(presets[i]);
            CHECK(sp.preset == presets[i]);
            CHECK(BlendPresetName(presets[i])[0] != '\0');
            if (presets[i] == BlendPreset::Opaque) {
                CHECK(!sp.blend.enabled);
            } else {
                CHECK(sp.blend.enabled);
            }
        }

        // Create VS + FS + PipelineLayout on NullDevice using real Vulkan bundle variants.
        ShaderLibraryConfig vkCfg{};
        vkCfg.targetBackend = rhi::BackendType::Vulkan;
        ShaderLibrary lib;
        CHECK(lib.Initialize(alloc.Context(), device, vkCfg).IsOk());
        CHECK(lib.MountBundle(AsSpan(fx.vulkanBundle)).IsOk());

        ShaderArtifactBundle parsed;
        CHECK(parsed.LoadFromBytes(alloc.Context(), AsSpan(fx.vulkanBundle)).IsOk());
        rhi::ShaderModuleHandle vsHandle{};
        rhi::ShaderModuleHandle fsHandle{};
        for (size_t i = 0; i < parsed.VariantCount(); ++i) {
            const ShaderVariantArtifact* a = parsed.Entry(i);
            if (!vsHandle && a->stage == rhi::ShaderStage::Vertex) {
                auto r = lib.AcquireVariant(a->variantKey, rhi::ShaderStage::Vertex);
                CHECK(r.IsOk());
                if (r.IsOk()) vsHandle = r.Value().handle;
            }
            if (!fsHandle && a->stage == rhi::ShaderStage::Fragment) {
                auto r = lib.AcquireVariant(a->variantKey, rhi::ShaderStage::Fragment);
                CHECK(r.IsOk());
                if (r.IsOk()) fsHandle = r.Value().handle;
            }
        }
        CHECK(vsHandle.IsValid() && fsHandle.IsValid());

        auto bglRes = device.CreateBindGroupLayout({StringView("S7.BGL"), 0u, {}});
        CHECK(bglRes.IsOk());
        const rhi::BindGroupLayoutHandle bgls[1] = {bglRes.Value()};
        auto plRes = device.CreatePipelineLayout({StringView("S7.PL"), Span<const rhi::BindGroupLayoutHandle>(bgls, 1u)});
        CHECK(plRes.IsOk());
        const rhi::PipelineLayoutHandle plHandle = plRes.Value();

        LeaseRegistry leases;
        CHECK(leases.Initialize(alloc.Context()).IsOk());
        Digest32 pkgDigestA{}; pkgDigestA.bytes[0] = 0xAAu;
        Digest32 pkgDigestB{}; pkgDigestB.bytes[0] = 0xBBu;
        auto leaseARes = leases.AcquireLease(device.GetEpoch(), pkgDigestA);
        auto leaseBRes = leases.AcquireLease(device.GetEpoch(), pkgDigestB);
        CHECK(leaseARes.IsOk() && leaseBRes.IsOk());
        const PackageLeaseToken leaseA = leaseARes.Value();
        const PackageLeaseToken leaseB = leaseBRes.Value();
        CHECK(leases.IsLiveForPackage(leaseA, device.GetEpoch(), pkgDigestA));
        CHECK(!leases.IsLiveForPackage(leaseA, device.GetEpoch(), pkgDigestB));
        {
            LeaseRegistry reusable;
            CHECK(reusable.Initialize(alloc.Context()).IsOk());
            const auto oldLease = reusable.AcquireLease(device.GetEpoch(), pkgDigestA);
            CHECK(oldLease.IsOk());
            reusable.Reset();
            CHECK(reusable.Initialize(alloc.Context()).IsOk());
            const auto newLease = reusable.AcquireLease(device.GetEpoch(), pkgDigestA);
            CHECK(newLease.IsOk() && !reusable.IsLive(oldLease.Value(), device.GetEpoch()));
            CHECK(reusable.IsLive(newLease.Value(), device.GetEpoch()));
        }

        render::PipelineCache cache;
        CHECK(cache.Initialize(alloc.Context(), device).IsOk());
        cache.SetLeaseValidator(render::PipelineLeaseValidator{&leases, LeaseCheckAdapter});

        const rhi::VertexBufferLayout vbQuad[1] = {{0u, 48u, true}};
        const rhi::VertexAttribute attrsQuad[2] = {
            {0u, 0u, rhi::VertexFormat::Float32x4, 0u},
            {1u, 0u, rhi::VertexFormat::Unorm8x4, 16u},
        };
        const rhi::VertexBufferLayout vbMesh[1] = {{0u, 20u, false}};
        const rhi::VertexAttribute attrsMesh[2] = {
            {0u, 0u, rhi::VertexFormat::Float32x2, 0u},
            {1u, 0u, rhi::VertexFormat::Uint32, 16u},
        };

        auto makeDesc = [&](BlendPreset preset, bool useMesh, rhi::ColorTargetState& ctStorage) noexcept {
            ctStorage = MakeColorTargetState(rhi::Format::RGBA8Unorm, preset, 0x0Fu);
            rhi::RenderPipelineDesc d{};
            d.label = StringView(BlendPresetName(preset));
            d.layout = plHandle;
            d.vertexShader = vsHandle;
            d.fragmentShader = fsHandle;
            d.vertexLayout.buffers = useMesh ? Span<const rhi::VertexBufferLayout>(vbMesh, 1u)
                                             : Span<const rhi::VertexBufferLayout>(vbQuad, 1u);
            d.vertexLayout.attributes = useMesh ? Span<const rhi::VertexAttribute>(attrsMesh, 2u)
                                                : Span<const rhi::VertexAttribute>(attrsQuad, 2u);
            d.colorTargets = Span<const rhi::ColorTargetState>(&ctStorage, 1u);
            d.sampleCount = 1u;
            return d;
        };

        g_syntheticClockUs = 0.0;
        const render::PipelineLeaseTag tagA{leaseA.id, leaseA.generation};
        const render::PipelineLeaseTag tagB{leaseB.id, leaseB.generation};

        // 2. Same program (vsHandle, fsHandle) with 4 different blends -> 4 distinct PSOs, 1 distinct program!
        rhi::RenderPipelineHandle blendHandles[4]{};
        for (size_t i = 0; i < 4u; ++i) {
            rhi::ColorTargetState ct{};
            const rhi::RenderPipelineDesc d = makeDesc(presets[i], false, ct);
            auto r = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, d, tagA, SyntheticNowUs);
            CHECK(r.IsOk() && !r.Value().fromCache);
            blendHandles[i] = r.Value().handle;
            for (size_t prev = 0; prev < i; ++prev) {
                CHECK(blendHandles[i] != blendHandles[prev]);
            }
            // Immediate re-acquire MUST hit cache with identical handle!
            auto rHit = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, d, tagA, SyntheticNowUs);
            CHECK(rHit.IsOk() && rHit.Value().fromCache && rHit.Value().handle == blendHandles[i]);
            ++blendPsos;
        }
        CHECK(cache.Stats().distinctPrograms == 1u);
        CHECK(cache.Misses() == 4u && cache.Hits() == 4u);

        // Record first bind + first draw on 2 of 4 PSOs -> prewarmedUnusedCount == 2!
        cache.RecordPipelineBound(blendHandles[0], 1u);
        cache.RecordPipelineFirstDraw(blendHandles[0], 1u, 15.0);
        cache.RecordPipelineBound(blendHandles[1], 1u);
        cache.RecordPipelineFirstDraw(blendHandles[1], 1u, 25.0);
        const render::PipelineCacheStats stMid = cache.Stats();
        CHECK(stMid.firstBoundCount == 2u && stMid.firstDrawnCount == 2u && stMid.prewarmedUnusedCount == 2u);
        CHECK(stMid.totalCreateUs > 0.0 && stMid.totalFirstDrawUs == 40.0);

        // 3. Forced identical 128-bit hash: DIFFERENT layout & DIFFERENT blend -> collision bucket keeps ALL live!
        {
            const rhi::PipelineKey128 forced{0x1122334455667788ULL, 0x99AABBCCDDEEFF00ULL};
            rhi::ColorTargetState ct1{}, ct2{}, ct3{};
            const rhi::RenderPipelineDesc dQuad = makeDesc(BlendPreset::Multiply, false, ct1);
            const rhi::RenderPipelineDesc dMesh = makeDesc(BlendPreset::Multiply, true, ct2);
            const rhi::RenderPipelineDesc dMeshAlpha = makeDesc(BlendPreset::Alpha, true, ct3);

            auto c1 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dQuad, forced, tagB, SyntheticNowUs);
            auto c2 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dMesh, forced, tagB, SyntheticNowUs);
            auto c3 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dMeshAlpha, forced, tagB, SyntheticNowUs);
            CHECK(c1.IsOk() && c2.IsOk() && c3.IsOk());
            CHECK(!c1.Value().fromCache && !c2.Value().fromCache && !c3.Value().fromCache);
            CHECK(c1.Value().handle != c2.Value().handle && c2.Value().handle != c3.Value().handle &&
                  c1.Value().handle != c3.Value().handle);
            CHECK(cache.Stats().hashCollisions >= 2u);

            // Re-lookup all 3 colliding entries -> each hits its own exact handle!
            auto h1 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dQuad, forced, tagB, SyntheticNowUs);
            auto h2 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dMesh, forced, tagB, SyntheticNowUs);
            auto h3 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dMeshAlpha, forced, tagB, SyntheticNowUs);
            CHECK(h1.IsOk() && h1.Value().fromCache && h1.Value().handle == c1.Value().handle);
            CHECK(h2.IsOk() && h2.Value().fromCache && h2.Value().handle == c2.Value().handle);
            CHECK(h3.IsOk() && h3.Value().fromCache && h3.Value().handle == c3.Value().handle);
            collisionPsos = 3u;
        }

        // 4. Expired lease rejection & selective InvalidateLease
        {
            CHECK(leases.ReleaseLease(leaseA).IsOk());
            rhi::ColorTargetState ct{};
            const rhi::RenderPipelineDesc d = makeDesc(BlendPreset::Opaque, false, ct);
            auto rej = cache.GetOrCreateEx(render::ShaderDomain::Canvas2D, d, tagA, SyntheticNowUs);
            CHECK(rej.IsErr() && rej.Code() == ErrorCode::InvalidState);
            CHECK(cache.Stats().leaseRejections >= 1u);
            ++leaseRejects;

            // InvalidateLease(tagA, true) destroys the 4 leaseA pipelines while preserving the 3 leaseB pipelines!
            const size_t evicted = cache.InvalidateLease(tagA, true);
            CHECK(evicted == 4u && cache.Size() == 3u);
        }

        // 4b. Pipeline cache hash collision across different PipelineLayouts & ShaderDomains +
        //     layout-swap invalidation (destroyed/recreated BGL/PL in same slot evicts stale PSO!)
        {
            const rhi::BindingLayoutEntry uboEntry[1] = {
                {0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Vertex, 1u},
            };
            auto bgl2Res = device.CreateBindGroupLayout({StringView("S7.BGL2"), 0u, {uboEntry, 1u}});
            CHECK(bgl2Res.IsOk());
            const rhi::BindGroupLayoutHandle bgls2[1] = {bgl2Res.Value()};
            auto pl2Res = device.CreatePipelineLayout({StringView("S7.PL2"), {bgls2, 1u}});
            CHECK(pl2Res.IsOk());

            rhi::ColorTargetState ct1{}, ct2{};
            rhi::RenderPipelineDesc dPl1 = makeDesc(BlendPreset::Opaque, false, ct1);
            rhi::RenderPipelineDesc dPl2 = makeDesc(BlendPreset::Opaque, false, ct2);
            dPl2.layout = pl2Res.Value();

            // Natural canonical keys differ when PipelineLayout or ShaderDomain differs.
            const rhi::PipelineKey128 natK1 = render::PipelineCache::ComputeKey(render::ShaderDomain::Canvas2D, dPl1);
            const rhi::PipelineKey128 natK2 = render::PipelineCache::ComputeKey(render::ShaderDomain::Canvas2D, dPl2);
            const rhi::PipelineKey128 natK3 = render::PipelineCache::ComputeKey(render::ShaderDomain::PostProcess, dPl2);
            CHECK(natK1 != natK2 && natK2 != natK3 && natK1 != natK3);

            // Forced identical 128-bit key across DIFFERENT PipelineLayouts & ShaderDomains:
            // must NEVER alias; all 3 distinct PSOs stay live and hit their own handles!
            const rhi::PipelineKey128 forcedLayoutKey{0xCAFEBABE00000001ULL, 0xDEADBEEF00000002ULL};
            const uint64_t colBefore = cache.Stats().hashCollisions;
            auto lp1 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dPl1, forcedLayoutKey, tagB, SyntheticNowUs);
            auto lp2 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dPl2, forcedLayoutKey, tagB, SyntheticNowUs);
            auto lp3 = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::PostProcess, dPl2, forcedLayoutKey, tagB, SyntheticNowUs);
            CHECK(lp1.IsOk() && lp2.IsOk() && lp3.IsOk());
            CHECK(!lp1.Value().fromCache && !lp2.Value().fromCache && !lp3.Value().fromCache);
            CHECK(lp1.Value().handle != lp2.Value().handle && lp2.Value().handle != lp3.Value().handle &&
                  lp1.Value().handle != lp3.Value().handle);
            CHECK(cache.Stats().hashCollisions > colBefore);
            auto lp1Hit = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dPl1, forcedLayoutKey, tagB, SyntheticNowUs);
            auto lp2Hit = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dPl2, forcedLayoutKey, tagB, SyntheticNowUs);
            auto lp3Hit = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::PostProcess, dPl2, forcedLayoutKey, tagB, SyntheticNowUs);
            CHECK(lp1Hit.IsOk() && lp1Hit.Value().fromCache && lp1Hit.Value().handle == lp1.Value().handle);
            CHECK(lp2Hit.IsOk() && lp2Hit.Value().fromCache && lp2Hit.Value().handle == lp2.Value().handle);
            CHECK(lp3Hit.IsOk() && lp3Hit.Value().fromCache && lp3Hit.Value().handle == lp3.Value().handle);
            collisionPsos += 3u;

            // Layout-swap invalidation:
            // 1. Live PSO blocks DestroyPipelineLayout (InvalidState) until retired.
            CHECK(device.DestroyPipelineLayout(pl2Res.Value()).Code() == ErrorCode::InvalidState);
            // 2. Destroy PSOs using pl2 + destroy pl2 + destroy bgl2 -> recreate bgl2' & pl2' (bumped generation)
            //    and force-lookup with the SAME key: PipelineCache MUST evict the stale entries and rebuild!
            CHECK(device.DestroyRenderPipeline(lp2.Value().handle).IsOk());
            CHECK(device.DestroyRenderPipeline(lp3.Value().handle).IsOk());
            CHECK(device.DestroyPipelineLayout(pl2Res.Value()).IsOk());
            CHECK(device.DestroyBindGroupLayout(bgl2Res.Value()).IsOk());
            device.CollectGarbage();

            auto bgl2New = device.CreateBindGroupLayout({StringView("S7.BGL2.Swapped"), 0u, {uboEntry, 1u}});
            CHECK(bgl2New.IsOk() && bgl2New.Value() != bgl2Res.Value());
            const rhi::BindGroupLayoutHandle bgls2New[1] = {bgl2New.Value()};
            auto pl2New = device.CreatePipelineLayout({StringView("S7.PL2.Swapped"), {bgls2New, 1u}});
            CHECK(pl2New.IsOk() && pl2New.Value() != pl2Res.Value());

            rhi::ColorTargetState ctSwap{};
            rhi::RenderPipelineDesc dSwap = makeDesc(BlendPreset::Opaque, false, ctSwap);
            dSwap.layout = pl2New.Value();
            const uint64_t staleBefore = cache.Stats().staleEvictions;
            const uint64_t telEvictBefore = cache.Telemetry().evictions;
            auto rebuilt = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::Canvas2D, dSwap, forcedLayoutKey, tagB, SyntheticNowUs);
            CHECK(rebuilt.IsOk() && !rebuilt.Value().fromCache && rebuilt.Value().handle != lp2.Value().handle);
            CHECK(cache.Stats().staleEvictions > staleBefore && cache.Telemetry().evictions > telEvictBefore);

            // Clean up swapped layout after destroying cache pipelines referencing it
            CHECK(device.DestroyRenderPipeline(rebuilt.Value().handle).IsOk());
            // Evict any remaining lp3 stale entry by querying PostProcess with dSwap
            auto rebuiltPost = cache.GetOrCreateWithForcedKeyForTest(render::ShaderDomain::PostProcess, dSwap, forcedLayoutKey, tagB, SyntheticNowUs);
            CHECK(rebuiltPost.IsOk() && !rebuiltPost.Value().fromCache && rebuiltPost.Value().handle != lp3.Value().handle);
            CHECK(device.DestroyRenderPipeline(rebuiltPost.Value().handle).IsOk());
            CHECK(device.DestroyPipelineLayout(pl2New.Value()).IsOk());
            CHECK(device.DestroyBindGroupLayout(bgl2New.Value()).IsOk());
            device.CollectGarbage();
        }

        // 5. MaterialBindingCache: dedup, forced digest collision, expired lease & stale epoch rejection
        {
            MaterialBindingCache mbc;
            CHECK(mbc.Initialize(alloc.Context()).IsOk());
            const uint8_t uboA[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
            const uint8_t uboB[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 99};

            MaterialBindingSnapshotDesc dA{};
            dA.deviceEpoch = device.GetEpoch();
            dA.lease = leaseB;
            dA.materialId = StringView("fx.tint");
            dA.passId = StringView("alpha");
            dA.pipelineLayout = plHandle;
            dA.constantBytes = Span<const uint8_t>(uboA, sizeof(uboA));

            auto id1 = mbc.AcquireSnapshot(dA, device.GetEpoch(), &leases);
            auto id2 = mbc.AcquireSnapshot(dA, device.GetEpoch(), &leases);
            CHECK(id1.IsOk() && id2.IsOk() && id1.Value() == id2.Value());
            CHECK(mbc.Stats().dedupHits == 1u);
            bindingDedupHits = mbc.Stats().dedupHits;

            // Forced identical digest with different UBO bytes -> MUST NOT dedup!
            Digest32 forcedDig{}; forcedDig.bytes[0] = 0x42u;
            MaterialBindingSnapshotDesc dB = dA;
            dB.constantBytes = Span<const uint8_t>(uboB, sizeof(uboB));
            auto col1 = mbc.AcquireSnapshotWithDigestForTest(dA, device.GetEpoch(), forcedDig, &leases);
            auto col2 = mbc.AcquireSnapshotWithDigestForTest(dB, device.GetEpoch(), forcedDig, &leases);
            CHECK(col1.IsOk() && col2.IsOk() && col1.Value() != col2.Value());
            CHECK(mbc.Stats().digestCollisions >= 1u);

            // Expired leaseA rejected!
            MaterialBindingSnapshotDesc dExpired = dA;
            dExpired.lease = leaseA;
            CHECK(mbc.AcquireSnapshot(dExpired, device.GetEpoch(), &leases).Code() == ErrorCode::InvalidState);
            CHECK(mbc.AcquireSnapshot(dExpired, device.GetEpoch(), nullptr).Code() == ErrorCode::InvalidState);
            CHECK(mbc.ResolveSnapshot(id1.Value(), device.GetEpoch(), nullptr).Code() == ErrorCode::InvalidState);
            ++leaseRejects;

            // Stale device epoch rejected!
            CHECK(mbc.AcquireSnapshot(dA, device.GetEpoch() + 1u, &leases).Code() == ErrorCode::CrossContext);
            CHECK(mbc.Stats().epochRejections >= 1u);

            mbc.Reset();
        }

        cache.DestroyAllPipelines();
        (void)device.DestroyPipelineLayout(plHandle);
        (void)device.DestroyBindGroupLayout(bglRes.Value());
        lib.Shutdown();
        device.CollectGarbage();
        CHECK(device.Stats().liveResources == 0u);
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    MixU64(blendPsos);
    MixU64(collisionPsos);
    MixU64(leaseRejects);
    MixU64(bindingDedupHits);
    printf("SHADER-S7 PASS blend_psos=%" PRIu64 " collision_psos=%" PRIu64 " lease_rejects=%" PRIu64
           " binding_dedup=%" PRIu64 " leaks=%" PRIu64 "\n",
           blendPsos, collisionPsos, leaseRejects, bindingDedupHits, alloc.ActiveCount());
}

// ---------------------------------------------------------------------------
// S8: Tiered Prewarm (Bootstrap/Scene/Optional), Descending k vs Driver Failure, & Separated Timings
// ---------------------------------------------------------------------------
struct S8SinkContext {
    rhi::IDevice* device = nullptr;
    render::PipelineCache* cache = nullptr;
    struct Layout {
        rhi::PipelineLayoutHandle handle{};
        rhi::BindGroupLayoutHandle groups[kMaxDescriptorGroups]{};
        uint32_t count = 0;
    };
    Layout layouts[32]{};
    bool failOnSlotCount8 = false;
    uint32_t k8Attempted = 0;
    uint32_t k4Attempted = 0;

    void DestroyLayouts() noexcept {
        for (const Layout& layout : layouts) {
            if (layout.handle.IsValid()) {
                CHECK(device->DestroyPipelineLayout(layout.handle).IsOk());
            }
            for (uint32_t group = 0; group < layout.count; ++group) {
                CHECK(device->DestroyBindGroupLayout(layout.groups[group]).IsOk());
            }
        }
    }
};

Result<rhi::PipelineLayoutHandle> S8ResolveLayout(void* ctx, const ShaderPackageManifest& manifest,
                                                  size_t pipelineIndex) noexcept {
    auto* s = static_cast<S8SinkContext*>(ctx);
    const uint32_t programIndex = manifest.Pipeline(pipelineIndex)->programIndex;
    if (programIndex >= 32u) {
        return Error{ErrorCode::OutOfCapacity, StringView("S8"), StringView("too many fixture programs"), 0};
    }
    S8SinkContext::Layout& layout = s->layouts[programIndex];
    if (layout.handle.IsValid()) {
        return layout.handle;
    }
    const Array<ProgramResourceEntry>& resources = manifest.Program(programIndex)->materialLayout;
    size_t i = 0;
    while (i < resources.Size()) {
        rhi::BindingLayoutEntry entries[kMaxDescriptorBindings]{};
        size_t count = 0;
        while (i < resources.Size() && resources[i].group == layout.count) {
            const ProgramResourceEntry& res = resources[i++];
            const rhi::BindingType type = res.kind == ReflectionResourceKind::Buffer ? rhi::BindingType::UniformBuffer
                    : res.kind == ReflectionResourceKind::Texture ? rhi::BindingType::SampledTexture
                                                                  : rhi::BindingType::Sampler;
            entries[count++] = {res.binding, type, static_cast<rhi::ShaderStage>(res.stageVisibility), 1u};
        }
        const auto group = s->device->CreateBindGroupLayout(
                {StringView("S8.BGL"), layout.count, Span<const rhi::BindingLayoutEntry>(entries, count)});
        if (group.IsErr()) {
            fprintf(stderr, "S8 group %u rejected at entry %u: %s\n", layout.count,
                    group.GetError().position, group.GetError().message.Data());
            return group.GetError();
        }
        layout.groups[layout.count++] = group.Value();
    }
    const auto result = s->device->CreatePipelineLayout(
            {StringView("S8.PL"), Span<const rhi::BindGroupLayoutHandle>(layout.groups, layout.count)});
    if (result.IsOk()) {
        layout.handle = result.Value();
    }
    return result;
}

Result<PipelineSinkResult> S8GetOrCreatePipeline(void* ctx,
                                                 const ShaderPackageManifest& manifest,
                                                 size_t pipelineIndex,
                                                 const rhi::RenderPipelineDesc& desc,
                                                 PackageLeaseToken lease) noexcept {
    auto* s = static_cast<S8SinkContext*>(ctx);
    const PipelineRecordV2* pipe = manifest.Pipeline(pipelineIndex);
    if (pipe != nullptr) {
        const ProgramRecordV2* prog = manifest.Program(pipe->programIndex);
        if (prog != nullptr && manifest.Stage(prog->fsIndex)->request.shaderId.View() == StringView("multi_slot.f")) {
            if (prog->mapping.pairs.Size() == 8u) {
                ++s->k8Attempted;
                if (s->failOnSlotCount8) {
                    return Result<PipelineSinkResult>::Failure(
                            Error{ErrorCode::CompileFailed, StringView("S8.Driver"), StringView("injected GPU driver PSO failure on legal k=8"), 8u});
                }
            } else if (prog->mapping.pairs.Size() == 4u) {
                ++s->k4Attempted;
            }
        }
    }
    // Keep the cross-backend refusal test separate from Null's PSO validation.
    // Retain the original reflected mapping, layouts and all shader inputs.
    CHECK(desc.programDesc != nullptr && desc.programDesc->targetBackend == manifest.Profile().nvshBackend);
    CHECK(s->device->CreateRenderPipeline(desc).Code() == ErrorCode::UnsupportedPlatform);
    rhi::PipelineProgramDesc nullProgram = *desc.programDesc;
    nullProgram.targetBackend = rhi::BackendType::Null;
    rhi::RenderPipelineDesc nullDesc = desc;
    nullDesc.programDesc = &nullProgram;
    auto res = s->cache->GetOrCreateEx(render::ShaderDomain::Canvas2D, nullDesc,
                                       render::PipelineLeaseTag{lease.id, lease.generation}, SyntheticNowUs);
    if (res.IsErr()) {
        fprintf(stderr, "S8 pipeline %zu rejected: %s at %u\n", pipelineIndex,
                res.GetError().message.Data(), res.GetError().position);
        return res.GetError();
    }
    return Result<PipelineSinkResult>::Success(
            PipelineSinkResult{res.Value().handle, res.Value().fromCache, res.Value().createUs});
}

void RunS8LoadTiersKSelectionAndTimings(const FixtureFiles& fx) noexcept {
    HeapAllocator alloc;
    uint64_t bootReady = 0;
    uint64_t sceneReady = 0;
    uint64_t kDowngraded = 0;
    uint64_t driverFailNotMasked = 0;
    uint64_t timingsSeparated = 0;

    if (fx.g06SamplesDir != nullptr) {
        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        rhi::NullDevice& device = *devRes.Value();

        Array<uint8_t> manBytes(alloc.Context());
        Array<uint8_t> bunBytes(alloc.Context());
        CHECK(ReadRelativeFile(fx.g06SamplesDir, "positive/shaders/web/WebGL2/pso_prewarm.json", alloc.Context(), manBytes));
        CHECK(ReadRelativeFile(fx.g06SamplesDir, "positive/shaders/web/WebGL2/shaders.nvsh", alloc.Context(), bunBytes));

        ShaderPackageManifest manifest;
        ShaderPackageDiagnostic diag{};
        CHECK(manifest.LoadFromCanonicalJson(alloc.Context(), AsText(manBytes), &diag).IsOk());

        ShaderLibraryConfig glCfg{};
        glCfg.targetBackend = rhi::BackendType::WebGL2;
        ShaderLibrary lib;
        CHECK(lib.Initialize(alloc.Context(), device, glCfg).IsOk());

        const NamedBundleBytes bundles[1] = {{StringView("shaders/web/WebGL2/shaders.nvsh"), AsSpan(bunBytes)}};
        PackageLeaseToken lease{};
        auto mountRes = lib.MountPackageV2(manifest, Span<const NamedBundleBytes>(bundles, 1u), &lease, &diag);
        CHECK(mountRes.IsOk());
        CHECK(lease.IsValid() && lib.IsLeaseLive(lease));

        render::PipelineCache cache;
        CHECK(cache.Initialize(alloc.Context(), device).IsOk());
        cache.SetLeaseValidator(render::PipelineLeaseValidator{const_cast<LeaseRegistry*>(&lib.Leases()), LeaseCheckAdapter});

        S8SinkContext sinkCtx{};
        sinkCtx.device = &device;
        sinkCtx.cache = &cache;
        PipelinePrewarmSink sink{&sinkCtx, S8ResolveLayout, S8GetOrCreatePipeline};

        // 1. Constrained device (maxSampledTexturesPerShaderStage = 6): k=8 skipped -> selects k=4 cleanly!
        rhi::Limits lim6 = device.GetLimits();
        lim6.maxSampledTexturesPerShaderStage = 6u;
        g_syntheticClockUs = 0.0;

        PackageWarmupReport bootRep{};
        CHECK(lib.WarmupPackageTier(manifest, lease, WarmupTier::Bootstrap, StringView(""), lim6, sink, &bootRep, &diag, SyntheticNowUs, 42.0).IsOk());
        CHECK(bootRep.builtinPipelinesRequired > 0u && bootRep.builtinPipelinesReady == bootRep.builtinPipelinesRequired);
        CHECK(bootRep.timings.manifestParseUs == 42.0);
        CHECK(bootRep.timings.moduleCreateUs > 0.0 && bootRep.timings.programLinkUs > 0.0 &&
              bootRep.timings.fullPsoReadyUs >= bootRep.timings.moduleCreateUs + bootRep.timings.programLinkUs);
        bootReady = bootRep.builtinPipelinesReady;
        timingsSeparated = 1u;

        PackageWarmupReport sceneRep{};
        CHECK(lib.WarmupPackageTier(manifest, lease, WarmupTier::Scene, StringView("battle"), lim6, sink, &sceneRep, &diag, SyntheticNowUs, 42.0).IsOk());
        CHECK(sceneRep.projectPipelinesReady > 0u);
        sceneReady = sceneRep.projectPipelinesReady;
        // The multi-slot family is required only by arena. Built-in Quad's four
        // samplers do not count as a successful fallback for a project use.
        CHECK(sinkCtx.k8Attempted == 0u && sinkCtx.k4Attempted == 0u);
        CHECK(lib.WarmupPackageTier(manifest, lease, WarmupTier::Scene, StringView("arena"),
                                    lim6, sink, &sceneRep, &diag, SyntheticNowUs, 42.0).IsOk());
        CHECK(sinkCtx.k8Attempted == 0u && sinkCtx.k4Attempted == 1u);
        kDowngraded = 1u;

        // Optional tier
        PackageWarmupReport optRep{};
        CHECK(lib.WarmupPackageTier(manifest, lease, WarmupTier::Optional, StringView("battle"), lim6, sink, &optRep, &diag, SyntheticNowUs, 42.0).IsOk());

        // 2. Full device (maxSampledTexturesPerShaderStage = 8) with injected driver failure on legal k=8:
        //    MUST fail closed with shader_device and NOT silently fall back to k=4!
        cache.DestroyAllPipelines();
        sinkCtx.k8Attempted = 0u;
        sinkCtx.k4Attempted = 0u;
        sinkCtx.failOnSlotCount8 = true;
        rhi::Limits lim8 = device.GetLimits();
        lim8.maxSampledTexturesPerShaderStage = 8u;
        PackageWarmupReport failRep{};
        const Result<PackageWarmupReport> failRes =
                lib.WarmupPackageTier(manifest, lease, WarmupTier::Scene, StringView("arena"), lim8, sink, &failRep, &diag, SyntheticNowUs, 10.0);
        CHECK(failRes.Code() == ErrorCode::CompileFailed);
        CHECK(diag.code == ShaderPackageErrorCode::Device && diag.errorCode == ErrorCode::CompileFailed);
        CHECK(sinkCtx.k8Attempted == 1u && sinkCtx.k4Attempted == 0u);
        driverFailNotMasked = sinkCtx.k8Attempted == 1u && sinkCtx.k4Attempted == 0u ? 1u : 0u;
        sinkCtx.failOnSlotCount8 = false;
        CHECK(lib.WarmupPackageTier(manifest, lease, WarmupTier::Scene, StringView("arena"),
                                    lim8, sink, &sceneRep, &diag, SyntheticNowUs, 10.0).IsOk());
        CHECK(sinkCtx.k8Attempted == 2u && sinkCtx.k4Attempted == 0u);

        // 3. Release package lease -> WarmupPackageTier rejects expired lease!
        CHECK(lib.ReleasePackageLease(lease).IsOk());
        CHECK(!lib.IsLeaseLive(lease));
        CHECK(lib.WarmupPackageTier(manifest, lease, WarmupTier::Bootstrap, StringView(""), lim8, sink, nullptr, &diag).IsErr());

        cache.DestroyAllPipelines();
        sinkCtx.DestroyLayouts();
        lib.Shutdown();
        device.CollectGarbage();
        CHECK(device.Stats().liveResources == 0u);
    }

    CHECK(alloc.ActiveCount() == 0u);
    CHECK(alloc.ActiveBytes() == 0u);
    MixU64(bootReady);
    MixU64(sceneReady);
    MixU64(kDowngraded);
    MixU64(driverFailNotMasked);
    MixU64(timingsSeparated);
    printf("SHADER-S8 PASS boot=%" PRIu64 " scene=%" PRIu64 " k_downgraded=%" PRIu64
           " driver_fail_closed=%" PRIu64 " timings=%" PRIu64 " leaks=%" PRIu64 "\n",
           bootReady, sceneReady, kDowngraded, driverFailNotMasked, timingsSeparated, alloc.ActiveCount());
}

// S9: G12's actual Web builtin package. Inspect the descriptor handed to the
// device, since a self-consistent manifest can still describe the wrong GLSL inputs.
Result<PipelineSinkResult> CheckBuiltinPipeline(void* ctx, const ShaderPackageManifest& manifest,
                                               size_t index, const rhi::RenderPipelineDesc& desc,
                                               PackageLeaseToken lease) noexcept {
    const auto* program = desc.programDesc;
    if (program == nullptr) {
        return Error{ErrorCode::InvalidArgument, StringView("S9"), StringView("missing program"), 0};
    }
    const bool quad = desc.label.StartsWith(StringView("Runtime2D.Quad"));
    CHECK(quad || desc.label.StartsWith(StringView("Runtime2D.Mesh")));
    CHECK(program->uniformBlocks.Size() == 1u && program->uniformBlocks[0].byteSize == 32u);
    CHECK(program->combinedSamplers.Size() == (quad ? 4u : 1u));
    CHECK(desc.vertexLayout.attributes.Size() == (quad ? 5u : 3u));
    const uint32_t colorLocation = quad ? 2u : 1u;
    uint32_t integers = 0;
    for (const auto& attr : desc.vertexLayout.attributes) {
        if (attr.location == colorLocation || (quad && attr.location == 3u)) {
            const auto expected = attr.location == colorLocation ? rhi::VertexFormat::Uint8x4 : rhi::VertexFormat::Uint32;
            CHECK(attr.format == expected);
            ++integers;
        }
    }
    CHECK(integers == (quad ? 2u : 1u));
    return S8GetOrCreatePipeline(ctx, manifest, index, desc, lease);
}

// G06 companion files are optional on hosts without DXC or the Metal toolchain.
// Supplying a directory requires a complete matching package, including all stages.
void CheckNativePackage(const char* directory, rhi::BackendType backend) noexcept {
    HeapAllocator heap;
    {
        const auto alloc = heap.Context();
        const bool metal = backend == rhi::BackendType::Metal;
        Array<uint8_t> json(alloc);
        Array<uint8_t> bytes(alloc);
        if (!ReadRelativeFile(directory, "pso_prewarm.json", alloc, json) ||
            !ReadRelativeFile(directory, "shaders.nvsh", alloc, bytes) || bytes.Size() == 0u) {
            CHECK(false);
            return;
        }
        ShaderPackageManifest manifest;
        CHECK(manifest.LoadFromCanonicalJson(alloc, AsText(json)).IsOk());
        CHECK(manifest.Profile().nvshBackend == backend && manifest.StageCount() > 0u);
        if (!manifest.IsLoaded() || !manifest.StageCount()) return;
        BundleLoadOptions opts{};
        opts.expectedBackend = backend;
        opts.metalMinIosVersion = 0x000f0000u;
        opts.metalMslVersion = 0x00020400u;
        ShaderArtifactBundle bundle;
        CHECK(bundle.LoadFromBytes(alloc, AsSpan(bytes), opts).IsOk());
        CHECK(bundle.VariantCount() == manifest.StageCount());
        const StringView path = manifest.Stage(0)->bundlePath.View();
        const NamedBundleBytes input{path, AsSpan(bytes)};
        auto device = MakeUnique<ModuleRecorder>(alloc, alloc, backend);
        CHECK(device && device->IsInitialized());
        if (!device || !device->IsInitialized()) return;
        device->bundle = &bundle;
        ShaderLibrary lib;
        ShaderLibraryConfig config{};
        config.targetBackend = backend;
        config.graphicsProfile = manifest.Profile().graphicsProfile;
        if (metal) {
            config.metalMinIosVersion = opts.metalMinIosVersion;
            config.metalMslVersion = opts.metalMslVersion;
        }
        CHECK(lib.Initialize(alloc, *device, config).IsOk());
        if (metal) CHECK(lib.MountBundle(input.bytes, opts).IsErr());
        PackageLeaseToken lease{};
        ShaderPackageDiagnostic diag{};
        if (lib.MountPackageV2(manifest, {&input, 1u}, &lease, &diag).IsErr()) {
            fprintf(stderr, "Native package mount failed: %s\n", ShaderPackageErrorCodeName(diag.code));
            CHECK(false);
            return;
        }
        CHECK(lib.IsLeaseLive(lease) && device->calls == 0u);
        bytes[bytes.Size() - 1u] ^= 1u;
        CHECK(lib.MountPackageV2(manifest, {&input, 1u}).IsErr());
        CHECK(lib.IsLeaseLive(lease) && lib.MountedBundleCount() == 1u && device->calls == 0u);
        for (size_t i = 0; i < bundle.VariantCount(); ++i) {
            const auto& stage = *bundle.Entry(i);
            CHECK(lib.AcquireVariant(stage.variantKey, stage.stage).IsOk());
            CHECK(lib.AcquireVariant(stage.variantKey, stage.stage).IsOk());
        }
        CHECK(device->calls == manifest.StageCount() && lib.CachedModuleCount() == manifest.StageCount());
        CHECK(lib.ReleasePackageLease(lease).IsOk());
        lib.Shutdown();
        device->CollectGarbage();
        CHECK(device->LiveShaderCount() == 0u);
    }
    CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

void RunS9WebBuiltins(const char* directory) noexcept {
    HeapAllocator alloc;
    const uint64_t failuresBefore = g_state.failures;
    PackageWarmupReport first{};
    PackageWarmupReport retry{};
    {
        Array<uint8_t> json(alloc.Context());
        Array<uint8_t> bytes(alloc.Context());
        if (!ReadRelativeFile(directory, "pso_prewarm.json", alloc.Context(), json) ||
            !ReadRelativeFile(directory, "builtin_runtime2d.nvsh", alloc.Context(), bytes) || bytes.Size() == 0u) {
            CHECK(false);
            return;
        }
        ShaderPackageManifest manifest;
        CHECK(manifest.LoadFromCanonicalJson(alloc.Context(), AsText(json)).IsOk());
        CHECK(manifest.BuildId() == StringView("shader-runtime-web"));
        CHECK(manifest.StageCount() == 4u && manifest.ProgramCount() == 2u);
        CHECK(manifest.PipelineCount() == 10u && manifest.BuiltinPipelines().Size() == 10u);

        auto devRes = MakeNullDevice(alloc.Context());
        CHECK(devRes.IsOk());
        if (devRes.IsErr()) return;
        rhi::NullDevice& device = *devRes.Value();
        ShaderLibraryConfig config{};
        config.targetBackend = rhi::BackendType::WebGL2;
        ShaderLibrary lib;
        CHECK(lib.Initialize(alloc.Context(), device, config).IsOk());
        const NamedBundleBytes bundle{StringView("shaders/web/WebGL2/builtin_runtime2d.nvsh"), AsSpan(bytes)};
        const Span<const NamedBundleBytes> bundles(&bundle, 1u);
        PackageLeaseToken lease{};
        CHECK(lib.MountPackageV2(manifest, bundles, &lease).IsOk());
        CHECK(lib.IsLeaseLive(lease));

        render::PipelineCache cache;
        CHECK(cache.Initialize(alloc.Context(), device).IsOk());
        cache.SetLeaseValidator(render::PipelineLeaseValidator{const_cast<LeaseRegistry*>(&lib.Leases()), LeaseCheckAdapter});
        S8SinkContext ctx{};
        ctx.device = &device;
        ctx.cache = &cache;
        PipelinePrewarmSink sink{&ctx, S8ResolveLayout, CheckBuiltinPipeline};
        auto warmup = [&](PackageWarmupReport& report) noexcept {
            return lib.WarmupPackageTier(manifest, lease, WarmupTier::Bootstrap, StringView(""),
                                         device.GetLimits(), sink, &report);
        };
        CHECK(warmup(first).IsOk());
        CHECK(first.builtinPipelinesReady == 10u && first.pipelinesCreated == 10u);
        CHECK(first.distinctPrograms == 2u && first.modulesCreated == 4u);

        PackageLeaseToken second{};
        CHECK(lib.MountPackageV2(manifest, bundles, &second).IsOk());
        CHECK(lib.IsLeaseLive(lease) && lib.IsLeaseLive(second));
        CHECK(lib.MountedBundleCount() == 1u && lib.CachedModuleCount() == 4u);
        CHECK(lib.ReleasePackageLease(second).IsOk());
        CHECK(!lib.IsLeaseLive(second) && lib.IsLeaseLive(lease));
        ShaderLibrary android;
        config.graphicsProfile = rhi::GraphicsProfile::AndroidGLES3;
        CHECK(android.Initialize(alloc.Context(), device, config).IsOk());
        CHECK(android.MountPackageV2(manifest, bundles).IsErr());
        CHECK(android.MountedBundleCount() == 0u && android.CachedModuleCount() == 0u);
        android.Shutdown();

        // A corrupted replacement must not invalidate the published package.
        bytes[bytes.Size() - 1u] ^= 1u;
        PackageLeaseToken rejected{};
        ShaderPackageDiagnostic diag{};
        CHECK(lib.MountPackageV2(manifest, bundles, &rejected, &diag).IsErr());
        CHECK(diag.code == ShaderPackageErrorCode::Stage);
        CHECK(!rejected.IsValid() && lib.IsLeaseLive(lease));
        CHECK(warmup(retry).IsOk());
        CHECK(retry.builtinPipelinesReady == 10u && retry.pipelinesCached == 10u);
        CHECK(retry.modulesCreated == 0u && retry.pipelinesCreated == 0u);
        cache.DestroyAllPipelines();
        ctx.DestroyLayouts();
        CHECK(lib.ReleasePackageLease(lease).IsOk());
        CHECK(!lib.IsLeaseLive(lease));
        lib.Shutdown();
        device.CollectGarbage();
        CHECK(device.Stats().liveResources == 0u);
    }
    CHECK(alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u);
    MixU64(first.builtinPipelinesReady);
    MixU64(retry.pipelinesCached);
    printf("SHADER-S9 %s builtins=%u retry_cached=%u leaks=%" PRIu64 "\n",
           g_state.failures == failuresBefore ? "PASS" : "FAIL",
           first.builtinPipelinesReady, retry.pipelinesCached, alloc.ActiveCount());
}

} // namespace

int main(int argc, char** argv) {
    const char* vulkanBundlePath = nullptr;
    const char* webgl2BundlePath = nullptr;
    const char* multiBundlePath = nullptr;
    const char* vulkanManifestPath = nullptr;
    const char* webgl2ManifestPath = nullptr;
    const char* g06SamplesDir = nullptr;
    const char* webBuiltinDir = nullptr;
    const char* dxilDir = nullptr;
    const char* metalDir = nullptr;

    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--vulkan-bundle") == 0) {
            vulkanBundlePath = argv[i + 1];
        } else if (strcmp(argv[i], "--webgl2-bundle") == 0) {
            webgl2BundlePath = argv[i + 1];
        } else if (strcmp(argv[i], "--multi-bundle") == 0) {
            multiBundlePath = argv[i + 1];
        } else if (strcmp(argv[i], "--vulkan-manifest") == 0) {
            vulkanManifestPath = argv[i + 1];
        } else if (strcmp(argv[i], "--webgl2-manifest") == 0) {
            webgl2ManifestPath = argv[i + 1];
        } else if (strcmp(argv[i], "--g06-samples-dir") == 0) {
            g06SamplesDir = argv[i + 1];
        } else if (strcmp(argv[i], "--web-builtin-dir") == 0) {
            webBuiltinDir = argv[i + 1];
        } else if (strcmp(argv[i], "--dxil-dir") == 0) {
            dxilDir = argv[i + 1];
        } else if (strcmp(argv[i], "--metal-dir") == 0) {
            metalDir = argv[i + 1];
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (vulkanBundlePath == nullptr || webgl2BundlePath == nullptr || multiBundlePath == nullptr ||
        vulkanManifestPath == nullptr || webgl2ManifestPath == nullptr || webBuiltinDir == nullptr) {
        fprintf(stderr,
                "Usage: %s --vulkan-bundle <p> --webgl2-bundle <p> --multi-bundle <p> "
                "--vulkan-manifest <p> --webgl2-manifest <p> --web-builtin-dir <dir>\n",
                argv[0]);
        return 2;
    }

    CHECK(nova::FoundationVersionTag() != nullptr && nova::FoundationVersionTag()[0] != '\0');
    HeapAllocator fixtureAlloc;
    {
        FixtureFiles fx;
        fx.g06SamplesDir = g06SamplesDir;
        if (!ReadFileBytes(vulkanBundlePath, fixtureAlloc.Context(), fx.vulkanBundle) ||
            !ReadFileBytes(webgl2BundlePath, fixtureAlloc.Context(), fx.webgl2Bundle) ||
            !ReadFileBytes(multiBundlePath, fixtureAlloc.Context(), fx.multiBundle) ||
            !ReadFileBytes(vulkanManifestPath, fixtureAlloc.Context(), fx.vulkanManifest) ||
            !ReadFileBytes(webgl2ManifestPath, fixtureAlloc.Context(), fx.webgl2Manifest)) {
            return 3;
        }

        RunS1VulkanOfflineWarmup(fx);
        RunS2WebGL2AndMultiBackendFilter(fx);
        RunS3CorruptionAndUncompiledNegatives(fx);
        RunS4CrossBackendAndFallback(fx);
        RunS5DuplicatesDeviceLostAndStress(fx);
        RunS6V2ManifestAndCrossImplVectors(fx);
        RunS7PipelineCacheAndMaterialBindings(fx);
        RunS8LoadTiersKSelectionAndTimings(fx);
        RunS9WebBuiltins(webBuiltinDir);
        if (dxilDir) CheckNativePackage(dxilDir, rhi::BackendType::D3D12);
        if (metalDir) CheckNativePackage(metalDir, rhi::BackendType::Metal);
    }

    const uint64_t finalLeaks = fixtureAlloc.ActiveCount();
    CHECK(finalLeaks == 0u);
    CHECK(fixtureAlloc.ActiveBytes() == 0u);

    const Digest32 finalDigest = g_state.digestHasher.Finalize();
    char hex[65]{};
    FormatDigestHex(finalDigest, hex);

    printf("SHADER_SUMMARY status=%s checks=%" PRIu64 " failures=%" PRIu64 " leaks=%" PRIu64 " digest=%.16s\n",
           (g_state.failures == 0u && finalLeaks == 0u) ? "PASS" : "FAIL", g_state.checks, g_state.failures,
           finalLeaks, hex);
    return (g_state.failures == 0u && finalLeaks == 0u) ? 0 : 1;
}
