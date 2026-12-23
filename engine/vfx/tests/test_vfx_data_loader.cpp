#include "vfx_data_loader.hpp"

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

} // namespace

int main() {
    HeapAllocator heap;
    TestState t{};
    {
        TestGroup1_EmitterEquivalenceAndDeterminism(t, heap.Context());
        TestGroup2_QualityTiersAndBudgetCap(t, heap.Context());
        TestGroup3_MultiEmitterEffectReplay(t, heap.Context());
        TestGroup4_ValidationAndNonPollution(t, heap.Context());
    }

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    VFX_DATA_CHECK(t, leaks == 0u);
    printf("NOVA_VFX_DATA_TESTS groups=%u checks=%u failures=%u leaks=%" PRIu64 "\n", t.groups, t.checks, t.failures,
           leaks);
    return (t.failures == 0u && leaks == 0u) ? 0 : 1;
}
