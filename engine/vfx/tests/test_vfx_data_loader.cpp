#include "vfx_data_loader.hpp"
#include "vfx_plan.hpp"

#ifndef NOVA_VFX_TEST_EXTERNAL_COMPILER
#include "nef1_compiler.cpp"
#else
#include "nef1_compiler.hpp"
namespace nova::vfx {
[[nodiscard]] bool GetNef1AuthoringPresetJson(StringView presetName, StringView& outJson) noexcept;
[[nodiscard]] Result<void> FormatNef1InspectJson(const Nef1Plan& plan, size_t blobBytes, bool hasEnvelope,
                                                 Array<char>& outJson) noexcept;
[[nodiscard]] Result<void> FormatNef1InspectText(const Nef1Plan& plan, size_t blobBytes, bool hasEnvelope,
                                                 Array<char>& outText) noexcept;
} // namespace nova::vfx
#endif

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backends/null/null_device.hpp"

namespace {
using namespace nova;
using namespace nova::vfx;

struct TestState {
    uint32_t checks = 0u;
    uint32_t failures = 0u;
    uint32_t groups = 0u;

    void Check(bool ok, const char* expr, int line) noexcept {
        ++checks;
        if (!ok) {
            ++failures;
            fprintf(stderr, "FAIL line=%d expr=%s\n", line, expr);
        }
    }
};

#define VFX_DATA_CHECK(t, cond) (t).Check(bool(cond), #cond, __LINE__)

struct LimitedAllocatorState {
    HeapAllocator backing;
    size_t maxAllocs = 0u;
    size_t allocCount = 0u;
};

void* LimitedAlloc(void* ud, size_t size, size_t align) noexcept {
    LimitedAllocatorState* st = static_cast<LimitedAllocatorState*>(ud);
    if (st->allocCount >= st->maxAllocs) {
        return nullptr;
    }
    ++st->allocCount;
    return st->backing.Context().AllocateRaw(size, align);
}

bool LimitedDealloc(void* ud, void* ptr, size_t size, size_t align) noexcept {
    LimitedAllocatorState* st = static_cast<LimitedAllocatorState*>(ud);
    return st->backing.Context().DeallocateRaw(ptr, size, align);
}

AllocatorContext MakeLimitedContext(LimitedAllocatorState& st) noexcept {
    AllocatorContext ctx{};
    ctx.state = &st;
    ctx.allocate = &LimitedAlloc;
    ctx.deallocate = &LimitedDealloc;
    ctx.instanceId = NextAllocatorInstanceId();
    return ctx;
}

struct MockResolverState {
    uint32_t texCalls = 0u;
    uint32_t matCalls = 0u;
};

rhi::TextureHandle MockResolveTexture(void* ud, StringView key) noexcept {
    MockResolverState* st = static_cast<MockResolverState*>(ud);
    ++st->texCalls;
    if (key == StringView("tex/spark_atlas")) {
        return rhi::TextureHandle{UINT64_C(0x1001)};
    }
    return rhi::TextureHandle{UINT64_C(0x1999)};
}

uint32_t MockResolveMaterial(void* ud, StringView key) noexcept {
    MockResolverState* st = static_cast<MockResolverState*>(ud);
    ++st->matCalls;
    if (key == StringView("mat/fire_additive")) {
        return 77u;
    }
    return 88u;
}

static const char* kFullEmitterJson = R"JSON({
  "schema": 1,
  "name": "fire_spark_emitter",
  "emitterId": 101,
  "maxParticles": 64,
  "localSpace": false,
  "simMode": "cpu_only",
  "dimensionMode": 2,
  "seed": 11651591643825243912,
  "streamId": 7,
  "attributes": ["position", "velocity", "color", "age", "lifetime", "size", "rotation", "sub_uv"],
  "spawnRate": 120.0,
  "bursts": [
    { "time": 0.0, "count": 8, "cycles": 2, "interval": 0.05 }
  ],
  "lifetimeMin": 0.25,
  "lifetimeMax": 0.5,
  "initShape": {
    "kind": "circle",
    "radius": 6.0
  },
  "velocityMin": [-10.0, -20.0, 0.0],
  "velocityMax": [10.0, -5.0, 0.0],
  "radialSpeedMin": 4.0,
  "radialSpeedMax": 12.0,
  "initialSizeMin": [4.0, 4.0],
  "initialSizeMax": [8.0, 8.0],
  "initialColor": "#FFC850FF",
  "initialRotationMin": 0.0,
  "initialRotationMax": 3.0,
  "angularVelocity": 1.5,
  "defaultZDepth": 0.25,
  "gravity": [0.0, 98.0, 0.0],
  "drag": 0.5,
  "sizeOverLife": [
    { "t": 0.0, "size": [6.0, 6.0] },
    { "t": 0.5, "size": [10.0, 10.0] },
    { "t": 1.0, "size": [2.0, 2.0] }
  ],
  "colorOverLife": [
    { "t": 0.0, "color": [255, 220, 100, 255] },
    { "t": 1.0, "color": "#FF280A00" }
  ],
  "subUv": {
    "columns": 2,
    "rows": 2,
    "frameCount": 4,
    "fps": 0.0,
    "loop": true
  },
  "ribbon": {
    "enabled": true,
    "maxPoints": 16,
    "pointLifetime": 0.2,
    "minVertexDistance": 1.0,
    "widthStart": 10.0,
    "widthEnd": 2.0,
    "colorStart": [100, 220, 255, 255],
    "colorEnd": [100, 220, 255, 0],
    "zDepth": 0.2
  },
  "outputs": [
    {
      "type": "canvas_quad",
      "canvasTarget": "world",
      "materialKey": "mat/fire_additive",
      "textureKey": "tex/spark_atlas",
      "blendMode": "additive",
      "sortingLayer": 2,
      "zIndex": 5,
      "zDepth": 0.25
    },
    {
      "type": "canvas_trail",
      "canvasTarget": "world",
      "materialKey": "mat/fire_additive",
      "textureKey": "tex/spark_atlas",
      "blendMode": "additive",
      "zDepth": 0.2
    }
  ],
  "qualityTiers": {
    "high": { "maxParticles": 64, "spawnRateScale": 1.0, "burstCountScale": 1.0, "ribbonEnabled": true },
    "medium": { "maxParticles": 32, "spawnRateScale": 0.75, "burstCountScale": 0.5, "ribbonEnabled": true },
    "low": { "maxParticles": 16, "spawnRateScale": 0.5, "burstCountScale": 0.25, "ribbonEnabled": false },
    "minimal": { "maxParticles": 8, "spawnRateScale": 0.25, "burstCountScale": 0.0, "ribbonEnabled": false }
  }
})JSON";

static const char* kMultiEffectJson = R"JSON({
  "schema": 1,
  "name": "boss_explosion",
  "assetGuid": 9001,
  "emitters": [
    {
      "name": "core_sparks",
      "emitterId": 201,
      "maxParticles": 32,
      "seed": 424242,
      "streamId": 1,
      "spawnRate": 90.0,
      "bursts": [{ "time": 0.0, "count": 6, "cycles": 1, "interval": 0.0 }],
      "lifetimeMin": 0.2,
      "lifetimeMax": 0.4,
      "initShape": { "kind": "ring", "innerRadius": 2.0, "radius": 8.0 },
      "velocityMin": [-15.0, -30.0],
      "velocityMax": [15.0, -10.0],
      "gravity": [0.0, 120.0],
      "drag": 0.25,
      "materialKey": "mat/spark",
      "textureKey": "tex/spark",
      "blendMode": "additive"
    },
    {
      "name": "smoke_trail",
      "emitterId": 202,
      "maxParticles": 24,
      "seed": 848484,
      "streamId": 2,
      "spawnRate": 45.0,
      "lifetimeMin": 0.3,
      "lifetimeMax": 0.6,
      "initShape": { "kind": "box", "halfExtents": [6.0, 4.0] },
      "velocityMin": [-4.0, -12.0],
      "velocityMax": [4.0, -4.0],
      "gravity": [0.0, -15.0],
      "drag": 1.0,
      "ribbon": {
        "enabled": true,
        "maxPoints": 12,
        "pointLifetime": 0.3,
        "minVertexDistance": 1.5,
        "widthStart": 12.0,
        "widthEnd": 1.0,
        "colorStart": "#808080FF",
        "colorEnd": "#80808000"
      },
      "materialKey": "mat/smoke",
      "textureKey": "tex/smoke",
      "blendMode": "premultiplied_alpha"
    }
  ]
})JSON";

EmitterDesc BuildHandCraftedEquivalent() noexcept {
    EmitterDesc d{};
    d.emitterId = 101u;
    d.simulation.maxParticles = 64u;
    d.simulation.localSpace = false;
    d.simulation.simMode = SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = UINT64_C(11651591643825243912);
    d.simulation.streamId = 7u;
    d.attributeMask = Attr_Position | Attr_Velocity | Attr_Color | Attr_Age | Attr_Lifetime | Attr_Size |
                      Attr_Rotation | Attr_SubUV;
    d.spawnRate = 120.0f;
    d.bursts[0] = BurstEntry{0.0f, 8u, 2u, 0.05f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.25f;
    d.lifetimeMax = 0.5f;
    d.initShape.kind = InitShapeKind::Circle;
    d.initShape.radius = 6.0f;
    d.velocityMin = Vec3(-10.0f, -20.0f, 0.0f);
    d.velocityMax = Vec3(10.0f, -5.0f, 0.0f);
    d.radialSpeedMin = 4.0f;
    d.radialSpeedMax = 12.0f;
    d.initialSizeMin = Vec2(4.0f, 4.0f);
    d.initialSizeMax = Vec2(8.0f, 8.0f);
    d.initialColorRGBA = PackRGBA8(255u, 200u, 80u, 255u);
    d.initialRotationMin = 0.0f;
    d.initialRotationMax = 3.0f;
    d.angularVelocity = 1.5f;
    d.defaultZDepth = 0.25f;
    d.gravity = Vec3(0.0f, 98.0f, 0.0f);
    d.drag = 0.5f;
    d.sizeOverLife.keys[0] = SizeKey{0.0f, Vec2(6.0f, 6.0f)};
    d.sizeOverLife.keys[1] = SizeKey{0.5f, Vec2(10.0f, 10.0f)};
    d.sizeOverLife.keys[2] = SizeKey{1.0f, Vec2(2.0f, 2.0f)};
    d.sizeOverLife.keyCount = 3u;
    d.colorOverLife.keys[0] = ColorKey{0.0f, PackRGBA8(255u, 220u, 100u, 255u)};
    d.colorOverLife.keys[1] = ColorKey{1.0f, PackRGBA8(255u, 40u, 10u, 0u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 2u;
    d.subUv.rows = 2u;
    d.subUv.frameCount = 4u;
    d.subUv.fps = 0.0f;
    d.subUv.loop = true;
    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 16u;
    d.ribbon.pointLifetime = 0.2f;
    d.ribbon.minVertexDistance = 1.0f;
    d.ribbon.widthStart = 10.0f;
    d.ribbon.widthEnd = 2.0f;
    d.ribbon.colorStartRGBA = PackRGBA8(100u, 220u, 255u, 255u);
    d.ribbon.colorEndRGBA = PackRGBA8(100u, 220u, 255u, 0u);
    d.ribbon.zDepth = 0.2f;
    d.outputs[0] = OutputConfig{};
    d.outputs[0].type = OutputType::CanvasQuad;
    d.outputs[0].canvasTarget = CanvasTarget::WorldCanvas;
    d.outputs[0].texture = rhi::TextureHandle{UINT64_C(0x1001)};
    d.outputs[0].materialBindingId = 77u;
    d.outputs[0].blendMode = 2u;
    d.outputs[0].sortingLayer = 2;
    d.outputs[0].zIndex = 5;
    d.outputs[0].zDepth = 0.25f;
    d.outputs[1] = OutputConfig{};
    d.outputs[1].type = OutputType::CanvasTrail;
    d.outputs[1].canvasTarget = CanvasTarget::WorldCanvas;
    d.outputs[1].texture = rhi::TextureHandle{UINT64_C(0x1001)};
    d.outputs[1].materialBindingId = 77u;
    d.outputs[1].blendMode = 2u;
    d.outputs[1].zDepth = 0.2f;
    d.outputCount = 2u;
    return d;
}

void TestGroup1_EmitterEquivalenceAndDeterminism(TestState& t, AllocatorContext alloc) noexcept {
    MockResolverState resState{};
    VfxLoadOptions opts{};
    opts.tier = VfxQualityTier::High;
    opts.resolver.userData = &resState;
    opts.resolver.resolveTexture = &MockResolveTexture;
    opts.resolver.resolveMaterial = &MockResolveMaterial;

    const Result<LoadedEmitterAsset> loadedRes = LoadEmitterFromJson(StringView(kFullEmitterJson), opts);
    VFX_DATA_CHECK(t, loadedRes.IsOk());
    if (loadedRes.IsErr()) return;
    const LoadedEmitterAsset& loaded = loadedRes.Value();

    VFX_DATA_CHECK(t, loaded.IsValid());
    VFX_DATA_CHECK(t, resState.texCalls == 2u && resState.matCalls == 2u);
    VFX_DATA_CHECK(t, loaded.name.Equals(StringView("fire_spark_emitter")));
    VFX_DATA_CHECK(t, loaded.outputKeyCount == 2u);
    VFX_DATA_CHECK(t, loaded.outputKeys[0].blendMode == 2u);
    VFX_DATA_CHECK(t, loaded.outputKeys[0].materialKey.Equals(StringView("mat/fire_additive")));
    VFX_DATA_CHECK(t, loaded.outputKeys[0].textureKey.Equals(StringView("tex/spark_atlas")));

    const EmitterDesc manualDesc = BuildHandCraftedEquivalent();
    const Result<CompiledEmitter> manualCompiled = CompileEmitter(manualDesc);
    VFX_DATA_CHECK(t, manualCompiled.IsOk());
    VFX_DATA_CHECK(t, loaded.compiled.compiledHash == manualCompiled.Value().compiledHash);

    // Run both in separate VfxSystem instances over 60 fixed ticks and verify bit-identical state!
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    VfxSystem sysLoaded;
    VfxSystem sysManual;
    VFX_DATA_CHECK(t, sysLoaded.Initialize(alloc, caps, 8u).IsOk());
    VFX_DATA_CHECK(t, sysManual.Initialize(alloc, caps, 8u).IsOk());
    sysLoaded.SetActiveWorld(1u);
    sysManual.SetActiveWorld(1u);

    const Result<EffectInstanceHandle> hA = sysLoaded.SpawnEmitter(loaded.compiled, 1u, Vec3(0.0f, 0.0f, 0.0f));
    const Result<EffectInstanceHandle> hB = sysManual.SpawnEmitter(manualCompiled.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
    VFX_DATA_CHECK(t, hA.IsOk() && hB.IsOk());

    constexpr float kDt = 1.0f / 60.0f;
    for (uint32_t step = 1u; step <= 60u; ++step) {
        const Vec3 pos(static_cast<float>(step) * 3.0f, static_cast<float>(step) * 1.5f, 0.0f);
        VFX_DATA_CHECK(t, sysLoaded.SetEffectTransform(hA.Value(), pos).IsOk());
        VFX_DATA_CHECK(t, sysManual.SetEffectTransform(hB.Value(), pos).IsOk());
        VFX_DATA_CHECK(t, sysLoaded.StepFixed(1u, kDt).IsOk());
        VFX_DATA_CHECK(t, sysManual.StepFixed(1u, kDt).IsOk());
    }

    const uint64_t fpLoaded = sysLoaded.ComputeStateFingerprint(0xBEEFu);
    const uint64_t fpManual = sysManual.ComputeStateFingerprint(0xBEEFu);
    VFX_DATA_CHECK(t, fpLoaded == fpManual);

    const ParticleBufferSoA* bufA = sysLoaded.TryGetParticleBuffer(hA.Value(), 0u);
    const RibbonTrailBuffer* ribA = sysLoaded.TryGetRibbonTrail(hA.Value(), 0u);
    VFX_DATA_CHECK(t, bufA != nullptr && bufA->aliveCount > 0u && bufA->totalSpawned > 0u);
    VFX_DATA_CHECK(t, ribA != nullptr && ribA->points.Size() >= 2u);

    // Verify all 5 blend modes parse deterministically.
    uint8_t bm = 255u;
    VFX_DATA_CHECK(t, ParseBlendModeName(StringView("alpha"), bm) && bm == 0u);
    VFX_DATA_CHECK(t, ParseBlendModeName(StringView("opaque"), bm) && bm == 1u);
    VFX_DATA_CHECK(t, ParseBlendModeName(StringView("additive"), bm) && bm == 2u);
    VFX_DATA_CHECK(t, ParseBlendModeName(StringView("premultiplied"), bm) && bm == 3u);
    VFX_DATA_CHECK(t, ParseBlendModeName(StringView("premultiplied_alpha"), bm) && bm == 3u);
    VFX_DATA_CHECK(t, ParseBlendModeName(StringView("multiply"), bm) && bm == 4u);
    VFX_DATA_CHECK(t, !ParseBlendModeName(StringView("screen"), bm));

    printf("EMITTER_HASH=%016" PRIx64 " DATA_HASH=%016" PRIx64 " SIM60_FP=%016" PRIx64 " alive=%u ribbon=%u\n",
           loaded.compiled.compiledHash, loaded.dataHash, fpLoaded, bufA->aliveCount,
           static_cast<uint32_t>(ribA->points.Size()));
    ++t.groups;
}

void TestGroup2_QualityTiersAndBudgetCap(TestState& t, AllocatorContext alloc) noexcept {
    VfxLoadOptions optHigh{};
    optHigh.tier = VfxQualityTier::High;
    VfxLoadOptions optMed{};
    optMed.tier = VfxQualityTier::Medium;
    VfxLoadOptions optLow{};
    optLow.tier = VfxQualityTier::Low;
    VfxLoadOptions optMin{};
    optMin.tier = VfxQualityTier::Minimal;
    VfxLoadOptions optCap{};
    optCap.tier = VfxQualityTier::High;
    optCap.maxParticleBudgetCap = 10u;

    const Result<LoadedEmitterAsset> eHigh = LoadEmitterFromJson(StringView(kFullEmitterJson), optHigh);
    const Result<LoadedEmitterAsset> eMed = LoadEmitterFromJson(StringView(kFullEmitterJson), optMed);
    const Result<LoadedEmitterAsset> eLow = LoadEmitterFromJson(StringView(kFullEmitterJson), optLow);
    const Result<LoadedEmitterAsset> eMin = LoadEmitterFromJson(StringView(kFullEmitterJson), optMin);
    const Result<LoadedEmitterAsset> eCap = LoadEmitterFromJson(StringView(kFullEmitterJson), optCap);

    VFX_DATA_CHECK(t, eHigh.IsOk() && eMed.IsOk() && eLow.IsOk() && eMin.IsOk() && eCap.IsOk());
    if (eHigh.IsErr() || eMed.IsErr() || eLow.IsErr() || eMin.IsErr() || eCap.IsErr()) return;

    VFX_DATA_CHECK(t, eHigh.Value().compiled.desc.simulation.maxParticles == 64u);
    VFX_DATA_CHECK(t, eHigh.Value().compiled.desc.ribbon.enabled);
    VFX_DATA_CHECK(t, eMed.Value().compiled.desc.simulation.maxParticles == 32u);
    VFX_DATA_CHECK(t, eMed.Value().compiled.desc.bursts[0].count == 4u);
    VFX_DATA_CHECK(t, eMed.Value().compiled.desc.ribbon.enabled);
    VFX_DATA_CHECK(t, eLow.Value().compiled.desc.simulation.maxParticles == 16u);
    VFX_DATA_CHECK(t, eLow.Value().compiled.desc.bursts[0].count == 2u);
    VFX_DATA_CHECK(t, !eLow.Value().compiled.desc.ribbon.enabled);
    VFX_DATA_CHECK(t, eMin.Value().compiled.desc.simulation.maxParticles == 8u);
    VFX_DATA_CHECK(t, eMin.Value().compiled.desc.burstCount == 0u);
    VFX_DATA_CHECK(t, !eMin.Value().compiled.desc.ribbon.enabled);
    VFX_DATA_CHECK(t, eCap.Value().compiled.desc.simulation.maxParticles == 10u);

    // Run degraded Low tier in VfxSystem: verify strict budget enforcement and disabled ribbon.
    VfxSystem sys;
    VFX_DATA_CHECK(t, sys.Initialize(alloc, rhi::NullDevice::NullCaps(), 4u).IsOk());
    sys.SetActiveWorld(1u);
    const Result<EffectInstanceHandle> h = sys.SpawnEmitter(eLow.Value().compiled, 1u, Vec3(0.0f, 0.0f, 0.0f));
    VFX_DATA_CHECK(t, h.IsOk());
    for (uint32_t i = 1u; i <= 30u; ++i) {
        VFX_DATA_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(static_cast<float>(i) * 4.0f, 0.0f, 0.0f)).IsOk());
        VFX_DATA_CHECK(t, sys.StepFixed(1u, 1.0f / 60.0f).IsOk());
        const ParticleBufferSoA* b = sys.TryGetParticleBuffer(h.Value(), 0u);
        VFX_DATA_CHECK(t, b != nullptr && b->aliveCount <= 16u);
    }
    const ParticleBufferSoA* b = sys.TryGetParticleBuffer(h.Value(), 0u);
    const RibbonTrailBuffer* r = sys.TryGetRibbonTrail(h.Value(), 0u);
    VFX_DATA_CHECK(t, b != nullptr && b->droppedSpawns > 0u);
    VFX_DATA_CHECK(t, r != nullptr && r->maxPoints == 0u && r->points.Size() == 0u);

    printf("TIER_LOW_FP=%016" PRIx64 " alive=%u dropped=%" PRIu64 "\n", sys.ComputeStateFingerprint(0x1234u),
           b->aliveCount, b->droppedSpawns);
    ++t.groups;
}

void TestGroup3_MultiEmitterEffectReplay(TestState& t, AllocatorContext alloc) noexcept {
    VfxLoadOptions opts{};
    opts.tier = VfxQualityTier::High;
    Result<LoadedEffectAsset> fxRes = LoadEffectFromJson(StringView(kMultiEffectJson), alloc, opts);
    VFX_DATA_CHECK(t, fxRes.IsOk());
    if (fxRes.IsErr()) return;
    const LoadedEffectAsset& fx = fxRes.Value();

    VFX_DATA_CHECK(t, fx.IsValid());
    VFX_DATA_CHECK(t, fx.Name() == StringView("boss_explosion"));
    VFX_DATA_CHECK(t, fx.AssetGuid() == 9001u);
    VFX_DATA_CHECK(t, fx.Compiled().Emitters().Size() == 2u);
    VFX_DATA_CHECK(t, fx.EmitterNames().Size() == 2u);
    VFX_DATA_CHECK(t, fx.Compiled().Emitters()[0].desc.outputs[0].blendMode == 2u);
    VFX_DATA_CHECK(t, fx.Compiled().Emitters()[1].desc.outputs[0].blendMode == 3u);
    VFX_DATA_CHECK(t, fx.Compiled().Emitters()[1].desc.outputCount == 2u); // Quad + Trail synthesized
    VFX_DATA_CHECK(t, fx.EmitterOutputKeys().Size() == 2u);
    VFX_DATA_CHECK(t, fx.EmitterOutputKeys()[0].outputCount == 1u &&
                          fx.EmitterOutputKeys()[0].outputs[0].textureKey.Equals(StringView("tex/spark")));
    VFX_DATA_CHECK(t, fx.EmitterOutputKeys()[1].outputCount == 2u &&
                          fx.EmitterOutputKeys()[1].outputs[0].textureKey.Equals(StringView("tex/smoke")) &&
                          fx.EmitterOutputKeys()[1].outputs[1].textureKey.Equals(StringView("tex/smoke")));

    // Default fallback tier scaling when JSON has no qualityTiers object (1/2, 1/4, 1/8 max; 3/4, 1/2, 1/4 rate/burst; Low/Minimal off ribbon).
    VfxLoadOptions medOpts{};
    medOpts.tier = VfxQualityTier::Medium;
    Result<LoadedEffectAsset> fxMed = LoadEffectFromJson(StringView(kMultiEffectJson), alloc, medOpts);
    VFX_DATA_CHECK(t, fxMed.IsOk());
    if (fxMed.IsOk()) {
        VFX_DATA_CHECK(t, fxMed.Value().Compiled().Emitters()[0].desc.simulation.maxParticles == 16u);
        VFX_DATA_CHECK(t, fabsf(fxMed.Value().Compiled().Emitters()[0].desc.spawnRate - 67.5f) < 1e-4f);
        VFX_DATA_CHECK(t, fxMed.Value().Compiled().Emitters()[1].desc.ribbon.enabled);
    }

    VfxLoadOptions lowOpts{};
    lowOpts.tier = VfxQualityTier::Low;
    Result<LoadedEffectAsset> fxLow = LoadEffectFromJson(StringView(kMultiEffectJson), alloc, lowOpts);
    VFX_DATA_CHECK(t, fxLow.IsOk());
    if (fxLow.IsOk()) {
        VFX_DATA_CHECK(t, fxLow.Value().Compiled().Emitters()[0].desc.simulation.maxParticles == 8u);
        VFX_DATA_CHECK(t, fabsf(fxLow.Value().Compiled().Emitters()[0].desc.spawnRate - 45.0f) < 1e-4f);
        VFX_DATA_CHECK(t, !fxLow.Value().Compiled().Emitters()[1].desc.ribbon.enabled);
    }

    VfxLoadOptions minOpts{};
    minOpts.tier = VfxQualityTier::Minimal;
    Result<LoadedEffectAsset> fxMin = LoadEffectFromJson(StringView(kMultiEffectJson), alloc, minOpts);
    VFX_DATA_CHECK(t, fxMin.IsOk());
    if (fxMin.IsOk()) {
        VFX_DATA_CHECK(t, fxMin.Value().Compiled().Emitters()[0].desc.simulation.maxParticles == 4u);
        VFX_DATA_CHECK(t, fabsf(fxMin.Value().Compiled().Emitters()[0].desc.spawnRate - 22.5f) < 1e-4f);
        VFX_DATA_CHECK(t, !fxMin.Value().Compiled().Emitters()[1].desc.ribbon.enabled);
    }

    // Partial qualityTier override inherits unspecified tier defaults instead of resetting to High.
    static const char* kPartialTierJson = R"JSON({
      "name": "partial_tier",
      "maxParticles": 64,
      "spawnRate": 100.0,
      "bursts": [{ "time": 0.0, "count": 8, "cycles": 1, "interval": 0.0 }],
      "lifetimeMin": 0.5,
      "lifetimeMax": 0.5,
      "ribbon": { "enabled": true, "maxPoints": 8, "pointLifetime": 0.5 },
      "qualityTiers": { "low": { "maxParticles": 20 } }
    })JSON";
    const Result<LoadedEmitterAsset> partialLow = LoadEmitterFromJson(StringView(kPartialTierJson), lowOpts);
    VFX_DATA_CHECK(t, partialLow.IsOk());
    if (partialLow.IsOk()) {
        VFX_DATA_CHECK(t, partialLow.Value().compiled.desc.simulation.maxParticles == 20u);
        VFX_DATA_CHECK(t, fabsf(partialLow.Value().compiled.desc.spawnRate - 50.0f) < 1e-4f);
        VFX_DATA_CHECK(t, partialLow.Value().compiled.desc.bursts[0].count == 4u);
        VFX_DATA_CHECK(t, !partialLow.Value().compiled.desc.ribbon.enabled);
    }

    VfxSystem sys;
    VFX_DATA_CHECK(t, sys.Initialize(alloc, rhi::NullDevice::NullCaps(), 8u).IsOk());
    sys.SetActiveWorld(1u);
    const Result<EffectInstanceHandle> h = sys.SpawnEffect(fx.Compiled(), 1u, Vec3(10.0f, 20.0f, 0.0f));
    VFX_DATA_CHECK(t, h.IsOk());

    for (uint32_t tick = 1u; tick <= 20u; ++tick) {
        VFX_DATA_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(10.0f + static_cast<float>(tick) * 2.5f, 20.0f, 0.0f)).IsOk());
        VFX_DATA_CHECK(t, sys.StepFixed(1u, 1.0f / 60.0f).IsOk());
    }

    const uint64_t fxFp = sys.ComputeStateFingerprint(0x9001u);
    printf("EFFECT_HASH=%016" PRIx64 " FX20_FP=%016" PRIx64 "\n", fx.DataHash(), fxFp);
    ++t.groups;
}

void CheckPoolReplacement(TestState& t, AllocatorContext alloc, const CompiledEmitter& emitter) noexcept {
    LimitedAllocatorState denied{};
    VfxSystem sys;
    const auto caps = rhi::NullDevice::NullCaps();
    VFX_DATA_CHECK(t, sys.Initialize(alloc, caps, 1u).IsOk());
    sys.SetActiveWorld(7u);
    const auto first = sys.SpawnEmitter(emitter, 7u);
    VFX_DATA_CHECK(t, first.IsOk());
    if (first.IsErr()) return;
    VFX_DATA_CHECK(t, sys.StepFixed(2u, 1.0f / 60.0f).IsOk());
    const uint64_t before = sys.ComputeStateFingerprint();
    VFX_DATA_CHECK(t, sys.SpawnEmitter(emitter, 7u).Code() == ErrorCode::OutOfCapacity);
    VFX_DATA_CHECK(t, sys.Initialize(MakeLimitedContext(denied), caps, 2u).Code() == ErrorCode::OutOfMemory);
    VFX_DATA_CHECK(t, sys.IsInitialized() && sys.IsAlive(first.Value()));
    VFX_DATA_CHECK(t, sys.ComputeStateFingerprint() == before);
    VFX_DATA_CHECK(t, sys.StepFixed(1u, 1.0f / 60.0f).IsOk() && sys.SimulationTickCount() == 3u);

    // Retry with the same world key and slot index. A delayed destroy must never kill the new effect.
    VFX_DATA_CHECK(t, sys.Initialize(alloc, caps, 1u).IsOk());
    sys.SetActiveWorld(7u);
    const auto second = sys.SpawnEmitter(emitter, 7u);
    VFX_DATA_CHECK(t, second.IsOk());
    if (second.IsErr()) return;
    VFX_DATA_CHECK(t, first.Value().index == second.Value().index && first.Value() != second.Value());
    VFX_DATA_CHECK(t, sys.TryGetParticleBuffer(first.Value()) == nullptr);
    VFX_DATA_CHECK(t, sys.DestroyEffect(first.Value()).IsErr());
    VFX_DATA_CHECK(t, sys.IsAlive(second.Value()) && sys.ActiveInstanceCount() == 1u);
    VFX_DATA_CHECK(t, sys.DestroyEffect(second.Value()).IsOk());
    const auto reused = sys.SpawnEmitter(emitter, 7u);
    VFX_DATA_CHECK(t, reused.IsOk() && !sys.IsAlive(second.Value()));
    if (reused.IsErr()) return;

    sys.Shutdown();
    VFX_DATA_CHECK(t, sys.Initialize(alloc, caps, 1u).IsOk());
    sys.SetActiveWorld(7u);
    VFX_DATA_CHECK(t, sys.SpawnEmitter(emitter, 7u).IsOk());
    VFX_DATA_CHECK(t, !sys.IsAlive(first.Value()) && !sys.IsAlive(second.Value()) && !sys.IsAlive(reused.Value()));
}

void CheckBuiltinCanvas(TestState& t) noexcept {
    VfxLoadOptions options{};
    options.builtinCanvas = true;
    constexpr auto layers = R"({
        "name":"groups", "maxParticles":8, "lifetimeMin":0.5, "lifetimeMax":1.0,
        "outputs":[
            {"type":"canvas_quad", "samplerKey":"linear", "pipelineKey":"quad"},
            {"type":"canvas_quad", "drawOrderMode":"painter"},
            {"type":"canvas_quad", "drawOrderMode":"y_sort"},
            {"type":"canvas_quad", "canvasTarget":"screen"}
        ]
    })";
    const auto builtin = LoadEmitterFromJson(layers, options);
    const auto generic = LoadEmitterFromJson(layers);
    VFX_DATA_CHECK(t, builtin.IsOk() && generic.IsOk());
    if (builtin && generic) {
        const auto& output = builtin.Value().compiled.desc.outputs;
        VFX_DATA_CHECK(t, output[0].groupOrder == 1u && output[1].groupOrder == 0u &&
                          output[2].groupOrder == 3u && output[3].groupOrder == 0u);
        VFX_DATA_CHECK(t, generic.Value().compiled.desc.outputs[0].groupOrder == 0u);
        VFX_DATA_CHECK(t, builtin.Value().dataHash != generic.Value().dataHash);
    }
    const auto fixed = LoadEmitterFromJson(R"({
        "name":"explicit", "maxParticles":8, "lifetimeMin":0.5, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","groupOrder":0}, {"type":"canvas_quad","groupOrder":42}]
    })", options);
    VFX_DATA_CHECK(t, fixed && fixed.Value().compiled.desc.outputs[0].groupOrder == 0u &&
                      fixed.Value().compiled.desc.outputs[1].groupOrder == 42u);
    const auto shorthand = LoadEmitterFromJson(R"({
        "name":"short", "maxParticles":8, "lifetimeMin":0.5, "lifetimeMax":1.0, "textureKey":"particle"
    })", options);
    VFX_DATA_CHECK(t, shorthand && shorthand.Value().compiled.desc.outputs[0].groupOrder == 1u);
    constexpr auto custom = R"({
        "name":"custom", "maxParticles":8, "lifetimeMin":0.5, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","pipelineKey":"project-specific"}]
    })";
    VFX_DATA_CHECK(t, LoadEmitterFromJson(custom).IsOk());
    VFX_DATA_CHECK(t, LoadEmitterFromJson(custom, options).Code() == ErrorCode::InvalidHandle);
    const auto conflict = LoadEmitterFromJson(R"({
        "name":"mixed", "maxParticles":8, "lifetimeMin":0.5, "lifetimeMax":1.0,
        "outputs":[{"type":"canvas_quad","groupOrder":0},
                   {"type":"canvas_quad","groupOrder":0,"sortBackToFront":false}]
    })", options);
    VFX_DATA_CHECK(t, conflict.Code() == ErrorCode::InvalidArgument);
}

void TestGroup4_ValidationAndNonPollution(TestState& t, AllocatorContext alloc) noexcept {
    CheckBuiltinCanvas(t);
    const Result<LoadedEmitterAsset> baseEm = LoadEmitterFromJson(StringView(kFullEmitterJson));
    VFX_DATA_CHECK(t, baseEm.IsOk());
    if (baseEm.IsErr()) return;
    LoadedEmitterAsset emitter = baseEm.Value();
    CheckPoolReplacement(t, alloc, emitter.compiled);
    const uint64_t origEmHash = emitter.dataHash;
    const uint64_t origCompiledHash = emitter.compiled.compiledHash;

    const char* badEmitterCases[] = {
        // Malformed / syntax
        "",
        "{",
        "[]",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0} extra",
        // Missing required fields
        "{\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5}",
        // Bad budget / negative / zero / oversized
        "{\"name\":\"e\",\"maxParticles\":0,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":-10,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":2000000,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        // Invalid lifetimes / NaN / Inf
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.0,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":-0.5,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":2.0,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":NaN,\"lifetimeMax\":1.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":Infinity}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1e999}",
        // Negative spawnRate / negative drag
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"spawnRate\":-5.0}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"drag\":-0.1}",
        // Unknown blendMode / simMode / initShape / attribute / schema
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"blendMode\":\"screen\"}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"blendMode\":\"\"}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"simMode\":\"magic_gpu\"}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"initShape\":{\"kind\":\"sphere\"}}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"attributes\":[\"position\",\"bogus\"]}",
        "{\"schema\":2,\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        // Bad curves / colors / subUv / ribbon / tiers
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"sizeOverLife\":[{\"t\":0.6,\"size\":[4,4]},{\"t\":0.2,\"size\":[2,2]}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"sizeOverLife\":[{\"t\":1.2,\"size\":[4,4]}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"initialColor\":\"#ZZZZZZ\"}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"initialColor\":[256,0,0,255]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"subUv\":{\"columns\":2,\"rows\":2,\"frameCount\":5}}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"ribbon\":{\"enabled\":true,\"maxPoints\":1,\"pointLifetime\":0.5}}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"qualityTiers\":{\"ultra\":{\"maxParticles\":64}}}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"qualityTiers\":{\"low\":{\"spawnRateScale\":1.5}}}",
        // Conflicting shorthand + outputs, unknown fields, duplicate keys
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"blendMode\":\"alpha\",\"outputs\":[{\"type\":\"canvas_quad\"}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"unknownField\":123}",
        "{\"name\":\"e\",\"name\":\"e2\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}",
        // G10 blend curves, drawOrderMode & opaque/depth invariants
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"alphaCurveMode\":\"cubic\"}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"alphaOverLife\":[{\"t\":0.0,\"alpha\":1.5}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"alphaOverLife\":[{\"t\":0.8,\"alpha\":1.0},{\"t\":0.2,\"alpha\":0.0}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"outputs\":[{\"type\":\"canvas_quad\",\"drawOrderMode\":\"invalid_mode\"}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"outputs\":[{\"type\":\"canvas_quad\",\"blendMode\":\"additive\",\"isOpaque\":true}]}",
        "{\"name\":\"e\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0,\"outputs\":[{\"type\":\"canvas_quad\",\"drawOrderMode\":\"transparent_depth_back_to_front\",\"zDepth\":2.0}]}",
    };

    // A valid depth isolates the matching negative case above from unknown-mode rejection.
    {
        constexpr char kTransparent[] =
            R"({"name":"e","maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,)"
            R"("outputs":[{"type":"canvas_quad","drawOrderMode":"transparent_depth_back_to_front","zDepth":1.0}]})";
        const auto loaded = LoadEmitterFromJson(StringView(kTransparent));
        VFX_DATA_CHECK(t, loaded.IsOk() && loaded.Value().compiled.desc.outputs[0].drawOrderMode ==
                                              DrawOrderMode::TransparentDepthBackToFront);
    }

    // Positive JSON check for G10 blend curves (alphaOverLife, interpMode), drawOrderMode, and opaque defaults.
    {
        static const char* kCurvesAndOrderJson = R"JSON({
          "schema": 1,
          "name": "g10_curves_order",
          "maxParticles": 16,
          "lifetimeMin": 0.5,
          "lifetimeMax": 0.5,
          "sizeCurveMode": "smoothstep",
          "colorCurveMode": "step",
          "alphaCurveMode": "smoothstep",
          "alphaOverLife": [
            { "t": 0.0, "alpha": 1.0 },
            { "t": 1.0, "alpha": 0.0 }
          ],
          "ribbon": {
            "enabled": true,
            "maxPoints": 8,
            "pointLifetime": 0.5,
            "alphaCurveMode": "step",
            "alphaOverLife": [
              { "t": 0.0, "alpha": 0.8 },
              { "t": 1.0, "alpha": 0.0 }
            ]
          },
          "outputs": [
            {
              "type": "canvas_quad",
              "blendMode": "opaque",
              "drawOrderMode": "explicit_depth_opaque_front_to_back",
              "zDepth": 0.4
            },
            {
              "type": "canvas_trail",
              "blendMode": "premultiplied_alpha",
              "drawOrderMode": "local_y_sort",
              "zDepth": 0.3
            }
          ]
        })JSON";
        const Result<LoadedEmitterAsset> cRes = LoadEmitterFromJson(StringView(kCurvesAndOrderJson));
        VFX_DATA_CHECK(t, cRes.IsOk());
        if (cRes.IsOk()) {
            const EmitterDesc& d = cRes.Value().compiled.desc;
            VFX_DATA_CHECK(t, d.sizeOverLife.interpMode == CurveInterpMode::SmoothStep);
            VFX_DATA_CHECK(t, d.colorOverLife.interpMode == CurveInterpMode::Step);
            VFX_DATA_CHECK(t, d.alphaOverLife.interpMode == CurveInterpMode::SmoothStep);
            VFX_DATA_CHECK(t, d.alphaOverLife.keyCount == 2u && fabsf(d.alphaOverLife.keys[0].alpha - 1.0f) < 1e-5f);
            VFX_DATA_CHECK(t, d.ribbon.alphaOverLife.interpMode == CurveInterpMode::Step &&
                                  d.ribbon.alphaOverLife.keyCount == 2u);
            VFX_DATA_CHECK(t, d.outputs[0].isOpaque && !d.outputs[0].sortBackToFront &&
                                  d.outputs[0].drawOrderMode == DrawOrderMode::ExplicitDepthOpaqueFrontToBack);
            VFX_DATA_CHECK(t, d.outputs[1].blendMode == static_cast<uint8_t>(BlendMode::PremultipliedAlpha) &&
                                  d.outputs[1].drawOrderMode == DrawOrderMode::LocalYSort);
        }
    }

    for (size_t i = 0u; i < sizeof(badEmitterCases) / sizeof(badEmitterCases[0]); ++i) {
        const Result<void> res = ReloadEmitterFromJson(emitter, StringView(badEmitterCases[i]));
        VFX_DATA_CHECK(t, res.IsErr());
        VFX_DATA_CHECK(t, emitter.IsValid());
        VFX_DATA_CHECK(t, emitter.dataHash == origEmHash);
        VFX_DATA_CHECK(t, emitter.compiled.compiledHash == origCompiledHash);
        VFX_DATA_CHECK(t, emitter.name.Equals(StringView("fire_spark_emitter")));
    }

    // Embedded NUL & invalid UTF-8 & invalid tier option.
    const char nulJson[] = "{\"name\":\"a\0b\",\"maxParticles\":8,\"lifetimeMin\":0.5,\"lifetimeMax\":1.0}";
    VFX_DATA_CHECK(t, ReloadEmitterFromJson(emitter, StringView(nulJson, sizeof(nulJson) - 1u)).Code() == ErrorCode::InvalidEncoding);
    VfxLoadOptions badOpt{};
    badOpt.tier = VfxQualityTier::Count;
    VFX_DATA_CHECK(t, ReloadEmitterFromJson(emitter, StringView(kFullEmitterJson), badOpt).Code() == ErrorCode::InvalidArgument);
    VFX_DATA_CHECK(t, emitter.dataHash == origEmHash);

    // Multi-emitter effect reload failure & OOM rollback (zero leaks, old effect preserved).
    Result<LoadedEffectAsset> fxRes = LoadEffectFromJson(StringView(kMultiEffectJson), alloc);
    VFX_DATA_CHECK(t, fxRes.IsOk());
    if (fxRes.IsOk()) {
        LoadedEffectAsset fx = std::move(fxRes.Value());
        const uint64_t origFxHash = fx.DataHash();

        VFX_DATA_CHECK(t, ReloadEffectFromJson(fx, StringView("{\"name\":\"empty\",\"emitters\":[]}"), alloc).IsErr());
        VFX_DATA_CHECK(t, fx.DataHash() == origFxHash);

        static const char* kDupNamesFx = R"JSON({
          "name": "dup_fx",
          "emitters": [
            { "name": "same", "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0 },
            { "name": "same", "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0 }
          ]
        })JSON";
        VFX_DATA_CHECK(t, ReloadEffectFromJson(fx, StringView(kDupNamesFx), alloc).Code() == ErrorCode::DuplicateKey);
        VFX_DATA_CHECK(t, fx.DataHash() == origFxHash);

        // OOM during effect reload -> preserves old effect and leaks 0 bytes.
        LimitedAllocatorState lim{};
        lim.maxAllocs = 1u;
        const Result<void> oomRes = ReloadEffectFromJson(fx, StringView(kMultiEffectJson), MakeLimitedContext(lim));
        VFX_DATA_CHECK(t, oomRes.Code() == ErrorCode::OutOfMemory);
        VFX_DATA_CHECK(t, fx.DataHash() == origFxHash);
        VFX_DATA_CHECK(t, lim.backing.ActiveCount() == 0u && lim.backing.ActiveBytes() == 0u);
    }

    ++t.groups;
}

// ============================================================================
// C18 Schema-2 Authoring Diagnostics, Multi-Node NEF1 Cooking, Budget & Fuzz
// ============================================================================

static const char* kSchema2FourNodeJson = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000001",
  "clock": "visual",
  "stepHz": 120,
  "seed": 424242,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {
      "emitterId": 10, "space": "local", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.75, "size": [48, 48], "angularVelocity": 2,
      "alpha": [[0, 0], [0.5, 1], [1, 0]],
      "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
    },
    {
      "emitterId": 20, "space": "world", "maxParticles": 1,
      "bursts": [{"time": 0.0125, "count": 1}, {"time": 0.2625, "count": 2}],
      "lifetime": 0.25, "size": [16, 16], "velocity": [0, -12], "speedLimit": 12,
      "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}]
    },
    {
      "emitterId": 30, "space": "world", "maxParticles": 2,
      "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
      "lifetime": 0.25, "size": [3, 3], "velocity": [6, 0],
      "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]
    },
    {
      "emitterId": 40, "space": "world", "maxParticles": 1,
      "bursts": [{"time": 0, "count": 1}],
      "lifetime": 0.5, "velocity": [120, 0],
      "outputs": [{"kind": "trail", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000204",
                   "history": {"capacity": 32, "spacing": 1, "lifetime": 0.125, "width": 2, "keepTail": true}}]
    }
  ]
})JSON";

static const char* kSchema2SixteenNodeOrderedJson = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000016",
  "clock": "visual",
  "stepHz": 60,
  "seed": 13579,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {"emitterId": 100, "space": "local", "maxParticles": 8, "bursts": [{"time": 0.25, "count": 2}, {"time": 0, "count": 4}], "lifetime": 1.0, "alpha": [[0, 0], [0.5, 1], [1, 0]], "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 101, "space": "world", "maxParticles": 4, "onDeath": {"source": 100, "count": 2, "inheritVelocity": 0.25}, "lifetime": 0.5, "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 102, "space": "world", "maxParticles": 4, "onDeath": {"source": 101, "count": 1, "inheritVelocity": 0.5}, "lifetime": 0.25, "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 103, "space": "world", "maxParticles": 6, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.5, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 104, "space": "world", "maxParticles": 4, "onDeath": {"source": 103, "count": 1, "inheritVelocity": 0.1}, "lifetime": 0.5, "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000202"}]},
    {"emitterId": 105, "space": "world", "maxParticles": 4, "onDeath": {"source": 104, "count": 2, "inheritVelocity": 0.2}, "lifetime": 0.25, "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000102", "texture": "ab00000000000203"}]},
    {"emitterId": 106, "space": "world", "maxParticles": 2, "bursts": [{"time": 0, "count": 1}], "lifetime": 0.5, "velocity": [40, 0], "outputs": [{"kind": "trail", "order": 0, "material": "ab00000000000102", "texture": "ab00000000000204", "history": {"capacity": 16, "spacing": 1, "lifetime": 0.25, "width": 3, "keepTail": true}}]},
    {"emitterId": 107, "space": "local", "maxParticles": 16, "bursts": [{"time": 0, "count": 4}], "lifetime": 1.0, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 108, "space": "local", "maxParticles": 16, "bursts": [{"time": 0, "count": 4}], "lifetime": 1.0, "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 109, "space": "local", "maxParticles": 16, "bursts": [{"time": 0, "count": 4}], "lifetime": 1.0, "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 110, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "velocity": [10, -10], "speedLimit": 20, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 111, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 112, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 113, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 114, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 115, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000203"}]}
  ]
})JSON";

// Same 16 emitters authored in reverse order: must cook to the EXACT SAME NEF1 bytes and SHA-256!
static const char* kSchema2SixteenNodeReversedJson = R"JSON({
  "schema": 2,
  "assetGuid": "ab00000000000016",
  "clock": "visual",
  "stepHz": 60,
  "seed": 13579,
  "mode": "auto",
  "recovery": "continuous",
  "emitters": [
    {"emitterId": 115, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 114, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 113, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 112, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 111, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 110, "space": "world", "maxParticles": 8, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.75, "velocity": [10, -10], "speedLimit": 20, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 109, "space": "local", "maxParticles": 16, "bursts": [{"time": 0, "count": 4}], "lifetime": 1.0, "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 108, "space": "local", "maxParticles": 16, "bursts": [{"time": 0, "count": 4}], "lifetime": 1.0, "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 107, "space": "local", "maxParticles": 16, "bursts": [{"time": 0, "count": 4}], "lifetime": 1.0, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 106, "space": "world", "maxParticles": 2, "bursts": [{"time": 0, "count": 1}], "lifetime": 0.5, "velocity": [40, 0], "outputs": [{"kind": "trail", "order": 0, "material": "ab00000000000102", "texture": "ab00000000000204", "history": {"capacity": 16, "spacing": 1, "lifetime": 0.25, "width": 3, "keepTail": true}}]},
    {"emitterId": 105, "space": "world", "maxParticles": 4, "onDeath": {"source": 104, "count": 2, "inheritVelocity": 0.2}, "lifetime": 0.25, "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000102", "texture": "ab00000000000203"}]},
    {"emitterId": 104, "space": "world", "maxParticles": 4, "onDeath": {"source": 103, "count": 1, "inheritVelocity": 0.1}, "lifetime": 0.5, "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000202"}]},
    {"emitterId": 103, "space": "world", "maxParticles": 6, "bursts": [{"time": 0, "count": 2}], "lifetime": 0.5, "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]},
    {"emitterId": 102, "space": "world", "maxParticles": 4, "onDeath": {"source": 101, "count": 1, "inheritVelocity": 0.5}, "lifetime": 0.25, "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]},
    {"emitterId": 101, "space": "world", "maxParticles": 4, "onDeath": {"source": 100, "count": 2, "inheritVelocity": 0.25}, "lifetime": 0.5, "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000101", "texture": "ab00000000000202"}]},
    {"emitterId": 100, "space": "local", "maxParticles": 8, "bursts": [{"time": 0.25, "count": 2}, {"time": 0, "count": 4}], "lifetime": 1.0, "alpha": [[0, 0], [0.5, 1], [1, 0]], "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]}
  ]
})JSON";

void TestSchema1StructuredDiagnostics(TestState& t, AllocatorContext alloc) noexcept {
    // 1. Curve quantization collapse in sizeOverLife
    {
        VfxLoadDiagnostic diag{};
        VfxLoadOptions opts{};
        opts.diagnostic = &diag;
        static const char* kQuantCollapse = R"JSON({
          "name": "quant_em", "emitterId": 701, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0,
          "sizeOverLife": [
            {"t": 0.0, "size": [4, 4]},
            {"t": 0.50000001, "size": [6, 6]},
            {"t": 0.50000002, "size": [8, 8]},
            {"t": 1.0, "size": [2, 2]}
          ]
        })JSON";
        const auto res = LoadEmitterFromJson(StringView(kQuantCollapse), opts);
        VFX_DATA_CHECK(t, res.IsErr());
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::CurveQuantizationCollapse);
        VFX_DATA_CHECK(t, diag.emitterId == 701u);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/sizeOverLife/2/t"));
    }

    // 2. Opaque + transparent blend mode conflict reports exact output fieldPath & emitterId
    {
        VfxLoadDiagnostic diag{};
        VfxLoadOptions opts{};
        opts.diagnostic = &diag;
        static const char* kBlendConflict = R"JSON({
          "name": "blend_em", "emitterId": 702, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0,
          "outputs": [{"type": "canvas_quad", "blendMode": "additive", "isOpaque": true}]
        })JSON";
        const auto res = LoadEmitterFromJson(StringView(kBlendConflict), opts);
        VFX_DATA_CHECK(t, res.IsErr());
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::InvalidBlendOrSortGroup);
        VFX_DATA_CHECK(t, diag.emitterId == 702u);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/outputs/0/isOpaque"));
    }

    // 3. Schema-2 JSON passed to Schema-1 loader reports UnsupportedSchema at /schema
    {
        VfxLoadDiagnostic diag{};
        VfxLoadOptions opts{};
        opts.diagnostic = &diag;
        const auto res = LoadEffectFromJson(StringView(kSchema2FourNodeJson), alloc, opts);
        VFX_DATA_CHECK(t, res.IsErr() && res.Code() == ErrorCode::VersionMismatch);
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::UnsupportedSchema);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/schema"));
    }

    // 4. Multi-emitter Schema-1 duplicate emitterId & deathSubEmitterKey cycle & depth > 2 diagnostics
    {
        VfxLoadDiagnostic diag{};
        VfxLoadOptions opts{};
        opts.diagnostic = &diag;
        static const char* kDupIdFx = R"JSON({
          "name": "dup_id_fx",
          "emitters": [
            {"name": "a", "emitterId": 500, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0},
            {"name": "b", "emitterId": 500, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0}
          ]
        })JSON";
        const auto dupRes = LoadEffectFromJson(StringView(kDupIdFx), alloc, opts);
        VFX_DATA_CHECK(t, dupRes.Code() == ErrorCode::DuplicateKey);
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::DuplicateEmitterNameOrId);
        VFX_DATA_CHECK(t, diag.emitterId == 500u && diag.emitterIndex == 1u);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/emitters/1/emitterId"));

        static const char* kCycleFx = R"JSON({
          "name": "cycle_fx",
          "emitters": [
            {"name": "a", "emitterId": 601, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0, "deathSubEmitterKey": 602},
            {"name": "b", "emitterId": 602, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0, "deathSubEmitterKey": 601}
          ]
        })JSON";
        const auto cycRes = LoadEffectFromJson(StringView(kCycleFx), alloc, opts);
        VFX_DATA_CHECK(t, cycRes.IsErr());
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::CascadeCycleDetected);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/emitters/0/deathSubEmitterKey"));

        static const char* kDepth3Fx = R"JSON({
          "name": "depth3_fx",
          "emitters": [
            {"name": "n0", "emitterId": 701, "maxParticles": 4, "lifetimeMin": 0.5, "lifetimeMax": 1.0, "deathSubEmitterKey": 702},
            {"name": "n1", "emitterId": 702, "maxParticles": 4, "lifetimeMin": 0.5, "lifetimeMax": 1.0, "deathSubEmitterKey": 703},
            {"name": "n2", "emitterId": 703, "maxParticles": 4, "lifetimeMin": 0.5, "lifetimeMax": 1.0, "deathSubEmitterKey": 704},
            {"name": "n3", "emitterId": 704, "maxParticles": 4, "lifetimeMin": 0.5, "lifetimeMax": 1.0}
          ]
        })JSON";
        const auto d3Res = LoadEffectFromJson(StringView(kDepth3Fx), alloc, opts);
        VFX_DATA_CHECK(t, d3Res.Code() == ErrorCode::OutOfCapacity);
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::CascadeDepthExceeded);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/emitters/0/deathSubEmitterKey"));
    }
}

void TestSchema2MultiNodeCascadeAndDiagnostics(TestState& t, AllocatorContext alloc) noexcept {
    Nef1Diagnostic diag{};

    // 1. Canonical 4-node golden vector exact 1092B & SHA-256
    Nef1CompileRequest req{};
    req.expectedGuid = UINT64_C(0xab00000000000001);
    req.useDefaultTestReflection = true;
    req.verifyRoundTrip = true;
    const Result<Nef1CompileResult> fourComp = CompileEffectSourceToNef1(
        StringView(kSchema2FourNodeJson, strlen(kSchema2FourNodeJson)), req, alloc, &diag);
    VFX_DATA_CHECK(t, fourComp.IsOk());
    if (fourComp.IsOk()) {
        char shaHex[65]{};
        FormatSha256Hex(fourComp.Value().EnvelopeSha256(), shaHex);
        VFX_DATA_CHECK(t, fourComp.Value().Nbl1Blob().Size() == 1092u);
        VFX_DATA_CHECK(t, fourComp.Value().Nef1Body().Size() == 1088u);
        VFX_DATA_CHECK(t, strcmp(shaHex, "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb") == 0);
    }

    // 2. Complex 16-emitter multi-cascade effect: source order permutation -> bit-identical NEF1!
    Nef1CompileRequest req16{};
    req16.expectedGuid = UINT64_C(0xab00000000000016);
    req16.useDefaultTestReflection = true;
    req16.verifyRoundTrip = true;
    const Result<Nef1CompileResult> compA = CompileEffectSourceToNef1(
        StringView(kSchema2SixteenNodeOrderedJson, strlen(kSchema2SixteenNodeOrderedJson)), req16, alloc, &diag);
    const Result<Nef1CompileResult> compB = CompileEffectSourceToNef1(
        StringView(kSchema2SixteenNodeReversedJson, strlen(kSchema2SixteenNodeReversedJson)), req16, alloc, &diag);
    VFX_DATA_CHECK(t, compA.IsOk() && compB.IsOk());
    if (compA.IsOk() && compB.IsOk()) {
        VFX_DATA_CHECK(t, compA.Value().EnvelopeSha256() == compB.Value().EnvelopeSha256());
        VFX_DATA_CHECK(t, compA.Value().Nbl1Blob().Size() == compB.Value().Nbl1Blob().Size());
        VFX_DATA_CHECK(t, memcmp(compA.Value().Nbl1Blob().Data(), compB.Value().Nbl1Blob().Data(),
                                 compA.Value().Nbl1Blob().Size()) == 0);
        const Nef1Plan& p16 = compA.Value().VerifiedPlan();
        VFX_DATA_CHECK(t, p16.Nodes().Size() == 16u);
        VFX_DATA_CHECK(t, p16.DeathEdges().Size() == 4u);
        VFX_DATA_CHECK(t, p16.Groups().Size() == 12u); // Two 3-node cascade groups + 10 single-node groups
        // Verify bursts on node 100 were canonically sorted by (firstTimeNs, authoredOrder)
        const Nef1NodeRow& n100 = p16.Nodes().Data()[0u];
        VFX_DATA_CHECK(t, n100.emitterId == 100u && n100.bursts.count == 2u);
        VFX_DATA_CHECK(t, p16.Bursts().Data()[n100.bursts.first].firstTimeNs == 0u);
        VFX_DATA_CHECK(t, p16.Bursts().Data()[n100.bursts.first + 1u].firstTimeNs == UINT64_C(250000000));
    }

    // 3. Cycle detection (self-ref, 2-node, 3-node, rho-shaped) & cascade depth > 2 with exact reason & idChain
    {
        static const char* kSelfRef = R"JSON({"schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[
          {"emitterId":10,"space":"world","maxParticles":1,"onDeath":{"source":10,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}
        ]})JSON";
        VFX_DATA_CHECK(t, ScanEffectSourceJson(StringView(kSelfRef), 0u, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::SelfReference && diag.emitterId == 10u &&
                          diag.badValue == 10u && diag.idChainCount == 2u &&
                          diag.FieldPathView() == StringView("/emitters/0/onDeath/source"));

        static const char* kCycle3 = R"JSON({"schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[
          {"emitterId":10,"space":"world","maxParticles":1,"onDeath":{"source":30,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]},
          {"emitterId":20,"space":"world","maxParticles":1,"onDeath":{"source":10,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000202"}]},
          {"emitterId":30,"space":"world","maxParticles":1,"onDeath":{"source":20,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000203"}]}
        ]})JSON";
        VFX_DATA_CHECK(t, ScanEffectSourceJson(StringView(kCycle3), 0u, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::DependencyCycle && diag.idChainCount == 4u &&
                          diag.idChain[0] == 10u && diag.idChain[1] == 30u && diag.idChain[2] == 20u &&
                          diag.idChain[3] == 10u);

        static const char* kDepth3 = R"JSON({"schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[
          {"emitterId":10,"space":"world","maxParticles":1,"bursts":[{"time":0,"count":1}],"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]},
          {"emitterId":20,"space":"world","maxParticles":1,"onDeath":{"source":10,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000202"}]},
          {"emitterId":30,"space":"world","maxParticles":1,"onDeath":{"source":20,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000203"}]},
          {"emitterId":40,"space":"world","maxParticles":1,"onDeath":{"source":30,"count":1},"lifetime":1,"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000204"}]}
        ]})JSON";
        VFX_DATA_CHECK(t, ScanEffectSourceJson(StringView(kDepth3), 0u, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::CascadeDepthExceeded && diag.emitterId == 40u &&
                          diag.idChainCount == 4u &&
                          diag.FieldPathView() == StringView("/emitters/3/onDeath/source"));
    }

    // 4. Curve quantization collapse, material/texture GUID collision, history subfield path, budget exceeded
    {
        static const char* kAlphaQuantCollapse = R"JSON({"schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[
          {"emitterId":11,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":1,
           "alpha":[[0,0],[0.50000001,0.5],[0.50000002,0.8],[1,0]],
           "outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}
        ]})JSON";
        VFX_DATA_CHECK(t, ScanEffectSourceJson(StringView(kAlphaQuantCollapse), 0u, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::CurveQuantizationCollapse && diag.emitterId == 11u &&
                          diag.FieldPathView() == StringView("/emitters/0/alpha/2"));

        static const char* kGuidKindConflict = R"JSON({"schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[
          {"emitterId":12,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":1,
           "outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000101"}]}
        ]})JSON";
        VFX_DATA_CHECK(t, ScanEffectSourceJson(StringView(kGuidKindConflict), 0u, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::OutputTextureKindMismatch && diag.emitterId == 12u &&
                          diag.FieldPathView() == StringView("/emitters/0/outputs/0/texture"));

        static const char* kBadHistWidth = R"JSON({"schema":2,"assetGuid":"ab00000000000001","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[
          {"emitterId":13,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":1,
           "outputs":[{"kind":"trail","order":0,"material":"ab00000000000102","texture":"ab00000000000204",
                       "history":{"capacity":8,"spacing":1,"lifetime":0.25,"width":0}}]}
        ]})JSON";
        VFX_DATA_CHECK(t, ScanEffectSourceJson(StringView(kBadHistWidth), 0u, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::OutputHistoryInvalid && diag.emitterId == 13u &&
                          diag.FieldPathView() == StringView("/emitters/0/outputs/0/history/width"));

        // Budget exceeded diagnostic on compile
        Nef1CompileRequest tightReq = req;
        tightReq.maxLiveSlotsLimit = 3u; // 4-node effect needs 5 live slots
        VFX_DATA_CHECK(t, CompileEffectSourceToNef1(StringView(kSchema2FourNodeJson), tightReq, alloc, &diag).IsErr());
        VFX_DATA_CHECK(t, diag.reason == Nef1DiagReason::BudgetExceeded && diag.badValue == 5u &&
                          diag.FieldPathView() == StringView("/emitters"));
    }
}

void TestBudgetPreflightAndPlanSelection(TestState& t, AllocatorContext alloc) noexcept {
    Nef1Diagnostic diag{};
    Nef1CompileRequest req{};
    req.expectedGuid = UINT64_C(0xab00000000000001);
    req.useDefaultTestReflection = true;
    req.verifyRoundTrip = true;

    const Result<Nef1PreflightReport> pfA = PreflightEffectSourceJson(
        StringView(kSchema2FourNodeJson, strlen(kSchema2FourNodeJson)), req, alloc, &diag);
    const Result<Nef1PreflightReport> pfB = PreflightEffectSourceJson(
        StringView(kSchema2FourNodeJson, strlen(kSchema2FourNodeJson)), req, alloc, &diag);
    VFX_DATA_CHECK(t, pfA.IsOk() && pfB.IsOk());
    if (pfA.IsErr() || pfB.IsErr()) {
        return;
    }

    const Nef1BudgetReport& b = pfA.Value().Budget();
    VFX_DATA_CHECK(t, b.valid && b.emitterCount == 4u && b.groupCount == 3u && b.outputCount == 4u &&
                          b.deathEdgeCount == 1u);
    VFX_DATA_CHECK(t, b.totalMaxLiveSlots == 5u && b.totalMaxHistoryPoints == 32u &&
                          b.totalMaxParentEventsPerStep == 1u && b.totalMaxCascadeBirthRequestsPerStep == 2u);
    VFX_DATA_CHECK(t, b.peakCpuBytes > 0u && b.peakAnalyticBytes > 0u && b.peakComputeBytes > 0u);
    // Group 0 (emitter 10) is Analytic-eligible; Groups 1 & 2 are NOT Analytic-eligible (peakAnalyticBytes == 0).
    VFX_DATA_CHECK(t, b.groups[0].peakAnalyticBytes > 0u && b.groups[1].peakAnalyticBytes == 0u &&
                          b.groups[2].peakAnalyticBytes == 0u);
    // Per-tier recommendations: High -> [Analytic, Compute, Compute], Low -> [Analytic, Cpu, Cpu], Minimal -> [Cpu, Cpu, Cpu]
    VFX_DATA_CHECK(t, b.tierRecommendations[0].allGroupsSatisfied);
    VFX_DATA_CHECK(t, b.tierRecommendations[0].recommendedGroupPaths[0] == Nef1Path_Analytic &&
                          b.tierRecommendations[0].recommendedGroupPaths[1] == Nef1Path_Compute &&
                          b.tierRecommendations[0].recommendedGroupPaths[2] == Nef1Path_Compute);
    VFX_DATA_CHECK(t, b.tierRecommendations[2].recommendedGroupPaths[0] == Nef1Path_Analytic &&
                          b.tierRecommendations[2].recommendedGroupPaths[1] == Nef1Path_Cpu &&
                          b.tierRecommendations[2].recommendedGroupPaths[2] == Nef1Path_Cpu);
    VFX_DATA_CHECK(t, b.tierRecommendations[3].recommendedGroupPaths[0] == Nef1Path_Cpu &&
                          b.tierRecommendations[3].recommendedGroupPaths[1] == Nef1Path_Cpu &&
                          b.tierRecommendations[3].recommendedGroupPaths[2] == Nef1Path_Cpu);
    // Monotonic scaled history across tiers
    VFX_DATA_CHECK(t, b.tierRecommendations[0].scaledHistoryPoints >= b.tierRecommendations[1].scaledHistoryPoints &&
                          b.tierRecommendations[1].scaledHistoryPoints >= b.tierRecommendations[2].scaledHistoryPoints);

    // Verify expected authoring warnings fired (burst count 2 > maxParticles 1 on emitter 20, plus analytic exclusions)
    bool sawBurstWarn = false;
    bool sawAnalyticExcl = false;
    for (size_t i = 0u; i < pfA.Value().Warnings().Size(); ++i) {
        const Nef1AuthoringWarning& w = pfA.Value().Warnings().Data()[i];
        if (w.code == Nef1WarningCode::BurstExceedsMaxParticles && w.emitterId == 20u) {
            sawBurstWarn = true;
        }
        if (w.code == Nef1WarningCode::AnalyticExcludedByFeature) {
            sawAnalyticExcl = true;
        }
    }
    VFX_DATA_CHECK(t, sawBurstWarn && sawAnalyticExcl);

    // Deterministic JSON serialization: identical byte-for-byte across repeated calls!
    Array<char> jsonA(alloc);
    Array<char> jsonB(alloc);
    VFX_DATA_CHECK(t, FormatPreflightReportJson(pfA.Value(), jsonA).IsOk());
    VFX_DATA_CHECK(t, FormatPreflightReportJson(pfB.Value(), jsonB).IsOk());
    VFX_DATA_CHECK(t, jsonA.Size() > 200u && jsonA.Size() == jsonB.Size());
    VFX_DATA_CHECK(t, memcmp(jsonA.Data(), jsonB.Data(), jsonA.Size()) == 0);
    // Check key fields appear in JSON output
    VFX_DATA_CHECK(t, jsonA.TryPushBack('\0'));
    VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"estimatedPeakMemoryBytes\":{") != nullptr);
    VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"recommendedPathsByTier\":[") != nullptr);
    VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"warnings\":[") != nullptr);
    VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"burst_exceeds_max_particles\"") != nullptr);

    // Additional authoring warnings: UnusedSpeedLimitSlack, ShortLifetimeSingleStep, HighOutputCountPerEmitter, ForceGpuWithoutBundledGpu
    {
        static const char* kWarnRichJson = R"JSON({
          "schema": 2, "assetGuid": "ab00000000000099", "clock": "visual", "stepHz": 60, "seed": 7,
          "mode": "force_gpu", "recovery": "continuous",
          "emitters": [{
            "emitterId": 99, "space": "world", "maxParticles": 4,
            "bursts": [{"time": 0, "count": 1}],
            "lifetime": 0.01, "speedLimit": 10,
            "outputs": [
              {"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"},
              {"kind": "quad", "order": 1, "material": "ab00000000000101", "texture": "ab00000000000202"},
              {"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}
            ]
          }]
        })JSON";
        Nef1CompileRequest wReq{};
        wReq.useDefaultTestReflection = true;
        wReq.verifyRoundTrip = true;
        const Result<Nef1PreflightReport> wPf = PreflightEffectSourceJson(StringView(kWarnRichJson), wReq, alloc, &diag);
        VFX_DATA_CHECK(t, wPf.IsOk());
        if (wPf.IsOk()) {
            bool sawShort = false, sawSlack = false, sawHighOut = false, sawForceGpu = false;
            for (size_t i = 0u; i < wPf.Value().Warnings().Size(); ++i) {
                const Nef1WarningCode c = wPf.Value().Warnings().Data()[i].code;
                if (c == Nef1WarningCode::ShortLifetimeSingleStep) sawShort = true;
                if (c == Nef1WarningCode::UnusedSpeedLimitSlack) sawSlack = true;
                if (c == Nef1WarningCode::HighOutputCountPerEmitter) sawHighOut = true;
                if (c == Nef1WarningCode::ForceGpuWithoutBundledGpu) sawForceGpu = true;
            }
            VFX_DATA_CHECK(t, sawShort && sawSlack && sawHighOut && sawForceGpu);
        }
    }

    // Verify SelectExecutionPlan byte-level memory budget enforcement in vfx_plan.cpp
    {
        const Result<Nef1CompileResult> comp = CompileEffectSourceToNef1(
            StringView(kSchema2FourNodeJson, strlen(kSchema2FourNodeJson)), req, alloc, &diag);
        VFX_DATA_CHECK(t, comp.IsOk());
        if (comp.IsOk()) {
            const Nef1Plan& plan = comp.Value().VerifiedPlan();
            VfxInjectedCapabilities caps{};
            const VfxPlanSelectionResult okSel = SelectExecutionPlan(plan, Nef1SimMode::CpuOnly, caps);
            VFX_DATA_CHECK(t, okSel.supported && okSel.estimatedCpuMemoryBytes == b.peakCpuBytes);
            const VfxPlanBudgetSummary sum = EstimateSelectedPlanBudget(plan, okSel);
            VFX_DATA_CHECK(t, sum.cpuBytes == b.peakCpuBytes && sum.cpuGroupCount == 3u && sum.totalGpuBytes == 0u);

            // Exact budget passes; 1 byte below rejects with OutOfCapacity + BudgetExceeded!
            caps.maxCpuMemoryBytesBudget = b.peakCpuBytes;
            VFX_DATA_CHECK(t, SelectExecutionPlan(plan, Nef1SimMode::CpuOnly, caps).supported);
            caps.maxCpuMemoryBytesBudget = b.peakCpuBytes - 1u;
            const VfxPlanSelectionResult overSel = SelectExecutionPlan(plan, Nef1SimMode::CpuOnly, caps);
            VFX_DATA_CHECK(t, !overSel.supported && overSel.errorCode == ErrorCode::OutOfCapacity);
        }
    }
}

void TestMalformedAndFuzzedNef1Rejection(TestState& t, AllocatorContext alloc) noexcept {
    Nef1Diagnostic diag{};
    Nef1CompileRequest req{};
    req.expectedGuid = UINT64_C(0xab00000000000001);
    req.useDefaultTestReflection = true;
    req.verifyRoundTrip = true;
    const Result<Nef1CompileResult> comp = CompileEffectSourceToNef1(
        StringView(kSchema2FourNodeJson, strlen(kSchema2FourNodeJson)), req, alloc, &diag);
    VFX_DATA_CHECK(t, comp.IsOk());
    if (comp.IsErr()) {
        return;
    }

    const Span<const uint8_t> validBlob = comp.Value().Nbl1Blob();
    VFX_DATA_CHECK(t, validBlob.Size() == 1092u);

    // 1. Exhaustive truncation sweep: EVERY prefix 0..1091 MUST fail closed cleanly!
    for (size_t len = 0u; len < validBlob.Size(); ++len) {
        const Result<Nef1Plan> r =
            ValidateAndReadNef1Envelope(Span<const uint8_t>(validBlob.Data(), len), alloc, nullptr, &diag);
        VFX_DATA_CHECK(t, r.IsErr());
    }

    // 2. Trailing garbage bytes rejected
    Array<uint8_t> mutated(alloc);
    VFX_DATA_CHECK(t, mutated.Reserve(validBlob.Size() + 8u));
    for (size_t i = 0u; i < validBlob.Size(); ++i) {
        (void)mutated.TryPushBack(validBlob.Data()[i]);
    }
    (void)mutated.TryPushBack(0u);
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr());

    auto resetMutated = [&]() noexcept {
        mutated.Clear();
        for (size_t i = 0u; i < validBlob.Size(); ++i) {
            (void)mutated.TryPushBack(validBlob.Data()[i]);
        }
    };

    // 3. Unknown flags & reserved fields rejected fail-closed across header & tables
    // (a) Unknown header featureBits (body offset 40)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 40u] |= 0x80u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::HeaderUnknownFlags);

    // (b) Non-zero reserved0 (body offset 60) & reserved1 (body offset 136)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 60u] = 1u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::HeaderUnknownFlags);
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 136u] = 1u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::HeaderUnknownFlags);

    // (c) Unknown G path bits (body offset 144 + 6)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 144u + 6u] |= 0x10u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::HeaderUnknownFlags);

    // (d) Unknown H history flags (body offset 768 + 4)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 768u + 4u] |= 0x04u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::HeaderUnknownFlags);

    // (e) Non-zero V reserved byte (body offset 888 + 3)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 888u + 3u] = 1u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::HeaderUnknownFlags);

    // (f) Non-canonical -0.0f in K table (body offset 616: age 0.0f -> 0x80000000)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 616u + 3u] = 0x80u;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr());

    // (g) Duplicate burst authoredOrder on node 20 (B rows at body offset 536 + 16*1 and 536 + 16*2)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 536u + 32u + 12u] = 0u; // change authoredOrder 1 -> 0
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.stage == Nef1DiagStage::Semantic);

    // (h) Burst count exceeding hard cap (B[0].count at body offset 536 + 8)
    resetMutated();
    mutated.Data()[kNbl1EnvelopeBytes + 536u + 8u] = 0xFFu;
    mutated.Data()[kNbl1EnvelopeBytes + 536u + 9u] = 0xFFu;
    mutated.Data()[kNbl1EnvelopeBytes + 536u + 10u] = 0xFFu;
    VFX_DATA_CHECK(t, ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag).IsErr() &&
                          diag.reason == Nef1DiagReason::InvalidNumericValue);

    // 4. Deterministic 256-case byte-mutation fuzz sweep across structural & semantic fields
    uint32_t rng = 0xC18F00Du;
    uint32_t fuzzRejected = 0u;
    for (uint32_t iter = 0u; iter < 256u; ++iter) {
        resetMutated();
        rng = rng * 1664525u + 1013904223u;
        const size_t pos = static_cast<size_t>(rng % validBlob.Size());
        rng = rng * 1664525u + 1013904223u;
        const uint8_t mask = static_cast<uint8_t>((rng & 0x7Fu) | 0x01u);
        mutated.Data()[pos] ^= mask;
        // Must NEVER crash or leak; outer envelope check MUST reject 100% of single-byte mutations!
        const Result<Nef1Plan> shaCheck =
            ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, &comp.Value().EnvelopeSha256(), &diag);
        const Nef1DiagReason expReason =
            (pos < kNbl1EnvelopeBytes) ? Nef1DiagReason::EnvelopeBadMagic : Nef1DiagReason::EnvelopeDigestMismatch;
        VFX_DATA_CHECK(t, shaCheck.IsErr() && diag.reason == expReason);
        // Also exercise raw body structural+semantic parser directly (without outer SHA check)
        const Result<Nef1Plan> bodyCheck =
            ValidateAndReadNef1Envelope(mutated.AsSpan(), alloc, nullptr, &diag);
        if (bodyCheck.IsErr()) {
            ++fuzzRejected;
        }
    }
    VFX_DATA_CHECK(t, fuzzRejected > 100u);
}

void TestAuthoringPresetsAndInspectorRoundTrip(TestState& t, AllocatorContext alloc) noexcept {
    // Unknown preset must fail closed.
    StringView missingPreset{};
    VFX_DATA_CHECK(t, !GetNef1AuthoringPresetJson(StringView("nonexistent_preset"), missingPreset));

    struct PresetExpectation {
        const char* name;
        const char* expectedGuidHex;
        uint32_t expectedEmitters;
        uint32_t expectedGroups;
        uint32_t expectedOutputs;
        uint32_t expectedCurves;
        uint32_t expectedBursts;
        uint32_t expectedCascades;
        uint32_t expectedHistories;
        bool expectZeroWarnings;
    };

    static constexpr PresetExpectation kPresets[4] = {
        {"burst_sparks", "c300000000000001", 2u, 1u, 2u, 2u, 1u, 1u, 0u, false},
        {"smoke_plume", "c300000000000002", 2u, 2u, 2u, 2u, 4u, 0u, 0u, true},
        {"hit_flash", "c300000000000003", 3u, 2u, 3u, 3u, 2u, 1u, 0u, false},
        {"weapon_trail", "c300000000000004", 2u, 1u, 3u, 2u, 1u, 1u, 1u, false},
    };

    // Production CLI default target variants (CPU quad + CPU trail) matching nef1_cook_cli.cpp.
    Nef1TargetVariantSpec prodVariants[2]{};
    prodVariants[0] = {0u, static_cast<uint8_t>(Nef1OutputKind::Quad), Nef1Path_Cpu, 1u,
                       ComputeSha256(StringView("NEF1/CpuQuad/1")), false};
    prodVariants[1] = {0u, static_cast<uint8_t>(Nef1OutputKind::Trail), Nef1Path_Cpu, 3u,
                       ComputeSha256(StringView("NEF1/CpuTrail/1")), false};

    for (uint32_t i = 0u; i < 4u; ++i) {
        const PresetExpectation& exp = kPresets[i];
        StringView presetJson{};
        VFX_DATA_CHECK(t, GetNef1AuthoringPresetJson(StringView(exp.name, strlen(exp.name)), presetJson));
        VFX_DATA_CHECK(t, !presetJson.IsEmpty());

        uint64_t expectedGuid = 0u;
        VFX_DATA_CHECK(t, ParseNef1GuidHex16(StringView(exp.expectedGuidHex, 16u), expectedGuid));

        Nef1Diagnostic diag{};
        // 1. Scan
        const Result<Nef1ScanResult> scanRes = ScanEffectSourceJson(presetJson, expectedGuid, alloc, &diag);
        VFX_DATA_CHECK(t, scanRes.IsOk());
        if (scanRes.IsOk()) {
            VFX_DATA_CHECK(t, scanRes.Value().AssetGuid() == expectedGuid);
            VFX_DATA_CHECK(t, scanRes.Value().EmitterCount() == exp.expectedEmitters);
        }

        // 2. Preflight & Compile under BOTH production variants and test-reflection mode.
        for (uint32_t mode = 0u; mode < 2u; ++mode) {
            Nef1CompileRequest req{};
            req.expectedGuid = expectedGuid;
            req.verifyRoundTrip = true;
            if (mode == 0u) {
                req.useDefaultTestReflection = false;
                req.targetVariants = Span<const Nef1TargetVariantSpec>(prodVariants, 2u);
            } else {
                req.useDefaultTestReflection = true;
            }

            const Result<Nef1PreflightReport> pfRes = PreflightEffectSourceJson(presetJson, req, alloc, &diag);
            VFX_DATA_CHECK(t, pfRes.IsOk());
            if (pfRes.IsOk()) {
                if (exp.expectZeroWarnings) {
                    VFX_DATA_CHECK(t, pfRes.Value().Warnings().IsEmpty());
                }
                Array<char> pfJson(alloc);
                VFX_DATA_CHECK(t, FormatPreflightReportJson(pfRes.Value(), pfJson).IsOk());
                VFX_DATA_CHECK(t, !pfJson.IsEmpty());
            }

            const Result<Nef1CompileResult> compRes = CompileEffectSourceToNef1(presetJson, req, alloc, &diag);
            VFX_DATA_CHECK(t, compRes.IsOk());
            if (compRes.IsErr()) {
                continue;
            }

            // 3. Readback validation
            Nef1ReadbackRequest rbReq{};
            rbReq.expectedGuid = expectedGuid;
            rbReq.expectedEnvelopeSha256 = &compRes.Value().EnvelopeSha256();
            const Result<Nef1Plan> rbRes = ReadbackValidateNef1(compRes.Value().Nbl1Blob(), rbReq, alloc, &diag);
            VFX_DATA_CHECK(t, rbRes.IsOk());
            if (rbRes.IsErr()) {
                continue;
            }

            const Nef1Plan& plan = rbRes.Value();
            VFX_DATA_CHECK(t, plan.Header().bodyVersion == kNef1BodyVersion);
            VFX_DATA_CHECK(t, plan.Nodes().Size() == exp.expectedEmitters);
            VFX_DATA_CHECK(t, plan.Groups().Size() == exp.expectedGroups);
            VFX_DATA_CHECK(t, plan.Outputs().Size() == exp.expectedOutputs);
            VFX_DATA_CHECK(t, plan.Bursts().Size() == exp.expectedBursts);
            VFX_DATA_CHECK(t, plan.DeathEdges().Size() == exp.expectedCascades);
            VFX_DATA_CHECK(t, plan.Histories().Size() == exp.expectedHistories);

            // 4. Inspect round-trip (JSON & human text, deterministic byte-for-byte)
            Array<char> jsonA(alloc);
            Array<char> jsonB(alloc);
            Array<char> textA(alloc);
            Array<char> textB(alloc);
            const size_t blobBytes = compRes.Value().Nbl1Blob().Size();
            VFX_DATA_CHECK(t, FormatNef1InspectJson(plan, blobBytes, true, jsonA).IsOk());
            VFX_DATA_CHECK(t, FormatNef1InspectJson(plan, blobBytes, true, jsonB).IsOk());
            VFX_DATA_CHECK(t, jsonA.Size() == jsonB.Size() && memcmp(jsonA.Data(), jsonB.Data(), jsonA.Size()) == 0);
            VFX_DATA_CHECK(t, jsonA.TryPushBack('\0'));
            VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"headerVersion\":1") != nullptr);
            VFX_DATA_CHECK(t, strstr(jsonA.Data(), exp.expectedGuidHex) != nullptr);
            VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"featureFlags\":{") != nullptr);
            VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"recommendedPathsByTier\":[") != nullptr);
            VFX_DATA_CHECK(t, strstr(jsonA.Data(), "\"estimatedPeakMemoryBytes\":{") != nullptr);
            char countsNeedle[128]{};
            snprintf(countsNeedle, sizeof(countsNeedle), "\"emitters\":%u,\"groups\":%u,\"outputs\":%u,\"curves\":%u",
                     exp.expectedEmitters, exp.expectedGroups, exp.expectedOutputs, exp.expectedCurves);
            VFX_DATA_CHECK(t, strstr(jsonA.Data(), countsNeedle) != nullptr);

            VFX_DATA_CHECK(t, FormatNef1InspectText(plan, blobBytes, true, textA).IsOk());
            VFX_DATA_CHECK(t, FormatNef1InspectText(plan, blobBytes, true, textB).IsOk());
            VFX_DATA_CHECK(t, textA.Size() == textB.Size() && memcmp(textA.Data(), textB.Data(), textA.Size()) == 0);
            VFX_DATA_CHECK(t, textA.TryPushBack('\0'));
            VFX_DATA_CHECK(t, strstr(textA.Data(), "NEF1 Binary Summary") != nullptr);
            VFX_DATA_CHECK(t, strstr(textA.Data(), "Header Version : 1") != nullptr);
            VFX_DATA_CHECK(t, strstr(textA.Data(), "Peak Memory (B):") != nullptr);
            VFX_DATA_CHECK(t, strstr(textA.Data(), "Recommended Paths by Tier:") != nullptr);

            // Also verify raw NEF1 body inspection (without NBL1 envelope)
            if (mode == 1u) {
                const Result<Nef1Plan> rawPlan = ValidateAndReadNef1Body(compRes.Value().Nef1Body(), alloc, &diag);
                VFX_DATA_CHECK(t, rawPlan.IsOk());
                if (rawPlan.IsOk()) {
                    Array<char> rawJson(alloc);
                    VFX_DATA_CHECK(t, FormatNef1InspectJson(rawPlan.Value(), compRes.Value().Nef1Body().Size(), false,
                                                            rawJson)
                                          .IsOk());
                    VFX_DATA_CHECK(t, rawJson.TryPushBack('\0'));
                    VFX_DATA_CHECK(t, strstr(rawJson.Data(), "\"hasEnvelope\":false") != nullptr);
                }
            }
        }
    }
}

void TestFlipbookAndStretchValidation(TestState& t, AllocatorContext alloc) noexcept {
    // ========================================================================
    // 1. Schema-2 valid & invalid flipbook / stretch diagnostics
    // ========================================================================
    {
        Nef1Diagnostic diag{};
        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        req.verifyRoundTrip = true;

        // Valid flipbook + stretch (including boundary values and key order frameCount-before-cols/rows)
        static const char* kValidSchema2FlipStretch = R"JSON({
          "schema": 2, "assetGuid": "ab00000000000051", "clock": "visual", "stepHz": 60, "seed": 51,
          "mode": "auto", "recovery": "continuous",
          "emitters": [
            {
              "emitterId": 510, "space": "world", "maxParticles": 8,
              "bursts": [{"time": 0, "count": 4}], "lifetime": 0.5,
              "flipbook": {"frameCount": 16, "cols": 4, "rows": 4, "fps": 12.5, "loop": true, "startFrame": 15},
              "stretch": {"enabled": true, "lengthScale": 1.25, "speedScale": 0.05, "maxStretch": 4.0},
              "outputs": [{"kind": "quad", "order": 0, "material": "ab00000000000101", "texture": "ab00000000000201"}]
            },
            {
              "emitterId": 511, "space": "local", "maxParticles": 4,
              "bursts": [{"time": 0, "count": 1}], "lifetime": 0.5,
              "flipbook": {"columns": 1, "rows": 1, "frameCount": 1, "fps": 0},
              "stretchedBillboard": {"lengthScale": 0, "speedScale": 0, "maxStretch": 1.0},
              "outputs": [{"kind": "quad", "order": 1, "material": "ab00000000000101", "texture": "ab00000000000202"}]
            }
          ]
        })JSON";
        const Result<Nef1CompileResult> okComp =
            CompileEffectSourceToNef1(StringView(kValidSchema2FlipStretch), req, alloc, &diag);
        VFX_DATA_CHECK(t, okComp.IsOk());

        struct BadSchema2Case {
            const char* json;
            Nef1DiagReason expectedReason;
            const char* expectedPath;
            uint32_t expectedEmitterId;
        };

        static const BadSchema2Case kBadSchema2Cases[] = {
            // Flipbook bounds & non-finite
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":601,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":0,"rows":2,"frameCount":2,"fps":10},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/cols", 601u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":602,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"rows":0,"frameCount":2,"fps":10},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/rows", 602u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":603,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"rows":2,"frameCount":0,"fps":10},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/frameCount", 603u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":604,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"frameCount":5,"cols":2,"rows":2,"fps":10},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/frameCount", 604u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":605,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"rows":2,"frameCount":4,"fps":-0.5},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/fps", 605u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":606,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"rows":2,"frameCount":4,"fps":NaN},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/fps", 606u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":607,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"rows":2,"frameCount":4,"fps":1e999},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/flipbook/fps", 607u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":608,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"columns":2,"rows":2},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::DuplicateKey, "/emitters/0/flipbook", 608u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":609,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"flipbook":{"cols":2,"rows":2,"bogus":1},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::UnknownField, "/emitters/0/flipbook", 609u},
            // Stretch bounds & non-finite
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":610,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretch":{"lengthScale":-0.1,"speedScale":0,"maxStretch":2.0},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/stretch/lengthScale", 610u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":611,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretch":{"lengthScale":1.0,"speedScale":-0.01,"maxStretch":2.0},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/stretch/speedScale", 611u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":612,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretch":{"lengthScale":1.0,"speedScale":0.1,"maxStretch":0.99},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/stretch/maxStretch", 612u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":613,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretch":{"lengthScale":Infinity,"speedScale":0,"maxStretch":2.0},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/stretch/lengthScale", 613u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":614,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretch":{"lengthScale":1.0,"speedScale":NaN,"maxStretch":2.0},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/stretch/speedScale", 614u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":615,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretchedBillboard":{"lengthScale":1.0,"speedScale":0.1,"maxStretch":1e999},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::InvalidNumericValue, "/emitters/0/stretchedBillboard/maxStretch", 615u},
            {R"({"schema":2,"assetGuid":"ab00000000000052","clock":"visual","stepHz":60,"seed":1,"mode":"auto","recovery":"continuous","emitters":[{"emitterId":616,"space":"world","maxParticles":4,"bursts":[{"time":0,"count":1}],"lifetime":0.5,"stretch":{"lengthScale":1.0,"extra":5},"outputs":[{"kind":"quad","order":0,"material":"ab00000000000101","texture":"ab00000000000201"}]}]})",
             Nef1DiagReason::UnknownField, "/emitters/0/stretch", 616u},
        };

        for (size_t i = 0u; i < sizeof(kBadSchema2Cases) / sizeof(kBadSchema2Cases[0]); ++i) {
            const BadSchema2Case& c = kBadSchema2Cases[i];
            const Result<Nef1ScanResult> r = ScanEffectSourceJson(StringView(c.json), 0u, alloc, &diag);
            VFX_DATA_CHECK(t, r.IsErr());
            VFX_DATA_CHECK(t, diag.reason == c.expectedReason);
            VFX_DATA_CHECK(t, diag.emitterId == c.expectedEmitterId);
            VFX_DATA_CHECK(t, diag.FieldPathView() == StringView(c.expectedPath, strlen(c.expectedPath)));
        }
    }

    // ========================================================================
    // 2. Schema-1 valid & invalid flipbook / subUv / stretch diagnostics
    // ========================================================================
    {
        static const char* kValidSchema1FlipStretch = R"JSON({
          "schema": 1, "name": "flip_stretch_s1", "emitterId": 801,
          "maxParticles": 16, "lifetimeMin": 0.4, "lifetimeMax": 0.8,
          "flipbook": {"frameCount": 12, "cols": 4, "rows": 3, "fps": 15.0, "loop": false},
          "stretch": {"enabled": true, "lengthScale": 1.2, "speedScale": 0.04, "maxStretch": 3.5}
        })JSON";
        VfxLoadDiagnostic diag{};
        VfxLoadOptions opts{};
        opts.diagnostic = &diag;
        const Result<LoadedEmitterAsset> okEm = LoadEmitterFromJson(StringView(kValidSchema1FlipStretch), opts);
        VFX_DATA_CHECK(t, okEm.IsOk());
        if (okEm.IsOk()) {
            const SubUvConfig& uv = okEm.Value().compiled.desc.subUv;
            VFX_DATA_CHECK(t, uv.columns == 4u && uv.rows == 3u && uv.frameCount == 12u && fabsf(uv.fps - 15.0f) < 1e-5f &&
                                  !uv.loop);
            VFX_DATA_CHECK(t, (okEm.Value().compiled.desc.attributeMask & Attr_SubUV) != 0u);
        }

        struct BadSchema1Case {
            const char* json;
            VfxLoadDiagReason expectedReason;
            const char* expectedPath;
            uint64_t expectedEmitterId;
        };

        static const BadSchema1Case kBadSchema1Cases[] = {
            {R"({"name":"e","emitterId":810,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"subUv":{"columns":0,"rows":2,"frameCount":2,"fps":10}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/subUv/columns", 810u},
            {R"({"name":"e","emitterId":811,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"flipbook":{"cols":0,"rows":2,"frameCount":2,"fps":10}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/flipbook/cols", 811u},
            {R"({"name":"e","emitterId":812,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"flipbook":{"cols":2,"rows":0,"frameCount":2,"fps":10}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/flipbook/rows", 812u},
            {R"({"name":"e","emitterId":813,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"flipbook":{"frameCount":5,"cols":2,"rows":2,"fps":10}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/flipbook/frameCount", 813u},
            {R"({"name":"e","emitterId":814,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"flipbook":{"cols":2,"rows":2,"frameCount":4,"fps":-1.0}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/flipbook/fps", 814u},
            {R"({"name":"e","emitterId":815,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"flipbook":{"cols":2,"rows":2,"frameCount":4,"fps":NaN}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/flipbook/fps", 815u},
            {R"({"name":"e","emitterId":816,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"flipbook":{"cols":2,"rows":2,"frameCount":4,"fps":1e999}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/flipbook/fps", 816u},
            {R"({"name":"e","emitterId":817,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"stretch":{"lengthScale":-0.5,"speedScale":0.0,"maxStretch":2.0}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/stretch/lengthScale", 817u},
            {R"({"name":"e","emitterId":818,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"stretch":{"lengthScale":1.0,"speedScale":-0.1,"maxStretch":2.0}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/stretch/speedScale", 818u},
            {R"({"name":"e","emitterId":819,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"stretch":{"lengthScale":1.0,"speedScale":0.1,"maxStretch":0.5}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/stretch/maxStretch", 819u},
            {R"({"name":"e","emitterId":820,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"stretchedBillboard":{"lengthScale":Infinity,"speedScale":0,"maxStretch":2.0}})",
             VfxLoadDiagReason::InvalidRangeOrValue, "/stretchedBillboard/lengthScale", 820u},
            {R"({"name":"e","emitterId":821,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"stretch":{"lengthScale":1.0,"unknown":2}})",
             VfxLoadDiagReason::UnknownField, "/stretch", 821u},
            {R"({"name":"e","emitterId":822,"maxParticles":8,"lifetimeMin":0.5,"lifetimeMax":1.0,"subUv":{"columns":2,"rows":2},"flipbook":{"cols":2,"rows":2}})",
             VfxLoadDiagReason::DuplicateKey, "/flipbook", 822u},
        };

        for (size_t i = 0u; i < sizeof(kBadSchema1Cases) / sizeof(kBadSchema1Cases[0]); ++i) {
            const BadSchema1Case& c = kBadSchema1Cases[i];
            const Result<LoadedEmitterAsset> r = LoadEmitterFromJson(StringView(c.json), opts);
            VFX_DATA_CHECK(t, r.IsErr());
            VFX_DATA_CHECK(t, diag.reason == c.expectedReason);
            VFX_DATA_CHECK(t, diag.emitterId == c.expectedEmitterId);
            VFX_DATA_CHECK(t, diag.FieldPathView() == StringView(c.expectedPath, strlen(c.expectedPath)));
        }

        // Multi-emitter Schema-1 effect fieldPath includes /emitters/<idx>/...
        static const char* kBadMultiStretch = R"JSON({
          "schema": 1, "name": "multi_stretch_bad",
          "emitters": [
            {"name": "ok_em", "emitterId": 830, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0,
             "flipbook": {"cols": 2, "rows": 2, "frameCount": 4, "fps": 8}},
            {"name": "bad_em", "emitterId": 831, "maxParticles": 8, "lifetimeMin": 0.5, "lifetimeMax": 1.0,
             "stretch": {"lengthScale": 1.0, "speedScale": 0.2, "maxStretch": 0.75}}
          ]
        })JSON";
        const Result<LoadedEffectAsset> multiRes = LoadEffectFromJson(StringView(kBadMultiStretch), alloc, opts);
        VFX_DATA_CHECK(t, multiRes.IsErr());
        VFX_DATA_CHECK(t, diag.reason == VfxLoadDiagReason::InvalidRangeOrValue);
        VFX_DATA_CHECK(t, diag.emitterId == 831u && diag.emitterIndex == 1u);
        VFX_DATA_CHECK(t, diag.FieldPathView() == StringView("/emitters/1/stretch/maxStretch"));
    }
}

} // namespace

int main() {
    HeapAllocator heap;
    TestState t{};
    {
        TestGroup1_EmitterEquivalenceAndDeterminism(t, heap.Context());
        TestGroup2_QualityTiersAndBudgetCap(t, heap.Context());
        TestGroup3_MultiEmitterEffectReplay(t, heap.Context());
        TestGroup4_ValidationAndNonPollution(t, heap.Context());

        const uint32_t beforeNef1Checks = t.checks;
        const uint32_t beforeNef1Fails = t.failures;
        TestSchema1StructuredDiagnostics(t, heap.Context());
        TestSchema2MultiNodeCascadeAndDiagnostics(t, heap.Context());
        TestBudgetPreflightAndPlanSelection(t, heap.Context());
        TestMalformedAndFuzzedNef1Rejection(t, heap.Context());
        TestAuthoringPresetsAndInspectorRoundTrip(t, heap.Context());
        TestFlipbookAndStretchValidation(t, heap.Context());
        printf("NEF1_COOK_AUTHORING_TESTS checks=%u failures=%u\n", t.checks - beforeNef1Checks,
               t.failures - beforeNef1Fails);
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    VFX_DATA_CHECK(t, leaks == 0u);
    printf("NOVA_VFX_DATA_TESTS groups=%u checks=%u failures=%u leaks=%" PRIu64 "\n", t.groups, t.checks, t.failures,
           leaks);
    return (t.failures == 0u && leaks == 0u) ? 0 : 1;
}
