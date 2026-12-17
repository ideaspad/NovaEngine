#include "canvas_output_2d.hpp"
#include "vfx.hpp"
#include "vfx_canvas_output.hpp"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "backends/null/null_device.hpp"
#include "batcher2d.hpp"
#include "camera2d_system.hpp"
#include "canvas_composer.hpp"
#include "graphics2d.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::adapter2d;

struct TestState {
    uint32_t checks = 0u;
    uint32_t failures = 0u;

    void Check(bool condition, const char* expr, int line) noexcept {
        ++checks;
        if (!condition) {
            ++failures;
            printf("FAIL line=%d expr=%s\n", line, expr);
        }
    }
};

#define VFX_CHECK(state, cond) (state).Check((cond), #cond, __LINE__)

[[nodiscard]] EmitterDesc MakeBaseEmitter(uint64_t seed) noexcept {
    EmitterDesc d;
    d.emitterId = 101u;
    d.simulation.maxParticles = 32u;
    d.simulation.localSpace = false;
    d.simulation.simMode = SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = seed;
    d.simulation.streamId = 7u;
    d.attributeMask = Attr_Position | Attr_Velocity | Attr_Color | Attr_Age | Attr_Lifetime | Attr_Size |
                      Attr_Rotation | Attr_SubUV;
    d.spawnRate = 120.0f;
    d.bursts[0] = BurstEntry{0.0f, 4u, 2u, 0.05f};
    d.burstCount = 1u;
    d.lifetimeMin = 0.08f;
    d.lifetimeMax = 0.16f;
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
    d.initialRotationMax = 3.14159265f;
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
    d.ribbon.zDepth = 0.20f;
    d.outputs[0] = OutputConfig{};
    d.outputs[0].type = OutputType::CanvasQuad;
    d.outputs[0].canvasTarget = CanvasTarget::WorldCanvas;
    d.outputs[0].zDepth = 0.25f;
    d.outputs[1] = OutputConfig{};
    d.outputs[1].type = OutputType::CanvasTrail;
    d.outputs[1].canvasTarget = CanvasTarget::WorldCanvas;
    d.outputs[1].zDepth = 0.20f;
    d.outputCount = 2u;
    return d;
}

// ============================================================================
// Group 1 (FX-01): Emitter & EffectAsset compilation, fixed-seed replay, invalid rejections
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup_FX01_CompilationAndReplay(TestState& t, AllocatorContext alloc) noexcept {
    const EmitterDesc base = MakeBaseEmitter(UINT64_C(0xA1B2C3D4E5F60708));
    const Result<CompiledEmitter> compiledA = CompileEmitter(base);
    const Result<CompiledEmitter> compiledB = CompileEmitter(base);
    VFX_CHECK(t, compiledA.IsOk());
    VFX_CHECK(t, compiledB.IsOk());
    VFX_CHECK(t, compiledA.Value().compiledHash == compiledB.Value().compiledHash);
    VFX_CHECK(t, compiledA.Value().compiledHash != 0u);

    // Multi-emitter EffectAsset compilation.
    EmitterDesc pair[2] = {base, base};
    pair[1].emitterId = 202u;
    pair[1].simulation.seed = UINT64_C(0x1122334455667788);
    pair[1].initShape.kind = InitShapeKind::Box;
    pair[1].initShape.halfExtents = Vec2(12.0f, 8.0f);
    EffectAssetDesc assetDesc{UINT64_C(0x9001), Span<const EmitterDesc>(pair, 2u)};
    Result<CompiledEffectAsset> compiledAsset = CompileEffectAsset(assetDesc, alloc);
    VFX_CHECK(t, compiledAsset.IsOk());
    VFX_CHECK(t, compiledAsset.Value().IsValid());
    VFX_CHECK(t, compiledAsset.Value().Emitters().Size() == 2u);

    // Fixed seed replays bit-identically across independent VfxSystem runs.
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    uint64_t replayHash1 = 0u;
    uint64_t replayHash2 = 0u;
    uint64_t diffSeedHash = 0u;
    {
        VfxSystem s1;
        VfxSystem s2;
        VFX_CHECK(t, s1.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, s2.Initialize(alloc, caps, 8u).IsOk());
        s1.SetActiveWorld(1u);
        s2.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> h1 = s1.SpawnEffect(compiledAsset.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
        const Result<EffectInstanceHandle> h2 = s2.SpawnEffect(compiledAsset.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
        VFX_CHECK(t, h1.IsOk() && h2.IsOk());

        for (uint32_t step = 0u; step < 10u; ++step) {
            const float x = 10.0f + static_cast<float>(step) * 3.5f;
            const float y = 20.0f + static_cast<float>(step) * 1.25f;
            VFX_CHECK(t, s1.SetEffectTransform(h1.Value(), Vec3(x, y, 0.0f)).IsOk());
            VFX_CHECK(t, s2.SetEffectTransform(h2.Value(), Vec3(x, y, 0.0f)).IsOk());
            VFX_CHECK(t, s1.StepFixed(1u, 1.0f / 60.0f).IsOk());
            VFX_CHECK(t, s2.StepFixed(1u, 1.0f / 60.0f).IsOk());
            VFX_CHECK(t, s1.ComputeStateFingerprint() == s2.ComputeStateFingerprint());
        }
        replayHash1 = s1.ComputeStateFingerprint();
        replayHash2 = s2.ComputeStateFingerprint();
    }
    {
        EmitterDesc alt = base;
        alt.simulation.seed = UINT64_C(0xDEADBEEF12345678);
        const Result<CompiledEmitter> compiledAlt = CompileEmitter(alt);
        VFX_CHECK(t, compiledAlt.IsOk());
        VfxSystem s3;
        VFX_CHECK(t, s3.Initialize(alloc, caps, 8u).IsOk());
        s3.SetActiveWorld(1u);
        const Result<EffectInstanceHandle> h3 = s3.SpawnEmitter(compiledAlt.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
        VFX_CHECK(t, h3.IsOk());
        VFX_CHECK(t, s3.StepFixed(10u, 1.0f / 60.0f).IsOk());
        diffSeedHash = s3.ComputeStateFingerprint();
    }
    VFX_CHECK(t, replayHash1 == replayHash2);
    VFX_CHECK(t, replayHash1 != diffSeedHash);

    // Explicit negative rejections (FX-01).
    {
        EmitterDesc invalid = base;
        invalid.simulation.dimensionMode = 3u;
        VFX_CHECK(t, CompileEmitter(invalid).IsErr());
        invalid = base;
        invalid.outputs[0].type = static_cast<OutputType>(2u);
        VFX_CHECK(t, CompileEmitter(invalid).IsErr());
    }
    const float kNan = nanf("");
    const float kPosInf = INFINITY;
    const float kNegInf = -INFINITY;

    {
        EmitterDesc bad = base;
        bad.lifetimeMin = 0.0f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.lifetimeMin = -0.25f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.lifetimeMax = 0.0f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.lifetimeMin = 2.0f;
        bad.lifetimeMax = 1.0f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.lifetimeMin = kNan;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.lifetimeMax = kPosInf;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.lifetimeMin = kNegInf;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.simulation.maxParticles = 0u;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.spawnRate = -5.0f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.bursts[0].count = 0u;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.drag = -0.1f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.sizeOverLife.keys[1].t = 0.8f;
        bad.sizeOverLife.keys[2].t = 0.4f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.colorOverLife.keys[0].t = 0.9f;
        bad.colorOverLife.keys[1].t = 0.2f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.ribbon.enabled = true;
        bad.ribbon.maxPoints = 1u;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.ribbon.enabled = true;
        bad.ribbon.pointLifetime = 0.0f;
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EmitterDesc bad = base;
        bad.attributeMask = Attr_Position; // Missing Age & Lifetime
        VFX_CHECK(t, CompileEmitter(bad).IsErr());
    }
    {
        EffectAssetDesc emptyAsset{1u, Span<const EmitterDesc>{}};
        VFX_CHECK(t, CompileEffectAsset(emptyAsset, alloc).IsErr());
    }
}

// ============================================================================
// Group 2 (FX-02): Dynamic SoA column allocation, O(1) swap-remove, budget drop counter
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup_FX02_SoAColumnsAndBudget(TestState& t, AllocatorContext alloc) noexcept {
    // 1. Minimal attributeMask allocates ONLY requested columns.
    ParticleBufferSoA minimal;
    const uint32_t minimalMask = Attr_Position | Attr_Age | Attr_Lifetime;
    VFX_CHECK(t, minimal.Allocate(alloc, 16u, minimalMask).IsOk());
    VFX_CHECK(t, minimal.positions.Capacity() == 16u && minimal.positions.Data() != nullptr);
    VFX_CHECK(t, minimal.ages.Capacity() == 16u && minimal.ages.Data() != nullptr);
    VFX_CHECK(t, minimal.lifetimes.Capacity() == 16u && minimal.lifetimes.Data() != nullptr);
    // Disabled columns must allocate ZERO bytes.
    VFX_CHECK(t, minimal.velocities.Capacity() == 0u && minimal.velocities.Data() == nullptr);
    VFX_CHECK(t, minimal.colorsRGBA.Capacity() == 0u && minimal.colorsRGBA.Data() == nullptr);
    VFX_CHECK(t, minimal.sizes.Capacity() == 0u && minimal.sizes.Data() == nullptr);
    VFX_CHECK(t, minimal.rotations.Capacity() == 0u && minimal.rotations.Data() == nullptr);
    VFX_CHECK(t, minimal.subUvFrames.Capacity() == 0u && minimal.subUvFrames.Data() == nullptr);
    VFX_CHECK(t, minimal.custom0.Capacity() == 0u && minimal.custom0.Data() == nullptr);
    const size_t expectedMinBytes = 16u * (sizeof(Vec3) + sizeof(float) + sizeof(float));
    VFX_CHECK(t, minimal.AllocatedColumnBytes() == expectedMinBytes);

    // Invalid allocations rejected.
    ParticleBufferSoA badBuf;
    VFX_CHECK(t, badBuf.Allocate(alloc, 0u, minimalMask).IsErr());
    VFX_CHECK(t, badBuf.Allocate(alloc, 16u, 0u).IsErr());
    VFX_CHECK(t, badBuf.Allocate(alloc, 16u, 1u << 20u).IsErr());

    // 2. Full attributeMask allocates all 9 columns & verifies lockstep O(1) swap-remove.
    ParticleBufferSoA full;
    VFX_CHECK(t, full.Allocate(alloc, 8u, Attr_AllKnown).IsOk());
    const size_t expectedFullBytes = 8u * (sizeof(Vec3) + sizeof(Vec3) + sizeof(uint32_t) + sizeof(float) +
                                           sizeof(float) + sizeof(Vec2) + sizeof(float) + sizeof(uint16_t) +
                                           sizeof(Vec4));
    VFX_CHECK(t, full.AllocatedColumnBytes() == expectedFullBytes);
    VFX_CHECK(t, full.AllocatedColumnBytes() > minimal.AllocatedColumnBytes());

    const uint64_t posGenBefore = full.positions.StorageGeneration();
    for (uint32_t i = 0u; i < 5u; ++i) {
        uint32_t slot = 0u;
        VFX_CHECK(t, full.TryAllocateSlot(slot));
        VFX_CHECK(t, slot == i);
        full.positions.Data()[slot] = Vec3(static_cast<float>(i + 1u), static_cast<float>((i + 1u) * 10u), 0.5f);
        full.velocities.Data()[slot] = Vec3(static_cast<float>(i), -1.0f, 0.0f);
        full.colorsRGBA.Data()[slot] = PackRGBA8(static_cast<uint8_t>(i + 10u), 20u, 30u, 255u);
        full.ages.Data()[slot] = static_cast<float>(i) * 0.1f;
        full.lifetimes.Data()[slot] = 1.0f + static_cast<float>(i);
        full.sizes.Data()[slot] = Vec2(static_cast<float>(i + 2u), static_cast<float>(i + 3u));
        full.rotations.Data()[slot] = static_cast<float>(i) * 0.25f;
        full.subUvFrames.Data()[slot] = static_cast<uint16_t>(i);
        full.custom0.Data()[slot] = Vec4(static_cast<float>(i), 1.0f, 2.0f, 3.0f);
    }

    // Swap-remove index 1 -> slot 4 moves into slot 1 across every column.
    VFX_CHECK(t, full.SwapRemove(1u));
    VFX_CHECK(t, full.aliveCount == 4u && full.totalKilled == 1u);
    VFX_CHECK(t, full.positions.Data()[1].x == 5.0f && full.velocities.Data()[1].x == 4.0f);
    VFX_CHECK(t, UnpackR(full.colorsRGBA.Data()[1]) == 14u);
    VFX_CHECK(t, full.lifetimes.Data()[1] == 5.0f && full.subUvFrames.Data()[1] == 4u);
    VFX_CHECK(t, full.custom0.Data()[1].x == 4.0f);

    // Swap-remove index 0 -> slot 3 moves into slot 0.
    VFX_CHECK(t, full.SwapRemove(0u));
    VFX_CHECK(t, full.aliveCount == 3u && full.totalKilled == 2u);
    VFX_CHECK(t, full.positions.Data()[0].x == 4.0f && full.subUvFrames.Data()[0] == 3u);

    // Out-of-bounds swap-remove fails safely.
    VFX_CHECK(t, !full.SwapRemove(3u));

    // 3. Budget overflow protection & explicit droppedSpawns counter (never overflows or reallocates).
    uint32_t allocatedExtra = 0u;
    for (uint32_t i = 0u; i < 12u; ++i) {
        uint32_t slot = 0u;
        if (full.TryAllocateSlot(slot)) {
            ++allocatedExtra;
        }
    }
    VFX_CHECK(t, allocatedExtra == 5u);
    VFX_CHECK(t, full.aliveCount == 8u);
    VFX_CHECK(t, full.droppedSpawns == 7u);
    VFX_CHECK(t, full.positions.StorageGeneration() == posGenBefore);

    // Recycle 3 slots and attempt 5 more spawns -> 3 succeed, 2 dropped (total 9 dropped).
    VFX_CHECK(t, full.SwapRemove(2u));
    VFX_CHECK(t, full.SwapRemove(2u));
    VFX_CHECK(t, full.SwapRemove(2u));
    VFX_CHECK(t, full.aliveCount == 5u);
    uint32_t recycledOk = 0u;
    for (uint32_t i = 0u; i < 5u; ++i) {
        uint32_t slot = 0u;
        if (full.TryAllocateSlot(slot)) {
            ++recycledOk;
        }
    }
    VFX_CHECK(t, recycledOk == 3u);
    VFX_CHECK(t, full.aliveCount == 8u);
    VFX_CHECK(t, full.droppedSpawns == 9u);
    VFX_CHECK(t, full.positions.StorageGeneration() == posGenBefore);
}

// ============================================================================
// Group 3 (FX-03): Deterministic CPU simulation, zero-step guard, multi-viewport invariant
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup_FX03_DeterministicCpuAndZeroStep(TestState& t, AllocatorContext alloc) noexcept {
    EmitterDesc desc = MakeBaseEmitter(UINT64_C(0x55AA1234FEDCBA98));
    desc.simulation.maxParticles = 12u; // Tight budget to also exercise droppedSpawns during simulation!
    desc.spawnRate = 180.0f;            // 3 particles per 1/60s tick
    desc.bursts[0] = BurstEntry{0.0f, 5u, 2u, 0.05f};
    desc.burstCount = 1u;

    const Result<CompiledEmitter> compiled = CompileEmitter(desc);
    VFX_CHECK(t, compiled.IsOk());

    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    VfxSystem sys;
    VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
    sys.SetActiveWorld(1u);

    const Result<EffectInstanceHandle> h = sys.SpawnEmitter(compiled.Value(), 1u, Vec3(100.0f, 50.0f, 0.0f));
    VFX_CHECK(t, h.IsOk());

    // Consecutive zero-step frames before tick 1 MUST NOT spawn bursts or advance age.
    const uint64_t hashBeforeZero = sys.ComputeStateFingerprint();
    for (uint32_t z = 0u; z < 5u; ++z) {
        VFX_CHECK(t, sys.StepFixed(0u, 1.0f / 60.0f).IsOk());
    }
    const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(h.Value(), 0u);
    VFX_CHECK(t, buf != nullptr);
    VFX_CHECK(t, sys.SimulationTickCount() == 0u);
    VFX_CHECK(t, buf->aliveCount == 0u && buf->totalSpawned == 0u && buf->droppedSpawns == 0u);
    VFX_CHECK(t, sys.ComputeStateFingerprint() == hashBeforeZero);

    // Run 12 fixed ticks and print canonical cross-target trace.
    constexpr float kFixedDt = 1.0f / 60.0f;
    for (uint32_t tick = 1u; tick <= 12u; ++tick) {
        const float px = 100.0f + static_cast<float>(tick) * 6.0f;
        const float py = 50.0f + static_cast<float>(tick) * 2.5f;
        VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(px, py, 0.0f)).IsOk());
        VFX_CHECK(t, sys.StepFixed(1u, kFixedDt).IsOk());

        // Mid-simulation consecutive zero-step guard at tick 6.
        if (tick == 6u) {
            const uint64_t midHash = sys.ComputeStateFingerprint();
            const uint32_t midAlive = buf->aliveCount;
            const uint64_t midSpawned = buf->totalSpawned;
            const uint64_t midDropped = buf->droppedSpawns;
            for (uint32_t z = 0u; z < 5u; ++z) {
                VFX_CHECK(t, sys.StepFixed(0u, kFixedDt).IsOk());
            }
            VFX_CHECK(t, sys.SimulationTickCount() == 6u);
            VFX_CHECK(t, buf->aliveCount == midAlive);
            VFX_CHECK(t, buf->totalSpawned == midSpawned);
            VFX_CHECK(t, buf->droppedSpawns == midDropped);
            VFX_CHECK(t, sys.ComputeStateFingerprint() == midHash);
        }

        const RibbonTrailBuffer* trail = sys.TryGetRibbonTrail(h.Value(), 0u);
        const uint64_t fp = sys.ComputeStateFingerprint();
        printf("tick=%u alive=%u spawned=%" PRIu64 " dropped=%" PRIu64 " ribbon=%u hash=%016" PRIx64 "\n", tick,
               buf->aliveCount, buf->totalSpawned, buf->droppedSpawns,
               trail != nullptr ? static_cast<uint32_t>(trail->points.Size()) : 0u, fp);
    }

    VFX_CHECK(t, sys.SimulationTickCount() == 12u);
    VFX_CHECK(t, buf->aliveCount <= 12u);
    VFX_CHECK(t, buf->droppedSpawns > 0u);

    // Multi-viewport single-tick invariant: extracting for 3 viewports NEVER mutates simulation!
    struct CountingOutput final : public IEffectOutput {
        OutputType type = OutputType::CanvasQuad;
        uint32_t calls = 0u;
        uint32_t lastAlive = 0u;
        OutputType Type() const noexcept override { return type; }
        Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState&,
                                RenderExtractionContext&) noexcept override {
            ++calls;
            lastAlive = particles.aliveCount;
            return Result<void>::Success();
        }
    };
    CountingOutput quadCounter;
    quadCounter.type = OutputType::CanvasQuad;
    CountingOutput trailCounter;
    trailCounter.type = OutputType::CanvasTrail;
    VFX_CHECK(t, sys.RegisterOutput(&quadCounter).IsOk());
    VFX_CHECK(t, sys.RegisterOutput(&trailCounter).IsOk());

    const uint64_t hashBeforeExtract = sys.ComputeStateFingerprint();
    const uint64_t ticksBeforeExtract = sys.SimulationTickCount();
    const uint64_t spawnedBeforeExtract = buf->totalSpawned;

    for (uint16_t vp = 1u; vp <= 3u; ++vp) {
        RenderExtractionContext ctx;
        ctx.viewportId = vp;
        ctx.worldKey = 1u;
        ctx.renderFrameIndex = 12u;
        VFX_CHECK(t, sys.Extract(ctx).IsOk());
    }
    VFX_CHECK(t, quadCounter.calls == 3u && trailCounter.calls == 3u);
    VFX_CHECK(t, quadCounter.lastAlive == buf->aliveCount);
    VFX_CHECK(t, sys.SimulationTickCount() == ticksBeforeExtract);
    VFX_CHECK(t, buf->totalSpawned == spawnedBeforeExtract);
    VFX_CHECK(t, sys.ComputeStateFingerprint() == hashBeforeExtract);

    // Origin shift moves world-space particles & ribbon points together, leaving local-space untouched.
    EmitterDesc localDesc = desc;
    localDesc.simulation.localSpace = true;
    localDesc.ribbon.enabled = false;
    const Result<CompiledEmitter> compiledLocal = CompileEmitter(localDesc);
    VFX_CHECK(t, compiledLocal.IsOk());
    const Result<EffectInstanceHandle> hLocal = sys.SpawnEmitter(compiledLocal.Value(), 1u, Vec3(10.0f, 10.0f, 0.0f));
    VFX_CHECK(t, hLocal.IsOk());
    VFX_CHECK(t, sys.StepFixed(2u, kFixedDt).IsOk());

    const ParticleBufferSoA* worldBuf = sys.TryGetParticleBuffer(h.Value(), 0u);
    const ParticleBufferSoA* localBuf = sys.TryGetParticleBuffer(hLocal.Value(), 0u);
    const RibbonTrailBuffer* worldTrail = sys.TryGetRibbonTrail(h.Value(), 0u);
    VFX_CHECK(t, worldBuf != nullptr && worldBuf->aliveCount > 0u);
    VFX_CHECK(t, localBuf != nullptr && localBuf->aliveCount > 0u);
    VFX_CHECK(t, worldTrail != nullptr && worldTrail->points.Size() >= 2u);

    const float worldP0Before = worldBuf->positions.Data()[0].x;
    const float localP0Before = localBuf->positions.Data()[0].x;
    const float trail0Before = worldTrail->points.Data()[0].position.x;

    sys.ShiftOrigin(1u, Vec3(-50.0f, 25.0f, 0.0f));
    VFX_CHECK(t, fabsf((worldBuf->positions.Data()[0].x - worldP0Before) - (-50.0f)) < 1e-4f);
    VFX_CHECK(t, fabsf((worldTrail->points.Data()[0].position.x - trail0Before) - (-50.0f)) < 1e-4f);
    VFX_CHECK(t, fabsf(localBuf->positions.Data()[0].x - localP0Before) < 1e-6f);
}

// ============================================================================
// Group 4 (FX-04): Pluggable 2D Canvas Quad + Ribbon Trail outputs, transparent sort,
//                  parent PushClipRect, Batcher2D + NullDevice submission, world switch clear
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup_FX04_CanvasOutputsClipSortAndWorldSwitch(TestState& t, AllocatorContext alloc) noexcept {
    // 1. Set up real NullDevice + Graphics2D + CanvasComposer + Batcher2D.
    rhi::DeviceDesc devDesc;
    devDesc.backend = rhi::BackendType::Null;
    Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, devDesc);
    VFX_CHECK(t, devRes.IsOk());
    rhi::NullDevice& device = *devRes.Value();

    // Create minimal RHI resources for Graphics2D + Batcher2D submission.
    rhi::TextureDesc colorTexDesc;
    colorTexDesc.extent = rhi::Extent3D{640u, 360u, 1u};
    colorTexDesc.format = rhi::Format::RGBA8Unorm;
    colorTexDesc.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
    const Result<rhi::TextureHandle> colorTex = device.CreateTexture(colorTexDesc);
    VFX_CHECK(t, colorTex.IsOk());

    rhi::TextureViewDesc viewDesc;
    viewDesc.viewType = rhi::TextureViewType::D2;
    const Result<rhi::TextureViewHandle> colorView = device.CreateTextureView(colorTex.Value(), viewDesc);
    VFX_CHECK(t, colorView.IsOk());

    rhi::TextureDesc spriteTexDesc;
    spriteTexDesc.extent = rhi::Extent3D{64u, 64u, 1u};
    spriteTexDesc.format = rhi::Format::RGBA8Unorm;
    spriteTexDesc.usage = rhi::TextureUsage::Sampled;
    const Result<rhi::TextureHandle> particleTex = device.CreateTexture(spriteTexDesc);
    const Result<rhi::TextureHandle> trailTex = device.CreateTexture(spriteTexDesc);
    VFX_CHECK(t, particleTex.IsOk() && trailTex.IsOk());

    const Result<rhi::SamplerHandle> sampler = device.CreateSampler(rhi::SamplerDesc{});
    VFX_CHECK(t, sampler.IsOk());

    rhi::ShaderModuleDesc vsDesc;
    vsDesc.stage = rhi::ShaderStage::Vertex;
    vsDesc.entryPoint = StringView("vs_main");
    vsDesc.source = StringView("vs");
    rhi::ShaderModuleDesc fsDesc;
    fsDesc.stage = rhi::ShaderStage::Fragment;
    fsDesc.entryPoint = StringView("fs_main");
    fsDesc.source = StringView("fs");
    const Result<rhi::ShaderModuleHandle> vs = device.CreateShaderModule(vsDesc);
    const Result<rhi::ShaderModuleHandle> fs = device.CreateShaderModule(fsDesc);
    VFX_CHECK(t, vs.IsOk() && fs.IsOk());

    const Result<rhi::PipelineLayoutHandle> pipeLayout = device.CreatePipelineLayout(rhi::PipelineLayoutDesc{});
    VFX_CHECK(t, pipeLayout.IsOk());

    const render::Instance2DVertexLayoutSpec instLayout = render::MakeInstance2DVertexLayout(0u);
    const render::Vertex2DVertexLayoutSpec meshLayout = render::MakeVertex2DVertexLayout(0u);
    rhi::ColorTargetState colorTargets[1] = {rhi::ColorTargetState{rhi::Format::RGBA8Unorm, rhi::BlendState{}, 0x0Fu}};

    rhi::RenderPipelineDesc instPipeDesc;
    instPipeDesc.layout = pipeLayout.Value();
    instPipeDesc.vertexShader = vs.Value();
    instPipeDesc.fragmentShader = fs.Value();
    instPipeDesc.vertexLayout = instLayout.Desc();
    instPipeDesc.colorTargets = Span<const rhi::ColorTargetState>(colorTargets, 1u);
    const Result<rhi::RenderPipelineHandle> instPipe = device.CreateRenderPipeline(instPipeDesc);

    rhi::RenderPipelineDesc meshPipeDesc = instPipeDesc;
    meshPipeDesc.vertexLayout = meshLayout.Desc();
    const Result<rhi::RenderPipelineHandle> meshPipe = device.CreateRenderPipeline(meshPipeDesc);
    VFX_CHECK(t, instPipe.IsOk() && meshPipe.IsOk());

    rhi::BufferDesc gpuBufDesc;
    gpuBufDesc.size = 64u * 1024u;
    gpuBufDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    const Result<rhi::BufferHandle> instGpuBuf = device.CreateBuffer(gpuBufDesc);
    const Result<rhi::BufferHandle> meshVertGpuBuf = device.CreateBuffer(gpuBufDesc);
    gpuBufDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
    const Result<rhi::BufferHandle> meshIdx16GpuBuf = device.CreateBuffer(gpuBufDesc);
    const Result<rhi::BufferHandle> meshIdx32GpuBuf = device.CreateBuffer(gpuBufDesc);
    VFX_CHECK(t, instGpuBuf.IsOk() && meshVertGpuBuf.IsOk() && meshIdx16GpuBuf.IsOk() && meshIdx32GpuBuf.IsOk());

    render::CanvasComposer composer;
    VFX_CHECK(t, composer.RegisterWorldCanvas(1u, 1u, render::kWorldCanvasDefaultOrder).IsOk());
    VFX_CHECK(t, composer.RegisterScreenCanvas(2u, 1u, render::kScreenCanvasDefaultOrder).IsOk());

    render::Graphics2D graphics;
    VFX_CHECK(t, graphics.Initialize(alloc, 256u, 512u, 1024u).IsOk());
    graphics.SetDefaultPipelines(instPipe.Value(), meshPipe.Value());
    graphics.SetDefaultSampler(sampler.Value());
    graphics.SetWhiteTexture(particleTex.Value());

    render::Batcher2D batcher;
    VFX_CHECK(t, batcher.Initialize(alloc, 256u, 512u, 1024u).IsOk());

    // 2. Register pluggable 2D quad + trail outputs with VfxSystem.
    CanvasQuadOutput2D quadOutput;
    CanvasTrailOutput2D trailOutput;
    VFX_CHECK(t, quadOutput.Initialize(alloc, 64u).IsOk());
    VFX_CHECK(t, trailOutput.Initialize(alloc, 32u).IsOk());

    VfxSystem vfx;
    VFX_CHECK(t, vfx.Initialize(alloc, device.GetCaps(), 16u).IsOk());
    VFX_CHECK(t, vfx.RegisterOutput(&quadOutput).IsOk());
    VFX_CHECK(t, vfx.RegisterOutput(&trailOutput).IsOk());

    const uint64_t kWorld1 = 1001u;
    const uint64_t kWorld2 = 2002u;
    vfx.SetActiveWorld(kWorld1);

    // Three WorldCanvas transparent emitters at unsorted zDepths (0.2, 0.8, 0.5) to test back-to-front sorting!
    auto makeDepthEmitter = [&](float zDepth, bool withRibbon, CanvasTarget target, uint64_t seed) noexcept {
        EmitterDesc d = MakeBaseEmitter(seed);
        d.spawnRate = 0.0f;
        d.bursts[0] = BurstEntry{0.0f, 3u, 1u, 0.0f};
        d.burstCount = 1u;
        d.defaultZDepth = 0.0f;
        d.ribbon.enabled = withRibbon;
        d.ribbon.zDepth = zDepth;
        d.outputs[0].type = OutputType::CanvasQuad;
        d.outputs[0].canvasTarget = target;
        d.outputs[0].texture = particleTex.Value();
        d.outputs[0].sampler = sampler.Value();
        d.outputs[0].pipeline = instPipe.Value();
        d.outputs[0].zDepth = zDepth;
        d.outputs[0].sortBackToFront = true;
        d.outputs[0].isOpaque = false;
        d.outputCount = 1u;
        if (withRibbon) {
            d.outputs[1].type = OutputType::CanvasTrail;
            d.outputs[1].canvasTarget = target;
            d.outputs[1].texture = trailTex.Value();
            d.outputs[1].sampler = sampler.Value();
            d.outputs[1].pipeline = meshPipe.Value();
            d.outputs[1].zDepth = zDepth - 0.01f;
            d.outputs[1].sortBackToFront = true;
            d.outputs[1].isOpaque = false;
            d.outputCount = 2u;
        }
        return CompileEmitter(d);
    };

    const Result<CompiledEmitter> nearEm = makeDepthEmitter(0.20f, false, CanvasTarget::WorldCanvas, 11u);
    const Result<CompiledEmitter> farEm = makeDepthEmitter(0.80f, true, CanvasTarget::WorldCanvas, 22u);
    const Result<CompiledEmitter> midEm = makeDepthEmitter(0.50f, false, CanvasTarget::WorldCanvas, 33u);
    VFX_CHECK(t, nearEm.IsOk() && farEm.IsOk() && midEm.IsOk());

    const Result<EffectInstanceHandle> hNear = vfx.SpawnEmitter(nearEm.Value(), kWorld1, Vec3(20.0f, 20.0f, 0.0f));
    const Result<EffectInstanceHandle> hFar = vfx.SpawnEmitter(farEm.Value(), kWorld1, Vec3(40.0f, 20.0f, 0.0f));
    const Result<EffectInstanceHandle> hMid = vfx.SpawnEmitter(midEm.Value(), kWorld1, Vec3(60.0f, 20.0f, 0.0f));
    VFX_CHECK(t, hNear.IsOk() && hFar.IsOk() && hMid.IsOk());

    // Step 5 ticks while moving hFar so its ribbon accumulates 5 points (10 vertices, 24 indices).
    for (uint32_t s = 0u; s < 5u; ++s) {
        VFX_CHECK(t, vfx.SetEffectTransform(hFar.Value(), Vec3(40.0f + static_cast<float>(s) * 8.0f, 20.0f, 0.0f)).IsOk());
        VFX_CHECK(t, vfx.StepFixed(1u, 1.0f / 60.0f).IsOk());
    }

    // Extract WorldCanvas effects into Graphics2D.
    graphics.BeginFrame();
    Canvas2DExtractionContext domainCtx{};
    domainCtx.graphics = &graphics;
    domainCtx.composer = &composer;
    domainCtx.worldCanvasId = 1u;
    domainCtx.screenCanvasId = 2u;
    domainCtx.fallbackTexture = particleTex.Value();
    domainCtx.fallbackSampler = sampler.Value();
    domainCtx.fallbackInstancedPipeline = instPipe.Value();
    domainCtx.fallbackMeshPipeline = meshPipe.Value();

    RenderExtractionContext extCtx{};
    extCtx.viewportId = 1u;
    extCtx.worldKey = kWorld1;
    extCtx.renderFrameIndex = 1u;
    extCtx.userData = &domainCtx;

    VFX_CHECK(t, vfx.Extract(extCtx).IsOk());
    VFX_CHECK(t, domainCtx.quadBatchesSubmitted == 3u);
    VFX_CHECK(t, domainCtx.quadInstancesSubmitted == 9u);
    VFX_CHECK(t, domainCtx.trailMeshesSubmitted == 1u);
    VFX_CHECK(t, domainCtx.trailVerticesSubmitted == 10u);
    VFX_CHECK(t, domainCtx.trailIndicesSubmitted == 24u);

    // Now test ScreenCanvas UI reward particles + trail under nested parent PushClipRect!
    VfxSystem uiVfx;
    VFX_CHECK(t, uiVfx.Initialize(alloc, device.GetCaps(), 8u).IsOk());
    VFX_CHECK(t, uiVfx.RegisterOutput(&quadOutput).IsOk());
    VFX_CHECK(t, uiVfx.RegisterOutput(&trailOutput).IsOk());
    uiVfx.SetActiveWorld(kWorld1);

    const Result<CompiledEmitter> uiEm = makeDepthEmitter(0.10f, true, CanvasTarget::ScreenCanvas, 44u);
    VFX_CHECK(t, uiEm.IsOk());
    const Result<EffectInstanceHandle> hUi = uiVfx.SpawnEmitter(uiEm.Value(), kWorld1, Vec3(80.0f, 60.0f, 0.0f));
    VFX_CHECK(t, hUi.IsOk());
    for (uint32_t s = 0u; s < 3u; ++s) {
        VFX_CHECK(t, uiVfx.SetEffectTransform(hUi.Value(), Vec3(80.0f + static_cast<float>(s) * 5.0f, 60.0f, 0.0f)).IsOk());
        VFX_CHECK(t, uiVfx.StepFixed(1u, 1.0f / 60.0f).IsOk());
    }

    // Nested parent clip rects: (10,10,200,150) intersect (50,40,100,80) = (50,40,100,80).
    VFX_CHECK(t, graphics.PushClipRect(rhi::Rect2D{10, 10, 200u, 150u}).IsOk());
    VFX_CHECK(t, graphics.PushClipRect(rhi::Rect2D{50, 40, 100u, 80u}).IsOk());
    VFX_CHECK(t, uiVfx.Extract(extCtx).IsOk());

    // Push a disjoint child clip rect -> intersection is empty, so all UI items must be culled!
    const uint32_t itemCountBeforeEmptyClip = static_cast<uint32_t>(graphics.Items().Size());
    VFX_CHECK(t, graphics.PushClipRect(rhi::Rect2D{500, 500, 20u, 20u}).IsOk());
    VFX_CHECK(t, uiVfx.Extract(extCtx).IsOk());
    VFX_CHECK(t, static_cast<uint32_t>(graphics.Items().Size()) == itemCountBeforeEmptyClip);
    VFX_CHECK(t, graphics.CulledCount() == 4u); // 3 quads + 1 trail mesh culled
    VFX_CHECK(t, graphics.PopClipRect().IsOk());
    VFX_CHECK(t, graphics.PopClipRect().IsOk());
    VFX_CHECK(t, graphics.PopClipRect().IsOk());

    // Compile through Batcher2D and verify strict transparent back-to-front ordering & clip state!
    render::BatcherConfig batchCfg{};
    VFX_CHECK(t, batcher.Compile(graphics, batchCfg).IsOk());

    const Span<const render::DrawItem2D> items = graphics.Items();
    const Span<const uint32_t> sorted = batcher.SortedIndices();
    VFX_CHECK(t, sorted.Size() == 14u); // 9 world quads + 1 world trail + 3 ui quads + 1 ui trail

    // Verify WorldCanvas items (0..9) precede ScreenCanvas items (10..13), and WorldCanvas is strictly far->near!
    float prevWorldZ = 1000.0f;
    uint32_t worldCount = 0u;
    uint32_t screenCount = 0u;
    for (size_t i = 0u; i < sorted.Size(); ++i) {
        const render::DrawItem2D& item = items[sorted[i]];
        if (item.batchKey.canvasId == 1u) {
            VFX_CHECK(t, screenCount == 0u); // World must strictly precede Screen
            VFX_CHECK(t, item.zDepth <= prevWorldZ + 1e-6f); // Far-to-near (0.80 -> 0.79 -> 0.50 -> 0.20)
            prevWorldZ = item.zDepth;
            VFX_CHECK(t, item.batchKey.clipStateId == 0u);
            ++worldCount;
        } else {
            VFX_CHECK(t, item.batchKey.canvasId == 2u);
            const render::ClipState2D* clip = graphics.TryGetClipState(item.batchKey.clipStateId);
            VFX_CHECK(t, clip != nullptr && !clip->empty);
            VFX_CHECK(t, clip->rect.x == 50 && clip->rect.y == 40 && clip->rect.width == 100u &&
                             clip->rect.height == 80u);
            ++screenCount;
        }
    }
    VFX_CHECK(t, worldCount == 10u && screenCount == 4u);

    // Verify reference zDepth ordering at key positions: 0.80 (3 quads) -> 0.79 (trail) -> 0.50 (3 quads) -> 0.20 (3 quads).
    VFX_CHECK(t, fabsf(items[sorted[0]].zDepth - 0.80f) < 1e-5f);
    VFX_CHECK(t, fabsf(items[sorted[3]].zDepth - 0.79f) < 1e-5f);
    VFX_CHECK(t, items[sorted[3]].batchKey.vertexLayout == render::Draw2DKind::IndexedMesh20B);
    VFX_CHECK(t, fabsf(items[sorted[4]].zDepth - 0.50f) < 1e-5f);
    VFX_CHECK(t, fabsf(items[sorted[7]].zDepth - 0.20f) < 1e-5f);

    // Submit compiled batches all the way into NullDevice!
    render::BatchSubmitConfig submitCfg{};
    submitCfg.device = &device;
    submitCfg.colorTarget = colorView.Value();
    submitCfg.targetExtent = rhi::Extent2D{640u, 360u};
    submitCfg.instanceGpuBuffer = instGpuBuf.Value();
    submitCfg.meshVertexGpuBuffer = meshVertGpuBuf.Value();
    submitCfg.meshIndex16GpuBuffer = meshIdx16GpuBuf.Value();
    submitCfg.meshIndex32GpuBuffer = meshIdx32GpuBuf.Value();
    const Result<render::BatchSubmitResult> submitRes = batcher.SubmitToDevice(graphics, submitCfg);
    VFX_CHECK(t, submitRes.IsOk());
    VFX_CHECK(t, submitRes.Value().drawCallsEncoded >= 4u);
    VFX_CHECK(t, device.Stats().submissionsSucceeded > 0u);
    VFX_CHECK(t, device.FirstError() == ErrorCode::Ok);

    // 3. Stopping an effect clears trails immediately; switching WorldKey clears ALL trails with ZERO leakage!
    const RibbonTrailBuffer* uiTrailBeforeStop = uiVfx.TryGetRibbonTrail(hUi.Value(), 0u);
    VFX_CHECK(t, uiTrailBeforeStop != nullptr && uiTrailBeforeStop->points.Size() >= 2u);
    VFX_CHECK(t, uiVfx.StopEffect(hUi.Value(), true).IsOk());
    VFX_CHECK(t, uiTrailBeforeStop->points.IsEmpty());

    // World switch kWorld1 -> kWorld2 clears all trails and destroys old world effects.
    VFX_CHECK(t, vfx.ActiveInstanceCount() == 3u);
    vfx.SetActiveWorld(kWorld2, true);
    VFX_CHECK(t, vfx.ActiveWorldKey() == kWorld2);
    VFX_CHECK(t, vfx.ActiveInstanceCount() == 0u);
    VFX_CHECK(t, !vfx.IsAlive(hFar.Value()));

    // Extracting in kWorld2 MUST emit ZERO quads and ZERO trails!
    graphics.BeginFrame();
    domainCtx.ResetStats();
    extCtx.worldKey = kWorld2;
    VFX_CHECK(t, vfx.Extract(extCtx).IsOk());
    VFX_CHECK(t, domainCtx.quadBatchesSubmitted == 0u);
    VFX_CHECK(t, domainCtx.quadInstancesSubmitted == 0u);
    VFX_CHECK(t, domainCtx.trailMeshesSubmitted == 0u);
    VFX_CHECK(t, domainCtx.trailVerticesSubmitted == 0u);
    VFX_CHECK(t, domainCtx.trailIndicesSubmitted == 0u);
    VFX_CHECK(t, graphics.Items().IsEmpty());

    // Also verify keep-alive world switch (destroyPreviousWorldEffects=false) STILL clears all trails and leaks ZERO!
    const Result<EffectInstanceHandle> hW2 = vfx.SpawnEmitter(farEm.Value(), kWorld2, Vec3(10.0f, 10.0f, 0.0f));
    VFX_CHECK(t, hW2.IsOk());
    for (uint32_t s = 0u; s < 3u; ++s) {
        VFX_CHECK(t, vfx.SetEffectTransform(hW2.Value(), Vec3(10.0f + static_cast<float>(s) * 6.0f, 10.0f, 0.0f)).IsOk());
        VFX_CHECK(t, vfx.StepFixed(1u, 1.0f / 60.0f).IsOk());
    }
    const RibbonTrailBuffer* w2Trail = vfx.TryGetRibbonTrail(hW2.Value(), 0u);
    VFX_CHECK(t, w2Trail != nullptr && w2Trail->points.Size() >= 2u);
    const uint64_t kWorld3 = 3003u;
    vfx.SetActiveWorld(kWorld3, false);
    VFX_CHECK(t, w2Trail->points.IsEmpty());
    extCtx.worldKey = kWorld3;
    VFX_CHECK(t, vfx.Extract(extCtx).IsOk());
    VFX_CHECK(t, domainCtx.trailMeshesSubmitted == 0u && graphics.Items().IsEmpty());

    // Cleanly destroy RHI resources before device shutdown.
    VFX_CHECK(t, device.DestroyBuffer(meshIdx32GpuBuf.Value()).IsOk());
    VFX_CHECK(t, device.DestroyBuffer(meshIdx16GpuBuf.Value()).IsOk());
    VFX_CHECK(t, device.DestroyBuffer(meshVertGpuBuf.Value()).IsOk());
    VFX_CHECK(t, device.DestroyBuffer(instGpuBuf.Value()).IsOk());
    VFX_CHECK(t, device.DestroyRenderPipeline(meshPipe.Value()).IsOk());
    VFX_CHECK(t, device.DestroyRenderPipeline(instPipe.Value()).IsOk());
    VFX_CHECK(t, device.DestroyPipelineLayout(pipeLayout.Value()).IsOk());
    VFX_CHECK(t, device.DestroyShaderModule(fs.Value()).IsOk());
    VFX_CHECK(t, device.DestroyShaderModule(vs.Value()).IsOk());
    VFX_CHECK(t, device.DestroySampler(sampler.Value()).IsOk());
    VFX_CHECK(t, device.DestroyTexture(trailTex.Value()).IsOk());
    VFX_CHECK(t, device.DestroyTexture(particleTex.Value()).IsOk());
    VFX_CHECK(t, device.DestroyTextureView(colorView.Value()).IsOk());
    VFX_CHECK(t, device.DestroyTexture(colorTex.Value()).IsOk());
    device.CompleteAllSubmissions();
    device.CollectGarbage();
}

// ============================================================================
// Group 5 (FX-05): Capability check against rhi::DeviceCaps (Tier 0 CPU vs ForceGpu)
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup_FX05_CapabilityCheck(TestState& t, AllocatorContext alloc) noexcept {
    // 1. Real NullDevice (Compute=0, StorageBuffer=0) and synthetic WebGL2 Tier 0 caps.
    rhi::DeviceDesc devDesc;
    devDesc.backend = rhi::BackendType::Null;
    Result<Unique<rhi::NullDevice>> devRes = rhi::NullDevice::Create(alloc, devDesc);
    VFX_CHECK(t, devRes.IsOk());
    rhi::NullDevice& nullDev = *devRes.Value();
    const rhi::DeviceCaps nullCaps = nullDev.GetCaps();

    rhi::DeviceCaps webgl2Caps{};
    webgl2Caps.backend = rhi::BackendType::WebGL2;
    webgl2Caps.tier = rhi::DeviceTier::Tier0;
    webgl2Caps.features = rhi::Feature::None;

    // Direct EvaluateSimCapability checks.
    const SimCapabilityReport rCpu = EvaluateSimCapability(webgl2Caps, SimMode::CpuOnly);
    VFX_CHECK(t, rCpu.supported && rCpu.resolvedBackend == ResolvedSimBackend::Cpu &&
                     rCpu.diagnostic == CapabilityDiagnosticCode::Ok);

    const SimCapabilityReport rAuto = EvaluateSimCapability(webgl2Caps, SimMode::Auto);
    VFX_CHECK(t, rAuto.supported && rAuto.resolvedBackend == ResolvedSimBackend::Cpu &&
                     rAuto.diagnostic == CapabilityDiagnosticCode::FallbackToCpu &&
                     rhi::HasFeature(rAuto.missingFeatures, rhi::Feature::Compute) &&
                     rhi::HasFeature(rAuto.missingFeatures, rhi::Feature::StorageBuffer));

    const SimCapabilityReport rForce = EvaluateSimCapability(nullCaps, SimMode::ForceGpu);
    VFX_CHECK(t, !rForce.supported && rForce.resolvedBackend == ResolvedSimBackend::None &&
                     rForce.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability &&
                     rhi::HasFeature(rForce.missingFeatures, rhi::Feature::Compute) &&
                     rhi::HasFeature(rForce.missingFeatures, rhi::Feature::StorageBuffer));

    // Partial capabilities MUST also reject ForceGpu with exact missing feature bit.
    rhi::DeviceCaps computeOnlyCaps = webgl2Caps;
    computeOnlyCaps.features = rhi::Feature::Compute;
    const SimCapabilityReport rNoStorage = EvaluateSimCapability(computeOnlyCaps, SimMode::ForceGpu);
    VFX_CHECK(t, !rNoStorage.supported && rNoStorage.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability &&
                     !rhi::HasFeature(rNoStorage.missingFeatures, rhi::Feature::Compute) &&
                     rhi::HasFeature(rNoStorage.missingFeatures, rhi::Feature::StorageBuffer));

    rhi::DeviceCaps storageOnlyCaps = webgl2Caps;
    storageOnlyCaps.features = rhi::Feature::StorageBuffer;
    const SimCapabilityReport rNoCompute = EvaluateSimCapability(storageOnlyCaps, SimMode::ForceGpu);
    VFX_CHECK(t, !rNoCompute.supported && rNoCompute.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability &&
                     rhi::HasFeature(rNoCompute.missingFeatures, rhi::Feature::Compute) &&
                     !rhi::HasFeature(rNoCompute.missingFeatures, rhi::Feature::StorageBuffer));

    // 2. VfxSystem bound to Tier 0 WebGL2 / NullDevice caps:
    //    ForceGpu MUST fail with UnsupportedCapability without silent fallback or GPU commands!
    EmitterDesc gpuDesc = MakeBaseEmitter(77u);
    gpuDesc.simulation.simMode = SimMode::ForceGpu;
    const Result<CompiledEmitter> compiledGpu = CompileEmitter(gpuDesc);
    VFX_CHECK(t, compiledGpu.IsOk());

    VfxSystem tier0Sys;
    VFX_CHECK(t, tier0Sys.Initialize(alloc, nullCaps, 8u).IsOk());
    tier0Sys.SetActiveWorld(1u);

    const Result<EffectInstanceHandle> rejected = tier0Sys.SpawnEmitter(compiledGpu.Value(), 1u);
    VFX_CHECK(t, rejected.IsErr());
    VFX_CHECK(t, rejected.Code() == ErrorCode::UnsupportedPlatform);
    VFX_CHECK(t, tier0Sys.LastCapabilityReport().diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);
    VFX_CHECK(t, tier0Sys.LastCapabilityReport().resolvedBackend == ResolvedSimBackend::None);
    VFX_CHECK(t, tier0Sys.ActiveInstanceCount() == 0u);
    // Zero GPU commands were issued on NullDevice.
    VFX_CHECK(t, nullDev.Stats().commandsEncoded == 0u && nullDev.Stats().submissionsSucceeded == 0u);

    // CpuOnly & Auto run cleanly on Tier 0 WebGL2 caps.
    tier0Sys.SetDeviceCaps(webgl2Caps);
    EmitterDesc autoDesc = MakeBaseEmitter(88u);
    autoDesc.simulation.simMode = SimMode::Auto;
    const Result<CompiledEmitter> compiledAuto = CompileEmitter(autoDesc);
    VFX_CHECK(t, compiledAuto.IsOk());
    const Result<EffectInstanceHandle> hAuto = tier0Sys.SpawnEmitter(compiledAuto.Value(), 1u);
    VFX_CHECK(t, hAuto.IsOk());
    VFX_CHECK(t, tier0Sys.GetInstanceBackend(hAuto.Value(), 0u) == ResolvedSimBackend::Cpu);
    VFX_CHECK(t, tier0Sys.LastCapabilityReport().diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
    VFX_CHECK(t, tier0Sys.StepFixed(3u, 1.0f / 60.0f).IsOk());
    const ParticleBufferSoA* autoBuf = tier0Sys.TryGetParticleBuffer(hAuto.Value(), 0u);
    VFX_CHECK(t, autoBuf != nullptr && autoBuf->aliveCount > 0u);

    // RecordGpuOutputs on Tier 0 emits 0 GPU commands.
    RenderContext rctx{};
    rctx.viewportId = 1u;
    rctx.worldKey = 1u;
    const Result<uint32_t> gpuZero =
        tier0Sys.RecordGpuOutputs(rctx, rhi::BufferHandle{1u}, rhi::BufferHandle{2u});
    VFX_CHECK(t, gpuZero.IsOk() && gpuZero.Value() == 0u);

    // 3. Tier 2 advertises both features but this build cannot execute GPU simulation.
    rhi::DeviceCaps tier2Caps{};
    tier2Caps.backend = rhi::BackendType::Vulkan;
    tier2Caps.tier = rhi::DeviceTier::Tier2;
    tier2Caps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;

    CanvasQuadOutput2D quadOut;
    CanvasTrailOutput2D trailOut;
    VFX_CHECK(t, quadOut.Initialize(alloc, 16u).IsOk());
    VFX_CHECK(t, trailOut.Initialize(alloc, 16u).IsOk());

    VfxSystem tier2Sys;
    VFX_CHECK(t, tier2Sys.Initialize(alloc, tier2Caps, 8u).IsOk());
    VFX_CHECK(t, tier2Sys.RegisterOutput(&quadOut).IsOk());
    VFX_CHECK(t, tier2Sys.RegisterOutput(&trailOut).IsOk());
    tier2Sys.SetActiveWorld(1u);

    const Result<EffectInstanceHandle> hGpu = tier2Sys.SpawnEmitter(compiledGpu.Value(), 1u);
    VFX_CHECK(t, hGpu.IsErr() && hGpu.Code() == ErrorCode::UnsupportedPlatform);
    VFX_CHECK(t, tier2Sys.ActiveInstanceCount() == 0u);
    VFX_CHECK(t, tier2Sys.LastCapabilityReport().resolvedBackend == ResolvedSimBackend::None);
    VFX_CHECK(t, tier2Sys.LastCapabilityReport().diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);
    VFX_CHECK(t, tier2Sys.LastCapabilityReport().missingFeatures == rhi::Feature::None);
    VFX_CHECK(t, !tier2Sys.LastCapabilityReport().reason.IsEmpty());

    const Result<EffectInstanceHandle> fallback = tier2Sys.SpawnEmitter(compiledAuto.Value(), 1u);
    VFX_CHECK(t, fallback.IsOk());
    VFX_CHECK(t, tier2Sys.GetInstanceBackend(fallback.Value(), 0u) == ResolvedSimBackend::Cpu);
    VFX_CHECK(t, tier2Sys.LastCapabilityReport().diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
    VFX_CHECK(t, tier2Sys.LastCapabilityReport().missingFeatures == rhi::Feature::None);
    VFX_CHECK(t, tier2Sys.StepFixed(3u, 1.0f / 60.0f).IsOk());
    const ParticleBufferSoA* particles = tier2Sys.TryGetParticleBuffer(fallback.Value(), 0u);
    VFX_CHECK(t, particles != nullptr && particles->aliveCount > 0u);
    VFX_CHECK(t, particles && autoBuf && particles->ComputeFingerprint() == autoBuf->ComputeFingerprint());
    const uint64_t beforeReject = tier2Sys.ComputeStateFingerprint();
    VFX_CHECK(t, tier2Sys.SpawnEmitter(compiledGpu.Value(), 1u).Code() == ErrorCode::UnsupportedPlatform);
    VFX_CHECK(t, tier2Sys.ActiveInstanceCount() == 1u && tier2Sys.ComputeStateFingerprint() == beforeReject);

    Canvas2DExtractionContext domainCtx{};
    rctx.userData = &domainCtx;
    const Result<uint32_t> gpuRecorded =
        tier2Sys.RecordGpuOutputs(rctx, rhi::BufferHandle{11u}, rhi::BufferHandle{12u});
    VFX_CHECK(t, gpuRecorded.IsOk() && gpuRecorded.Value() == 0u);
    VFX_CHECK(t, quadOut.RecordGPU(rhi::BufferHandle{11u}, rhi::BufferHandle{12u}, rctx).Code() ==
                     ErrorCode::UnsupportedPlatform);
    VFX_CHECK(t, trailOut.RecordGPU(rhi::BufferHandle{11u}, rhi::BufferHandle{12u}, rctx).Code() ==
                     ErrorCode::UnsupportedPlatform);
    VFX_CHECK(t, domainCtx.gpuRecordCalls == 0u);
}

// ============================================================================
// C18-01 Hardening A (Step 1): Stepping pre-checks, wide zero-interval bursts,
//                              O(1) full-pool drop RNG parity, mute no-backlog, generation guard
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_StepCapacityAndGeneration(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. Pre-step time validation rejects NaN / Inf / <= 0 even on simSteps==0 without mutating state.
    {
        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
        sys.SetActiveWorld(1u);
        const Result<CompiledEmitter> em = CompileEmitter(MakeBaseEmitter(1001u));
        VFX_CHECK(t, em.IsOk());
        const Result<EffectInstanceHandle> h = sys.SpawnEmitter(em.Value(), 1u);
        VFX_CHECK(t, h.IsOk());
        const uint64_t fp0 = sys.ComputeStateFingerprint();

        VFX_CHECK(t, sys.StepFixed(0u, nanf("")).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, sys.StepFixed(0u, -kDt).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, sys.StepFixed(0u, 0.0f).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, sys.StepFixed(1u, INFINITY).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, sys.SimulationTickCount() == 0u && sys.ComputeStateFingerprint() == fp0);

        // Extreme spawnRate conversion overflow rejected BEFORE mutating any state.
        EmitterDesc ovDesc = MakeBaseEmitter(1002u);
        ovDesc.spawnRate = 1e38f;
        ovDesc.burstCount = 0u;
        const Result<CompiledEmitter> ovEm = CompileEmitter(ovDesc);
        VFX_CHECK(t, ovEm.IsOk());
        const Result<EffectInstanceHandle> hOv = sys.SpawnEmitter(ovEm.Value(), 1u);
        VFX_CHECK(t, hOv.IsOk());
        const uint64_t fpBeforeOv = sys.ComputeStateFingerprint();
        VFX_CHECK(t, sys.StepFixed(1u, 100.0f).Code() == ErrorCode::Overflow);
        VFX_CHECK(t, sys.SimulationTickCount() == 0u && sys.ComputeStateFingerprint() == fpBeforeOv);

        // Destroy overflowing emitter -> normal stepping recovers cleanly on first action.
        VFX_CHECK(t, sys.DestroyEffect(hOv.Value()).IsOk());
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk() && sys.SimulationTickCount() == 1u);
    }

    // 2. Wide burst merging (zero-interval 1e6 * 1e6 = 1e12 request) + O(1) full-pool drop preserves RNG sequence!
    {
        EmitterDesc hugeDesc = MakeBaseEmitter(UINT64_C(0x5EED1234));
        hugeDesc.simulation.maxParticles = 8u;
        hugeDesc.spawnRate = 0.0f;
        hugeDesc.burstCount = 1u;
        hugeDesc.bursts[0] = BurstEntry{0.0f, 1000000u, 1000000u, 0.0f};
        hugeDesc.ribbon.enabled = false;

        EmitterDesc exactDesc = hugeDesc;
        exactDesc.bursts[0] = BurstEntry{0.0f, 8u, 1u, 0.0f};

        const Result<CompiledEmitter> cHuge = CompileEmitter(hugeDesc);
        const Result<CompiledEmitter> cExact = CompileEmitter(exactDesc);
        VFX_CHECK(t, cHuge.IsOk() && cExact.IsOk());

        VfxSystem sysHuge;
        VfxSystem sysExact;
        VFX_CHECK(t, sysHuge.Initialize(alloc, caps, 4u).IsOk());
        VFX_CHECK(t, sysExact.Initialize(alloc, caps, 4u).IsOk());
        sysHuge.SetActiveWorld(1u);
        sysExact.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> hHuge = sysHuge.SpawnEmitter(cHuge.Value(), 1u);
        const Result<EffectInstanceHandle> hExact = sysExact.SpawnEmitter(cExact.Value(), 1u);
        VFX_CHECK(t, hHuge.IsOk() && hExact.IsOk());

        VFX_CHECK(t, sysHuge.StepFixed(1u, kDt).IsOk());
        VFX_CHECK(t, sysExact.StepFixed(1u, kDt).IsOk());

        const ParticleBufferSoA* bHuge = sysHuge.TryGetParticleBuffer(hHuge.Value(), 0u);
        const ParticleBufferSoA* bExact = sysExact.TryGetParticleBuffer(hExact.Value(), 0u);
        VFX_CHECK(t, bHuge != nullptr && bExact != nullptr);
        VFX_CHECK(t, bHuge->aliveCount == 8u && bExact->aliveCount == 8u);
        VFX_CHECK(t, bHuge->totalSpawned == 8u && bExact->totalSpawned == 8u);
        VFX_CHECK(t, bHuge->droppedSpawns == (UINT64_C(1000000000000) - 8u));
        VFX_CHECK(t, sysHuge.LastStepCost().burstCyclesMerged == 1000000u);
        VFX_CHECK(t, sysHuge.LastStepCost().spawnInitialized == 8u);
        VFX_CHECK(t, sysHuge.LastStepCost().spawnDropped == (UINT64_C(1000000000000) - 8u));

        // Particle attributes and subsequent RNG steps MUST match bit-for-bit!
        for (uint32_t i = 0u; i < 8u; ++i) {
            VFX_CHECK(t, CanonicalFloatBits(bHuge->positions.Data()[i].x) ==
                             CanonicalFloatBits(bExact->positions.Data()[i].x));
            VFX_CHECK(t, CanonicalFloatBits(bHuge->velocities.Data()[i].y) ==
                             CanonicalFloatBits(bExact->velocities.Data()[i].y));
            VFX_CHECK(t, CanonicalFloatBits(bHuge->lifetimes.Data()[i]) ==
                             CanonicalFloatBits(bExact->lifetimes.Data()[i]));
        }

        // Positive-interval multi-cycle merge (10,000 cycles in one dt=2.0s step).
        EmitterDesc posIntDesc = exactDesc;
        posIntDesc.bursts[0] = BurstEntry{0.0f, 50u, 10000u, 0.0001f};
        const Result<CompiledEmitter> cPosInt = CompileEmitter(posIntDesc);
        VFX_CHECK(t, cPosInt.IsOk());
        const Result<EffectInstanceHandle> hPosInt = sysExact.SpawnEmitter(cPosInt.Value(), 1u);
        VFX_CHECK(t, hPosInt.IsOk());
        VFX_CHECK(t, sysExact.StepFixed(1u, 2.0f).IsOk());
        const ParticleBufferSoA* bPosInt = sysExact.TryGetParticleBuffer(hPosInt.Value(), 0u);
        VFX_CHECK(t, bPosInt != nullptr && bPosInt->aliveCount == 8u &&
                         bPosInt->droppedSpawns == (UINT64_C(500000) - 8u));

        // Counter overflow guard on ParticleBufferSoA::TryAddDroppedSpawns.
        ParticleBufferSoA cntBuf;
        VFX_CHECK(t, cntBuf.Allocate(alloc, 2u, Attr_Position | Attr_Age | Attr_Lifetime).IsOk());
        VFX_CHECK(t, cntBuf.TryAddDroppedSpawns(UINT64_MAX - 5u));
        VFX_CHECK(t, !cntBuf.TryAddDroppedSpawns(6u));
        VFX_CHECK(t, cntBuf.droppedSpawns == UINT64_MAX - 5u);
    }

    // 3. Muted / suspended emitter MUST NOT accumulate missed bursts into a spike on resume.
    {
        EmitterDesc muteDesc = MakeBaseEmitter(UINT64_C(0xABCD0102));
        muteDesc.simulation.maxParticles = 32u;
        muteDesc.spawnRate = 60.0f; // 1 particle per 1/60s tick
        muteDesc.burstCount = 1u;
        muteDesc.bursts[0] = BurstEntry{0.05f, 10u, 1u, 0.0f};
        muteDesc.ribbon.enabled = false;
        const Result<CompiledEmitter> cMute = CompileEmitter(muteDesc);
        VFX_CHECK(t, cMute.IsOk());

        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
        sys.SetActiveWorld(1u);
        const Result<EffectInstanceHandle> h = sys.SpawnEmitter(cMute.Value(), 1u);
        VFX_CHECK(t, h.IsOk());
        VFX_CHECK(t, sys.SetEffectEmitting(h.Value(), false).IsOk());
        VFX_CHECK(t, sys.StepFixed(6u, kDt).IsOk()); // Advances past 0.05s burst trigger while muted
        const ParticleBufferSoA* b = sys.TryGetParticleBuffer(h.Value(), 0u);
        VFX_CHECK(t, b != nullptr && b->totalSpawned == 0u && b->aliveCount == 0u);

        VFX_CHECK(t, sys.SetEffectEmitting(h.Value(), true).IsOk());
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
        VFX_CHECK(t, b->totalSpawned == 1u); // Only 1 rate particle, ZERO 10-particle burst backlog!
    }

    // 4. Generation exhaustion protection prevents 32-bit wrap-around handle collision.
    {
        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 1u).IsOk());
        sys.SetActiveWorld(1u);
        const Result<CompiledEmitter> em = CompileEmitter(MakeBaseEmitter(2024u));
        VFX_CHECK(t, em.IsOk());

        const Result<EffectInstanceHandle> hFirst = sys.SpawnEmitter(em.Value(), 1u);
        VFX_CHECK(t, hFirst.IsOk() && hFirst.Value().generation == 1u);
        VFX_CHECK(t, sys.DestroyEffect(hFirst.Value()).IsOk());

        // Cannot move generation floor backward or to 0.
        VFX_CHECK(t, sys.AdvanceGenerationFloor(0u).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, sys.AdvanceGenerationFloor(1u).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, sys.AdvanceGenerationFloor(UINT32_MAX).IsOk());

        const Result<EffectInstanceHandle> hMax = sys.SpawnEmitter(em.Value(), 1u);
        VFX_CHECK(t, hMax.IsOk() && hMax.Value().generation == UINT32_MAX);
        VFX_CHECK(t, sys.IsGenerationExhausted());
        // Stale gen-1 handle cannot destroy gen-UINT32_MAX instance.
        VFX_CHECK(t, sys.DestroyEffect(hFirst.Value()).Code() == ErrorCode::InvalidHandle);
        VFX_CHECK(t, sys.IsAlive(hMax.Value()));

        VFX_CHECK(t, sys.DestroyEffect(hMax.Value()).IsOk());
        // Must refuse to wrap generation back to 1!
        VFX_CHECK(t, sys.SpawnEmitter(em.Value(), 1u).Code() == ErrorCode::Overflow);
        VFX_CHECK(t, sys.ActiveInstanceCount() == 0u);
        // Generation exhaustion survives Shutdown + Initialize.
        sys.Shutdown();
        VFX_CHECK(t, sys.Initialize(alloc, caps, 1u).IsOk());
        VFX_CHECK(t, sys.IsGenerationExhausted());
        VFX_CHECK(t, sys.SpawnEmitter(em.Value(), 1u).Code() == ErrorCode::Overflow);
    }
}

// ============================================================================
// C18-01 Hardening B (Step 2): Multi-emitter independent resource resolution,
//                              formal death-event cascade (64 queue / depth 2 / step quota / pool / stale),
//                              and fixed-step event deduplication + replay reconciliation
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_MultiEmitterCascadeAndDedup(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. LoadEffectFromJson preserves per-emitter output keys; extraction resolves by (generation, emitter, output).
    static const char* kDualEmitterJson = R"JSON({
      "schema": 1,
      "name": "dual_fx",
      "assetGuid": 7777,
      "emitters": [
        {
          "name": "em_a",
          "emitterId": 501,
          "maxParticles": 8,
          "spawnRate": 0.0,
          "bursts": [{ "time": 0.0, "count": 2, "cycles": 1, "interval": 0.0 }],
          "lifetimeMin": 0.5,
          "lifetimeMax": 0.5,
          "outputs": [
            { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "tex/a_quad", "pipelineKey": "pipe/a_q" }
          ]
        },
        {
          "name": "em_b",
          "emitterId": 502,
          "maxParticles": 8,
          "spawnRate": 0.0,
          "bursts": [{ "time": 0.0, "count": 2, "cycles": 1, "interval": 0.0 }],
          "lifetimeMin": 0.5,
          "lifetimeMax": 0.5,
          "outputs": [
            { "type": "canvas_quad", "canvasTarget": "world", "textureKey": "tex/b_quad", "pipelineKey": "pipe/b_q" }
          ]
        }
      ]
    })JSON";

    Result<LoadedEffectAsset> loadedFx = LoadEffectFromJson(StringView(kDualEmitterJson), alloc);
    VFX_CHECK(t, loadedFx.IsOk());
    if (loadedFx.IsOk()) {
        VFX_CHECK(t, loadedFx.Value().EmitterOutputKeys().Size() == 2u);
        VFX_CHECK(t, loadedFx.Value().EmitterOutputKeys()[0].outputCount == 1u);
        VFX_CHECK(t, loadedFx.Value().EmitterOutputKeys()[0].outputs[0].textureKey.Equals(StringView("tex/a_quad")));
        VFX_CHECK(t, loadedFx.Value().EmitterOutputKeys()[1].outputs[0].textureKey.Equals(StringView("tex/b_quad")));

        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
        sys.SetActiveWorld(1u);

        runtime2d::CanvasQuadOutput2D rtQuad;
        VFX_CHECK(t, rtQuad.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, sys.RegisterOutput(&rtQuad).IsOk());

        const Result<EffectInstanceHandle> hA = sys.SpawnEffect(loadedFx.Value().Compiled(), 1u, Vec3(10.0f, 10.0f, 0.0f));
        const Result<EffectInstanceHandle> hB = sys.SpawnEffect(loadedFx.Value().Compiled(), 1u, Vec3(50.0f, 10.0f, 0.0f));
        VFX_CHECK(t, hA.IsOk() && hB.IsOk() && hA.Value().generation != hB.Value().generation);
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());

        render::Graphics2D gfx;
        VFX_CHECK(t, gfx.Initialize(alloc, 64u, 64u, 64u).IsOk());
        gfx.BeginFrame();

        // Provide 4 distinct textures keyed by (instanceGeneration, emitterIndex, outputIndex).
        runtime2d::VfxOutputBindingOverride overrides[4]{};
        overrides[0] = {hA.Value().generation, 0u, 0u, OutputConfig{}};
        overrides[0].config.type = OutputType::CanvasQuad;
        overrides[0].config.texture = rhi::TextureHandle{UINT64_C(0xA001)};
        overrides[0].config.pipeline = rhi::RenderPipelineHandle{UINT64_C(0xB001)};
        overrides[0].config.sampler = rhi::SamplerHandle{UINT64_C(0xC001)};

        overrides[1] = {hA.Value().generation, 1u, 0u, OutputConfig{}};
        overrides[1].config.type = OutputType::CanvasQuad;
        overrides[1].config.texture = rhi::TextureHandle{UINT64_C(0xA002)};
        overrides[1].config.pipeline = rhi::RenderPipelineHandle{UINT64_C(0xB002)};
        overrides[1].config.sampler = rhi::SamplerHandle{UINT64_C(0xC001)};

        overrides[2] = {hB.Value().generation, 0u, 0u, OutputConfig{}};
        overrides[2].config.type = OutputType::CanvasQuad;
        overrides[2].config.texture = rhi::TextureHandle{UINT64_C(0xA003)};
        overrides[2].config.pipeline = rhi::RenderPipelineHandle{UINT64_C(0xB003)};
        overrides[2].config.sampler = rhi::SamplerHandle{UINT64_C(0xC001)};

        overrides[3] = {hB.Value().generation, 1u, 0u, OutputConfig{}};
        overrides[3].config.type = OutputType::CanvasQuad;
        overrides[3].config.texture = rhi::TextureHandle{UINT64_C(0xA004)};
        overrides[3].config.pipeline = rhi::RenderPipelineHandle{UINT64_C(0xB004)};
        overrides[3].config.sampler = rhi::SamplerHandle{UINT64_C(0xC001)};

        runtime2d::VfxCanvasExtractionContext dctx{};
        dctx.graphics = &gfx;
        dctx.enableViewportCulling = false;
        dctx.outputOverrides = overrides;
        dctx.outputOverrideCount = 4u;

        RenderExtractionContext rex{1u, 1u, 1u, &dctx};
        VFX_CHECK(t, sys.Extract(rex).IsOk());
        VFX_CHECK(t, dctx.quadBatchesSubmitted == 4u && dctx.quadInstancesSubmitted == 8u);
        VFX_CHECK(t, gfx.Items().Size() == 8u);
        // Each pair of particles must carry its own distinct (generation, emitterIndex, outputIndex) texture!
        VFX_CHECK(t, gfx.Items()[0].sourceTexture.value == UINT64_C(0xA001));
        VFX_CHECK(t, gfx.Items()[2].sourceTexture.value == UINT64_C(0xA002));
        VFX_CHECK(t, gfx.Items()[4].sourceTexture.value == UINT64_C(0xA003));
        VFX_CHECK(t, gfx.Items()[6].sourceTexture.value == UINT64_C(0xA004));
        VFX_CHECK(t, gfx.Items()[0].batchKey.pipeline.value == UINT64_C(0xB001));
        VFX_CHECK(t, gfx.Items()[2].batchKey.pipeline.value == UINT64_C(0xB002));
        VFX_CHECK(t, gfx.Items()[4].batchKey.pipeline.value == UINT64_C(0xB003));
        VFX_CHECK(t, gfx.Items()[6].batchKey.pipeline.value == UINT64_C(0xB004));
    }

    // 2. Formal death-event cascade: canonical order, queue cap 64, step quota, depth cap 2,
    //    child runs next step, pool cap, and world-switch/stale discard.
    {
        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 16u).IsOk());
        sys.SetActiveWorld(1u);
        VFX_CHECK(t, sys.SetCascadeConfig(CascadeConfig{64u, 3u}).Code() == ErrorCode::InvalidArgument);

        EmitterDesc rootDesc = MakeBaseEmitter(3001u);
        rootDesc.simulation.maxParticles = 80u;
        rootDesc.spawnRate = 0.0f;
        rootDesc.burstCount = 1u;
        rootDesc.bursts[0] = BurstEntry{0.0f, 80u, 1u, 0.0f};
        rootDesc.lifetimeMin = 0.01f;
        rootDesc.lifetimeMax = 0.01f;
        rootDesc.ribbon.enabled = false;
        rootDesc.deathSubEmitterKey = 101u;

        EmitterDesc childDesc = rootDesc;
        childDesc.emitterId = 3002u;
        childDesc.simulation.maxParticles = 4u;
        childDesc.bursts[0] = BurstEntry{0.0f, 1u, 1u, 0.0f};
        childDesc.deathSubEmitterKey = 102u;

        EmitterDesc grandDesc = childDesc;
        grandDesc.emitterId = 3003u;
        grandDesc.deathSubEmitterKey = 102u; // Depth-2 deaths must be dropped by depth cap!

        const Result<CompiledEmitter> cRoot = CompileEmitter(rootDesc);
        const Result<CompiledEmitter> cChild = CompileEmitter(childDesc);
        const Result<CompiledEmitter> cGrand = CompileEmitter(grandDesc);
        VFX_CHECK(t, cRoot.IsOk() && cChild.IsOk() && cGrand.IsOk());
        VFX_CHECK(t, sys.RegisterDeathSubEmitter(101u, cChild.Value()).IsOk());
        VFX_CHECK(t, sys.RegisterDeathSubEmitter(102u, cGrand.Value()).IsOk());

        // 2a. Queue cap (64) with step quota > 64 + canonical particle index ordering + world-switch discard.
        VFX_CHECK(t, sys.SetCascadeConfig(CascadeConfig{100u, 2u}).IsOk());
        sys.SetDeferCascadeConsumption(true);
        const Result<EffectInstanceHandle> hRoot80 = sys.SpawnEmitter(cRoot.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
        VFX_CHECK(t, hRoot80.IsOk());
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Spawns 80 particles (age 0)
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // All 80 expire -> stages 64, drops 16 by queue cap!
        VFX_CHECK(t, sys.PendingDeathEvents().Size() == kMaxPendingDeathEvents);
        VFX_CHECK(t, sys.GetCascadeCounters().droppedQueueCap == 16u);
        VFX_CHECK(t, sys.GetCascadeCounters().droppedStepQuota == 0u);
        for (uint32_t idx = 0u; idx < kMaxPendingDeathEvents; ++idx) {
            VFX_CHECK(t, sys.PendingDeathEvents()[idx].initialParticleIndex == idx);
            VFX_CHECK(t, sys.PendingDeathEvents()[idx].slotIndex == hRoot80.Value().index);
            VFX_CHECK(t, sys.PendingDeathEvents()[idx].emitterIndex == 0u);
        }
        // Switching world before consumption discards all 64 pending events with zero child spawns!
        sys.SetActiveWorld(2u, true);
        VFX_CHECK(t, sys.PendingDeathEvents().IsEmpty());
        VFX_CHECK(t, sys.GetCascadeCounters().droppedStaleOrWorldSwitch == 64u);
        VFX_CHECK(t, sys.FlushPendingDeathEvents().IsOk());
        VFX_CHECK(t, sys.ActiveInstanceCount() == 0u);

        // Destroying parent before consumption also discards its staged death events!
        sys.ResetCascadeCounters();
        const Result<EffectInstanceHandle> hKillMe = sys.SpawnEmitter(cRoot.Value(), 2u);
        VFX_CHECK(t, hKillMe.IsOk());
        VFX_CHECK(t, sys.StepFixed(2u, kDt).IsOk());
        VFX_CHECK(t, sys.PendingDeathEvents().Size() == kMaxPendingDeathEvents);
        VFX_CHECK(t, sys.DestroyEffect(hKillMe.Value()).IsOk());
        VFX_CHECK(t, sys.PendingDeathEvents().IsEmpty());
        VFX_CHECK(t, sys.GetCascadeCounters().droppedStaleOrWorldSwitch == kMaxPendingDeathEvents);
        VFX_CHECK(t, sys.FlushPendingDeathEvents().IsOk());
        VFX_CHECK(t, sys.ActiveInstanceCount() == 0u);

        // 2b. Step quota cap, next-step child participation, depth-2 cap, and instance pool cap.
        sys.SetDeferCascadeConsumption(false);
        sys.ResetCascadeCounters();
        VFX_CHECK(t, sys.SetCascadeConfig(CascadeConfig{3u, 2u}).IsOk());

        EmitterDesc smallRoot = rootDesc;
        smallRoot.simulation.maxParticles = 6u;
        smallRoot.bursts[0] = BurstEntry{0.0f, 6u, 1u, 0.0f};
        const Result<CompiledEmitter> cSmallRoot = CompileEmitter(smallRoot);
        VFX_CHECK(t, cSmallRoot.IsOk());

        const Result<EffectInstanceHandle> hRoot = sys.SpawnEmitter(cSmallRoot.Value(), 2u);
        VFX_CHECK(t, hRoot.IsOk());
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Tick A: root spawns 6 particles
        VFX_CHECK(t, sys.ActiveInstanceCount() == 1u);

        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Tick B: 6 die -> 3 staged, 3 droppedStepQuota -> 3 depth-1 spawned!
        VFX_CHECK(t, sys.GetCascadeCounters().droppedStepQuota == 3u);
        VFX_CHECK(t, sys.GetCascadeCounters().childrenSpawned == 3u);
        VFX_CHECK(t, sys.ActiveInstanceCount() == 4u); // root + 3 depth-1 children
        // Verify depth-1 children did NOT simulate on Tick B (they wait for Tick C)!
        VFX_CHECK(t, sys.LastStepCost().emittersStepped == 1u);

        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Tick C: depth-1 children spawn their burst particle (1 each)
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Tick D: depth-1 particles die -> 3 depth-2 grandchildren spawned!
        VFX_CHECK(t, sys.GetCascadeCounters().childrenSpawned == 6u);
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Tick E: depth-2 grandchildren spawn their burst particle
        VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk()); // Tick F: depth-2 particles die -> dropped by depth cap (0 depth-3)!
        VFX_CHECK(t, sys.GetCascadeCounters().droppedDepthCap == 3u);
        VFX_CHECK(t, sys.GetCascadeCounters().childrenSpawned == 6u);
        VFX_CHECK(t, sys.GetCascadeCounters().childrenRetired >= 3u);

        // 2c. Instance pool cap during cascade records droppedInstancePoolCap cleanly.
        VfxSystem tightSys;
        VFX_CHECK(t, tightSys.Initialize(alloc, caps, 2u).IsOk());
        tightSys.SetActiveWorld(1u);
        VFX_CHECK(t, tightSys.RegisterDeathSubEmitter(101u, cChild.Value()).IsOk());
        VFX_CHECK(t, tightSys.SetCascadeConfig(CascadeConfig{6u, 2u}).IsOk());
        VFX_CHECK(t, tightSys.SpawnEmitter(cSmallRoot.Value(), 1u).IsOk());
        VFX_CHECK(t, tightSys.StepFixed(2u, kDt).IsOk()); // 6 deaths -> 1 slot free, 5 droppedInstancePoolCap!
        VFX_CHECK(t, tightSys.GetCascadeCounters().childrenSpawned == 1u);
        VFX_CHECK(t, tightSys.GetCascadeCounters().droppedInstancePoolCap == 5u);
    }

    // 3. Fixed-step event deduplication (replay never duplicates emission) & logical-key reconciliation.
    {
        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
        sys.SetActiveWorld(1u);
        const Result<CompiledEmitter> em = CompileEmitter(MakeBaseEmitter(4001u));
        VFX_CHECK(t, em.IsOk());

        bool wasDup = true;
        const Result<EffectInstanceHandle> h1 =
            sys.SpawnEmitterOnceForStep(em.Value(), 1u, /*simTick=*/5u, /*eventKey=*/999u, wasDup, Vec3(1.0f, 2.0f, 0.0f),
                                        0.0f, Vec2(1.0f, 1.0f), /*logicalKey=*/42u);
        VFX_CHECK(t, h1.IsOk() && !wasDup && sys.ActiveInstanceCount() == 1u);
        VFX_CHECK(t, sys.HasStepEventFired(1u, 5u, 999u));

        // Replaying same (world, tick, eventKey) MUST deduplicate without spawning a second instance!
        const Result<EffectInstanceHandle> hDup =
            sys.SpawnEmitterOnceForStep(em.Value(), 1u, 5u, 999u, wasDup, Vec3(1.0f, 2.0f, 0.0f), 0.0f,
                                        Vec2(1.0f, 1.0f), 42u);
        VFX_CHECK(t, hDup.IsOk() && wasDup && hDup.Value() == h1.Value());
        VFX_CHECK(t, sys.ActiveInstanceCount() == 1u && sys.GetCascadeCounters().deduplicatedStepEvents == 1u);

        VFX_CHECK(t, sys.StepFixed(3u, kDt).IsOk());
        const uint64_t keepKeys[1] = {42u};
        VFX_CHECK(t, sys.ReconcileReplayInstances(1u, Span<const uint64_t>(keepKeys, 1u), true) == 0u);
        const ParticleBufferSoA* buf42 = sys.TryGetParticleBuffer(h1.Value(), 0u);
        VFX_CHECK(t, buf42 != nullptr && buf42->aliveCount > 0u);

        // Removing key 42 from reconciled set stops and clears it cleanly.
        VFX_CHECK(t, sys.ReconcileReplayInstances(1u, Span<const uint64_t>{}, true) == 1u);
        VFX_CHECK(t, buf42->aliveCount == 0u);
    }
}

// ============================================================================
// C18-01 Hardening C (Step 3): Viewport coarse culling with CameraViewCache2D,
//                              quality tier ratios & rebuild failure preservation,
//                              and traversal/upload/coverage cost accounting
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_ViewportCullingTiersAndCost(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. Dual-viewport culling via C11-01 CameraViewCache2D + partial trail retention + conservative fallback.
    {
        camera::Camera2DSystem camSys;
        camera::ScreenAdapterConfig screenCfg{};
        screenCfg.designWidth = 640.0f;
        screenCfg.designHeight = 360.0f;
        camera::SurfaceMetrics metrics{};
        metrics.logicalWidth = 640u;
        metrics.logicalHeight = 360u;
        metrics.rawDpr = 1.0f;

        VFX_CHECK(t, camSys.RegisterViewport(1u, screenCfg).IsOk());
        VFX_CHECK(t, camSys.RegisterViewport(2u, screenCfg).IsOk());
        VFX_CHECK(t, camSys.CommitSurfaceMetrics(1u, metrics).IsOk());
        VFX_CHECK(t, camSys.CommitSurfaceMetrics(2u, metrics).IsOk());

        camera::Camera2DState cam1{};
        cam1.position = Vec2(320.0f, 180.0f);
        camera::Camera2DState cam2{};
        cam2.position = Vec2(3000.0f, 180.0f);
        VFX_CHECK(t, camSys.SetCameraState(1u, cam1).IsOk());
        VFX_CHECK(t, camSys.SetCameraState(2u, cam2).IsOk());

        const Result<camera::Camera2DSnapshot> snap1 = camSys.GetSnapshot(1u);
        const Result<camera::Camera2DSnapshot> snap2 = camSys.GetSnapshot(2u);
        VFX_CHECK(t, snap1.IsOk() && snap2.IsOk());

        camera::CameraViewCache2D viewCache(camSys);
        const Result<camera::CameraView2D> view1 =
            viewCache.Resolve(snap1.Value().Token(), camera::CameraSample::InterpolatedVisual);
        const Result<camera::CameraView2D> view2 =
            viewCache.Resolve(snap2.Value().Token(), camera::CameraSample::InterpolatedVisual);
        VFX_CHECK(t, view1.IsOk() && view2.IsOk());

        render::CanvasComposer composer;
        VFX_CHECK(t, composer.RegisterWorldCanvas(1u, 1u).IsOk());
        VFX_CHECK(t, composer.RegisterWorldCanvas(3u, 2u).IsOk());
        VFX_CHECK(t, composer.RegisterScreenCanvas(2u, 1u).IsOk());
        VFX_CHECK(t, composer.BindCameraSnapshot(1u, snap1.Value()).IsOk());
        VFX_CHECK(t, composer.BindCameraSnapshot(3u, snap2.Value()).IsOk());
        VFX_CHECK(t, composer.BindCameraSnapshot(2u, snap1.Value()).IsOk());

        VfxSystem vfx;
        VFX_CHECK(t, vfx.Initialize(alloc, caps, 8u).IsOk());
        vfx.SetActiveWorld(1u);

        runtime2d::CanvasQuadOutput2D quadOut;
        runtime2d::CanvasTrailOutput2D trailOut;
        VFX_CHECK(t, quadOut.Initialize(alloc, 64u).IsOk());
        VFX_CHECK(t, trailOut.Initialize(alloc, 64u).IsOk());
        VFX_CHECK(t, vfx.RegisterOutput(&quadOut).IsOk());
        VFX_CHECK(t, vfx.RegisterOutput(&trailOut).IsOk());

        EmitterDesc baseEm = MakeBaseEmitter(5001u);
        baseEm.spawnRate = 0.0f;
        baseEm.burstCount = 1u;
        baseEm.bursts[0] = BurstEntry{0.0f, 4u, 1u, 0.0f};
        baseEm.initShape.kind = InitShapeKind::Point;
        baseEm.velocityMin = Vec3(0.0f, 0.0f, 0.0f);
        baseEm.velocityMax = Vec3(0.0f, 0.0f, 0.0f);
        baseEm.radialSpeedMin = 0.0f;
        baseEm.radialSpeedMax = 0.0f;
        baseEm.gravity = Vec3(0.0f, 0.0f, 0.0f);
        baseEm.lifetimeMin = 1.0f;
        baseEm.lifetimeMax = 1.0f;
        baseEm.ribbon.enabled = true;
        baseEm.ribbon.pointLifetime = 1.0f;
        baseEm.outputs[0].texture = rhi::TextureHandle{UINT64_C(0x11)};
        baseEm.outputs[0].sampler = rhi::SamplerHandle{UINT64_C(0x22)};
        baseEm.outputs[0].pipeline = rhi::RenderPipelineHandle{UINT64_C(0x33)};
        baseEm.outputs[1].texture = rhi::TextureHandle{UINT64_C(0x12)};
        baseEm.outputs[1].sampler = rhi::SamplerHandle{UINT64_C(0x22)};
        baseEm.outputs[1].pipeline = rhi::RenderPipelineHandle{UINT64_C(0x34)};

        EmitterDesc localEm = baseEm;
        localEm.simulation.localSpace = true;
        localEm.ribbon.enabled = false;
        localEm.outputCount = 1u;

        const Result<CompiledEmitter> cWorld = CompileEmitter(baseEm);
        const Result<CompiledEmitter> cLocal = CompileEmitter(localEm);
        VFX_CHECK(t, cWorld.IsOk() && cLocal.IsOk());

        // hOn: inside VP1; hOff: inside VP2 (outside VP1); hCross: ribbon crossing left border of VP1; hLocal: local space inside VP1.
        const Result<EffectInstanceHandle> hOn = vfx.SpawnEmitter(cWorld.Value(), 1u, Vec3(300.0f, 180.0f, 0.0f));
        const Result<EffectInstanceHandle> hOff = vfx.SpawnEmitter(cWorld.Value(), 1u, Vec3(3000.0f, 180.0f, 0.0f));
        const Result<EffectInstanceHandle> hCross = vfx.SpawnEmitter(cWorld.Value(), 1u, Vec3(-30.0f, 180.0f, 0.0f));
        const Result<EffectInstanceHandle> hLocal =
            vfx.SpawnEmitter(cLocal.Value(), 1u, Vec3(200.0f, 150.0f, 0.0f), 0.785398f, Vec2(2.0f, 2.0f));
        VFX_CHECK(t, hOn.IsOk() && hOff.IsOk() && hCross.IsOk() && hLocal.IsOk());

        for (uint32_t s = 0u; s < 4u; ++s) {
            VFX_CHECK(t, vfx.SetEffectTransform(hOn.Value(), Vec3(300.0f + static_cast<float>(s) * 8.0f, 180.0f, 0.0f)).IsOk());
            VFX_CHECK(t, vfx.SetEffectTransform(hOff.Value(), Vec3(3000.0f + static_cast<float>(s) * 8.0f, 180.0f, 0.0f)).IsOk());
            VFX_CHECK(t, vfx.SetEffectTransform(hCross.Value(), Vec3(-30.0f + static_cast<float>(s) * 20.0f, 180.0f, 0.0f)).IsOk());
            VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());
        }

        const uint64_t fpBeforeCull = vfx.ComputeStateFingerprint();
        render::Graphics2D gfx;
        VFX_CHECK(t, gfx.Initialize(alloc, 128u, 256u, 512u).IsOk());

        // Extract VP1 with culling ON: hOff (2 outputs) is culled; hOn + hCross + hLocal are drawn!
        gfx.BeginFrame();
        runtime2d::VfxCanvasExtractionContext ctx1{};
        ctx1.graphics = &gfx;
        ctx1.composer = &composer;
        ctx1.worldCanvasId = 1u;
        ctx1.screenCanvasId = 2u;
        ctx1.enableViewportCulling = true;
        ctx1.worldCameraView = &view1.Value();
        RenderExtractionContext rex1{1u, 1u, 1u, &ctx1};
        VFX_CHECK(t, vfx.Extract(rex1).IsOk());

        VFX_CHECK(t, ctx1.outputsCulled == 2u); // hOff quad + hOff trail skipped completely
        VFX_CHECK(t, ctx1.quadBatchesSubmitted == 3u && ctx1.quadInstancesSubmitted == 12u);
        VFX_CHECK(t, ctx1.particlesTraversed == 12u); // hOff's 4 particles were NEVER traversed!
        VFX_CHECK(t, ctx1.trailMeshesSubmitted == 2u && ctx1.trailPointsTraversed == 8u);
        VFX_CHECK(t, ctx1.trailVerticesSubmitted == 16u && ctx1.trailIndicesSubmitted == 36u); // Cross-boundary trail intact!
        VFX_CHECK(t, ctx1.quadUploadBytes == 12u * sizeof(render::Instance2D));
        VFX_CHECK(t, ctx1.trailVertexUploadBytes == 16u * sizeof(render::Vertex2D));
        VFX_CHECK(t, ctx1.trailIndexUploadBytes == 36u * sizeof(uint16_t));
        VFX_CHECK(t, ctx1.TotalUploadBytes() ==
                         ctx1.quadUploadBytes + ctx1.trailVertexUploadBytes + ctx1.trailIndexUploadBytes);
        VFX_CHECK(t, ctx1.TotalEstimatedCoveragePx2() > 0.0);
        // Culling MUST NOT alter simulation state, alive counts, or RNG!
        VFX_CHECK(t, vfx.ComputeStateFingerprint() == fpBeforeCull);

        // Extract VP2 (centered at x=3000): hOff IS visible, while hOn/hCross/hLocal are culled!
        gfx.BeginFrame();
        runtime2d::VfxCanvasExtractionContext ctx2{};
        ctx2.graphics = &gfx;
        ctx2.composer = &composer;
        ctx2.worldCanvasId = 3u;
        ctx2.screenCanvasId = 2u;
        ctx2.enableViewportCulling = true;
        ctx2.worldCameraView = &view2.Value();
        RenderExtractionContext rex2{2u, 1u, 1u, &ctx2};
        VFX_CHECK(t, vfx.Extract(rex2).IsOk());
        VFX_CHECK(t, ctx2.quadBatchesSubmitted == 1u && ctx2.quadInstancesSubmitted == 4u);
        VFX_CHECK(t, ctx2.trailMeshesSubmitted == 1u && ctx2.outputsCulled == 5u);
        VFX_CHECK(t, vfx.ComputeStateFingerprint() == fpBeforeCull);

        // Disjoint Graphics2D clip rect culls everything in VP2 with 0 upload bytes and 0 coverage!
        gfx.BeginFrame();
        ctx2.ResetStats();
        VFX_CHECK(t, gfx.PushClipRect(rhi::Rect2D{0, 0, 10u, 10u}).IsOk());
        VFX_CHECK(t, vfx.Extract(rex2).IsOk());
        VFX_CHECK(t, gfx.PopClipRect().IsOk());
        VFX_CHECK(t, ctx2.quadInstancesSubmitted == 0u && ctx2.trailMeshesSubmitted == 0u);
        VFX_CHECK(t, ctx2.TotalUploadBytes() == 0u && ctx2.TotalEstimatedCoveragePx2() == 0.0);

        // Uncertain viewport bounds (NaN explicit rect) -> conservative draw (never drops visible effects).
        gfx.BeginFrame();
        runtime2d::VfxCanvasExtractionContext ctxCons{};
        ctxCons.graphics = &gfx;
        ctxCons.composer = &composer;
        ctxCons.worldCanvasId = 1u;
        ctxCons.screenCanvasId = 2u;
        ctxCons.enableViewportCulling = true;
        ctxCons.hasExplicitViewportRect = true;
        ctxCons.explicitViewportRect = Rect2(Vec2(nanf(""), 0.0f), Vec2(640.0f, 360.0f));
        RenderExtractionContext rexCons{1u, 1u, 1u, &ctxCons};
        VFX_CHECK(t, vfx.Extract(rexCons).IsOk());
        VFX_CHECK(t, ctxCons.outputsCulled == 0u && ctxCons.outputsConservativeDrawn == 7u);
        VFX_CHECK(t, ctxCons.quadInstancesSubmitted == 16u && ctxCons.trailMeshesSubmitted == 3u);
    }

    // 2. Quality tier default ratios (1, 1/2, 1/4, 1/8; 1, 3/4, 1/2, 1/4; Low/Minimal disable ribbon)
    //    + rebuild failure preserves old tier and reports error reason.
    {
        static const char* kTierDefaultJson = R"JSON({
          "schema": 1,
          "name": "tier_probe",
          "maxParticles": 64,
          "spawnRate": 120.0,
          "bursts": [{ "time": 0.0, "count": 8, "cycles": 1, "interval": 0.0 }],
          "lifetimeMin": 0.5,
          "lifetimeMax": 0.5,
          "ribbon": { "enabled": true, "maxPoints": 16, "pointLifetime": 0.5, "widthStart": 8.0, "widthEnd": 2.0 },
          "materialKey": "mat/spark",
          "textureKey": "tex/spark",
          "blendMode": "alpha"
        })JSON";

        const VfxQualityTier tiers[4] = {VfxQualityTier::High, VfxQualityTier::Medium, VfxQualityTier::Low,
                                         VfxQualityTier::Minimal};
        const uint32_t expMax[4] = {64u, 32u, 16u, 8u};
        const float expRate[4] = {120.0f, 90.0f, 60.0f, 30.0f};
        const uint32_t expBurst[4] = {8u, 6u, 4u, 2u};
        const bool expRibbon[4] = {true, true, false, false};

        uint64_t prevUploadBytes = UINT64_MAX;
        for (uint32_t i = 0u; i < 4u; ++i) {
            VfxLoadOptions opts{};
            opts.tier = tiers[i];
            const Result<LoadedEmitterAsset> loaded = LoadEmitterFromJson(StringView(kTierDefaultJson), opts);
            VFX_CHECK(t, loaded.IsOk());
            if (loaded.IsErr()) continue;
            const EmitterDesc& d = loaded.Value().compiled.desc;
            VFX_CHECK(t, d.simulation.maxParticles == expMax[i]);
            VFX_CHECK(t, fabsf(d.spawnRate - expRate[i]) < 1e-4f);
            VFX_CHECK(t, d.burstCount == 1u && d.bursts[0].count == expBurst[i]);
            VFX_CHECK(t, d.ribbon.enabled == expRibbon[i]);

            VfxSystem sys;
            runtime2d::CanvasQuadOutput2D qOut;
            runtime2d::CanvasTrailOutput2D tOut;
            render::Graphics2D gfx;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 2u).IsOk());
            VFX_CHECK(t, qOut.Initialize(alloc, 64u).IsOk());
            VFX_CHECK(t, tOut.Initialize(alloc, 32u).IsOk());
            VFX_CHECK(t, gfx.Initialize(alloc, 64u, 128u, 256u).IsOk());
            VFX_CHECK(t, sys.RegisterOutput(&qOut).IsOk() && sys.RegisterOutput(&tOut).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(loaded.Value().compiled, 1u);
            VFX_CHECK(t, h.IsOk());
            for (uint32_t s = 0u; s < 5u; ++s) {
                VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(static_cast<float>(s) * 4.0f, 0.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }
            gfx.BeginFrame();
            runtime2d::VfxCanvasExtractionContext ectx{};
            ectx.graphics = &gfx;
            ectx.enableViewportCulling = false;
            RenderExtractionContext rex{1u, 1u, 1u, &ectx};
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, ectx.TotalUploadBytes() <= prevUploadBytes);
            prevUploadBytes = ectx.TotalUploadBytes();
        }

        // Transactional ReplaceEmitter failure preserves old tier + state; retry succeeds with new generation!
        struct CapAllocState {
            HeapAllocator backing;
            uint32_t remaining = 1000u;
        };
        auto capAlloc = [](void* ud, size_t sz, size_t al) noexcept -> void* {
            auto* st = static_cast<CapAllocState*>(ud);
            if (st->remaining == 0u) return nullptr;
            --st->remaining;
            return st->backing.Context().AllocateRaw(sz, al);
        };
        auto capDealloc = [](void* ud, void* ptr, size_t sz, size_t al) noexcept -> bool {
            return static_cast<CapAllocState*>(ud)->backing.Context().DeallocateRaw(ptr, sz, al);
        };
        CapAllocState capState{};
        AllocatorContext limAlloc{&capState, capAlloc, capDealloc, NextAllocatorInstanceId()};

        VfxLoadOptions optHigh{};
        optHigh.tier = VfxQualityTier::High;
        VfxLoadOptions optLow{};
        optLow.tier = VfxQualityTier::Low;
        const Result<LoadedEmitterAsset> aHigh = LoadEmitterFromJson(StringView(kTierDefaultJson), optHigh);
        const Result<LoadedEmitterAsset> aLow = LoadEmitterFromJson(StringView(kTierDefaultJson), optLow);
        VFX_CHECK(t, aHigh.IsOk() && aLow.IsOk());

        {
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(limAlloc, caps, 1u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> hOld = sys.SpawnEmitter(aHigh.Value().compiled, 1u);
            VFX_CHECK(t, hOld.IsOk());
            VFX_CHECK(t, sys.StepFixed(3u, kDt).IsOk());
            const uint64_t fpBeforeFail = sys.ComputeStateFingerprint();

            // Inject OOM during tier rebuild -> fails with OutOfMemory, old High-tier instance untouched!
            capState.remaining = 1u;
            const Result<EffectInstanceHandle> failedRep = sys.ReplaceEmitter(hOld.Value(), aLow.Value().compiled);
            VFX_CHECK(t, failedRep.IsErr() && failedRep.Code() == ErrorCode::OutOfMemory);
            VFX_CHECK(t, sys.IsAlive(hOld.Value()) && sys.ComputeStateFingerprint() == fpBeforeFail);
            VFX_CHECK(t, sys.TryGetParticleBuffer(hOld.Value(), 0u)->capacity == 64u);

            // Restore allocator and retry -> succeeds with fresh generation; old handle cannot destroy new instance!
            capState.remaining = 1000u;
            const Result<EffectInstanceHandle> hNew = sys.ReplaceEmitter(hOld.Value(), aLow.Value().compiled);
            VFX_CHECK(t, hNew.IsOk() && hNew.Value().index == hOld.Value().index &&
                             hNew.Value().generation != hOld.Value().generation);
            VFX_CHECK(t, sys.DestroyEffect(hOld.Value()).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.IsAlive(hNew.Value()));
            VFX_CHECK(t, sys.TryGetParticleBuffer(hNew.Value(), 0u)->capacity == 16u);
        }
        VFX_CHECK(t, capState.backing.ActiveCount() == 0u && capState.backing.ActiveBytes() == 0u);
    }
}

// ============================================================================
// C18-01 Hardening D (Step 4): Device-lost output suspension, last-pipeline rebuild failure
//                              retaining DeviceLost state, retry + frame-boundary commit,
//                              and live particle/trail preservation on recovery frame 1
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_DeviceLostAndOutputRebuild(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    struct MockDeviceResolverState {
        uint64_t deviceGen = 2u;
        bool failLastPipeline = false;
        uint32_t pipelineCalls = 0u;
        uint32_t totalPipelinesExpected = 0u;
    };
    auto resTex = [](void* ud, StringView key, OutputType type) noexcept -> Result<rhi::TextureHandle> {
        const auto* st = static_cast<const MockDeviceResolverState*>(ud);
        const uint64_t h = (st->deviceGen << 48u) | ((static_cast<uint64_t>(type) + 1u) << 32u) |
                           (Fnv1a64(key) & UINT64_C(0xFFFFFFFF));
        return Result<rhi::TextureHandle>::Success(rhi::TextureHandle{h != 0u ? h : 1u});
    };
    auto resSamp = [](void* ud, StringView, OutputType) noexcept -> Result<rhi::SamplerHandle> {
        const auto* st = static_cast<const MockDeviceResolverState*>(ud);
        return Result<rhi::SamplerHandle>::Success(rhi::SamplerHandle{(st->deviceGen << 48u) | 0x55u});
    };
    auto resPipe = [](void* ud, StringView key, OutputType type) noexcept -> Result<rhi::RenderPipelineHandle> {
        auto* st = static_cast<MockDeviceResolverState*>(ud);
        ++st->pipelineCalls;
        if (st->failLastPipeline && st->pipelineCalls == st->totalPipelinesExpected) {
            return Result<rhi::RenderPipelineHandle>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("Test.Device"), StringView("last pipeline creation failed"), 99u});
        }
        const uint64_t h = (st->deviceGen << 48u) | ((static_cast<uint64_t>(type) + 10u) << 32u) |
                           (Fnv1a64(key) & UINT64_C(0xFFFFFFFF));
        return Result<rhi::RenderPipelineHandle>::Success(rhi::RenderPipelineHandle{h != 0u ? h : 1u});
    };

    VfxSystem vfx;
    runtime2d::CanvasQuadOutput2D quadOut;
    runtime2d::CanvasTrailOutput2D trailOut;
    runtime2d::VfxOutputResourceSet resSet;
    render::Graphics2D gfx;

    VFX_CHECK(t, vfx.Initialize(alloc, caps, 8u).IsOk());
    VFX_CHECK(t, quadOut.Initialize(alloc, 64u).IsOk());
    VFX_CHECK(t, trailOut.Initialize(alloc, 64u).IsOk());
    VFX_CHECK(t, resSet.Initialize(alloc, 1u).IsOk());
    VFX_CHECK(t, gfx.Initialize(alloc, 64u, 128u, 256u).IsOk());
    VFX_CHECK(t, vfx.RegisterOutput(&quadOut).IsOk() && vfx.RegisterOutput(&trailOut).IsOk());
    vfx.SetActiveWorld(1u);

    EmitterDesc em = MakeBaseEmitter(6001u);
    em.lifetimeMin = 1.0f;
    em.lifetimeMax = 1.0f;
    em.spawnRate = 60.0f;
    em.burstCount = 1u;
    em.bursts[0] = BurstEntry{0.0f, 6u, 1u, 0.0f};
    em.ribbon.enabled = true;
    em.ribbon.pointLifetime = 1.0f;
    em.outputs[0].texture = rhi::TextureHandle{UINT64_C(0x0001000000000001)};
    em.outputs[0].sampler = rhi::SamplerHandle{UINT64_C(0x0001000000000002)};
    em.outputs[0].pipeline = rhi::RenderPipelineHandle{UINT64_C(0x0001000000000003)};
    em.outputs[1].texture = rhi::TextureHandle{UINT64_C(0x0001000000000004)};
    em.outputs[1].sampler = rhi::SamplerHandle{UINT64_C(0x0001000000000002)};
    em.outputs[1].pipeline = rhi::RenderPipelineHandle{UINT64_C(0x0001000000000005)};

    const Result<CompiledEmitter> compiled = CompileEmitter(em);
    VFX_CHECK(t, compiled.IsOk());
    const Result<EffectInstanceHandle> h = vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(40.0f, 40.0f, 0.0f));
    VFX_CHECK(t, h.IsOk());

    for (uint32_t s = 1u; s <= 6u; ++s) {
        VFX_CHECK(t, vfx.SetEffectTransform(h.Value(), Vec3(40.0f + static_cast<float>(s) * 5.0f, 40.0f, 0.0f)).IsOk());
        VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());
    }
    const ParticleBufferSoA* pb = vfx.TryGetParticleBuffer(h.Value(), 0u);
    const RibbonTrailBuffer* rt = vfx.TryGetRibbonTrail(h.Value(), 0u);
    VFX_CHECK(t, pb != nullptr && pb->aliveCount == 12u && rt != nullptr && rt->points.Size() == 6u);
    const uint64_t spawnedBeforeLoss = pb->totalSpawned;

    // 1. Device Lost: stops stale-device submission and suspends new VFX emission while preserving live particles/trails!
    resSet.MarkDeviceLost(&vfx);
    VFX_CHECK(t, resSet.IsDeviceLost() && vfx.IsEmissionSuspended());

    gfx.BeginFrame();
    runtime2d::VfxCanvasExtractionContext dctx{};
    dctx.graphics = &gfx;
    dctx.outputSet = &resSet;
    dctx.enableViewportCulling = false;
    RenderExtractionContext rex{1u, 1u, 1u, &dctx};
    VFX_CHECK(t, vfx.Extract(rex).Code() == ErrorCode::DeviceLost);
    VFX_CHECK(t, gfx.Items().IsEmpty() && dctx.outputsSkippedDeviceLost >= 1u);

    // Stepping during rebuild MUST NOT emit new particles or append new trail points, while keeping alive particles!
    VFX_CHECK(t, vfx.SetEffectTransform(h.Value(), Vec3(120.0f, 40.0f, 0.0f)).IsOk());
    VFX_CHECK(t, vfx.StepFixed(2u, kDt).IsOk());
    VFX_CHECK(t, pb->totalSpawned == spawnedBeforeLoss);
    VFX_CHECK(t, pb->aliveCount == 12u);
    VFX_CHECK(t, rt->points.Size() == 6u);

    // 2. Inject failure on the VERY LAST pipeline creation -> remains DeviceLost, cannot commit, emission stays suspended!
    runtime2d::VfxOutputFallbackKeys fbKeys{};
    (void)fbKeys.textureKey.TrySet(StringView("tex/fallback"));
    (void)fbKeys.samplerKey.TrySet(StringView("samp/linear"));
    (void)fbKeys.instancedPipelineKey.TrySet(StringView("pipe/quad"));
    (void)fbKeys.meshPipelineKey.TrySet(StringView("pipe/trail"));

    runtime2d::VfxOutputBindingSpec specs[2]{};
    specs[0].instanceGeneration = h.Value().generation;
    specs[0].emitterIndex = 0u;
    specs[0].outputIndex = 0u;
    specs[0].baseConfig = em.outputs[0];
    (void)specs[0].resourceKeys.textureKey.TrySet(StringView("tex/spark"));
    (void)specs[0].resourceKeys.samplerKey.TrySet(StringView("samp/linear"));
    (void)specs[0].resourceKeys.pipelineKey.TrySet(StringView("pipe/quad_vfx"));

    specs[1].instanceGeneration = h.Value().generation;
    specs[1].emitterIndex = 0u;
    specs[1].outputIndex = 1u;
    specs[1].baseConfig = em.outputs[1];
    (void)specs[1].resourceKeys.textureKey.TrySet(StringView("tex/trail"));
    (void)specs[1].resourceKeys.samplerKey.TrySet(StringView("samp/linear"));
    (void)specs[1].resourceKeys.pipelineKey.TrySet(StringView("pipe/trail_vfx"));

    MockDeviceResolverState resState{};
    resState.deviceGen = 2u;
    resState.failLastPipeline = true;
    resState.totalPipelinesExpected = 4u; // 2 fallback pipelines + 2 spec pipelines -> 4th fails!
    runtime2d::VfxOutputDeviceResolver resolver{&resState, resTex, resSamp, resPipe};

    const Result<void> badRebuild =
        resSet.StageRebuild(2u, fbKeys, Span<const runtime2d::VfxOutputBindingSpec>(specs, 2u), resolver);
    VFX_CHECK(t, badRebuild.IsErr() && badRebuild.Code() == ErrorCode::OutOfMemory);
    VFX_CHECK(t, resSet.IsDeviceLost() && !resSet.HasStagedRebuild() && resSet.ActiveDeviceGeneration() == 1u);
    VFX_CHECK(t, resSet.CommitRebuildAtFrameBoundary(&vfx).Code() == ErrorCode::InvalidState);
    VFX_CHECK(t, vfx.IsEmissionSuspended());
    VFX_CHECK(t, vfx.Extract(rex).Code() == ErrorCode::DeviceLost);
    VFX_CHECK(t, gfx.Items().IsEmpty());

    // 3. Retry rebuild with healthy device -> stage succeeds, commit at frame boundary restores Ready + emission!
    resState.failLastPipeline = false;
    resState.pipelineCalls = 0u;
    VFX_CHECK(t, resSet.StageRebuild(2u, fbKeys, Span<const runtime2d::VfxOutputBindingSpec>(specs, 2u), resolver).IsOk());
    VFX_CHECK(t, resSet.HasStagedRebuild() && resSet.IsDeviceLost()); // Not active until frame-boundary commit!
    VFX_CHECK(t, resSet.CommitRebuildAtFrameBoundary(&vfx).IsOk());
    VFX_CHECK(t, !resSet.IsDeviceLost() && resSet.ActiveDeviceGeneration() == 2u && !vfx.IsEmissionSuspended());

    // 4. Recovery Frame 1: live particles & ribbon trails render immediately with Gen-2 device handles!
    gfx.BeginFrame();
    dctx.ResetStats();
    VFX_CHECK(t, vfx.Extract(rex).IsOk());
    VFX_CHECK(t, dctx.quadBatchesSubmitted == 1u && dctx.quadInstancesSubmitted == 12u);
    VFX_CHECK(t, dctx.trailMeshesSubmitted == 1u && dctx.trailVerticesSubmitted == 12u && dctx.trailIndicesSubmitted == 30u);
    VFX_CHECK(t, gfx.Items().Size() == 13u);
    for (size_t i = 0u; i < gfx.Items().Size(); ++i) {
        VFX_CHECK(t, (gfx.Items()[i].sourceTexture.value >> 48u) == 2u);
        VFX_CHECK(t, (gfx.Items()[i].batchKey.pipeline.value >> 48u) == 2u);
    }

    // 5. First step after recovery resumes normal emission cleanly (1 rate particle, 1 new trail point).
    VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());
    VFX_CHECK(t, pb->totalSpawned == spawnedBeforeLoss + 1u);
    VFX_CHECK(t, rt->points.Size() == 7u);
}

} // namespace

int main() {
    TestState state{};
    nova::HeapAllocator heap;
    {
        const nova::AllocatorContext alloc = heap.Context();
        TestGroup_FX01_CompilationAndReplay(state, alloc);
        TestGroup_FX02_SoAColumnsAndBudget(state, alloc);
        TestGroup_FX03_DeterministicCpuAndZeroStep(state, alloc);
        TestGroup_FX04_CanvasOutputsClipSortAndWorldSwitch(state, alloc);
        TestGroup_FX05_CapabilityCheck(state, alloc);
        TestHardening_StepCapacityAndGeneration(state, alloc);
        TestHardening_MultiEmitterCascadeAndDedup(state, alloc);
        TestHardening_ViewportCullingTiersAndCost(state, alloc);
        TestHardening_DeviceLostAndOutputRebuild(state, alloc);
    }

    const uint64_t leaks = static_cast<uint64_t>(heap.ActiveCount()) + static_cast<uint64_t>(heap.ActiveBytes()) +
                           static_cast<uint64_t>(heap.InvalidDeallocationCount()) +
                           static_cast<uint64_t>(heap.CrossContextDeallocationCount());
    VFX_CHECK(state, leaks == 0u);

    printf("NOVA_VFX2D_TESTS groups=5 checks=%u failures=%u leaks=%" PRIu64 "\n", state.checks, state.failures, leaks);
    return state.failures == 0u ? 0 : 1;
}
