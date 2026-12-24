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
        Unique<camera::Camera2DSystem> camSysPtr = MakeUnique<camera::Camera2DSystem>(alloc);
        VFX_CHECK(t, camSysPtr.Get() != nullptr);
        if (!camSysPtr) return;
        camera::Camera2DSystem& camSys = *camSysPtr;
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

    // A later child from the same CPU template has no binding in the original
    // rebuild. Its old device handles must never re-enter the command stream.
    const auto child = vfx.SpawnEmitter(compiled.Value(), 1u);
    VFX_CHECK(t, child.IsOk());
    VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());
    gfx.BeginFrame();
    dctx.ResetStats();
    VFX_CHECK(t, vfx.Extract(rex).IsOk());
    VFX_CHECK(t, dctx.quadBatchesSubmitted == 2u);
    bool usedFallback = false;
    for (size_t i = 0u; i < gfx.Items().Size(); ++i) {
        const auto& item = gfx.Items()[i];
        VFX_CHECK(t, (item.sourceTexture.value >> 48u) == 2u);
        VFX_CHECK(t, (item.batchKey.pipeline.value >> 48u) == 2u);
        if (item.sourceTexture == resSet.FallbackTexture()) {
            usedFallback = true;
            VFX_CHECK(t, item.batchKey.pipeline == resSet.FallbackInstancedPipeline());
        }
    }
    VFX_CHECK(t, usedFallback);
}

// ============================================================================
// G10 / WP-07 A: Blend modes (all 5 BlendMode2D), blend curves (Linear/Step/SmoothStep,
//                AlphaOverLife, NaN clamping), premultiplied/opaque color encoding
// ============================================================================
template <typename QuadOutput, typename TrailOutput, typename ExtractionContext>
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_BlendModesAndBlendCurves(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. BlendMode validation & deterministic color encoding across all 5 canonical modes.
    for (uint8_t m = 0u; m < static_cast<uint8_t>(BlendMode::Count); ++m) {
        VFX_CHECK(t, IsValidBlendMode(m));
    }
    VFX_CHECK(t, !IsValidBlendMode(static_cast<uint8_t>(BlendMode::Count)));
    VFX_CHECK(t, !IsValidBlendMode(255u));
    VFX_CHECK(t, IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::Opaque)));
    VFX_CHECK(t, !IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::Alpha)));
    VFX_CHECK(t, !IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::Additive)));
    VFX_CHECK(t, !IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::PremultipliedAlpha)));
    VFX_CHECK(t, !IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::Multiply)));

    const uint32_t semiGray = PackRGBA8(200u, 100u, 50u, 128u);
    const uint32_t fadeZero = PackRGBA8(128u, 128u, 128u, 0u);
    VFX_CHECK(t, EncodeColorForBlendMode(semiGray, static_cast<uint8_t>(BlendMode::Alpha)) == semiGray);
    VFX_CHECK(t, EncodeColorForBlendMode(semiGray, static_cast<uint8_t>(BlendMode::Additive)) == semiGray);
    VFX_CHECK(t, EncodeColorForBlendMode(semiGray, static_cast<uint8_t>(BlendMode::Opaque)) ==
                     PackRGBA8(200u, 100u, 50u, 255u));
    VFX_CHECK(t, EncodeColorForBlendMode(fadeZero, static_cast<uint8_t>(BlendMode::PremultipliedAlpha)) == 0u);
    VFX_CHECK(t, EncodeColorForBlendMode(fadeZero, static_cast<uint8_t>(BlendMode::Multiply)) == 0u);
    const uint32_t premul = EncodeColorForBlendMode(semiGray, static_cast<uint8_t>(BlendMode::PremultipliedAlpha));
    VFX_CHECK(t, (premul & 0xFFu) == 100u && ((premul >> 8u) & 0xFFu) == 50u &&
                     ((premul >> 16u) & 0xFFu) == 25u && ((premul >> 24u) & 0xFFu) == 128u);
    VFX_CHECK(t, EncodeColorForBlendMode(semiGray, static_cast<uint8_t>(BlendMode::Multiply)) == premul);

    // 2. Curve interpolation modes (Linear, Step, SmoothStep) + NaN clamping to keys[0].
    {
        AlphaOverLifeConfig ac{};
        ac.keyCount = 2u;
        ac.keys[0] = AlphaKey{0.0f, 1.0f};
        ac.keys[1] = AlphaKey{1.0f, 0.0f};

        ac.interpMode = CurveInterpMode::Linear;
        VFX_CHECK(t, fabsf(EvaluateAlphaOverLife(ac, 0.25f, 0.5f) - 0.75f) < 1e-5f);
        VFX_CHECK(t, fabsf(EvaluateAlphaOverLife(ac, nanf(""), 0.5f) - 1.0f) < 1e-5f);

        ac.interpMode = CurveInterpMode::Step;
        VFX_CHECK(t, fabsf(EvaluateAlphaOverLife(ac, 0.75f, 0.5f) - 1.0f) < 1e-5f);
        VFX_CHECK(t, fabsf(EvaluateAlphaOverLife(ac, 1.0f, 0.5f) - 0.0f) < 1e-5f);

        ac.interpMode = CurveInterpMode::SmoothStep;
        const float ss = EvaluateAlphaOverLife(ac, 0.25f, 0.5f); // smoothstep(0.25)=0.15625 -> 1 - 0.15625 = 0.84375
        VFX_CHECK(t, fabsf(ss - 0.84375f) < 1e-5f);

        SizeOverLifeConfig sc{};
        sc.keyCount = 2u;
        sc.keys[0] = SizeKey{0.0f, Vec2(2.0f, 4.0f)};
        sc.keys[1] = SizeKey{1.0f, Vec2(10.0f, 12.0f)};
        sc.interpMode = CurveInterpMode::Step;
        const Vec2 sNan = EvaluateSizeOverLife(sc, nanf(""), Vec2(1.0f, 1.0f));
        VFX_CHECK(t, fabsf(sNan.x - 2.0f) < 1e-5f && fabsf(sNan.y - 4.0f) < 1e-5f);
        const Vec2 sMid = EvaluateSizeOverLife(sc, 0.5f, Vec2(1.0f, 1.0f));
        VFX_CHECK(t, fabsf(sMid.x - 2.0f) < 1e-5f);

        ColorOverLifeConfig cc{};
        cc.keyCount = 2u;
        cc.keys[0] = ColorKey{0.0f, PackRGBA8(10u, 20u, 30u, 255u)};
        cc.keys[1] = ColorKey{1.0f, PackRGBA8(210u, 220u, 230u, 0u)};
        cc.interpMode = CurveInterpMode::SmoothStep;
        VFX_CHECK(t, EvaluateColorOverLife(cc, nanf(""), 0u) == cc.keys[0].colorRGBA);
        const uint32_t cQuarter = EvaluateColorOverLife(cc, 0.25f, 0u);
        VFX_CHECK(t, (cQuarter & 0xFFu) >= 40u && (cQuarter & 0xFFu) <= 43u); // 10 + 200*0.15625 = 41.25
    }

    // 3. CompileEmitter rejects invalid blendMode, mismatched isOpaque, out-of-range zDepth, and bad alpha curves.
    {
        EmitterDesc badBlend = MakeBaseEmitter(7001u);
        badBlend.outputs[0].blendMode = 5u;
        VFX_CHECK(t, CompileEmitter(badBlend).IsErr());

        EmitterDesc badOpaque = MakeBaseEmitter(7002u);
        badOpaque.outputs[0].blendMode = static_cast<uint8_t>(BlendMode::Alpha);
        badOpaque.outputs[0].isOpaque = true;
        VFX_CHECK(t, CompileEmitter(badOpaque).IsErr());

        EmitterDesc badExplicitDepth = MakeBaseEmitter(7003u);
        badExplicitDepth.outputs[0].blendMode = static_cast<uint8_t>(BlendMode::Opaque);
        badExplicitDepth.outputs[0].isOpaque = true;
        badExplicitDepth.outputs[0].drawOrderMode = DrawOrderMode::ExplicitDepthOpaqueFrontToBack;
        badExplicitDepth.outputs[0].zDepth = 1.5f;
        VFX_CHECK(t, CompileEmitter(badExplicitDepth).IsErr());

        EmitterDesc badTransDepth = MakeBaseEmitter(7004u);
        badTransDepth.outputs[0].drawOrderMode = DrawOrderMode::TransparentDepthBackToFront;
        badTransDepth.outputs[0].zDepth = -0.05f;
        VFX_CHECK(t, CompileEmitter(badTransDepth).IsErr());

        EmitterDesc badAlphaKey = MakeBaseEmitter(7005u);
        badAlphaKey.alphaOverLife.keyCount = 2u;
        badAlphaKey.alphaOverLife.keys[0] = AlphaKey{0.0f, 1.0f};
        badAlphaKey.alphaOverLife.keys[1] = AlphaKey{1.0f, 1.2f};
        VFX_CHECK(t, CompileEmitter(badAlphaKey).IsErr());

        EmitterDesc badAlphaOrder = MakeBaseEmitter(7006u);
        badAlphaOrder.alphaOverLife.keyCount = 2u;
        badAlphaOrder.alphaOverLife.keys[0] = AlphaKey{0.7f, 1.0f};
        badAlphaOrder.alphaOverLife.keys[1] = AlphaKey{0.2f, 0.0f};
        VFX_CHECK(t, CompileEmitter(badAlphaOrder).IsErr());

        EmitterDesc badCurveMode = MakeBaseEmitter(7007u);
        badCurveMode.alphaOverLife.interpMode = static_cast<CurveInterpMode>(3u);
        VFX_CHECK(t, CompileEmitter(badCurveMode).IsErr());
    }

    // 4. All 5 BlendModes + AlphaOverLife (without ColorOverLife, verifying no exponential decay) through
    //    CanvasQuadOutput2D + CanvasTrailOutput2D + Graphics2D + Batcher2D!
    {
        VfxSystem vfx;
        QuadOutput quadOut;
        TrailOutput trailOut;
        render::Graphics2D gfx;
        render::Batcher2D batcher;
        VFX_CHECK(t, vfx.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, quadOut.Initialize(alloc, 64u).IsOk());
        VFX_CHECK(t, trailOut.Initialize(alloc, 64u).IsOk());
        VFX_CHECK(t, gfx.Initialize(alloc, 128u, 256u, 512u).IsOk());
        VFX_CHECK(t, batcher.Initialize(alloc, 128u, 64u).IsOk());
        VFX_CHECK(t, vfx.RegisterOutput(&quadOut).IsOk() && vfx.RegisterOutput(&trailOut).IsOk());
        vfx.SetActiveWorld(1u);

        EffectInstanceHandle handles[5]{};
        for (uint8_t m = 0u; m < 5u; ++m) {
            EmitterDesc d = MakeBaseEmitter(7100u + m);
            d.simulation.maxParticles = 4u;
            d.spawnRate = 0.0f;
            d.burstCount = 1u;
            d.bursts[0] = BurstEntry{0.0f, 1u, 1u, 0.0f};
            d.lifetimeMin = 1.0f;
            d.lifetimeMax = 1.0f;
            d.velocityMin = Vec3(0.0f, 0.0f, 0.0f);
            d.velocityMax = Vec3(0.0f, 0.0f, 0.0f);
            d.radialSpeedMin = 0.0f;
            d.radialSpeedMax = 0.0f;
            d.gravity = Vec3(0.0f, 0.0f, 0.0f);
            d.initialColorRGBA = PackRGBA8(200u, 100u, 50u, 255u);
            d.colorOverLife.keyCount = 0u; // Test AlphaOverLife standalone (must not decay exponentially!)
            d.alphaOverLife.keyCount = 2u;
            d.alphaOverLife.interpMode = CurveInterpMode::Linear;
            d.alphaOverLife.keys[0] = AlphaKey{0.0f, 1.0f};
            d.alphaOverLife.keys[1] = AlphaKey{1.0f, 0.0f};
            d.ribbon.enabled = true;
            d.ribbon.pointLifetime = 1.0f;
            d.ribbon.colorStartRGBA = PackRGBA8(200u, 100u, 50u, 255u);
            d.ribbon.colorEndRGBA = PackRGBA8(200u, 100u, 50u, 255u);
            d.ribbon.alphaOverLife.keyCount = 2u;
            d.ribbon.alphaOverLife.keys[0] = AlphaKey{0.0f, 1.0f};
            d.ribbon.alphaOverLife.keys[1] = AlphaKey{1.0f, 0.0f};

            for (uint32_t oi = 0u; oi < 2u; ++oi) {
                d.outputs[oi].blendMode = m;
                d.outputs[oi].isOpaque = IsOpaqueBlendMode(m);
                d.outputs[oi].sortBackToFront = !d.outputs[oi].isOpaque;
                // One sort mode per group. Depth-ordered opaque draws precede painter-order draws.
                d.outputs[oi].groupOrder = d.outputs[oi].isOpaque ? 0u : 1u;
                d.outputs[oi].drawOrderMode =
                    d.outputs[oi].isOpaque ? DrawOrderMode::ExplicitDepthOpaqueFrontToBack
                                           : DrawOrderMode::NormalPainterOrder;
                d.outputs[oi].zDepth = 0.5f;
                d.outputs[oi].pipeline = rhi::RenderPipelineHandle{}; // Resolve via fallbackInstancedPipelines[m]
            }
            const Result<CompiledEmitter> compiled = CompileEmitter(d);
            VFX_CHECK(t, compiled.IsOk());
            const Result<EffectInstanceHandle> h =
                vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(20.0f + static_cast<float>(m) * 40.0f, 30.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());
            handles[m] = h.Value();
        }

        // Advance 30 ticks = 0.5s (age/lifetime = 0.5 -> alphaOverLife = 0.5 -> alpha ~= 128).
        for (uint32_t s = 0u; s < 30u; ++s) {
            for (uint8_t m = 0u; m < 5u; ++m) {
                VFX_CHECK(t, vfx.SetEffectTransform(handles[m],
                                                    Vec3(20.0f + static_cast<float>(m) * 40.0f + static_cast<float>(s) * 2.0f,
                                                         30.0f, 0.0f))
                                 .IsOk());
            }
            VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());
        }

        // Verify particle alpha stayed near 128 (0.5 * 255) after 30 ticks (NOT 0 from exponential decay!).
        const ParticleBufferSoA* pAlpha = vfx.TryGetParticleBuffer(handles[0], 0u);
        VFX_CHECK(t, pAlpha != nullptr && pAlpha->aliveCount == 1u);
        const uint32_t rawAlpha = (pAlpha->colorsRGBA.Data()[0] >> 24u) & 0xFFu;
        VFX_CHECK(t, rawAlpha >= 120u && rawAlpha <= 140u);

        gfx.BeginFrame();
        ExtractionContext dctx{};
        dctx.graphics = &gfx;
        dctx.fallbackTexture = rhi::TextureHandle{UINT64_C(0x10)};
        dctx.fallbackSampler = rhi::SamplerHandle{UINT64_C(0x20)};
        for (uint8_t m = 0u; m < 5u; ++m) {
            dctx.fallbackInstancedPipelines[m] = rhi::RenderPipelineHandle{UINT64_C(0x100) + m};
            dctx.fallbackMeshPipelines[m] = rhi::RenderPipelineHandle{UINT64_C(0x200) + m};
        }
        RenderExtractionContext rex{1u, 1u, 1u, &dctx};
        VFX_CHECK(t, vfx.Extract(rex).IsOk());
        VFX_CHECK(t, dctx.quadInstancesSubmitted == 5u && dctx.trailMeshesSubmitted == 5u);

        // Verify per-blend-mode pipeline selection & encoded colors in Graphics2D items.
        bool seenInstPipe[5]{};
        bool seenMeshPipe[5]{};
        for (size_t i = 0u; i < gfx.Items().Size(); ++i) {
            const render::DrawItem2D& item = gfx.Items()[i];
            if (item.batchKey.vertexLayout == render::Draw2DKind::InstancedQuad48B) {
                const uint64_t idx = item.batchKey.pipeline.value - UINT64_C(0x100);
                VFX_CHECK(t, idx < 5u);
                if (idx < 5u) {
                    seenInstPipe[idx] = true;
                    const uint32_t col = gfx.Instances()[item.payloadIndex].colorRGBA;
                    const uint32_t r = col & 0xFFu;
                    const uint32_t a = (col >> 24u) & 0xFFu;
                    if (idx == static_cast<uint64_t>(BlendMode::Opaque)) {
                        VFX_CHECK(t, a == 255u && r == 200u);
                    } else if (idx == static_cast<uint64_t>(BlendMode::PremultipliedAlpha) ||
                               idx == static_cast<uint64_t>(BlendMode::Multiply)) {
                        // Premultiplied RGB is ~half of straight RGB (200 * ~0.5 ~= 100).
                        VFX_CHECK(t, r >= 90u && r <= 115u && a >= 120u && a <= 140u);
                    } else {
                        // Straight Alpha & Additive preserve un-premultiplied RGB=200.
                        VFX_CHECK(t, r == 200u && a >= 120u && a <= 140u);
                    }
                }
            } else {
                const uint64_t idx = item.batchKey.pipeline.value - UINT64_C(0x200);
                VFX_CHECK(t, idx < 5u);
                if (idx < 5u) {
                    seenMeshPipe[idx] = true;
                }
            }
        }
        for (uint8_t m = 0u; m < 5u; ++m) {
            VFX_CHECK(t, seenInstPipe[m] && seenMeshPipe[m]);
        }

        render::BatcherConfig bcfg{};
        VFX_CHECK(t, batcher.Compile(gfx, bcfg).Code() == ErrorCode::InvalidArgument);
        bcfg.hasDepthAttachment = true;
        VFX_CHECK(t, batcher.Compile(gfx, bcfg).IsOk());
        VFX_CHECK(t, batcher.Batches().Size() == 10u); // 5 distinct quad blend batches + 5 distinct trail blend batches
    }
}

// ============================================================================
// G10 / WP-07 B: Unified draw-order interleaving (A/B/A painter order & LocalYSort)
//                and WorldCamera + Graphics2D PushClipRect culling
// ============================================================================
template <typename QuadOutput, typename TrailOutput, typename ExtractionContext>
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_UnifiedDrawOrderAndCameraClip(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. A/B/A interleaving (Sprite A -> VFX B -> Sprite C) via NormalPainterOrder + SetInstanceStableOrder,
    //    plus LocalYSort interleaving (Sprite Top y=10 -> VFX Mid y=50 -> Sprite Bot y=90).
    {
        VfxSystem vfx;
        QuadOutput quadOut;
        render::Graphics2D gfx;
        render::Batcher2D batcher;
        VFX_CHECK(t, vfx.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, quadOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, gfx.Initialize(alloc, 64u, 64u, 64u).IsOk());
        VFX_CHECK(t, batcher.Initialize(alloc, 64u, 32u).IsOk());
        VFX_CHECK(t, vfx.RegisterOutput(&quadOut).IsOk());
        vfx.SetActiveWorld(1u);

        auto makeSingleParticleEmitter = [](uint64_t seed, DrawOrderMode orderMode, int16_t layer) noexcept {
            EmitterDesc d = MakeBaseEmitter(seed);
            d.simulation.maxParticles = 2u;
            d.spawnRate = 0.0f;
            d.burstCount = 1u;
            d.bursts[0] = BurstEntry{0.0f, 1u, 1u, 0.0f};
            d.initShape.kind = InitShapeKind::Point;
            d.velocityMin = Vec3(0.0f, 0.0f, 0.0f);
            d.velocityMax = Vec3(0.0f, 0.0f, 0.0f);
            d.radialSpeedMin = 0.0f;
            d.radialSpeedMax = 0.0f;
            d.gravity = Vec3(0.0f, 0.0f, 0.0f);
            d.ribbon.enabled = false;
            d.outputCount = 1u;
            d.outputs[0].type = OutputType::CanvasQuad;
            d.outputs[0].drawOrderMode = orderMode;
            d.outputs[0].sortingLayer = layer;
            d.outputs[0].zIndex = 0;
            d.outputs[0].groupOrder = 0;
            d.outputs[0].texture = rhi::TextureHandle{UINT64_C(0x501)};
            d.outputs[0].sampler = rhi::SamplerHandle{UINT64_C(0x502)};
            d.outputs[0].pipeline = rhi::RenderPipelineHandle{UINT64_C(0x503)};
            return CompileEmitter(d);
        };

        const Result<CompiledEmitter> cPainter = makeSingleParticleEmitter(8001u, DrawOrderMode::NormalPainterOrder, 1);
        const Result<CompiledEmitter> cYSort = makeSingleParticleEmitter(8002u, DrawOrderMode::LocalYSort, 2);
        VFX_CHECK(t, cPainter.IsOk() && cYSort.IsOk());

        const Result<EffectInstanceHandle> hPainter = vfx.SpawnEmitter(cPainter.Value(), 1u, Vec3(100.0f, 50.0f, 0.0f));
        const Result<EffectInstanceHandle> hYSort = vfx.SpawnEmitter(cYSort.Value(), 1u, Vec3(100.0f, 50.0f, 0.0f));
        VFX_CHECK(t, hPainter.IsOk() && hYSort.IsOk());
        VFX_CHECK(t, vfx.SetInstanceStableOrder(hPainter.Value(), 20u).IsOk());
        const uint64_t lowOrderHash = vfx.ComputeStateFingerprint();
        VFX_CHECK(t, vfx.SetInstanceStableOrder(hPainter.Value(), UINT64_C(0x100000014)).IsOk());
        VFX_CHECK(t, vfx.ComputeStateFingerprint() != lowOrderHash);
        VFX_CHECK(t, vfx.SetInstanceStableOrder(hPainter.Value(), 20u).IsOk());
        VFX_CHECK(t, vfx.ComputeStateFingerprint() == lowOrderHash);
        VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());

        gfx.BeginFrame();
        // Submit Sprite A (stableOrder=10) and Sprite C (stableOrder=30) BEFORE extracting VFX B (stableOrder=20)!
        render::Instance2D sprA{};
        sprA.x = 10.0f;
        sprA.y = 50.0f;
        sprA.colorRGBA = PackRGBA8(11u, 0u, 0u, 255u);
        render::Instance2D sprC{};
        sprC.x = 200.0f;
        sprC.y = 50.0f;
        sprC.colorRGBA = PackRGBA8(33u, 0u, 0u, 255u);

        const rhi::TextureHandle kSharedTex{UINT64_C(0x501)};
        render::DrawSubmitOptions optPainter{};
        optPainter.sortingLayer = 1;
        optPainter.groupMode = render::DrawGroupMode::NormalPainterOrder;
        optPainter.pipeline = rhi::RenderPipelineHandle{UINT64_C(0x503)};
        optPainter.sampler = rhi::SamplerHandle{UINT64_C(0x502)};
        optPainter.explicitStableOrder = 10u;
        VFX_CHECK(t, gfx.DrawInstances(kSharedTex, Span<const render::Instance2D>(&sprA, 1u), optPainter).IsOk());
        optPainter.explicitStableOrder = 30u;
        VFX_CHECK(t, gfx.DrawInstances(kSharedTex, Span<const render::Instance2D>(&sprC, 1u), optPainter).IsOk());

        // Submit Y-sorted sprites at y=90 and y=10 on layer 2 (VFX is at y=50).
        render::Instance2D sprBot{};
        sprBot.x = 100.0f;
        sprBot.y = 90.0f;
        sprBot.colorRGBA = PackRGBA8(90u, 0u, 0u, 255u);
        render::Instance2D sprTop{};
        sprTop.x = 100.0f;
        sprTop.y = 10.0f;
        sprTop.colorRGBA = PackRGBA8(10u, 0u, 0u, 255u);

        render::DrawSubmitOptions optYSort = optPainter;
        optYSort.sortingLayer = 2;
        optYSort.groupMode = render::DrawGroupMode::LocalYSort;
        optYSort.explicitStableOrder = 0u;
        VFX_CHECK(t, gfx.DrawInstances(kSharedTex, Span<const render::Instance2D>(&sprBot, 1u), optYSort).IsOk());
        VFX_CHECK(t, gfx.DrawInstances(kSharedTex, Span<const render::Instance2D>(&sprTop, 1u), optYSort).IsOk());

        ExtractionContext dctx{};
        dctx.graphics = &gfx;
        dctx.enableViewportCulling = false;
        RenderExtractionContext rex{1u, 1u, 1u, &dctx};
        VFX_CHECK(t, vfx.Extract(rex).IsOk());

        render::BatcherConfig bcfg{};
        VFX_CHECK(t, batcher.Compile(gfx, bcfg).IsOk());
        const Span<const uint32_t> sorted = batcher.SortedIndices();
        VFX_CHECK(t, sorted.Size() == 6u);

        // Layer 1 (indices 0..2): Sprite A (stableOrder=10, r=11) -> VFX B (stableOrder=20) -> Sprite C (stableOrder=30, r=33).
        VFX_CHECK(t, gfx.Items()[sorted[0]].stableOrder == 10u);
        VFX_CHECK(t, gfx.Items()[sorted[1]].stableOrder == 20u);
        VFX_CHECK(t, gfx.Items()[sorted[2]].stableOrder == 30u);
        VFX_CHECK(t, (gfx.Instances()[gfx.Items()[sorted[0]].payloadIndex].colorRGBA & 0xFFu) == 11u);
        VFX_CHECK(t, (gfx.Instances()[gfx.Items()[sorted[2]].payloadIndex].colorRGBA & 0xFFu) == 33u);

        // Layer 2 (indices 3..5): Sprite Top (y=10) -> VFX Mid (y=50) -> Sprite Bot (y=90).
        // LocalYSort uses the foot of each item. Check both its original center and the derived sort key.
        constexpr float centers[] = {10.0f, 50.0f, 90.0f};
        for (size_t i = 0u; i < 3u; ++i) {
            const auto& item = gfx.Items()[sorted[i + 3u]];
            const auto& instance = gfx.Instances()[item.payloadIndex];
            VFX_CHECK(t, fabsf(instance.y - centers[i]) < 1e-4f);
            VFX_CHECK(t, fabsf(item.sortY - (centers[i] + 0.5f * fabsf(instance.sy))) < 1e-4f);
        }
    }

    // 2. WorldCameraView + active Graphics2D PushClipRect culling (including DPR=2.0 physical clip & empty clip).
    {
        Unique<camera::Camera2DSystem> camSysPtr = MakeUnique<camera::Camera2DSystem>(alloc);
        VFX_CHECK(t, camSysPtr.Get() != nullptr);
        if (!camSysPtr) return;
        camera::Camera2DSystem& camSys = *camSysPtr;
        camera::ScreenAdapterConfig screenCfg{};
        screenCfg.designWidth = 640.0f;
        screenCfg.designHeight = 360.0f;
        camera::SurfaceMetrics metrics{};
        metrics.logicalWidth = 640u;
        metrics.logicalHeight = 360u;
        metrics.rawDpr = 2.0f;

        VFX_CHECK(t, camSys.RegisterViewport(1u, screenCfg).IsOk());
        VFX_CHECK(t, camSys.CommitSurfaceMetrics(1u, metrics).IsOk());
        camera::Camera2DState cam{};
        cam.position = Vec2(320.0f, 180.0f);
        VFX_CHECK(t, camSys.SetCameraState(1u, cam).IsOk());
        const Result<camera::Camera2DSnapshot> snap = camSys.GetSnapshot(1u);
        VFX_CHECK(t, snap.IsOk());
        camera::CameraViewCache2D viewCache(camSys);
        const Result<camera::CameraView2D> view =
            viewCache.Resolve(snap.Value().Token(), camera::CameraSample::InterpolatedVisual);
        VFX_CHECK(t, view.IsOk());

        VfxSystem vfx;
        QuadOutput quadOut;
        TrailOutput trailOut;
        render::Graphics2D gfx;
        VFX_CHECK(t, vfx.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, quadOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, trailOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, gfx.Initialize(alloc, 64u, 64u, 128u).IsOk());
        VFX_CHECK(t, vfx.RegisterOutput(&quadOut).IsOk() && vfx.RegisterOutput(&trailOut).IsOk());
        vfx.SetActiveWorld(1u);

        EmitterDesc em = MakeBaseEmitter(8100u);
        em.spawnRate = 0.0f;
        em.burstCount = 1u;
        em.bursts[0] = BurstEntry{0.0f, 2u, 1u, 0.0f};
        em.initShape.kind = InitShapeKind::Point;
        em.velocityMin = Vec3(0.0f, 0.0f, 0.0f);
        em.velocityMax = Vec3(0.0f, 0.0f, 0.0f);
        em.radialSpeedMin = 0.0f;
        em.radialSpeedMax = 0.0f;
        em.gravity = Vec3(0.0f, 0.0f, 0.0f);
        em.lifetimeMin = 1.0f;
        em.lifetimeMax = 1.0f;
        em.ribbon.enabled = false;
        em.outputCount = 1u;
        em.outputs[0].texture = rhi::TextureHandle{UINT64_C(0x11)};
        em.outputs[0].sampler = rhi::SamplerHandle{UINT64_C(0x22)};
        em.outputs[0].pipeline = rhi::RenderPipelineHandle{UINT64_C(0x33)};

        const Result<CompiledEmitter> compiled = CompileEmitter(em);
        VFX_CHECK(t, compiled.IsOk());

        // Both emitters are inside the 640x360 world camera:
        // hInClip at world (40, 40) -> physical screen (80, 80) at DPR=2.0.
        // hOutClip at world (300, 200) -> physical screen (600, 400) at DPR=2.0.
        const Result<EffectInstanceHandle> hInClip = vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(40.0f, 40.0f, 0.0f));
        const Result<EffectInstanceHandle> hOutClip = vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(300.0f, 200.0f, 0.0f));
        VFX_CHECK(t, hInClip.IsOk() && hOutClip.IsOk());
        VFX_CHECK(t, vfx.StepFixed(1u, kDt).IsOk());

        // Clip physical rect (0, 0, 200, 200) includes hInClip (80, 80) and excludes hOutClip (600, 400)!
        gfx.BeginFrame();
        VFX_CHECK(t, gfx.PushClipRect(rhi::Rect2D{0, 0, 200u, 200u}).IsOk());
        ExtractionContext dctx{};
        dctx.graphics = &gfx;
        dctx.enableViewportCulling = true;
        dctx.worldCameraView = &view.Value();
        RenderExtractionContext rex{1u, 1u, 1u, &dctx};
        VFX_CHECK(t, vfx.Extract(rex).IsOk());
        VFX_CHECK(t, dctx.quadInstancesSubmitted == 2u);
        VFX_CHECK(t, dctx.outputsCulled == 1u); // hOutClip culled by worldCameraView + PushClipRect intersection!

        // Push a disjoint child clip rect -> empty intersection culls even hInClip!
        dctx.ResetStats();
        VFX_CHECK(t, gfx.PushClipRect(rhi::Rect2D{400, 400, 50u, 50u}).IsOk());
        VFX_CHECK(t, vfx.Extract(rex).IsOk());
        VFX_CHECK(t, dctx.quadInstancesSubmitted == 0u && dctx.outputsCulled == 2u);
        VFX_CHECK(t, gfx.PopClipRect().IsOk() && gfx.PopClipRect().IsOk());
    }
}

// ============================================================================
// G10 / WP-07 C: Two-phase ADR-0018 commit (PrepareFixedStep / CommitPreparedStep /
//                DiscardPreparedStep), single-publish per tick, zero-alloc onCommit,
//                OOM failure non-corruption, and device-recovery idempotence
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_TwoPhaseCommitSinglePublishAndRecovery(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    struct LimitedAllocState {
        HeapAllocator backing;
        size_t maxAllocs = 0u;
        size_t allocCount = 0u;
    };
    auto limAllocFn = [](void* ud, size_t size, size_t align) noexcept -> void* {
        LimitedAllocState* st = static_cast<LimitedAllocState*>(ud);
        if (st->allocCount >= st->maxAllocs) {
            return nullptr;
        }
        ++st->allocCount;
        return st->backing.Context().AllocateRaw(size, align);
    };
    auto limDeallocFn = [](void* ud, void* ptr, size_t size, size_t align) noexcept -> bool {
        LimitedAllocState* st = static_cast<LimitedAllocState*>(ud);
        return st->backing.Context().DeallocateRaw(ptr, size, align);
    };

    // 1. Parity vs direct StepFixed + snapshot isolation before commit + zero-alloc CommitPreparedStep & steady Prepare!
    {
        HeapAllocator trackedHeap;
        const AllocatorContext trackedAlloc = trackedHeap.Context();

        EmitterDesc d = MakeBaseEmitter(9001u);
        d.simulation.maxParticles = 32u;
        d.ribbon.enabled = true;
        const Result<CompiledEmitter> compiled = CompileEmitter(d);
        VFX_CHECK(t, compiled.IsOk());

        VfxSystem sysRef;
        VfxSystem sysTwoPhase;
        VFX_CHECK(t, sysRef.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, sysTwoPhase.Initialize(trackedAlloc, caps, 8u).IsOk());
        sysRef.SetActiveWorld(1u);
        sysTwoPhase.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> hRef = sysRef.SpawnEmitter(compiled.Value(), 1u, Vec3(10.0f, 10.0f, 0.0f));
        const Result<EffectInstanceHandle> hTwo = sysTwoPhase.SpawnEmitter(compiled.Value(), 1u, Vec3(10.0f, 10.0f, 0.0f));
        VFX_CHECK(t, hRef.IsOk() && hTwo.IsOk());

        // Invalid targetTick == 0 rejected.
        VFX_CHECK(t, sysTwoPhase.PrepareFixedStep(0u, kDt).Code() == ErrorCode::InvalidArgument);
        VFX_CHECK(t, !sysTwoPhase.HasPreparedStep() && !sysTwoPhase.HasPublishedStepTick());

        // Run 20 ticks comparing two-phase vs direct StepFixed.
        for (uint64_t tick = 1u; tick <= 20u; ++tick) {
            const Vec3 pos(10.0f + static_cast<float>(tick) * 4.0f, 10.0f + static_cast<float>(tick), 0.0f);
            VFX_CHECK(t, sysRef.SetEffectTransform(hRef.Value(), pos).IsOk());
            VFX_CHECK(t, sysRef.StepFixed(1u, kDt).IsOk());

            const uint64_t liveFpBefore = sysTwoPhase.ComputeStateFingerprint();
            const uint64_t liveTickBefore = sysTwoPhase.SimulationTickCount();
            const uint64_t allocsBeforePrepare = trackedHeap.TotalAllocationCount();

            VFX_CHECK(t, sysTwoPhase.StageEffectTransform(hTwo.Value(), pos).IsOk());
            VFX_CHECK(t, sysTwoPhase.PrepareFixedStep(tick, kDt).IsOk());
            VFX_CHECK(t, sysTwoPhase.HasPreparedStep() && sysTwoPhase.PreparedTargetTick() == tick);

            // Live snapshot MUST be 100% untouched before CommitPreparedStep()!
            VFX_CHECK(t, sysTwoPhase.ComputeStateFingerprint() == liveFpBefore);
            VFX_CHECK(t, sysTwoPhase.SimulationTickCount() == liveTickBefore);

            // External mutations & StepFixed rejected while prepared step is pending.
            VFX_CHECK(t, sysTwoPhase.StepFixed(1u, kDt).Code() == ErrorCode::InvalidState);
            VFX_CHECK(t, sysTwoPhase.SpawnEmitter(compiled.Value(), 1u).Code() == ErrorCode::InvalidState);
            if (tick == 2u) {
                const EffectInstanceHandle h = hTwo.Value();
                const uint32_t next = sysTwoPhase.NextGeneration();
                VFX_CHECK(t, sysTwoPhase.AdvanceGenerationFloor(next + 1u).Code() == ErrorCode::InvalidState);
                VFX_CHECK(t, sysTwoPhase.SetEffectTransform(h, Vec3{}).Code() == ErrorCode::InvalidState);
                VFX_CHECK(t, sysTwoPhase.SetEffectEmitting(h, false).Code() == ErrorCode::InvalidState);
                VFX_CHECK(t, sysTwoPhase.SetInstanceStableOrder(h, 13u).Code() == ErrorCode::InvalidState);
                VFX_CHECK(t, sysTwoPhase.SetInstanceLogicalKey(h, 9u).Code() == ErrorCode::InvalidState);
                VFX_CHECK(t, sysTwoPhase.StopEffect(h).Code() == ErrorCode::InvalidState);
                VFX_CHECK(t, sysTwoPhase.FlushPendingDeathEvents().Code() == ErrorCode::InvalidState);
                sysTwoPhase.ClearAllTrails(1u);
                sysTwoPhase.ShiftOrigin(1u, Vec3(2.0f, 5.0f, 0.0f));
                VFX_CHECK(t, sysTwoPhase.NextGeneration() == next);
                VFX_CHECK(t, !sysTwoPhase.FindInstanceByLogicalKey(1u, 9u).IsValid());
                VFX_CHECK(t, sysTwoPhase.ComputeStateFingerprint() == liveFpBefore);
            }

            // CommitPreparedStep() MUST perform ZERO heap allocations!
            const uint64_t allocsBeforeCommit = trackedHeap.TotalAllocationCount();
            VFX_CHECK(t, sysTwoPhase.CommitPreparedStep());
            VFX_CHECK(t, trackedHeap.TotalAllocationCount() == allocsBeforeCommit);
            VFX_CHECK(t, !sysTwoPhase.HasPreparedStep() && sysTwoPhase.HasPublishedStepTick() &&
                             sysTwoPhase.LastPublishedStepTick() == tick);

            // Duplicate CommitPreparedStep() returns false (single-publish!).
            VFX_CHECK(t, !sysTwoPhase.CommitPreparedStep());

            // Steady-state PrepareFixedStep + CommitPreparedStep (after staging pool warms up on tick 1) = 0 allocs!
            if (tick >= 3u) {
                VFX_CHECK(t, trackedHeap.TotalAllocationCount() == allocsBeforePrepare);
            }

            // Bit-for-bit parity with direct StepFixed!
            VFX_CHECK(t, sysTwoPhase.ComputeStateFingerprint() == sysRef.ComputeStateFingerprint());
        }

        // Duplicate / replayed targetTick rejected with AlreadyExists without corrupting snapshot!
        const uint64_t fpAfter20 = sysTwoPhase.ComputeStateFingerprint();
        VFX_CHECK(t, sysTwoPhase.StageEffectTransform(hTwo.Value(), Vec3{}).IsOk());
        VFX_CHECK(t, sysTwoPhase.StageEffectEmitting(hTwo.Value(), false).IsOk());
        VFX_CHECK(t, sysTwoPhase.PrepareFixedStep(20u, kDt).Code() == ErrorCode::AlreadyExists);
        VFX_CHECK(t, sysTwoPhase.PrepareFixedStep(15u, kDt).Code() == ErrorCode::AlreadyExists);
        VFX_CHECK(t, !sysTwoPhase.HasPreparedStep() && sysTwoPhase.ComputeStateFingerprint() == fpAfter20);
        VFX_CHECK(t, sysRef.StepFixed(1u, kDt).IsOk());
        VFX_CHECK(t, sysTwoPhase.PrepareFixedStep(21u, kDt).IsOk() && sysTwoPhase.CommitPreparedStep());
        VFX_CHECK(t, sysTwoPhase.ComputeStateFingerprint() == sysRef.ComputeStateFingerprint());

        // World switch resets published tick guard cleanly so World 2 can start at tick 1.
        sysTwoPhase.SetActiveWorld(2u, true);
        VFX_CHECK(t, !sysTwoPhase.HasPublishedStepTick() && sysTwoPhase.LastPublishedStepTick() == 0u);
        VFX_CHECK(t, sysTwoPhase.PrepareFixedStep(1u, kDt).IsOk());
        VFX_CHECK(t, sysTwoPhase.CommitPreparedStep());
        VFX_CHECK(t, sysTwoPhase.LastPublishedStepTick() == 1u);

        sysTwoPhase.Shutdown();
        VFX_CHECK(t, trackedHeap.ActiveCount() == 0u && trackedHeap.ActiveBytes() == 0u);
    }

    // 2. DiscardPreparedStep() rollback with cascading sub-emitter child + retry + mid-prepare OOM non-corruption.
    {
        EmitterDesc childDesc = MakeBaseEmitter(9102u);
        childDesc.emitterId = 9102u;
        childDesc.simulation.maxParticles = 4u;
        childDesc.spawnRate = 0.0f;
        childDesc.burstCount = 1u;
        childDesc.bursts[0] = BurstEntry{0.0f, 2u, 1u, 0.0f};
        childDesc.lifetimeMin = 0.5f;
        childDesc.lifetimeMax = 0.5f;
        childDesc.ribbon.enabled = false;

        EmitterDesc parentDesc = MakeBaseEmitter(9101u);
        parentDesc.emitterId = 9101u;
        parentDesc.simulation.maxParticles = 4u;
        parentDesc.spawnRate = 0.0f;
        parentDesc.burstCount = 1u;
        parentDesc.bursts[0] = BurstEntry{0.0f, 1u, 1u, 0.0f};
        parentDesc.lifetimeMin = kDt * 0.5f; // Dies on tick 2 -> spawns cascade child!
        parentDesc.lifetimeMax = kDt * 0.5f;
        parentDesc.ribbon.enabled = false;
        parentDesc.deathSubEmitterKey = 9102u;

        const Result<CompiledEmitter> cChild = CompileEmitter(childDesc);
        const Result<CompiledEmitter> cParent = CompileEmitter(parentDesc);
        VFX_CHECK(t, cChild.IsOk() && cParent.IsOk());

        VfxSystem sys;
        VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, sys.RegisterDeathSubEmitter(9102u, cChild.Value()).IsOk());
        sys.SetActiveWorld(1u);
        const Result<EffectInstanceHandle> hP = sys.SpawnEmitter(cParent.Value(), 1u, Vec3(5.0f, 5.0f, 0.0f));
        VFX_CHECK(t, hP.IsOk());

        // Tick 1 spawns parent particle.
        VFX_CHECK(t, sys.PrepareFixedStep(1u, kDt).IsOk() && sys.CommitPreparedStep());
        const uint64_t fpBeforeDeathTick = sys.ComputeStateFingerprint();
        const uint32_t activeBeforeDeathTick = sys.ActiveInstanceCount();
        VFX_CHECK(t, activeBeforeDeathTick == 1u);

        // Tick 2 kills parent particle and spawns cascade child in staging, then we DISCARD!
        VFX_CHECK(t, sys.PrepareFixedStep(2u, kDt).IsOk());
        VFX_CHECK(t, sys.ActiveInstanceCount() == activeBeforeDeathTick); // Live untouched!
        sys.DiscardPreparedStep();
        VFX_CHECK(t, !sys.HasPreparedStep());
        VFX_CHECK(t, sys.ComputeStateFingerprint() == fpBeforeDeathTick);
        VFX_CHECK(t, sys.ActiveInstanceCount() == activeBeforeDeathTick);

        // Retry tick 2 and commit -> cascade child is now cleanly live!
        VFX_CHECK(t, sys.PrepareFixedStep(2u, kDt).IsOk() && sys.CommitPreparedStep());
        VFX_CHECK(t, sys.ActiveInstanceCount() == 2u);
    }

    // 3. OOM during PrepareFixedStep() staging clone leaves live snapshot 100% untouched & leaks 0 bytes.
    {
        LimitedAllocState lim{};
        lim.maxAllocs = 1000u;
        AllocatorContext limCtx{};
        limCtx.state = &lim;
        limCtx.allocate = limAllocFn;
        limCtx.deallocate = limDeallocFn;
        limCtx.instanceId = NextAllocatorInstanceId();

        EmitterDesc d = MakeBaseEmitter(9201u);
        const Result<CompiledEmitter> compiled = CompileEmitter(d);
        VFX_CHECK(t, compiled.IsOk());

        {
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(limCtx, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(compiled.Value(), 1u);
            VFX_CHECK(t, h.IsOk());
            VFX_CHECK(t, sys.StepFixed(2u, kDt).IsOk());
            const uint64_t fpBeforeOom = sys.ComputeStateFingerprint();

            // Clamp allocator so staging clone fails with OutOfMemory partway through!
            lim.maxAllocs = lim.allocCount + 1u;
            const Result<void> oomPrep = sys.PrepareFixedStep(3u, kDt);
            VFX_CHECK(t, oomPrep.Code() == ErrorCode::OutOfMemory);
            VFX_CHECK(t, !sys.HasPreparedStep());
            VFX_CHECK(t, sys.ComputeStateFingerprint() == fpBeforeOom);

            // Lift limit -> recovery PrepareFixedStep(3u, kDt) + CommitPreparedStep() succeeds!
            lim.maxAllocs = lim.allocCount + 1000u;
            VFX_CHECK(t, sys.PrepareFixedStep(3u, kDt).IsOk() && sys.CommitPreparedStep());
        }
        VFX_CHECK(t, lim.backing.ActiveCount() == 0u && lim.backing.ActiveBytes() == 0u);
    }

    // 4. Device recovery combined with two-phase single-publish:
    //    neither drops active particles nor duplicates emissions on tick replay!
    {
        VfxSystem vfx;
        runtime2d::CanvasQuadOutput2D quadOut;
        runtime2d::CanvasTrailOutput2D trailOut;
        runtime2d::VfxOutputResourceSet resSet;
        render::Graphics2D gfx;
        VFX_CHECK(t, vfx.Initialize(alloc, caps, 8u).IsOk());
        VFX_CHECK(t, quadOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, trailOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, resSet.Initialize(alloc, 1u).IsOk());
        VFX_CHECK(t, gfx.Initialize(alloc, 64u, 64u, 128u).IsOk());
        VFX_CHECK(t, vfx.RegisterOutput(&quadOut).IsOk() && vfx.RegisterOutput(&trailOut).IsOk());
        vfx.SetActiveWorld(1u);

        EmitterDesc em = MakeBaseEmitter(9301u);
        em.lifetimeMin = 1.0f;
        em.lifetimeMax = 1.0f;
        em.spawnRate = 60.0f;
        em.burstCount = 1u;
        em.bursts[0] = BurstEntry{0.0f, 4u, 1u, 0.0f};
        em.ribbon.enabled = true;
        em.ribbon.pointLifetime = 1.0f;
        const Result<CompiledEmitter> compiled = CompileEmitter(em);
        VFX_CHECK(t, compiled.IsOk());
        const Result<EffectInstanceHandle> h = vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(20.0f, 20.0f, 0.0f));
        VFX_CHECK(t, h.IsOk());

        for (uint64_t tick = 1u; tick <= 6u; ++tick) {
            VFX_CHECK(t, vfx.StageEffectTransform(h.Value(), Vec3(20.0f + static_cast<float>(tick) * 4.0f, 20.0f, 0.0f))
                             .IsOk());
            VFX_CHECK(t, vfx.PrepareFixedStep(tick, kDt).IsOk() && vfx.CommitPreparedStep());
        }
        const ParticleBufferSoA* pb = vfx.TryGetParticleBuffer(h.Value(), 0u);
        VFX_CHECK(t, pb != nullptr && pb->aliveCount == 10u);
        const uint64_t spawnedBeforeLoss = pb->totalSpawned;

        // Device lost: emission suspended, active particles kept, replaying committed tick 6 rejected!
        resSet.MarkDeviceLost(&vfx);
        VFX_CHECK(t, vfx.PrepareFixedStep(6u, kDt).Code() == ErrorCode::AlreadyExists);
        VFX_CHECK(t, vfx.PrepareFixedStep(7u, kDt).IsOk() && vfx.CommitPreparedStep());
        pb = vfx.TryGetParticleBuffer(h.Value(), 0u);
        VFX_CHECK(t, pb != nullptr && pb->totalSpawned == spawnedBeforeLoss && pb->aliveCount == 10u);

        // Rebuild & restore at frame boundary -> active particles survive and tick 8 emits exactly 1 new particle!
        auto okTex = [](void*, StringView, OutputType) noexcept { return Result<rhi::TextureHandle>::Success(rhi::TextureHandle{UINT64_C(0x0002000000000001)}); };
        auto okSamp = [](void*, StringView, OutputType) noexcept { return Result<rhi::SamplerHandle>::Success(rhi::SamplerHandle{UINT64_C(0x0002000000000002)}); };
        auto okPipe = [](void*, StringView, OutputType) noexcept { return Result<rhi::RenderPipelineHandle>::Success(rhi::RenderPipelineHandle{UINT64_C(0x0002000000000003)}); };
        runtime2d::VfxOutputFallbackKeys fb{};
        (void)fb.textureKey.TrySet(StringView("t"));
        (void)fb.samplerKey.TrySet(StringView("s"));
        (void)fb.instancedPipelineKey.TrySet(StringView("p1"));
        (void)fb.meshPipelineKey.TrySet(StringView("p2"));
        runtime2d::VfxOutputDeviceResolver resolver{nullptr, okTex, okSamp, okPipe};

        VFX_CHECK(t, resSet.StageRebuild(2u, fb, Span<const runtime2d::VfxOutputBindingSpec>(), resolver).IsOk());
        VFX_CHECK(t, resSet.CommitRebuildAtFrameBoundary(&vfx).IsOk());

        gfx.BeginFrame();
        runtime2d::VfxCanvasExtractionContext dctx{};
        dctx.graphics = &gfx;
        dctx.outputSet = &resSet;
        dctx.enableViewportCulling = false;
        RenderExtractionContext rex{1u, 1u, 2u, &dctx};
        VFX_CHECK(t, vfx.Extract(rex).IsOk());
        VFX_CHECK(t, dctx.quadInstancesSubmitted == 10u);

        // Replaying tick 7 still rejected; tick 8 emits cleanly without duplication.
        VFX_CHECK(t, vfx.PrepareFixedStep(7u, kDt).Code() == ErrorCode::AlreadyExists);
        VFX_CHECK(t, vfx.PrepareFixedStep(8u, kDt).IsOk() && vfx.CommitPreparedStep());
        pb = vfx.TryGetParticleBuffer(h.Value(), 0u);
        VFX_CHECK(t, pb != nullptr && pb->totalSpawned == spawnedBeforeLoss + 1u && pb->aliveCount == 11u);
    }
}

// ============================================================================
// R7 Stress Hardening A: Active-emitter destruction lifecycle & Stop/Restart
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_LifecycleAndStopRestart(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. Destroy active multi-emitter instance while particles & ribbons are live:
    //    no memory leak, handle immediately invalid across all APIs, sibling emitters unaffected,
    //    slot reuse bumps generation so stale handle cannot touch the recycled slot.
    {
        nova::HeapAllocator scopedHeap;
        const AllocatorContext scopedAlloc = scopedHeap.Context();
        {
            EmitterDesc dA = MakeBaseEmitter(UINT64_C(0x10101010A1A1A1A1));
            dA.emitterId = 8101u;
            dA.lifetimeMin = 0.5f;
            dA.lifetimeMax = 0.8f;
            dA.ribbon.enabled = true;
            dA.ribbon.pointLifetime = 0.5f;

            EmitterDesc dB0 = MakeBaseEmitter(UINT64_C(0x20202020B2B2B2B2));
            dB0.emitterId = 8102u;
            dB0.simulation.maxParticles = 48u;
            dB0.lifetimeMin = 0.5f;
            dB0.lifetimeMax = 0.8f;
            dB0.ribbon.enabled = true;
            dB0.ribbon.pointLifetime = 0.5f;

            EmitterDesc dB1 = dB0;
            dB1.emitterId = 8103u;
            dB1.simulation.seed = UINT64_C(0x21212121B3B3B3B3);
            dB1.initShape.kind = InitShapeKind::Box;
            dB1.initShape.halfExtents = Vec2(8.0f, 4.0f);

            EmitterDesc dC = MakeBaseEmitter(UINT64_C(0x30303030C3C3C3C3));
            dC.emitterId = 8104u;
            dC.lifetimeMin = 0.5f;
            dC.lifetimeMax = 0.8f;
            dC.ribbon.enabled = true;
            dC.ribbon.pointLifetime = 0.5f;

            const Result<CompiledEmitter> cA = CompileEmitter(dA);
            const Result<CompiledEmitter> cC = CompileEmitter(dC);
            VFX_CHECK(t, cA.IsOk() && cC.IsOk());

            EmitterDesc bPair[2] = {dB0, dB1};
            EffectAssetDesc bAssetDesc{UINT64_C(0x810B), Span<const EmitterDesc>(bPair, 2u)};
            Result<CompiledEffectAsset> cB = CompileEffectAsset(bAssetDesc, scopedAlloc);
            VFX_CHECK(t, cB.IsOk());

            VfxSystem sys;
            VfxSystem ctrlSys;
            VFX_CHECK(t, sys.Initialize(scopedAlloc, caps, 8u).IsOk());
            VFX_CHECK(t, ctrlSys.Initialize(alloc, caps, 8u).IsOk());
            sys.SetActiveWorld(1u);
            ctrlSys.SetActiveWorld(1u);

            const Result<EffectInstanceHandle> hA = sys.SpawnEmitter(cA.Value(), 1u, Vec3(10.0f, 10.0f, 0.0f));
            const Result<EffectInstanceHandle> hB = sys.SpawnEffect(cB.Value(), 1u, Vec3(100.0f, 50.0f, 0.0f));
            const Result<EffectInstanceHandle> hC = sys.SpawnEmitter(cC.Value(), 1u, Vec3(200.0f, 90.0f, 0.0f));
            VFX_CHECK(t, hA.IsOk() && hB.IsOk() && hC.IsOk());

            const Result<EffectInstanceHandle> ctrlA = ctrlSys.SpawnEmitter(cA.Value(), 1u, Vec3(10.0f, 10.0f, 0.0f));
            const Result<EffectInstanceHandle> ctrlC = ctrlSys.SpawnEmitter(cC.Value(), 1u, Vec3(200.0f, 90.0f, 0.0f));
            VFX_CHECK(t, ctrlA.IsOk() && ctrlC.IsOk());

            VfxInstanceOverrides bOv{};
            bOv.tintColorRGBA = PackRGBA8(255u, 120u, 80u, 255u);
            bOv.uniformScale = 1.5f;
            VFX_CHECK(t, sys.SetEffectOverrides(hB.Value(), bOv).IsOk());

            for (uint32_t step = 1u; step <= 6u; ++step) {
                const float s = static_cast<float>(step);
                VFX_CHECK(t, sys.SetEffectTransform(hA.Value(), Vec3(10.0f + s * 4.0f, 10.0f + s, 0.0f)).IsOk());
                VFX_CHECK(t, sys.SetEffectTransform(hB.Value(), Vec3(100.0f + s * 5.0f, 50.0f - s * 2.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.SetEffectTransform(hC.Value(), Vec3(200.0f - s * 3.0f, 90.0f + s * 2.0f, 0.0f)).IsOk());
                VFX_CHECK(t, ctrlSys.SetEffectTransform(ctrlA.Value(), Vec3(10.0f + s * 4.0f, 10.0f + s, 0.0f)).IsOk());
                VFX_CHECK(t, ctrlSys.SetEffectTransform(ctrlC.Value(), Vec3(200.0f - s * 3.0f, 90.0f + s * 2.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
                VFX_CHECK(t, ctrlSys.StepFixed(1u, kDt).IsOk());
            }

            const ParticleBufferSoA* bufB0 = sys.TryGetParticleBuffer(hB.Value(), 0u);
            const ParticleBufferSoA* bufB1 = sys.TryGetParticleBuffer(hB.Value(), 1u);
            const RibbonTrailBuffer* trailB0 = sys.TryGetRibbonTrail(hB.Value(), 0u);
            const RibbonTrailBuffer* trailB1 = sys.TryGetRibbonTrail(hB.Value(), 1u);
            VFX_CHECK(t, bufB0 != nullptr && bufB0->aliveCount > 0u);
            VFX_CHECK(t, bufB1 != nullptr && bufB1->aliveCount > 0u);
            VFX_CHECK(t, trailB0 != nullptr && trailB0->points.Size() >= 2u);
            VFX_CHECK(t, trailB1 != nullptr && trailB1->points.Size() >= 2u);
            VFX_CHECK(t, sys.ActiveInstanceCount() == 3u);

            const ParticleBufferSoA* bufABefore = sys.TryGetParticleBuffer(hA.Value(), 0u);
            const ParticleBufferSoA* bufCBefore = sys.TryGetParticleBuffer(hC.Value(), 0u);
            const RibbonTrailBuffer* trailABefore = sys.TryGetRibbonTrail(hA.Value(), 0u);
            const RibbonTrailBuffer* trailCBefore = sys.TryGetRibbonTrail(hC.Value(), 0u);
            VFX_CHECK(t, bufABefore != nullptr && bufCBefore != nullptr);
            VFX_CHECK(t, trailABefore != nullptr && trailCBefore != nullptr);
            const uint64_t fpABufBefore = bufABefore->ComputeFingerprint();
            const uint64_t fpATrailBefore = trailABefore->ComputeFingerprint();
            const uint64_t fpCBufBefore = bufCBefore->ComputeFingerprint();
            const uint64_t fpCTrailBefore = trailCBefore->ComputeFingerprint();
            const uint32_t aliveABefore = bufABefore->aliveCount;
            const uint32_t aliveCBefore = bufCBefore->aliveCount;

            const size_t heapBytesBefore = scopedHeap.ActiveBytes();
            const size_t heapCountBefore = scopedHeap.ActiveCount();

            // Destroy B while both child emitters have active particles and ribbons.
            VFX_CHECK(t, sys.DestroyEffect(hB.Value()).IsOk());
            VFX_CHECK(t, sys.ActiveInstanceCount() == 2u);
            VFX_CHECK(t, scopedHeap.ActiveBytes() < heapBytesBefore);
            VFX_CHECK(t, scopedHeap.ActiveCount() < heapCountBefore);

            // Destroyed handle is immediately invalid across every query and mutation API.
            VFX_CHECK(t, !sys.IsAlive(hB.Value()));
            VFX_CHECK(t, sys.TryGetParticleBuffer(hB.Value(), 0u) == nullptr);
            VFX_CHECK(t, sys.TryGetParticleBuffer(hB.Value(), 1u) == nullptr);
            VFX_CHECK(t, sys.TryGetRibbonTrail(hB.Value(), 0u) == nullptr);
            VFX_CHECK(t, sys.TryGetRibbonTrail(hB.Value(), 1u) == nullptr);
            VFX_CHECK(t, sys.DestroyEffect(hB.Value()).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.StopEffect(hB.Value(), true).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.SetEffectEmitting(hB.Value(), true).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.SetEffectTransform(hB.Value(), Vec3(1.0f, 2.0f, 0.0f)).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.TriggerEffectBurst(hB.Value(), 2u).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.SetEffectOverrides(hB.Value(), VfxInstanceOverrides{}).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.GetEffectOverrides(hB.Value()).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.QueryInstanceTelemetry(hB.Value()).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.TryGetEmitterWorldBounds(hB.Value(), 0u).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.ReplaceEmitter(hB.Value(), cA.Value()).Code() == ErrorCode::InvalidHandle);

            // Surviving siblings A and C are completely untouched.
            VFX_CHECK(t, sys.IsAlive(hA.Value()) && sys.IsAlive(hC.Value()));
            const ParticleBufferSoA* bufAAfter = sys.TryGetParticleBuffer(hA.Value(), 0u);
            const ParticleBufferSoA* bufCAfter = sys.TryGetParticleBuffer(hC.Value(), 0u);
            const RibbonTrailBuffer* trailAAfter = sys.TryGetRibbonTrail(hA.Value(), 0u);
            const RibbonTrailBuffer* trailCAfter = sys.TryGetRibbonTrail(hC.Value(), 0u);
            VFX_CHECK(t, bufAAfter != nullptr && bufAAfter->aliveCount == aliveABefore &&
                             bufAAfter->ComputeFingerprint() == fpABufBefore);
            VFX_CHECK(t, trailAAfter != nullptr && trailAAfter->ComputeFingerprint() == fpATrailBefore);
            VFX_CHECK(t, bufCAfter != nullptr && bufCAfter->aliveCount == aliveCBefore &&
                             bufCAfter->ComputeFingerprint() == fpCBufBefore);
            VFX_CHECK(t, trailCAfter != nullptr && trailCAfter->ComputeFingerprint() == fpCTrailBefore);

            // Continue stepping 6 more ticks: A and C remain bit-identical to the clean control system!
            for (uint32_t step = 7u; step <= 12u; ++step) {
                const float s = static_cast<float>(step);
                VFX_CHECK(t, sys.SetEffectTransform(hA.Value(), Vec3(10.0f + s * 4.0f, 10.0f + s, 0.0f)).IsOk());
                VFX_CHECK(t, sys.SetEffectTransform(hC.Value(), Vec3(200.0f - s * 3.0f, 90.0f + s * 2.0f, 0.0f)).IsOk());
                VFX_CHECK(t, ctrlSys.SetEffectTransform(ctrlA.Value(), Vec3(10.0f + s * 4.0f, 10.0f + s, 0.0f)).IsOk());
                VFX_CHECK(t, ctrlSys.SetEffectTransform(ctrlC.Value(), Vec3(200.0f - s * 3.0f, 90.0f + s * 2.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
                VFX_CHECK(t, ctrlSys.StepFixed(1u, kDt).IsOk());
            }
            VFX_CHECK(t, sys.TryGetParticleBuffer(hA.Value(), 0u)->ComputeFingerprint() ==
                             ctrlSys.TryGetParticleBuffer(ctrlA.Value(), 0u)->ComputeFingerprint());
            VFX_CHECK(t, sys.TryGetRibbonTrail(hA.Value(), 0u)->ComputeFingerprint() ==
                             ctrlSys.TryGetRibbonTrail(ctrlA.Value(), 0u)->ComputeFingerprint());
            VFX_CHECK(t, sys.TryGetParticleBuffer(hC.Value(), 0u)->ComputeFingerprint() ==
                             ctrlSys.TryGetParticleBuffer(ctrlC.Value(), 0u)->ComputeFingerprint());
            VFX_CHECK(t, sys.TryGetRibbonTrail(hC.Value(), 0u)->ComputeFingerprint() ==
                             ctrlSys.TryGetRibbonTrail(ctrlC.Value(), 0u)->ComputeFingerprint());

            // Spawning a new instance reuses B's slot index with a strictly newer generation; stale hB cannot touch it.
            const Result<EffectInstanceHandle> hD = sys.SpawnEmitter(cA.Value(), 1u, Vec3(300.0f, 300.0f, 0.0f));
            VFX_CHECK(t, hD.IsOk());
            VFX_CHECK(t, hD.Value().index == hB.Value().index && hD.Value().generation > hB.Value().generation);
            VFX_CHECK(t, sys.IsAlive(hD.Value()) && !sys.IsAlive(hB.Value()));
            VFX_CHECK(t, sys.DestroyEffect(hB.Value()).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.StopEffect(hB.Value(), true).Code() == ErrorCode::InvalidHandle);
            VFX_CHECK(t, sys.IsAlive(hD.Value()));
        }
        // Scoped allocator must reach zero active allocations and zero invalid/cross-context frees.
        VFX_CHECK(t, scopedHeap.ActiveCount() == 0u && scopedHeap.ActiveBytes() == 0u &&
                         scopedHeap.InvalidDeallocationCount() == 0u &&
                         scopedHeap.CrossContextDeallocationCount() == 0u);
    }

    // 2. Stop / Restart:
    //    (a) Hard stop (StopEffect(h, true)) clears particles/trails/bounds, pauses cleanly,
    //        and deterministic re-emission on SetEffectEmitting(h, true) matches across two systems.
    //    (b) Soft stop (StopEffect(h, false)) drains existing particles/trails to zero without spawning,
    //        then resumes cleanly.
    //    (c) Full state reset via StopEffect(h, true) + ReplaceEmitter + SetEffectEmitting
    //        (and DestroyEffect + SpawnEmitter) replays from tick 0 bit-identically.
    {
        EmitterDesc d = MakeBaseEmitter(UINT64_C(0x5709AE57A4700001));
        d.simulation.maxParticles = 32u;
        d.spawnRate = 120.0f; // 2/tick at 60 Hz
        d.burstCount = 1u;
        d.bursts[0] = BurstEntry{0.0f, 4u, 1u, 0.0f};
        d.lifetimeMin = 0.08f;
        d.lifetimeMax = 0.12f;
        d.ribbon.enabled = true;
        d.ribbon.pointLifetime = 0.12f;
        d.ribbon.minVertexDistance = 1.0f;
        const Result<CompiledEmitter> ce = CompileEmitter(d);
        VFX_CHECK(t, ce.IsOk());

        // (a) Hard stop + restart parity across two independent systems.
        VfxSystem s1;
        VfxSystem s2;
        VFX_CHECK(t, s1.Initialize(alloc, caps, 8u).IsOk() && s2.Initialize(alloc, caps, 8u).IsOk());
        s1.SetActiveWorld(1u);
        s2.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> h1 = s1.SpawnEmitter(ce.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
        const Result<EffectInstanceHandle> h2 = s2.SpawnEmitter(ce.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
        VFX_CHECK(t, h1.IsOk() && h2.IsOk());

        for (uint32_t step = 1u; step <= 5u; ++step) {
            const Vec3 pos(static_cast<float>(step) * 5.0f, static_cast<float>(step) * 2.0f, 0.0f);
            VFX_CHECK(t, s1.SetEffectTransform(h1.Value(), pos).IsOk());
            VFX_CHECK(t, s2.SetEffectTransform(h2.Value(), pos).IsOk());
            VFX_CHECK(t, s1.StepFixed(1u, kDt).IsOk() && s2.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, s1.ComputeStateFingerprint() == s2.ComputeStateFingerprint());
        }
        const ParticleBufferSoA* b1 = s1.TryGetParticleBuffer(h1.Value(), 0u);
        const RibbonTrailBuffer* r1 = s1.TryGetRibbonTrail(h1.Value(), 0u);
        VFX_CHECK(t, b1 != nullptr && b1->aliveCount > 0u && r1 != nullptr && r1->points.Size() >= 2u);
        const uint64_t spawnedBeforeStop = b1->totalSpawned;

        // Hard stop clears active particles, ribbon points, anchor, and bounds.
        VFX_CHECK(t, s1.StopEffect(h1.Value(), true).IsOk() && s2.StopEffect(h2.Value(), true).IsOk());
        const Result<VfxInstanceTelemetry> telStopped = s1.QueryInstanceTelemetry(h1.Value());
        const Result<EmitterBounds2D> boundsStopped = s1.TryGetEmitterWorldBounds(h1.Value(), 0u);
        VFX_CHECK(t, telStopped.IsOk() && !telStopped.Value().emitting && telStopped.Value().aliveParticles == 0u &&
                         telStopped.Value().activeTrailPoints == 0u);
        VFX_CHECK(t, boundsStopped.IsOk() && !boundsStopped.Value().hasGeometry);
        VFX_CHECK(t, b1->aliveCount == 0u && r1->points.IsEmpty() && !r1->hasLastAnchor);

        // Stepping while stopped produces zero new particles or ribbon points.
        for (uint32_t step = 0u; step < 4u; ++step) {
            VFX_CHECK(t, s1.StepFixed(1u, kDt).IsOk() && s2.StepFixed(1u, kDt).IsOk());
        }
        VFX_CHECK(t, b1->aliveCount == 0u && b1->totalSpawned == spawnedBeforeStop && r1->points.IsEmpty());
        VFX_CHECK(t, s1.ComputeStateFingerprint() == s2.ComputeStateFingerprint());

        // Restart emission: re-emits deterministically across both systems.
        VFX_CHECK(t, s1.SetEffectEmitting(h1.Value(), true).IsOk() && s2.SetEffectEmitting(h2.Value(), true).IsOk());
        for (uint32_t step = 1u; step <= 6u; ++step) {
            const Vec3 pos(100.0f + static_cast<float>(step) * 5.0f, 20.0f, 0.0f);
            VFX_CHECK(t, s1.SetEffectTransform(h1.Value(), pos).IsOk());
            VFX_CHECK(t, s2.SetEffectTransform(h2.Value(), pos).IsOk());
            VFX_CHECK(t, s1.StepFixed(1u, kDt).IsOk() && s2.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, s1.ComputeStateFingerprint() == s2.ComputeStateFingerprint());
        }
        VFX_CHECK(t, b1->aliveCount > 0u && b1->totalSpawned > spawnedBeforeStop && r1->points.Size() >= 2u);

        // (b) Soft stop (clearParticlesAndTrails = false): existing particles/ribbon drain to 0, then restart works.
        const uint64_t spawnedBeforeSoftStop = b1->totalSpawned;
        const uint32_t aliveBeforeSoftStop = b1->aliveCount;
        const size_t trailBeforeSoftStop = r1->points.Size();
        VFX_CHECK(t, s1.StopEffect(h1.Value(), false).IsOk());
        VFX_CHECK(t, b1->aliveCount == aliveBeforeSoftStop && r1->points.Size() == trailBeforeSoftStop);
        VFX_CHECK(t, s1.StepFixed(16u, kDt).IsOk()); // 16/60 = 0.267s > 0.12s max particle & ribbon lifetime
        VFX_CHECK(t, b1->aliveCount == 0u && r1->points.IsEmpty() && b1->totalSpawned == spawnedBeforeSoftStop);
        VFX_CHECK(t, s1.SetEffectEmitting(h1.Value(), true).IsOk());
        for (uint32_t step = 1u; step <= 3u; ++step) {
            VFX_CHECK(t, s1.SetEffectTransform(h1.Value(), Vec3(200.0f + static_cast<float>(step) * 4.0f, 0.0f, 0.0f))
                             .IsOk());
            VFX_CHECK(t, s1.StepFixed(1u, kDt).IsOk());
        }
        VFX_CHECK(t, b1->aliveCount > 0u && b1->totalSpawned > spawnedBeforeSoftStop && r1->points.Size() >= 2u);

        // (c) Full state reset (Stop + ReplaceEmitter + SetEffectEmitting, and Destroy + Spawn) replays bit-identically
        //     to a fresh emitter from tick 0.
        VfxSystem replaySys;
        VFX_CHECK(t, replaySys.Initialize(alloc, caps, 4u).IsOk());
        replaySys.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> hFresh = replaySys.SpawnEmitter(ce.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
        VFX_CHECK(t, hFresh.IsOk());
        for (uint32_t step = 1u; step <= 6u; ++step) {
            VFX_CHECK(t, replaySys.SetEffectTransform(hFresh.Value(), Vec3(static_cast<float>(step) * 6.0f, 3.0f, 0.0f))
                             .IsOk());
            VFX_CHECK(t, replaySys.StepFixed(1u, kDt).IsOk());
        }
        const ParticleBufferSoA* freshBuf = replaySys.TryGetParticleBuffer(hFresh.Value(), 0u);
        const RibbonTrailBuffer* freshTrail = replaySys.TryGetRibbonTrail(hFresh.Value(), 0u);
        VFX_CHECK(t, freshBuf != nullptr && freshTrail != nullptr && freshBuf->aliveCount > 0u);
        const uint64_t freshBufFp = freshBuf->ComputeFingerprint();
        const uint64_t freshTrailFp = freshTrail->ComputeFingerprint();
        const uint64_t freshSpawned = freshBuf->totalSpawned;
        const uint32_t freshAlive = freshBuf->aliveCount;

        // Reset in-place via StopEffect(true) + ReplaceEmitter + SetEffectEmitting(true) + restore initial transform.
        VFX_CHECK(t, replaySys.StopEffect(hFresh.Value(), true).IsOk());
        const Result<EffectInstanceHandle> hReplaced = replaySys.ReplaceEmitter(hFresh.Value(), ce.Value());
        VFX_CHECK(t, hReplaced.IsOk());
        VFX_CHECK(t, !replaySys.IsAlive(hFresh.Value()) && replaySys.IsAlive(hReplaced.Value()));
        VFX_CHECK(t, hReplaced.Value().index == hFresh.Value().index &&
                         hReplaced.Value().generation > hFresh.Value().generation);
        const ParticleBufferSoA* repBuf = replaySys.TryGetParticleBuffer(hReplaced.Value(), 0u);
        const RibbonTrailBuffer* repTrail = replaySys.TryGetRibbonTrail(hReplaced.Value(), 0u);
        VFX_CHECK(t, repBuf != nullptr && repBuf->aliveCount == 0u && repBuf->totalSpawned == 0u &&
                         repBuf->droppedSpawns == 0u);
        VFX_CHECK(t, repTrail != nullptr && repTrail->points.IsEmpty());
        VFX_CHECK(t, replaySys.SetEffectEmitting(hReplaced.Value(), true).IsOk());
        VFX_CHECK(t, replaySys.SetEffectTransform(hReplaced.Value(), Vec3(0.0f, 0.0f, 0.0f)).IsOk());

        for (uint32_t step = 1u; step <= 6u; ++step) {
            VFX_CHECK(t, replaySys
                             .SetEffectTransform(hReplaced.Value(), Vec3(static_cast<float>(step) * 6.0f, 3.0f, 0.0f))
                             .IsOk());
            VFX_CHECK(t, replaySys.StepFixed(1u, kDt).IsOk());
        }
        VFX_CHECK(t, repBuf->aliveCount == freshAlive && repBuf->totalSpawned == freshSpawned);
        VFX_CHECK(t, repBuf->ComputeFingerprint() == freshBufFp);
        VFX_CHECK(t, repTrail->ComputeFingerprint() == freshTrailFp);

        // Reset via DestroyEffect + SpawnEmitter also replays bit-identically.
        VFX_CHECK(t, replaySys.DestroyEffect(hReplaced.Value()).IsOk());
        const Result<EffectInstanceHandle> hRespawned = replaySys.SpawnEmitter(ce.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
        VFX_CHECK(t, hRespawned.IsOk());
        for (uint32_t step = 1u; step <= 6u; ++step) {
            VFX_CHECK(t, replaySys
                             .SetEffectTransform(hRespawned.Value(), Vec3(static_cast<float>(step) * 6.0f, 3.0f, 0.0f))
                             .IsOk());
            VFX_CHECK(t, replaySys.StepFixed(1u, kDt).IsOk());
        }
        VFX_CHECK(t, replaySys.TryGetParticleBuffer(hRespawned.Value(), 0u)->ComputeFingerprint() == freshBufFp);
        VFX_CHECK(t, replaySys.TryGetRibbonTrail(hRespawned.Value(), 0u)->ComputeFingerprint() == freshTrailFp);

#if defined(NOVA_VFX2D_EXPECT_DEFECT_STOP_PENDING_BURST) && NOVA_VFX2D_EXPECT_DEFECT_STOP_PENDING_BURST
        // Defect check (engine/vfx/vfx_system.cpp:1351-1370):
        // StopEffect(h, true) clears particles/trails/bounds but does NOT clear slot->overrides.pendingBurstCount.
        // If a burst was queued before StopEffect(h, true) and emission is re-enabled before any step runs,
        // the stale pre-stop pendingBurstCount fires on the next StepFixed.
        {
            EmitterDesc burstOnly = d;
            burstOnly.spawnRate = 0.0f;
            burstOnly.burstCount = 0u;
            burstOnly.ribbon.enabled = false;
            const Result<CompiledEmitter> cBurstOnly = CompileEmitter(burstOnly);
            VFX_CHECK(t, cBurstOnly.IsOk());
            VfxSystem defSys;
            VFX_CHECK(t, defSys.Initialize(alloc, caps, 4u).IsOk());
            defSys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> hDef = defSys.SpawnEmitter(cBurstOnly.Value(), 1u);
            VFX_CHECK(t, hDef.IsOk());
            VFX_CHECK(t, defSys.TriggerEffectBurst(hDef.Value(), 5u).IsOk());
            VFX_CHECK(t, defSys.StopEffect(hDef.Value(), true).IsOk());
            VFX_CHECK(t, defSys.SetEffectEmitting(hDef.Value(), true).IsOk());
            VFX_CHECK(t, defSys.StepFixed(1u, kDt).IsOk());
            const ParticleBufferSoA* defBuf = defSys.TryGetParticleBuffer(hDef.Value(), 0u);
            VFX_CHECK(t, defBuf != nullptr && defBuf->totalSpawned == 0u && defBuf->aliveCount == 0u);
        }
#endif
    }
}

// ============================================================================
// R7 Stress Hardening B: Capacity-exact particles & Ribbon/Trail teleport continuity
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_CapacityExactAndTeleportRibbon(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    // 1. Capacity-exact particles: spawn exactly maxParticles (0 drops), then +1 (1 drop, no overflow, no realloc).
    {
        const uint32_t kCapacities[3] = {1u, 5u, 32u};
        for (uint32_t ci = 0u; ci < 3u; ++ci) {
            const uint32_t cap = kCapacities[ci];
            EmitterDesc d = MakeBaseEmitter(UINT64_C(0xCA9AC17000000000) + static_cast<uint64_t>(cap));
            d.simulation.maxParticles = cap;
            d.spawnRate = 0.0f;
            d.burstCount = 0u;
            d.lifetimeMin = 0.25f;
            d.lifetimeMax = 0.25f;
            d.ribbon.enabled = false;
            const Result<CompiledEmitter> ce = CompileEmitter(d);
            VFX_CHECK(t, ce.IsOk());

            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(ce.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());

            const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(h.Value(), 0u);
            VFX_CHECK(t, buf != nullptr && buf->capacity == cap && buf->aliveCount == 0u);
            const uint64_t posGen = buf->positions.StorageGeneration();
            const uint64_t ageGen = buf->ages.StorageGeneration();
            const uint64_t lifeGen = buf->lifetimes.StorageGeneration();

            // Spawn exact capacity.
            VFX_CHECK(t, sys.TriggerEffectBurst(h.Value(), cap).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, buf->aliveCount == cap && buf->totalSpawned == cap && buf->droppedSpawns == 0u);
            VFX_CHECK(t, buf->positions.Size() == cap && buf->ages.Size() == cap && buf->lifetimes.Size() == cap);
            VFX_CHECK(t, sys.LastStepCost().spawnRequests == cap && sys.LastStepCost().spawnInitialized == cap &&
                             sys.LastStepCost().spawnDropped == 0u);

            // Spawn exactly 1 more -> must be counted as dropped, zero overflow, zero reallocation.
            VFX_CHECK(t, sys.TriggerEffectBurst(h.Value(), 1u).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, buf->aliveCount == cap && buf->totalSpawned == cap && buf->droppedSpawns == 1u);
            VFX_CHECK(t, buf->positions.Size() == cap && buf->positions.StorageGeneration() == posGen &&
                             buf->ages.StorageGeneration() == ageGen && buf->lifetimes.StorageGeneration() == lifeGen);
            VFX_CHECK(t, sys.LastStepCost().spawnRequests == 1u && sys.LastStepCost().spawnInitialized == 0u &&
                             sys.LastStepCost().spawnDropped == 1u);
            const Result<VfxInstanceTelemetry> tel = sys.QueryInstanceTelemetry(h.Value());
            VFX_CHECK(t, tel.IsOk() && tel.Value().aliveParticles == cap && tel.Value().totalSpawned == cap &&
                             tel.Value().droppedSpawns == 1u);

            // Another +1 drop increments droppedSpawns monotonically without overflow.
            VFX_CHECK(t, sys.TriggerEffectBurst(h.Value(), 1u).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, buf->aliveCount == cap && buf->totalSpawned == cap && buf->droppedSpawns == 2u);

            // For cap == 1, verify full expire -> recycle -> exact refill -> +1 drop cycle.
            if (cap == 1u) {
                VFX_CHECK(t, sys.StepFixed(20u, kDt).IsOk()); // 20/60 = 0.333s > 0.25s lifetime
                VFX_CHECK(t, buf->aliveCount == 0u && buf->totalKilled == 1u && buf->droppedSpawns == 2u);
                VFX_CHECK(t, sys.TriggerEffectBurst(h.Value(), 1u).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
                VFX_CHECK(t, buf->aliveCount == 1u && buf->totalSpawned == 2u && buf->droppedSpawns == 2u);
                VFX_CHECK(t, sys.TriggerEffectBurst(h.Value(), 1u).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
                VFX_CHECK(t, buf->aliveCount == 1u && buf->totalSpawned == 2u && buf->droppedSpawns == 3u);
                VFX_CHECK(t, buf->positions.StorageGeneration() == posGen);
            }
        }

        // Exact capacity via steady spawnRate (maxParticles = 5, 1 particle/tick): ticks 1..5 fill, tick 6 drops +1.
        {
            EmitterDesc rateDesc = MakeBaseEmitter(UINT64_C(0xCA9AC17000000099));
            rateDesc.simulation.maxParticles = 5u;
            rateDesc.spawnRate = 60.0f; // 1 particle per 1/60s tick
            rateDesc.burstCount = 0u;
            rateDesc.lifetimeMin = 2.0f;
            rateDesc.lifetimeMax = 2.0f;
            rateDesc.ribbon.enabled = false;
            const Result<CompiledEmitter> cRate = CompileEmitter(rateDesc);
            VFX_CHECK(t, cRate.IsOk());

            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(cRate.Value(), 1u);
            VFX_CHECK(t, h.IsOk());
            const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(h.Value(), 0u);
            VFX_CHECK(t, buf != nullptr);
            const uint64_t posGen = buf->positions.StorageGeneration();

            for (uint32_t tick = 1u; tick <= 5u; ++tick) {
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
                VFX_CHECK(t, buf->aliveCount == tick && buf->totalSpawned == tick && buf->droppedSpawns == 0u);
            }
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, buf->aliveCount == 5u && buf->totalSpawned == 5u && buf->droppedSpawns == 1u);
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, buf->aliveCount == 5u && buf->totalSpawned == 5u && buf->droppedSpawns == 2u);
            VFX_CHECK(t, buf->positions.StorageGeneration() == posGen);
        }

        // Exact capacity via PrepareFixedStepWithBursts + CommitPreparedStep (6 exact, then +1 dropped).
        {
            EmitterDesc twoPhaseDesc = MakeBaseEmitter(UINT64_C(0xCA9AC170000000AA));
            twoPhaseDesc.simulation.maxParticles = 6u;
            twoPhaseDesc.spawnRate = 0.0f;
            twoPhaseDesc.burstCount = 0u;
            twoPhaseDesc.lifetimeMin = 2.0f;
            twoPhaseDesc.lifetimeMax = 2.0f;
            twoPhaseDesc.ribbon.enabled = false;
            const Result<CompiledEmitter> cTp = CompileEmitter(twoPhaseDesc);
            VFX_CHECK(t, cTp.IsOk());

            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(cTp.Value(), 1u);
            VFX_CHECK(t, h.IsOk());

            FixedStepBurst bExact{h.Value(), Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), 6u, 0xFFFFFFFFu, 1.0f};
            VFX_CHECK(t, sys.PrepareFixedStepWithBursts(1u, kDt, Span<const FixedStepBurst>(&bExact, 1u)).IsOk());
            VFX_CHECK(t, sys.CommitPreparedStep());
            const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(h.Value(), 0u);
            VFX_CHECK(t, buf != nullptr && buf->aliveCount == 6u && buf->totalSpawned == 6u && buf->droppedSpawns == 0u);

            FixedStepBurst bOneMore{h.Value(), Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), 1u, 0xFFFFFFFFu, 1.0f};
            VFX_CHECK(t, sys.PrepareFixedStepWithBursts(2u, kDt, Span<const FixedStepBurst>(&bOneMore, 1u)).Code() ==
                             ErrorCode::OutOfCapacity);
            VFX_CHECK(t, !sys.HasPreparedStep());
            buf = sys.TryGetParticleBuffer(h.Value(), 0u);
            VFX_CHECK(t, buf != nullptr && buf->aliveCount == 6u && buf->totalSpawned == 6u && buf->droppedSpawns == 0u);

            // Staged burst via PrepareFixedStep commits cleanly and counts the +1 overflow in droppedSpawns.
            VFX_CHECK(t, sys.StageEffectBurst(h.Value(), 1u).IsOk());
            VFX_CHECK(t, sys.PrepareFixedStep(2u, kDt).IsOk() && sys.CommitPreparedStep());
            buf = sys.TryGetParticleBuffer(h.Value(), 0u);
            VFX_CHECK(t, buf != nullptr && buf->aliveCount == 6u && buf->totalSpawned == 6u && buf->droppedSpawns == 1u);
        }
    }

    // 2. Ribbon/Trail continuity on teleport:
    //    Verifies engine discontinuity contracts (ClearAllTrails, per-instance StopEffect(true)+resume,
    //    ShiftOrigin rebasing, hairpin/extreme jump finite-vertex safety, and VfxRateDistanceSim teleport keyframes)
    //    against BOTH adapter2d::CanvasTrailOutput2D and runtime2d::CanvasTrailOutput2D with direct mesh inspection.
    {
        auto checkTrailPointsFiniteAndMaxSeg = [&](const RibbonTrailBuffer* trail, float maxAllowedSeg) noexcept {
            VFX_CHECK(t, trail != nullptr);
            if (trail == nullptr) {
                return;
            }
            const Span<const RibbonTrailPoint> pts = trail->points.AsSpan();
            for (size_t i = 0u; i < pts.Size(); ++i) {
                VFX_CHECK(t, isfinite(pts[i].position.x) != 0 && isfinite(pts[i].position.y) != 0 &&
                                 isfinite(pts[i].position.z) != 0 && isfinite(pts[i].width) != 0 &&
                                 isfinite(pts[i].age) != 0 && isfinite(pts[i].lifetime) != 0);
                if (i > 0u) {
                    const float dx = pts[i].position.x - pts[i - 1u].position.x;
                    const float dy = pts[i].position.y - pts[i - 1u].position.y;
                    const float segLen = sqrtf(dx * dx + dy * dy);
                    VFX_CHECK(t, isfinite(segLen) != 0 && segLen <= maxAllowedSeg);
                }
            }
        };

        auto checkExtractedMeshFiniteAndMaxEdge = [&](const render::Graphics2D& gfx, float maxAllowedEdge,
                                                      bool enforceEdgeLimit) noexcept {
            const Span<const render::Vertex2D> verts = gfx.MeshVertices();
            const Span<const uint16_t> idxs = gfx.MeshIndices16();
            for (size_t i = 0u; i < verts.Size(); ++i) {
                VFX_CHECK(t, isfinite(verts[i].x) != 0 && isfinite(verts[i].y) != 0 && isfinite(verts[i].u) != 0 &&
                                 isfinite(verts[i].v) != 0);
            }
            VFX_CHECK(t, (idxs.Size() % 3u) == 0u);
            for (size_t i = 0u; i + 2u < idxs.Size(); i += 3u) {
                const uint16_t i0 = idxs[i];
                const uint16_t i1 = idxs[i + 1u];
                const uint16_t i2 = idxs[i + 2u];
                VFX_CHECK(t, i0 < verts.Size() && i1 < verts.Size() && i2 < verts.Size());
                if (enforceEdgeLimit && i0 < verts.Size() && i1 < verts.Size() && i2 < verts.Size()) {
                    const uint16_t tri[3] = {i0, i1, i2};
                    for (uint32_t e = 0u; e < 3u; ++e) {
                        const render::Vertex2D& a = verts[tri[e]];
                        const render::Vertex2D& b = verts[tri[(e + 1u) % 3u]];
                        const float dx = b.x - a.x;
                        const float dy = b.y - a.y;
                        const float len = sqrtf(dx * dx + dy * dy);
                        VFX_CHECK(t, isfinite(len) != 0 && len <= maxAllowedEdge);
                    }
                }
            }
        };

        EmitterDesc trailDesc = MakeBaseEmitter(UINT64_C(0x7E1E904700000001));
        trailDesc.spawnRate = 0.0f;
        trailDesc.burstCount = 0u;
        trailDesc.ribbon.enabled = true;
        trailDesc.ribbon.maxPoints = 16u;
        trailDesc.ribbon.pointLifetime = 1.0f;
        trailDesc.ribbon.minVertexDistance = 1.0f;
        trailDesc.ribbon.widthStart = 10.0f;
        trailDesc.ribbon.widthEnd = 10.0f;
        trailDesc.outputs[0] = OutputConfig{};
        trailDesc.outputs[0].type = OutputType::CanvasTrail;
        trailDesc.outputs[0].canvasTarget = CanvasTarget::WorldCanvas;
        trailDesc.outputs[0].zDepth = 0.2f;
        trailDesc.outputCount = 1u;
        const Result<CompiledEmitter> cTrail = CompileEmitter(trailDesc);
        VFX_CHECK(t, cTrail.IsOk());

        // Set up both adapter2d and runtime2d trail outputs for mesh extraction verification.
        CanvasTrailOutput2D adapterTrailOut;
        runtime2d::CanvasTrailOutput2D runtimeTrailOut;
        runtime2d::VfxOutputResourceSet resSet;
        render::Graphics2D gfx;
        VFX_CHECK(t, adapterTrailOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, runtimeTrailOut.Initialize(alloc, 32u).IsOk());
        VFX_CHECK(t, resSet.Initialize(alloc, 1u).IsOk());
        VFX_CHECK(t, gfx.Initialize(alloc, 64u, 256u, 512u).IsOk());

        auto okTex = [](void*, StringView, OutputType) noexcept {
            return Result<rhi::TextureHandle>::Success(rhi::TextureHandle{UINT64_C(0x0001000000000001)});
        };
        auto okSamp = [](void*, StringView, OutputType) noexcept {
            return Result<rhi::SamplerHandle>::Success(rhi::SamplerHandle{UINT64_C(0x0001000000000002)});
        };
        auto okPipe = [](void*, StringView, OutputType) noexcept {
            return Result<rhi::RenderPipelineHandle>::Success(rhi::RenderPipelineHandle{UINT64_C(0x0001000000000003)});
        };
        runtime2d::VfxOutputFallbackKeys fbKeys{};
        (void)fbKeys.textureKey.TrySet(StringView("t"));
        (void)fbKeys.samplerKey.TrySet(StringView("s"));
        (void)fbKeys.instancedPipelineKey.TrySet(StringView("p1"));
        (void)fbKeys.meshPipelineKey.TrySet(StringView("p2"));
        runtime2d::VfxOutputDeviceResolver resolver{nullptr, okTex, okSamp, okPipe};
        VFX_CHECK(t, resSet.StageRebuild(2u, fbKeys, Span<const runtime2d::VfxOutputBindingSpec>(), resolver).IsOk());
        VFX_CHECK(t, resSet.CommitRebuildAtFrameBoundary(nullptr).IsOk());

        // (a) World-level teleport discontinuity: ClearAllTrails(worldKey) + SetEffectTransform -> zero stretch, zero NaN.
        {
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(cTrail.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());

            for (uint32_t step = 0u; step < 4u; ++step) {
                VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(static_cast<float>(step) * 10.0f, 0.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }
            const RibbonTrailBuffer* trail = sys.TryGetRibbonTrail(h.Value(), 0u);
            VFX_CHECK(t, trail != nullptr && trail->points.Size() == 4u);
            checkTrailPointsFiniteAndMaxSeg(trail, 10.01f);

            // Teleport 12,806 units away using ClearAllTrails discontinuity contract.
            sys.ClearAllTrails(1u);
            VFX_CHECK(t, trail->points.IsEmpty() && !trail->hasLastAnchor);
            const Result<EmitterBounds2D> clearedBounds = sys.TryGetEmitterWorldBounds(h.Value(), 0u);
            VFX_CHECK(t, clearedBounds.IsOk() && !clearedBounds.Value().hasGeometry);

            VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(10000.0f, -8000.0f, 0.0f)).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, trail->points.Size() == 1u);

            // Single post-teleport anchor must NOT emit a stretched or degenerate trail mesh.
            VFX_CHECK(t, sys.RegisterOutput(&adapterTrailOut).IsOk());
            gfx.BeginFrame();
            Canvas2DExtractionContext aCtx{};
            aCtx.graphics = &gfx;
            aCtx.fallbackTexture = rhi::TextureHandle{UINT64_C(0x0001000000000001)};
            aCtx.fallbackSampler = rhi::SamplerHandle{UINT64_C(0x0001000000000002)};
            aCtx.fallbackMeshPipeline = rhi::RenderPipelineHandle{UINT64_C(0x0001000000000003)};
            aCtx.enableViewportCulling = false;
            RenderExtractionContext rex{1u, 1u, 1u, &aCtx};
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, aCtx.trailMeshesSubmitted == 0u && gfx.MeshVertices().IsEmpty());

            // Advance smoothly after teleport: 3 points at (10000,-8000), (10010,-8000), (10020,-8000).
            VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(10010.0f, -8000.0f, 0.0f)).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(10020.0f, -8000.0f, 0.0f)).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            VFX_CHECK(t, trail->points.Size() == 3u);
            checkTrailPointsFiniteAndMaxSeg(trail, 10.01f);

            const Result<EmitterBounds2D> postBounds = sys.TryGetEmitterWorldBounds(h.Value(), 0u);
            VFX_CHECK(t, postBounds.IsOk() && postBounds.Value().hasGeometry && !postBounds.Value().conservative);
            VFX_CHECK(t, postBounds.Value().minPoint.x >= 9990.0f && postBounds.Value().maxPoint.x <= 10030.0f &&
                             postBounds.Value().minPoint.y >= -8010.0f && postBounds.Value().maxPoint.y <= -7990.0f);

            // Verify extracted mesh via adapter2d::CanvasTrailOutput2D.
            gfx.BeginFrame();
            aCtx = Canvas2DExtractionContext{};
            aCtx.graphics = &gfx;
            aCtx.fallbackTexture = rhi::TextureHandle{UINT64_C(0x0001000000000001)};
            aCtx.fallbackSampler = rhi::SamplerHandle{UINT64_C(0x0001000000000002)};
            aCtx.fallbackMeshPipeline = rhi::RenderPipelineHandle{UINT64_C(0x0001000000000003)};
            aCtx.enableViewportCulling = false;
            rex.userData = &aCtx;
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, aCtx.trailMeshesSubmitted == 1u && aCtx.trailVerticesSubmitted == 6u &&
                             aCtx.trailIndicesSubmitted == 12u);
            VFX_CHECK(t, isfinite(aCtx.estimatedTrailCoveragePx2) != 0 && aCtx.estimatedTrailCoveragePx2 > 150.0 &&
                             aCtx.estimatedTrailCoveragePx2 < 250.0);
            // Max edge in a 10x10 ribbon quad is sqrt(10^2 + 10^2) ~= 14.14; cap at 20.0 proves zero teleport stretch.
            checkExtractedMeshFiniteAndMaxEdge(gfx, 20.0f, true);

            // Verify extracted mesh via runtime2d::CanvasTrailOutput2D as well.
            sys.UnregisterOutput(OutputType::CanvasTrail);
            VFX_CHECK(t, sys.RegisterOutput(&runtimeTrailOut).IsOk());
            gfx.BeginFrame();
            runtime2d::VfxCanvasExtractionContext rCtx{};
            rCtx.graphics = &gfx;
            rCtx.outputSet = &resSet;
            rCtx.enableViewportCulling = false;
            rex.userData = &rCtx;
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, rCtx.trailMeshesSubmitted == 1u && rCtx.trailVerticesSubmitted == 6u &&
                             rCtx.trailIndicesSubmitted == 12u);
            VFX_CHECK(t, isfinite(rCtx.estimatedTrailCoveragePx2) != 0 && rCtx.estimatedTrailCoveragePx2 > 150.0 &&
                             rCtx.estimatedTrailCoveragePx2 < 250.0);
            checkExtractedMeshFiniteAndMaxEdge(gfx, 20.0f, true);
        }

        // (b) Per-instance teleport via StopEffect(hA, true) + SetEffectTransform + SetEffectEmitting(hA, true)
        //     keeps sibling emitter hB's ribbon trail continuous while breaking hA cleanly.
        {
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> hA = sys.SpawnEmitter(cTrail.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
            const Result<EffectInstanceHandle> hB = sys.SpawnEmitter(cTrail.Value(), 1u, Vec3(0.0f, 100.0f, 0.0f));
            VFX_CHECK(t, hA.IsOk() && hB.IsOk());

            for (uint32_t step = 0u; step < 3u; ++step) {
                const float x = static_cast<float>(step) * 8.0f;
                VFX_CHECK(t, sys.SetEffectTransform(hA.Value(), Vec3(x, 0.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.SetEffectTransform(hB.Value(), Vec3(x, 100.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }

            // Teleport ONLY hA to (6000, 6000).
            VFX_CHECK(t, sys.StopEffect(hA.Value(), true).IsOk());
            VFX_CHECK(t, sys.SetEffectTransform(hA.Value(), Vec3(6000.0f, 6000.0f, 0.0f)).IsOk());
            VFX_CHECK(t, sys.SetEffectEmitting(hA.Value(), true).IsOk());

            for (uint32_t step = 0u; step < 3u; ++step) {
                const float dx = static_cast<float>(step) * 8.0f;
                VFX_CHECK(t, sys.SetEffectTransform(hA.Value(), Vec3(6000.0f + dx, 6000.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.SetEffectTransform(hB.Value(), Vec3(24.0f + dx, 100.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }
            const RibbonTrailBuffer* trailA = sys.TryGetRibbonTrail(hA.Value(), 0u);
            const RibbonTrailBuffer* trailB = sys.TryGetRibbonTrail(hB.Value(), 0u);
            VFX_CHECK(t, trailA != nullptr && trailA->points.Size() == 3u);
            VFX_CHECK(t, trailB != nullptr && trailB->points.Size() == 6u);
            checkTrailPointsFiniteAndMaxSeg(trailA, 8.01f);
            checkTrailPointsFiniteAndMaxSeg(trailB, 8.01f);
            VFX_CHECK(t, trailA->points.Data()[0].position.x >= 5999.0f &&
                             trailB->points.Data()[0].position.x <= 1.0f);
        }

        // (c) Origin-rebasing teleport via ShiftOrigin keeps existing ribbon & new segments strictly bounded.
        {
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            VFX_CHECK(t, sys.RegisterOutput(&adapterTrailOut).IsOk());
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(cTrail.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());
            for (uint32_t step = 0u; step < 4u; ++step) {
                VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(static_cast<float>(step) * 8.0f, 0.0f, 0.0f)).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }
            sys.ShiftOrigin(1u, Vec3(50000.0f, -50000.0f, 0.0f));
            VFX_CHECK(t, sys.SetEffectTransform(h.Value(), Vec3(50032.0f, -50000.0f, 0.0f)).IsOk());
            VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            const RibbonTrailBuffer* trail = sys.TryGetRibbonTrail(h.Value(), 0u);
            VFX_CHECK(t, trail != nullptr && trail->points.Size() == 5u);
            checkTrailPointsFiniteAndMaxSeg(trail, 8.01f);

            gfx.BeginFrame();
            Canvas2DExtractionContext aCtx{};
            aCtx.graphics = &gfx;
            aCtx.fallbackTexture = rhi::TextureHandle{UINT64_C(0x0001000000000001)};
            aCtx.fallbackSampler = rhi::SamplerHandle{UINT64_C(0x0001000000000002)};
            aCtx.fallbackMeshPipeline = rhi::RenderPipelineHandle{UINT64_C(0x0001000000000003)};
            aCtx.enableViewportCulling = false;
            RenderExtractionContext rex{1u, 1u, 2u, &aCtx};
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, aCtx.trailMeshesSubmitted == 1u);
            checkExtractedMeshFiniteAndMaxEdge(gfx, 20.0f, true);
        }

        // (d) 180-degree hairpin reversal (pNext - pPrev == 0) produces 100% finite vertices (zero NaN/Inf)
        //     in BOTH adapter2d::CanvasTrailOutput2D and runtime2d::CanvasTrailOutput2D.
        {
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(cTrail.Value(), 1u, Vec3(0.0f, 0.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());
            const Vec3 hairpinPts[4] = {
                Vec3(0.0f, 0.0f, 0.0f),
                Vec3(10.0f, 0.0f, 0.0f),
                Vec3(0.0f, 0.0f, 0.0f),
                Vec3(10.0f, 0.0f, 0.0f),
            };
            for (uint32_t i = 0u; i < 4u; ++i) {
                VFX_CHECK(t, sys.SetEffectTransform(h.Value(), hairpinPts[i]).IsOk());
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }
            const RibbonTrailBuffer* trail = sys.TryGetRibbonTrail(h.Value(), 0u);
            VFX_CHECK(t, trail != nullptr && trail->points.Size() == 4u);
            checkTrailPointsFiniteAndMaxSeg(trail, 10.01f);

            VFX_CHECK(t, sys.RegisterOutput(&adapterTrailOut).IsOk());
            gfx.BeginFrame();
            Canvas2DExtractionContext aCtx{};
            aCtx.graphics = &gfx;
            aCtx.fallbackTexture = rhi::TextureHandle{UINT64_C(0x0001000000000001)};
            aCtx.fallbackSampler = rhi::SamplerHandle{UINT64_C(0x0001000000000002)};
            aCtx.fallbackMeshPipeline = rhi::RenderPipelineHandle{UINT64_C(0x0001000000000003)};
            aCtx.enableViewportCulling = false;
            RenderExtractionContext rex{1u, 1u, 3u, &aCtx};
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, aCtx.trailMeshesSubmitted == 1u && isfinite(aCtx.estimatedTrailCoveragePx2) != 0);
            checkExtractedMeshFiniteAndMaxEdge(gfx, 20.0f, true);

            sys.UnregisterOutput(OutputType::CanvasTrail);
            VFX_CHECK(t, sys.RegisterOutput(&runtimeTrailOut).IsOk());
            gfx.BeginFrame();
            runtime2d::VfxCanvasExtractionContext rCtx{};
            rCtx.graphics = &gfx;
            rCtx.outputSet = &resSet;
            rCtx.enableViewportCulling = false;
            rex.userData = &rCtx;
            VFX_CHECK(t, sys.Extract(rex).IsOk());
            VFX_CHECK(t, rCtx.trailMeshesSubmitted == 1u && isfinite(rCtx.estimatedTrailCoveragePx2) != 0);
            checkExtractedMeshFiniteAndMaxEdge(gfx, 20.0f, true);
        }

        // (e) VfxRateDistanceSim anchor-curve teleport keyframe & ResetDistanceAnchor:
        //     zero particles emitted across a 10,000-unit teleport discontinuity, finite positions afterwards.
        {
            VfxRateDistConfig rdCfg{};
            rdCfg.stepHz = 4u; // h = 0.25s
            rdCfg.capacity = 64u;
            rdCfg.lifetimeNs = UINT64_C(2000000000); // 2.0s
            rdCfg.ratePerSec = 0.0;
            rdCfg.ratePerUnit = 1.0;
            rdCfg.maxSubstepsPerCall = 4u;
            rdCfg.maxBacklogSteps = 8u;

            VfxRateDistanceSim sim;
            VFX_CHECK(t, sim.Initialize(alloc, rdCfg, Vec2(0.0f, 0.0f)).IsOk());

            // Step 1: smooth move (0,0) -> (5,0) emits 5 distance particles in [0, 5].
            const VfxAnchorKeyframe smooth1[2] = {
                VfxAnchorKeyframe{0.0, Vec2(0.0f, 0.0f), false},
                VfxAnchorKeyframe{0.25, Vec2(5.0f, 0.0f), false},
            };
            const Result<uint32_t> s1 = sim.AdvanceDt(0.25, Span<const VfxAnchorKeyframe>(smooth1, 2u));
            VFX_CHECK(t, s1.IsOk() && s1.Value() == 1u && sim.AcceptedBirthCount() == 5u);

            // Step 2: interior teleport keyframe (5,0) -> (10000,0) with teleport=true emits ZERO stretched particles!
            const VfxAnchorKeyframe tpCurve[3] = {
                VfxAnchorKeyframe{0.25, Vec2(5.0f, 0.0f), false},
                VfxAnchorKeyframe{0.40, Vec2(10000.0f, 0.0f), true},
                VfxAnchorKeyframe{0.50, Vec2(10000.0f, 0.0f), false},
            };
            const Result<uint32_t> s2 = sim.AdvanceDt(0.25, Span<const VfxAnchorKeyframe>(tpCurve, 3u));
            VFX_CHECK(t, s2.IsOk() && s2.Value() == 1u && sim.AcceptedBirthCount() == 5u && sim.DroppedSpawns() == 0u);

            // Step 3: smooth move (10000,0) -> (10004,0) emits exactly 4 particles near 10000..10004.
            const VfxAnchorKeyframe smooth2[2] = {
                VfxAnchorKeyframe{0.50, Vec2(10000.0f, 0.0f), false},
                VfxAnchorKeyframe{0.75, Vec2(10004.0f, 0.0f), false},
            };
            const Result<uint32_t> s3 = sim.AdvanceDt(0.25, Span<const VfxAnchorKeyframe>(smooth2, 2u));
            VFX_CHECK(t, s3.IsOk() && s3.Value() == 1u && sim.AcceptedBirthCount() == 9u);
            const Span<const VfxRateDistParticle> alive = sim.AliveParticles();
            VFX_CHECK(t, alive.Size() == 9u);
            for (size_t i = 0u; i < alive.Size(); ++i) {
                VFX_CHECK(t, isfinite(alive[i].pos.x) != 0 && isfinite(alive[i].pos.y) != 0);
                // No particle may exist in the skipped teleport gap (10, 9990).
                VFX_CHECK(t, alive[i].pos.x <= 6.0f || alive[i].pos.x >= 9999.0f);
            }

            // Explicit ResetDistanceAnchor to 50000, then smooth move 50000 -> 50003 emits 3 particles near 50000.
            sim.ResetDistanceAnchor(Vec2(50000.0f, 0.0f));
            const VfxAnchorKeyframe smooth3[2] = {
                VfxAnchorKeyframe{0.75, Vec2(50000.0f, 0.0f), false},
                VfxAnchorKeyframe{1.00, Vec2(50003.0f, 0.0f), false},
            };
            const Result<uint32_t> s4 = sim.AdvanceDt(0.25, Span<const VfxAnchorKeyframe>(smooth3, 2u));
            VFX_CHECK(t, s4.IsOk() && s4.Value() == 1u && sim.AcceptedBirthCount() == 12u);
            const Span<const VfxRateDistParticle> aliveAfterReset = sim.AliveParticles();
            for (size_t i = 0u; i < aliveAfterReset.Size(); ++i) {
                VFX_CHECK(t, isfinite(aliveAfterReset[i].pos.x) != 0 && isfinite(aliveAfterReset[i].pos.y) != 0);
                VFX_CHECK(t, aliveAfterReset[i].pos.x <= 6.0f ||
                                 (aliveAfterReset[i].pos.x >= 9999.0f && aliveAfterReset[i].pos.x <= 10005.0f) ||
                                 aliveAfterReset[i].pos.x >= 49999.0f);
            }

#if defined(NOVA_VFX2D_EXPECT_DEFECT_RATE_DIST_TERMINAL_TELEPORT) && NOVA_VFX2D_EXPECT_DEFECT_RATE_DIST_TERMINAL_TELEPORT
            // Defect check (engine/vfx/vfx_cpu_runtime.cpp:189-192):
            // VfxRateDistanceSim::SampleAnchorAt returns early on `t >= curve[last].localTimeSeconds`
            // without setting `outTeleported = curve[last].teleport`, so a terminal teleport keyframe
            // at `stepEndT` emits distance particles across the entire teleport jump!
            {
                VfxRateDistanceSim defSim;
                VFX_CHECK(t, defSim.Initialize(alloc, rdCfg, Vec2(0.0f, 0.0f)).IsOk());
                const VfxAnchorKeyframe terminalTp[2] = {
                    VfxAnchorKeyframe{0.0, Vec2(0.0f, 0.0f), false},
                    VfxAnchorKeyframe{0.25, Vec2(10000.0f, 0.0f), true},
                };
                const Result<uint32_t> res = defSim.AdvanceDt(0.25, Span<const VfxAnchorKeyframe>(terminalTp, 2u));
                VFX_CHECK(t, res.IsOk() && defSim.AcceptedBirthCount() == 0u && defSim.DroppedSpawns() == 0u);
            }
#endif
        }
    }
}

// ============================================================================
// R7 Stress Hardening C: Deterministic seeds across independent systems & runs
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestHardening_DeterministicSeeds(TestState& t, AllocatorContext alloc) noexcept {
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    constexpr float kDt = 1.0f / 60.0f;

    auto makeSeededAsset = [&](uint64_t seed0, uint64_t seed1, uint64_t streamId,
                               AllocatorContext assetAlloc) noexcept {
        EmitterDesc pair[2] = {MakeBaseEmitter(seed0), MakeBaseEmitter(seed1)};
        pair[0].emitterId = 9501u;
        pair[0].simulation.maxParticles = 14u; // Tight enough to exercise drops + swap-removes
        pair[0].simulation.streamId = streamId;
        pair[0].initShape.kind = InitShapeKind::Ring;
        pair[0].initShape.innerRadius = 3.0f;
        pair[0].initShape.radius = 9.0f;

        pair[1].emitterId = 9502u;
        pair[1].simulation.maxParticles = 16u;
        pair[1].simulation.streamId = streamId;
        pair[1].initShape.kind = InitShapeKind::Box;
        pair[1].initShape.halfExtents = Vec2(10.0f, 6.0f);
        pair[1].ribbon.enabled = true;
        pair[1].ribbon.pointLifetime = 0.3f;

        EffectAssetDesc desc{UINT64_C(0x9500), Span<const EmitterDesc>(pair, 2u)};
        return CompileEffectAsset(desc, assetAlloc);
    };

    // 1. Same seed across two completely independent VfxSystems with separate HeapAllocators:
    //    state hash, per-emitter buffer/ribbon hashes, and per-particle float bits match at EVERY tick.
    uint64_t finalHashSameSeed1 = 0u;
    {
        nova::HeapAllocator heapA;
        nova::HeapAllocator heapB;
        {
            Result<CompiledEffectAsset> assetA =
                makeSeededAsset(UINT64_C(0x5EED000011112222), UINT64_C(0x5EED000033334444), 7u, heapA.Context());
            Result<CompiledEffectAsset> assetB =
                makeSeededAsset(UINT64_C(0x5EED000011112222), UINT64_C(0x5EED000033334444), 7u, heapB.Context());
            VFX_CHECK(t, assetA.IsOk() && assetB.IsOk());
            VFX_CHECK(t, assetA.Value().CompiledHash() == assetB.Value().CompiledHash());

            VfxSystem sysA;
            VfxSystem sysB;
            VFX_CHECK(t, sysA.Initialize(heapA.Context(), caps, 8u).IsOk());
            VFX_CHECK(t, sysB.Initialize(heapB.Context(), caps, 8u).IsOk());
            sysA.SetActiveWorld(1u);
            sysB.SetActiveWorld(1u);

            const Result<EffectInstanceHandle> hA = sysA.SpawnEffect(assetA.Value(), 1u, Vec3(12.0f, 24.0f, 0.0f));
            const Result<EffectInstanceHandle> hB = sysB.SpawnEffect(assetB.Value(), 1u, Vec3(12.0f, 24.0f, 0.0f));
            VFX_CHECK(t, hA.IsOk() && hB.IsOk());

            for (uint32_t tick = 1u; tick <= 30u; ++tick) {
                const float f = static_cast<float>(tick);
                const Vec3 p(12.0f + f * 3.25f, 24.0f - f * 1.5f, 0.0f);
                VFX_CHECK(t, sysA.SetEffectTransform(hA.Value(), p).IsOk());
                VFX_CHECK(t, sysB.SetEffectTransform(hB.Value(), p).IsOk());
                if (tick == 10u) {
                    VFX_CHECK(t, sysA.TriggerEffectBurst(hA.Value(), 4u).IsOk());
                    VFX_CHECK(t, sysB.TriggerEffectBurst(hB.Value(), 4u).IsOk());
                }
                if (tick == 20u) {
                    sysA.ShiftOrigin(1u, Vec3(-25.0f, 15.0f, 0.0f));
                    sysB.ShiftOrigin(1u, Vec3(-25.0f, 15.0f, 0.0f));
                }
                VFX_CHECK(t, sysA.StepFixed(1u, kDt).IsOk() && sysB.StepFixed(1u, kDt).IsOk());
                VFX_CHECK(t, sysA.ComputeStateFingerprint() == sysB.ComputeStateFingerprint());
            }
            finalHashSameSeed1 = sysA.ComputeStateFingerprint();
            VFX_CHECK(t, finalHashSameSeed1 != 0u);

            for (uint32_t e = 0u; e < 2u; ++e) {
                const ParticleBufferSoA* pA = sysA.TryGetParticleBuffer(hA.Value(), e);
                const ParticleBufferSoA* pB = sysB.TryGetParticleBuffer(hB.Value(), e);
                VFX_CHECK(t, pA != nullptr && pB != nullptr && pA->aliveCount > 0u && pA->aliveCount == pB->aliveCount);
                VFX_CHECK(t, pA->ComputeFingerprint() == pB->ComputeFingerprint());
                for (uint32_t i = 0u; i < pA->aliveCount; ++i) {
                    VFX_CHECK(t, CanonicalFloatBits(pA->positions.Data()[i].x) ==
                                     CanonicalFloatBits(pB->positions.Data()[i].x));
                    VFX_CHECK(t, CanonicalFloatBits(pA->velocities.Data()[i].y) ==
                                     CanonicalFloatBits(pB->velocities.Data()[i].y));
                    VFX_CHECK(t, CanonicalFloatBits(pA->lifetimes.Data()[i]) ==
                                     CanonicalFloatBits(pB->lifetimes.Data()[i]));
                }
                const RibbonTrailBuffer* rA = sysA.TryGetRibbonTrail(hA.Value(), e);
                const RibbonTrailBuffer* rB = sysB.TryGetRibbonTrail(hB.Value(), e);
                VFX_CHECK(t, rA != nullptr && rB != nullptr && rA->ComputeFingerprint() == rB->ComputeFingerprint());
            }
        }
        VFX_CHECK(t, heapA.ActiveCount() == 0u && heapA.ActiveBytes() == 0u);
        VFX_CHECK(t, heapB.ActiveCount() == 0u && heapB.ActiveBytes() == 0u);
    }

    // 2. Sequential runs across Shutdown + Initialize with identical seed reproduce the exact same final state hash.
    {
        Result<CompiledEffectAsset> asset =
            makeSeededAsset(UINT64_C(0x5EED000011112222), UINT64_C(0x5EED000033334444), 7u, alloc);
        VFX_CHECK(t, asset.IsOk());
        VfxSystem sys;
        uint64_t seqHashes[2] = {0u, 0u};
        for (uint32_t run = 0u; run < 2u; ++run) {
            VFX_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEffect(asset.Value(), 1u, Vec3(12.0f, 24.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());
            for (uint32_t tick = 1u; tick <= 30u; ++tick) {
                const float f = static_cast<float>(tick);
                const Vec3 p(12.0f + f * 3.25f, 24.0f - f * 1.5f, 0.0f);
                VFX_CHECK(t, sys.SetEffectTransform(h.Value(), p).IsOk());
                if (tick == 10u) {
                    VFX_CHECK(t, sys.TriggerEffectBurst(h.Value(), 4u).IsOk());
                }
                if (tick == 20u) {
                    sys.ShiftOrigin(1u, Vec3(-25.0f, 15.0f, 0.0f));
                }
                VFX_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            }
            seqHashes[run] = sys.ComputeStateFingerprint();
            sys.Shutdown();
        }
        VFX_CHECK(t, seqHashes[0] == finalHashSameSeed1 && seqHashes[1] == finalHashSameSeed1);
    }

    // 3. Different seeds (including adjacent seed + 1, 0 vs 1) and different streamId produce distinct hashes & buffers.
    {
        auto runSingleEmitterSeed = [&](uint64_t seed, uint64_t streamId, uint64_t& outSysHash,
                                        uint64_t& outBufHash) noexcept {
            EmitterDesc d = MakeBaseEmitter(seed);
            d.simulation.streamId = streamId;
            d.ribbon.enabled = false;
            const Result<CompiledEmitter> ce = CompileEmitter(d);
            VFX_CHECK(t, ce.IsOk());
            VfxSystem sys;
            VFX_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
            sys.SetActiveWorld(1u);
            const Result<EffectInstanceHandle> h = sys.SpawnEmitter(ce.Value(), 1u, Vec3(5.0f, 5.0f, 0.0f));
            VFX_CHECK(t, h.IsOk());
            VFX_CHECK(t, sys.StepFixed(12u, kDt).IsOk());
            const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(h.Value(), 0u);
            VFX_CHECK(t, buf != nullptr && buf->aliveCount > 0u);
            outSysHash = sys.ComputeStateFingerprint();
            outBufHash = buf != nullptr ? buf->ComputeFingerprint() : 0u;
        };

        uint64_t sysSeed0 = 0u, bufSeed0 = 0u;
        uint64_t sysSeed1 = 0u, bufSeed1 = 0u;
        uint64_t sysAdjA = 0u, bufAdjA = 0u;
        uint64_t sysAdjB = 0u, bufAdjB = 0u;
        uint64_t sysStreamA = 0u, bufStreamA = 0u;
        uint64_t sysStreamB = 0u, bufStreamB = 0u;

        runSingleEmitterSeed(0u, 1u, sysSeed0, bufSeed0);
        runSingleEmitterSeed(1u, 1u, sysSeed1, bufSeed1);
        runSingleEmitterSeed(UINT64_C(0x123456789ABCDEF0), 7u, sysAdjA, bufAdjA);
        runSingleEmitterSeed(UINT64_C(0x123456789ABCDEF1), 7u, sysAdjB, bufAdjB);
        runSingleEmitterSeed(UINT64_C(0xCAFEBABE00001234), 1u, sysStreamA, bufStreamA);
        runSingleEmitterSeed(UINT64_C(0xCAFEBABE00001234), 2u, sysStreamB, bufStreamB);

        VFX_CHECK(t, sysSeed0 != sysSeed1 && bufSeed0 != bufSeed1);
        VFX_CHECK(t, sysAdjA != sysAdjB && bufAdjA != bufAdjB);
        VFX_CHECK(t, sysStreamA != sysStreamB && bufStreamA != bufStreamB);
    }

    // 4. Deterministic channel RNG test vector & seed sensitivity.
    {
        const uint32_t kVec[7] = {1u, 0u, 7u, 0u, 0u, 0u, 1u};
        VFX_CHECK(t, VfxChannelRngWords(kVec) == UINT32_C(0x937b451d));
        const uint32_t wSameA = VfxChannelRngWord(UINT64_C(0xA5A5A5A5), 42u, 3u, kVfxRngChanVelocity0);
        const uint32_t wSameB = VfxChannelRngWord(UINT64_C(0xA5A5A5A5), 42u, 3u, kVfxRngChanVelocity0);
        const uint32_t wDiff = VfxChannelRngWord(UINT64_C(0xA5A5A5A6), 42u, 3u, kVfxRngChanVelocity0);
        VFX_CHECK(t, wSameA == wSameB && wSameA != wDiff);
        for (uint32_t b = 0u; b < 16u; ++b) {
            const float f0 = VfxChannelRngFloat01(UINT64_C(0x13579BDF), 9u, b, kVfxRngChanLifetime);
            const float f1 = VfxChannelRngFloat01(UINT64_C(0x13579BDF), 9u, b, kVfxRngChanLifetime);
            VFX_CHECK(t, isfinite(f0) != 0 && f0 >= 0.0f && f0 < 1.0f &&
                             CanonicalFloatBits(f0) == CanonicalFloatBits(f1));
        }
    }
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
        TestHardening_BlendModesAndBlendCurves<CanvasQuadOutput2D, CanvasTrailOutput2D,
                                                  Canvas2DExtractionContext>(state, alloc);
        TestHardening_BlendModesAndBlendCurves<runtime2d::CanvasQuadOutput2D, runtime2d::CanvasTrailOutput2D,
                                                  runtime2d::VfxCanvasExtractionContext>(state, alloc);
        TestHardening_UnifiedDrawOrderAndCameraClip<CanvasQuadOutput2D, CanvasTrailOutput2D,
                                                  Canvas2DExtractionContext>(state, alloc);
        TestHardening_UnifiedDrawOrderAndCameraClip<runtime2d::CanvasQuadOutput2D, runtime2d::CanvasTrailOutput2D,
                                                  runtime2d::VfxCanvasExtractionContext>(state, alloc);
        TestHardening_TwoPhaseCommitSinglePublishAndRecovery(state, alloc);
        TestHardening_LifecycleAndStopRestart(state, alloc);
        TestHardening_CapacityExactAndTeleportRibbon(state, alloc);
        TestHardening_DeterministicSeeds(state, alloc);
    }

    const uint64_t leaks = static_cast<uint64_t>(heap.ActiveCount()) + static_cast<uint64_t>(heap.ActiveBytes()) +
                           static_cast<uint64_t>(heap.InvalidDeallocationCount()) +
                           static_cast<uint64_t>(heap.CrossContextDeallocationCount());
    VFX_CHECK(state, leaks == 0u);

    printf("NOVA_VFX2D_TESTS groups=5 checks=%u failures=%u leaks=%" PRIu64 "\n", state.checks, state.failures, leaks);
    return state.failures == 0u ? 0 : 1;
}
