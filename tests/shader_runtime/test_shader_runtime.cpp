#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "backends/null/null_device.hpp"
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

void RecomputeBundleHeaderChecksum(Array<uint8_t>& bytes) noexcept {
    if (bytes.Size() < kShaderBundleHeaderSize) {
        return;
    }
    memset(bytes.Data() + 56u, 0, kSha256Size);
    const Digest32 d = ComputeSha256(Span<const uint8_t>(bytes.Data(), bytes.Size()));
    memcpy(bytes.Data() + 56u, d.bytes, kSha256Size);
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

        // First inspect multi-backend bundle directly for deterministic filtering.
        ShaderArtifactBundle multiBundle;
        CHECK(multiBundle.LoadFromBytes(alloc.Context(), AsSpan(fx.multiBundle)).IsOk());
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
        const Result<MountReport> glMount = glLib.MountBundle(AsSpan(fx.multiBundle));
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
        const Result<MountReport> vkMount = vkLib.MountBundle(AsSpan(fx.multiBundle));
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

} // namespace

int main(int argc, char** argv) {
    const char* vulkanBundlePath = nullptr;
    const char* webgl2BundlePath = nullptr;
    const char* multiBundlePath = nullptr;
    const char* vulkanManifestPath = nullptr;
    const char* webgl2ManifestPath = nullptr;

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
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    if (vulkanBundlePath == nullptr || webgl2BundlePath == nullptr || multiBundlePath == nullptr ||
        vulkanManifestPath == nullptr || webgl2ManifestPath == nullptr) {
        fprintf(stderr,
                "Usage: %s --vulkan-bundle <p> --webgl2-bundle <p> --multi-bundle <p> "
                "--vulkan-manifest <p> --webgl2-manifest <p>\n",
                argv[0]);
        return 2;
    }

    CHECK(nova::FoundationVersionTag() != nullptr && nova::FoundationVersionTag()[0] != '\0');
    HeapAllocator fixtureAlloc;
    {
        FixtureFiles fx;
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
