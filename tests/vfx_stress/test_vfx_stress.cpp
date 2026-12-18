#include "stress_support.hpp"

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::stress;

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

#define STRESS_CHECK(state, cond) (state).Check((cond), #cond, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] EmitterDesc MakeSaturatedEmitterDesc(uint32_t maxParticles, uint64_t seed) noexcept {
    EmitterDesc d;
    d.emitterId = 1001u;
    d.simulation.maxParticles = maxParticles;
    d.simulation.localSpace = false;
    d.simulation.simMode = SimMode::CpuOnly;
    d.simulation.dimensionMode = 2u;
    d.simulation.seed = seed;
    d.simulation.streamId = 3u;
    d.attributeMask = Attr_AllKnown;
    d.spawnRate = 100000.0f;
    d.burstCount = kMaxBurstsPerEmitter;
    for (uint32_t i = 0u; i < kMaxBurstsPerEmitter; ++i) {
        d.bursts[i] = BurstEntry{static_cast<float>(i) * 0.02f, 200u, 10u, 0.05f};
    }
    d.lifetimeMin = 0.05f;
    d.lifetimeMax = 0.15f;
    d.initShape.kind = InitShapeKind::Ring;
    d.initShape.innerRadius = 2.0f;
    d.initShape.radius = 12.0f;
    d.velocityMin = nova::vfx::Vec3(-40.0f, -60.0f, 0.0f);
    d.velocityMax = nova::vfx::Vec3(40.0f, 20.0f, 0.0f);
    d.radialSpeedMin = 5.0f;
    d.radialSpeedMax = 25.0f;
    d.initialSizeMin = Vec2(4.0f, 4.0f);
    d.initialSizeMax = Vec2(10.0f, 10.0f);
    d.initialColorRGBA = PackRGBA8(255u, 180u, 60u, 255u);
    d.initialRotationMin = 0.0f;
    d.initialRotationMax = 6.2831853f;
    d.angularVelocity = 2.0f;
    d.gravity = nova::vfx::Vec3(0.0f, 120.0f, 0.0f);
    d.drag = 0.35f;
    d.sizeOverLife.keys[0] = SizeKey{0.0f, Vec2(6.0f, 6.0f)};
    d.sizeOverLife.keys[1] = SizeKey{0.5f, Vec2(12.0f, 12.0f)};
    d.sizeOverLife.keys[2] = SizeKey{1.0f, Vec2(1.0f, 1.0f)};
    d.sizeOverLife.keyCount = 3u;
    d.colorOverLife.keys[0] = ColorKey{0.0f, PackRGBA8(255u, 220u, 90u, 255u)};
    d.colorOverLife.keys[1] = ColorKey{1.0f, PackRGBA8(200u, 30u, 10u, 0u)};
    d.colorOverLife.keyCount = 2u;
    d.subUv.columns = 4u;
    d.subUv.rows = 4u;
    d.subUv.frameCount = 16u;
    d.subUv.fps = 24.0f;
    d.subUv.loop = true;
    d.ribbon.enabled = true;
    d.ribbon.maxPoints = 16u;
    d.ribbon.pointLifetime = 10.0f;
    d.ribbon.minVertexDistance = 0.5f;
    d.ribbon.widthStart = 8.0f;
    d.ribbon.widthEnd = 1.0f;
    d.outputs[0].type = OutputType::CanvasQuad;
    d.outputs[1].type = OutputType::CanvasTrail;
    d.outputCount = 2u;
    return d;
}

// ============================================================================
// Group 1: Emitter & Particle Pool Saturation, Graceful Capping & OOM Safety
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup1_PoolSaturationAndOomGracefulCap(TestState& t, HeapAllocator& heap) noexcept {
    const AllocatorContext alloc = heap.Context();
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    const uint64_t startActiveBytes = heap.ActiveBytes();
    const uint64_t startActiveCount = heap.ActiveCount();
    Hasher64 groupHash;

    // 1A. Compiler hard ceilings: exact max succeeds, max+1 rejected.
    {
        EmitterDesc maxValid = MakeSaturatedEmitterDesc(64u, UINT64_C(0x1111222233334444));
        maxValid.outputCount = kMaxOutputsPerEmitter;
        for (uint32_t i = 0u; i < kMaxOutputsPerEmitter; ++i) {
            maxValid.outputs[i].type = (i % 2u == 0u) ? OutputType::CanvasQuad : OutputType::CanvasTrail;
        }
        STRESS_CHECK(t, CompileEmitter(maxValid).IsOk());
        // Four output slots remain valid, but the old four-type fixture now contains removed types.
        EmitterDesc removedTypes = maxValid;
        for (uint32_t i = 0u; i < kMaxOutputsPerEmitter; ++i) {
            removedTypes.outputs[i].type = static_cast<OutputType>(i);
        }
        STRESS_CHECK(t, CompileEmitter(removedTypes).Code() == ErrorCode::InvalidArgument);

        EmitterDesc tooManyBursts = maxValid;
        tooManyBursts.burstCount = kMaxBurstsPerEmitter + 1u;
        STRESS_CHECK(t, CompileEmitter(tooManyBursts).Code() == ErrorCode::InvalidArgument);

        EmitterDesc tooManyOutputs = maxValid;
        tooManyOutputs.outputCount = kMaxOutputsPerEmitter + 1u;
        STRESS_CHECK(t, CompileEmitter(tooManyOutputs).Code() == ErrorCode::InvalidArgument);

        FixedArray<EmitterDesc, kMaxEmittersPerEffect + 1u> manyEmitters{};
        for (uint32_t i = 0u; i < kMaxEmittersPerEffect + 1u; ++i) {
            manyEmitters[i] = maxValid;
            manyEmitters[i].emitterId = 500u + i;
        }
        EffectAssetDesc maxAsset{UINT64_C(0xA016), Span<const EmitterDesc>(manyEmitters.Data(), kMaxEmittersPerEffect)};
        STRESS_CHECK(t, CompileEffectAsset(maxAsset, alloc).IsOk());

        EffectAssetDesc overflowAsset{UINT64_C(0xA017),
                                      Span<const EmitterDesc>(manyEmitters.Data(), kMaxEmittersPerEffect + 1u)};
        STRESS_CHECK(t, CompileEffectAsset(overflowAsset, alloc).Code() == ErrorCode::InvalidArgument);
    }

    // 1B. Instance pool saturation (maxInstances = 16), 32 overflow spawns -> OutOfCapacity, 0 leaks.
    uint64_t satDroppedSpawns = 0u;
    uint64_t satTotalKilled = 0u;
    uint64_t satRibbonEvicted = 0u;
    uint64_t satHotAllocs = 0u;
    {
        const EmitterDesc satDesc = MakeSaturatedEmitterDesc(64u, UINT64_C(0xCAFEBABE10203040));
        const Result<CompiledEmitter> compiled = CompileEmitter(satDesc);
        STRESS_CHECK(t, compiled.IsOk());

        VfxSystem sys;
        constexpr uint32_t kMaxInst = 16u;
        STRESS_CHECK(t, sys.Initialize(alloc, caps, kMaxInst).IsOk());
        sys.SetActiveWorld(1u);

        FixedArray<EffectInstanceHandle, kMaxInst> handles{};
        for (uint32_t i = 0u; i < kMaxInst; ++i) {
            Result<EffectInstanceHandle> h =
                sys.SpawnEmitter(compiled.Value(), 1u, nova::vfx::Vec3(static_cast<float>(i) * 4.0f, 0.0f, 0.0f));
            STRESS_CHECK(t, h.IsOk());
            handles[i] = h.Value();
        }
        STRESS_CHECK(t, sys.ActiveInstanceCount() == kMaxInst);

        const uint64_t fpAtCap = sys.ComputeStateFingerprint();
        const uint64_t activeBeforeOverflow = heap.ActiveCount();
        for (uint32_t extra = 0u; extra < 32u; ++extra) {
            Result<EffectInstanceHandle> overflow = sys.SpawnEmitter(compiled.Value(), 1u);
            STRESS_CHECK(t, overflow.IsErr() && overflow.Code() == ErrorCode::OutOfCapacity);
        }
        STRESS_CHECK(t, sys.ActiveInstanceCount() == kMaxInst);
        STRESS_CHECK(t, sys.ComputeStateFingerprint() == fpAtCap);
        STRESS_CHECK(t, heap.ActiveCount() == activeBeforeOverflow);

        // Destroy half, verify stale handles rejected, respawn into freed slots with new generation.
        for (uint32_t i = 0u; i < kMaxInst; i += 2u) {
            const EffectInstanceHandle oldH = handles[i];
            STRESS_CHECK(t, sys.DestroyEffect(oldH).IsOk());
            STRESS_CHECK(t, !sys.IsAlive(oldH));
            STRESS_CHECK(t, sys.DestroyEffect(oldH).Code() == ErrorCode::InvalidHandle);
            STRESS_CHECK(t, sys.SetEffectTransform(oldH, nova::vfx::Vec3{}).Code() == ErrorCode::InvalidHandle);
            STRESS_CHECK(t, sys.SetEffectEmitting(oldH, false).Code() == ErrorCode::InvalidHandle);
        }
        STRESS_CHECK(t, sys.ActiveInstanceCount() == kMaxInst / 2u);
        for (uint32_t i = 0u; i < kMaxInst; i += 2u) {
            const uint32_t prevGen = handles[i].generation;
            Result<EffectInstanceHandle> h = sys.SpawnEmitter(compiled.Value(), 1u);
            STRESS_CHECK(t, h.IsOk());
            STRESS_CHECK(t, h.Value().generation != prevGen);
            handles[i] = h.Value();
        }
        STRESS_CHECK(t, sys.ActiveInstanceCount() == kMaxInst);
        STRESS_CHECK(t, sys.SpawnEmitter(compiled.Value(), 1u).Code() == ErrorCode::OutOfCapacity);

        // 1C. Particle pool & ribbon trail saturation over 100 steps with 0 hot-path allocations.
        const ParticleBufferSoA* buf0 = sys.TryGetParticleBuffer(handles[0], 0u);
        STRESS_CHECK(t, buf0 != nullptr);
        const nova::vfx::Vec3* const initialPosPtr = buf0->positions.Data();
        const uint64_t allocsBeforeSim = heap.TotalAllocationCount();
        const uint64_t freesBeforeSim = heap.TotalDeallocationCount();

        for (uint32_t step = 0u; step < 100u; ++step) {
            STRESS_CHECK(t, sys.SetEffectTransform(handles[0], nova::vfx::Vec3(static_cast<float>(step) * 3.0f,
                                                                               static_cast<float>(step) * 1.5f, 0.0f))
                                .IsOk());
            STRESS_CHECK(t, sys.StepFixed(1u, 1.0f / 60.0f).IsOk());
            STRESS_CHECK(t, buf0->aliveCount <= 64u);
            STRESS_CHECK(t, buf0->positions.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->velocities.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->colorsRGBA.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->ages.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->lifetimes.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->sizes.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->rotations.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->subUvFrames.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->custom0.Size() == buf0->aliveCount);
            STRESS_CHECK(t, buf0->totalSpawned - buf0->totalKilled == buf0->aliveCount);
        }

        satHotAllocs = (heap.TotalAllocationCount() - allocsBeforeSim) + (heap.TotalDeallocationCount() - freesBeforeSim);
        STRESS_CHECK(t, satHotAllocs == 0u);
        STRESS_CHECK(t, buf0->positions.Data() == initialPosPtr);
        STRESS_CHECK(t, buf0->positions.Capacity() == 64u);
        STRESS_CHECK(t, buf0->droppedSpawns > 100000u);
        STRESS_CHECK(t, buf0->totalKilled > 500u);

        const RibbonTrailBuffer* trail0 = sys.TryGetRibbonTrail(handles[0], 0u);
        STRESS_CHECK(t, trail0 != nullptr);
        STRESS_CHECK(t, trail0->points.Size() == 16u);
        STRESS_CHECK(t, trail0->evictedPoints == 84u);
        for (size_t i = 1u; i < trail0->points.Size(); ++i) {
            STRESS_CHECK(t, trail0->points.Data()[i - 1u].age >= trail0->points.Data()[i].age);
        }

        satDroppedSpawns = buf0->droppedSpawns;
        satTotalKilled = buf0->totalKilled;
        satRibbonEvicted = trail0->evictedPoints;
        groupHash.MixU64(sys.ComputeStateFingerprint());
    }

    // 1D. Direct ParticleBufferSoA boundary & capacity=1 edge case + out-of-bounds SwapRemove rejection.
    {
        ParticleBufferSoA tiny;
        STRESS_CHECK(t, tiny.Allocate(alloc, 1u, Attr_AllKnown).IsOk());
        uint32_t idx = 99u;
        STRESS_CHECK(t, tiny.TryAllocateSlot(idx) && idx == 0u);
        STRESS_CHECK(t, !tiny.TryAllocateSlot(idx) && tiny.droppedSpawns == 1u);
        STRESS_CHECK(t, !tiny.SwapRemove(1u));
        STRESS_CHECK(t, !tiny.SwapRemove(UINT32_MAX));
        STRESS_CHECK(t, tiny.SwapRemove(0u) && tiny.aliveCount == 0u);
        STRESS_CHECK(t, !tiny.SwapRemove(0u));
        groupHash.MixU64(tiny.ComputeFingerprint());
    }

    // 1E. Deterministic OOM fault injection via BoundedAllocator (0 crashes, 0 leaks, strong rollback).
    uint32_t oomRejectionsVerified = 0u;
    {
        // Case 1: VfxSystem::Initialize OOM
        BoundedAllocator zeroBudget(heap, 32u);
        VfxSystem oomSys;
        Result<void> initRes = oomSys.Initialize(zeroBudget.Context(), caps, 64u);
        STRESS_CHECK(t, initRes.IsErr() && initRes.Code() == ErrorCode::OutOfMemory);
        STRESS_CHECK(t, !oomSys.IsInitialized());
        STRESS_CHECK(t, zeroBudget.ActiveCount() == 0u && zeroBudget.ActiveBytes() == 0u);
        ++oomRejectionsVerified;

        // Case 2: ParticleBufferSoA::Allocate mid-column OOM (fails on 4th of 9 columns, rolls back 1..3).
        BoundedAllocator midColBudget(heap, 1024u * 1024u, 3u);
        ParticleBufferSoA oomBuf;
        Result<void> bufRes = oomBuf.Allocate(midColBudget.Context(), 128u, Attr_AllKnown);
        STRESS_CHECK(t, bufRes.IsErr() && bufRes.Code() == ErrorCode::OutOfMemory);
        STRESS_CHECK(t, !oomBuf.IsAllocated());
        STRESS_CHECK(t, midColBudget.ActiveCount() == 0u && midColBudget.ActiveBytes() == 0u);
        STRESS_CHECK(t, midColBudget.RejectedCalls() >= 1u);
        ++oomRejectionsVerified;

        // Case 3: Multi-emitter SpawnEffect mid-emitter OOM preserves existing effect & leaks 0 bytes.
        BoundedAllocator spawnBudget(heap, 16u * 1024u * 1024u, UINT64_MAX);
        VfxSystem partialSys;
        STRESS_CHECK(t, partialSys.Initialize(spawnBudget.Context(), caps, 8u).IsOk());
        partialSys.SetActiveWorld(1u);

        EmitterDesc smallDesc = MakeSaturatedEmitterDesc(16u, UINT64_C(0x5555));
        smallDesc.ribbon.enabled = false;
        const Result<CompiledEmitter> smallCompiled = CompileEmitter(smallDesc);
        STRESS_CHECK(t, smallCompiled.IsOk());
        Result<EffectInstanceHandle> survivor = partialSys.SpawnEmitter(smallCompiled.Value(), 1u);
        STRESS_CHECK(t, survivor.IsOk());
        STRESS_CHECK(t, partialSys.StepFixed(2u, 1.0f / 60.0f).IsOk());
        const uint64_t survivorFp = partialSys.ComputeStateFingerprint();
        const uint64_t bytesBeforeOomSpawn = spawnBudget.ActiveBytes();
        const uint64_t countBeforeOomSpawn = spawnBudget.ActiveCount();

        // Build 4-emitter asset with normal allocator, then cap spawnBudget so emitter #2 fails mid-spawn.
        FixedArray<EmitterDesc, 4u> quadEmitters{};
        for (uint32_t i = 0u; i < 4u; ++i) {
            quadEmitters[i] = MakeSaturatedEmitterDesc(512u, UINT64_C(0x7000) + i);
        }
        Result<CompiledEffectAsset> bigAsset =
            CompileEffectAsset(EffectAssetDesc{UINT64_C(0x9999), Span<const EmitterDesc>(quadEmitters.Data(), 4u)},
                               alloc);
        STRESS_CHECK(t, bigAsset.IsOk());

        // Allow only 5 more allocations inside SpawnEffect (enough for temporary Array + part of emitter 0, then OOM).
        spawnBudget.SetLimits(16u * 1024u * 1024u, spawnBudget.AllocCalls() + 5u);
        Result<EffectInstanceHandle> failedSpawn = partialSys.SpawnEffect(bigAsset.Value(), 1u);
        STRESS_CHECK(t, failedSpawn.IsErr() && failedSpawn.Code() == ErrorCode::OutOfMemory);
        STRESS_CHECK(t, partialSys.ActiveInstanceCount() == 1u);
        STRESS_CHECK(t, partialSys.ComputeStateFingerprint() == survivorFp);
        STRESS_CHECK(t, spawnBudget.ActiveBytes() == bytesBeforeOomSpawn);
        STRESS_CHECK(t, spawnBudget.ActiveCount() == countBeforeOomSpawn);
        ++oomRejectionsVerified;
    }

    // 1F. Huge zero-interval burst (1e6 * 1e6 = 1e12 requested) drops in O(1) with 0 hot allocs & exact RNG parity.
    {
        EmitterDesc giantBurst = MakeSaturatedEmitterDesc(16u, UINT64_C(0x13572468));
        giantBurst.spawnRate = 0.0f;
        giantBurst.burstCount = 1u;
        giantBurst.bursts[0] = BurstEntry{0.0f, 1000000u, 1000000u, 0.0f};
        giantBurst.ribbon.enabled = false;
        const Result<CompiledEmitter> compiledGiant = CompileEmitter(giantBurst);
        STRESS_CHECK(t, compiledGiant.IsOk());

        VfxSystem giantSys;
        STRESS_CHECK(t, giantSys.Initialize(alloc, caps, 4u).IsOk());
        giantSys.SetActiveWorld(1u);
        const Result<EffectInstanceHandle> hGiant = giantSys.SpawnEmitter(compiledGiant.Value(), 1u);
        STRESS_CHECK(t, hGiant.IsOk());
        const uint64_t allocsBefore = heap.TotalAllocationCount();
        STRESS_CHECK(t, giantSys.StepFixed(1u, 1.0f / 60.0f).IsOk());
        STRESS_CHECK(t, heap.TotalAllocationCount() == allocsBefore);
        const ParticleBufferSoA* gb = giantSys.TryGetParticleBuffer(hGiant.Value(), 0u);
        STRESS_CHECK(t, gb != nullptr && gb->aliveCount == 16u &&
                            gb->droppedSpawns == (UINT64_C(1000000000000) - 16u));
        groupHash.MixU64(giantSys.ComputeStateFingerprint());
    }

    STRESS_CHECK(t, heap.ActiveBytes() == startActiveBytes && heap.ActiveCount() == startActiveCount);
    groupHash.MixU32(oomRejectionsVerified);
    printf("STRESS_G1 inst_cap=16 part_cap=64 dropped=%" PRIu64 " killed=%" PRIu64 " ribbon_evicted=%" PRIu64
           " hot_allocs=%" PRIu64 " oom_cases=%u hash=%016" PRIx64 "\n",
           satDroppedSpawns, satTotalKilled, satRibbonEvicted, satHotAllocs, oomRejectionsVerified, groupHash.value);
}

// ============================================================================
// Group 2: Burst & Sub-Emitter Cascade Cross-Target Deterministic Hashing
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup2_BurstAndSubEmitterCrossTargetDeterminism(TestState& t, HeapAllocator& heap) noexcept {
    const AllocatorContext alloc = heap.Context();
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    const uint64_t startActiveBytes = heap.ActiveBytes();
    const uint64_t startActiveCount = heap.ActiveCount();
    constexpr float kDt = 1.0f / 60.0f;

    // Templates for 2D mother (depth 0), depth-1 sparks, and depth-2 embers.
    EmitterDesc motherDesc;
    motherDesc.emitterId = 2000u;
    motherDesc.simulation.maxParticles = 32u;
    motherDesc.simulation.dimensionMode = 2u;
    motherDesc.simulation.seed = UINT64_C(0xF1E2D3C4B5A69788);
    motherDesc.simulation.streamId = 17u;
    motherDesc.attributeMask = Attr_Default2D | Attr_Rotation | Attr_SubUV;
    motherDesc.spawnRate = 0.0f;
    motherDesc.burstCount = 3u;
    motherDesc.bursts[0] = BurstEntry{0.0f, 6u, 3u, 0.20f};
    motherDesc.bursts[1] = BurstEntry{0.10f, 5u, 2u, 0.25f};
    motherDesc.bursts[2] = BurstEntry{0.35f, 8u, 1u, 0.0f};
    motherDesc.lifetimeMin = 0.08f;
    motherDesc.lifetimeMax = 0.14f;
    motherDesc.initShape.kind = InitShapeKind::Circle;
    motherDesc.initShape.radius = 8.0f;
    motherDesc.velocityMin = nova::vfx::Vec3(-30.0f, -80.0f, 0.0f);
    motherDesc.velocityMax = nova::vfx::Vec3(30.0f, -40.0f, 0.0f);
    motherDesc.radialSpeedMin = 10.0f;
    motherDesc.radialSpeedMax = 25.0f;
    motherDesc.gravity = nova::vfx::Vec3(0.0f, 140.0f, 0.0f);
    motherDesc.drag = 0.25f;
    motherDesc.angularVelocity = 3.0f;
    motherDesc.subUv.columns = 2u;
    motherDesc.subUv.rows = 2u;
    motherDesc.subUv.frameCount = 4u;
    motherDesc.ribbon.enabled = true;
    motherDesc.ribbon.maxPoints = 16u;
    motherDesc.ribbon.pointLifetime = 0.5f;
    motherDesc.ribbon.minVertexDistance = 0.5f;

    EmitterDesc depth1Desc;
    depth1Desc.emitterId = 2001u;
    depth1Desc.simulation.maxParticles = 12u;
    depth1Desc.simulation.dimensionMode = 2u;
    depth1Desc.simulation.seed = UINT64_C(0x1111AAAA2222BBBB);
    depth1Desc.simulation.streamId = 23u;
    depth1Desc.attributeMask = Attr_Default2D | Attr_Rotation;
    depth1Desc.burstCount = 1u;
    depth1Desc.bursts[0] = BurstEntry{0.0f, 4u, 1u, 0.0f};
    depth1Desc.lifetimeMin = 0.06f;
    depth1Desc.lifetimeMax = 0.10f;
    depth1Desc.initShape.kind = InitShapeKind::Ring;
    depth1Desc.initShape.innerRadius = 1.0f;
    depth1Desc.initShape.radius = 4.0f;
    depth1Desc.radialSpeedMin = 20.0f;
    depth1Desc.radialSpeedMax = 50.0f;
    depth1Desc.gravity = nova::vfx::Vec3(0.0f, 98.0f, 0.0f);
    depth1Desc.drag = 0.4f;

    EmitterDesc depth2Desc = depth1Desc;
    depth2Desc.emitterId = 2002u;
    depth2Desc.simulation.maxParticles = 6u;
    depth2Desc.simulation.seed = UINT64_C(0x3333CCCC4444DDDD);
    depth2Desc.bursts[0] = BurstEntry{0.0f, 2u, 1u, 0.0f};
    depth2Desc.lifetimeMin = 0.05f;
    depth2Desc.lifetimeMax = 0.08f;

    // Run 2D burst + sub-emitter cascade twice in independent VfxSystems and verify bit-identical replay.
    auto runCascade2D = [&](uint64_t& outHash, CascadeStats& outStats) noexcept -> bool {
        VfxSystem sys;
        // Tight instance cap = 16 intentionally exercises pool cap during heavy depth-2 burst cascades.
        if (sys.Initialize(alloc, caps, 16u).IsErr()) {
            return false;
        }
        sys.SetActiveWorld(1u);
        Result<CompiledEmitter> compiledMother = CompileEmitter(motherDesc);
        if (compiledMother.IsErr()) {
            return false;
        }
        Result<EffectInstanceHandle> motherH = sys.SpawnEmitter(compiledMother.Value(), 1u, nova::vfx::Vec3{100.0f, 200.0f, 0.0f});
        if (motherH.IsErr()) {
            return false;
        }

        SubEmitterCascade2D cascade(/*maxEventsPerStep=*/4u, /*worldKey=*/1u);
        if (!cascade.Track(motherH.Value(), 0u)) {
            return false;
        }

        Hasher64 h;
        for (uint32_t step = 1u; step <= 90u; ++step) {
            const float mx = 100.0f + static_cast<float>(step) * 1.5f;
            const float my = 200.0f - static_cast<float>(step) * 0.75f;
            if (sys.SetEffectTransform(motherH.Value(), nova::vfx::Vec3{mx, my, 0.0f}).IsErr()) {
                return false;
            }
            if (!cascade.StepOneTick(sys, kDt, depth1Desc, depth2Desc)) {
                return false;
            }
            if ((step % 15u) == 0u) {
                h.MixU32(step);
                h.MixU64(sys.ComputeStateFingerprint());
                cascade.MixStatsHash(h);
            }
        }
        outHash = h.value;
        outStats = cascade.Stats();
        return true;
    };

    uint64_t hash2dA = 0u;
    uint64_t hash2dB = 0u;
    CascadeStats statsA{};
    CascadeStats statsB{};
    STRESS_CHECK(t, runCascade2D(hash2dA, statsA));
    STRESS_CHECK(t, runCascade2D(hash2dB, statsB));
    STRESS_CHECK(t, hash2dA == hash2dB);
    STRESS_CHECK(t, statsA.depth1Spawned == statsB.depth1Spawned && statsA.depth1Spawned > 10u);
    STRESS_CHECK(t, statsA.depth2Spawned == statsB.depth2Spawned && statsA.depth2Spawned > 10u);
    STRESS_CHECK(t, statsA.droppedByDepthCap > 0u);
    STRESS_CHECK(t, statsA.droppedByStepEventCap > 0u);
    STRESS_CHECK(t, statsA.retiredChildren > 0u);

    // Also verify built-in VfxSystem formal death-event cascade produces bit-identical replay with all drop counters!
    auto runFormalCascade = [&](uint64_t& outFp, CascadeCounters& outCounters) noexcept -> bool {
        EmitterDesc mDesc = motherDesc;
        mDesc.deathSubEmitterKey = 7001u;
        EmitterDesc d1Desc = depth1Desc;
        d1Desc.deathSubEmitterKey = 7002u;
        EmitterDesc d2Desc = depth2Desc;
        d2Desc.deathSubEmitterKey = 7002u;

        const Result<CompiledEmitter> cM = CompileEmitter(mDesc);
        const Result<CompiledEmitter> cD1 = CompileEmitter(d1Desc);
        const Result<CompiledEmitter> cD2 = CompileEmitter(d2Desc);
        if (cM.IsErr() || cD1.IsErr() || cD2.IsErr()) return false;

        VfxSystem sys;
        if (sys.Initialize(alloc, caps, 16u).IsErr()) return false;
        sys.SetActiveWorld(1u);
        if (sys.SetCascadeConfig(CascadeConfig{4u, 2u}).IsErr()) return false;
        if (sys.RegisterDeathSubEmitter(7001u, cD1.Value()).IsErr()) return false;
        if (sys.RegisterDeathSubEmitter(7002u, cD2.Value()).IsErr()) return false;
        const Result<EffectInstanceHandle> mh = sys.SpawnEmitter(cM.Value(), 1u, nova::vfx::Vec3{100.0f, 200.0f, 0.0f});
        if (mh.IsErr()) return false;

        Hasher64 fh;
        for (uint32_t step = 1u; step <= 90u; ++step) {
            if (sys.SetEffectTransform(mh.Value(),
                                       nova::vfx::Vec3{100.0f + static_cast<float>(step) * 1.5f,
                                                       200.0f - static_cast<float>(step) * 0.75f, 0.0f})
                    .IsErr()) {
                return false;
            }
            if (sys.StepFixed(1u, kDt).IsErr()) return false;
            if ((step % 15u) == 0u) {
                fh.MixU64(sys.ComputeStateFingerprint());
            }
        }
        outFp = fh.value;
        outCounters = sys.GetCascadeCounters();
        return true;
    };
    uint64_t formalFpA = 0u;
    uint64_t formalFpB = 0u;
    CascadeCounters formalCntA{};
    CascadeCounters formalCntB{};
    STRESS_CHECK(t, runFormalCascade(formalFpA, formalCntA));
    STRESS_CHECK(t, runFormalCascade(formalFpB, formalCntB));
    STRESS_CHECK(t, formalFpA == formalFpB);
    STRESS_CHECK(t, formalCntA.childrenSpawned == formalCntB.childrenSpawned && formalCntA.childrenSpawned > 20u);
    STRESS_CHECK(t, formalCntA.droppedDepthCap > 0u && formalCntA.droppedStepQuota > 0u && formalCntA.childrenRetired > 0u);

    STRESS_CHECK(t, heap.ActiveBytes() == startActiveBytes && heap.ActiveCount() == startActiveCount);
    printf("STRESS_G2 d1=%u d2=%u drop_depth=%u drop_step=%u drop_pool=%u retired=%u "
           "hash2d=%016" PRIx64 "\n",
           statsA.depth1Spawned, statsA.depth2Spawned, statsA.droppedByDepthCap, statsA.droppedByStepEventCap,
           statsA.droppedByInstancePoolCap, statsA.retiredChildren, hash2dA);
}

// ============================================================================
// Group 3: Pause/Resume Clock Isolation & World vs Local Origin Migration
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup3_PauseResumeClockIsolationAndOriginRebase(TestState& t, HeapAllocator& heap) noexcept {
    const AllocatorContext alloc = heap.Context();
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    const uint64_t startActiveBytes = heap.ActiveBytes();
    const uint64_t startActiveCount = heap.ActiveCount();
    constexpr float kDt = 1.0f / 60.0f;
    Hasher64 groupHash;

    // 3A. Pause/Resume clock isolation: paused World VFX vs active UI clock + bit-exact resume parity.
    uint64_t pausedWorldFp = 0u;
    uint64_t resumedWorldFp = 0u;
    uint64_t uiActiveFp = 0u;
    {
        EmitterDesc worldDesc;
        worldDesc.emitterId = 3100u;
        worldDesc.simulation.maxParticles = 64u;
        worldDesc.simulation.localSpace = false;
        worldDesc.simulation.seed = UINT64_C(0xC10C0001);
        worldDesc.attributeMask = Attr_Default2D | Attr_Rotation;
        worldDesc.spawnRate = 90.0f;
        worldDesc.burstCount = 2u;
        worldDesc.bursts[0] = BurstEntry{0.10f, 5u, 3u, 0.25f};
        worldDesc.bursts[1] = BurstEntry{0.50f, 8u, 2u, 0.30f};
        worldDesc.lifetimeMin = 0.4f;
        worldDesc.lifetimeMax = 0.8f;
        worldDesc.velocityMin = nova::vfx::Vec3(-20.0f, -30.0f, 0.0f);
        worldDesc.velocityMax = nova::vfx::Vec3(20.0f, 10.0f, 0.0f);
        worldDesc.gravity = nova::vfx::Vec3(0.0f, 80.0f, 0.0f);
        worldDesc.ribbon.enabled = true;
        worldDesc.ribbon.maxPoints = 32u;
        worldDesc.ribbon.pointLifetime = 1.0f;
        worldDesc.ribbon.minVertexDistance = 0.5f;
        worldDesc.outputCount = 2u;
        worldDesc.outputs[0].type = OutputType::CanvasQuad;
        worldDesc.outputs[0].canvasTarget = CanvasTarget::WorldCanvas;
        worldDesc.outputs[1].type = OutputType::CanvasTrail;
        worldDesc.outputs[1].canvasTarget = CanvasTarget::WorldCanvas;

        EmitterDesc uiDesc = worldDesc;
        uiDesc.emitterId = 3101u;
        uiDesc.simulation.seed = UINT64_C(0xC10C0002);
        uiDesc.outputs[0].canvasTarget = CanvasTarget::ScreenCanvas;
        uiDesc.outputs[1].canvasTarget = CanvasTarget::ScreenCanvas;

        const Result<CompiledEmitter> compWorld = CompileEmitter(worldDesc);
        const Result<CompiledEmitter> compUi = CompileEmitter(uiDesc);
        STRESS_CHECK(t, compWorld.IsOk() && compUi.IsOk());

        VfxSystem worldSys;
        VfxSystem refWorldSys;
        VfxSystem uiSys;
        STRESS_CHECK(t, worldSys.Initialize(alloc, caps, 8u).IsOk());
        STRESS_CHECK(t, refWorldSys.Initialize(alloc, caps, 8u).IsOk());
        STRESS_CHECK(t, uiSys.Initialize(alloc, caps, 8u).IsOk());
        worldSys.SetActiveWorld(1u);
        refWorldSys.SetActiveWorld(1u);
        uiSys.SetActiveWorld(1u);

        CaptureQuadOutput2D quadOut;
        CaptureTrailOutput2D trailOut;
        STRESS_CHECK(t, worldSys.RegisterOutput(&quadOut).IsOk());
        STRESS_CHECK(t, worldSys.RegisterOutput(&trailOut).IsOk());

        Result<EffectInstanceHandle> hWorld = worldSys.SpawnEmitter(compWorld.Value(), 1u, nova::vfx::Vec3{10.0f, 20.0f, 0.0f});
        Result<EffectInstanceHandle> hRef = refWorldSys.SpawnEmitter(compWorld.Value(), 1u, nova::vfx::Vec3{10.0f, 20.0f, 0.0f});
        Result<EffectInstanceHandle> hUi = uiSys.SpawnEmitter(compUi.Value(), 1u, nova::vfx::Vec3{50.0f, 60.0f, 0.0f});
        STRESS_CHECK(t, hWorld.IsOk() && hRef.IsOk() && hUi.IsOk());

        // Phase 1: 25 ticks active for all clocks.
        for (uint32_t s = 1u; s <= 25u; ++s) {
            const nova::vfx::Vec3 p(10.0f + static_cast<float>(s) * 2.0f, 20.0f, 0.0f);
            STRESS_CHECK(t, worldSys.SetEffectTransform(hWorld.Value(), p).IsOk());
            STRESS_CHECK(t, refWorldSys.SetEffectTransform(hRef.Value(), p).IsOk());
            STRESS_CHECK(t, worldSys.StepFixed(1u, kDt).IsOk());
            STRESS_CHECK(t, refWorldSys.StepFixed(1u, kDt).IsOk());
            STRESS_CHECK(t, uiSys.StepFixed(1u, kDt).IsOk());
        }
        pausedWorldFp = worldSys.ComputeStateFingerprint();
        const uint64_t uiFpAtPauseStart = uiSys.ComputeStateFingerprint();

        // Phase 2: World paused for 40 frames (StepFixed(0, dt)) + dual-viewport Extract; UI keeps advancing 40 ticks.
        Capture2DUserData capData;
        for (uint32_t frame = 0u; frame < 40u; ++frame) {
            STRESS_CHECK(t, worldSys.StepFixed(0u, kDt).IsOk());
            for (uint16_t vp = 1u; vp <= 2u; ++vp) {
                capData.Clear();
                RenderExtractionContext ext{vp, 1u, frame, &capData};
                STRESS_CHECK(t, worldSys.Extract(ext).IsOk());
                STRESS_CHECK(t, capData.particleCount > 0u);
            }
            STRESS_CHECK(t, worldSys.SimulationTickCount() == 25u);
            STRESS_CHECK(t, worldSys.ComputeStateFingerprint() == pausedWorldFp);

            // UI clock advances independently during simulation pause.
            STRESS_CHECK(t, uiSys.StepFixed(1u, kDt).IsOk());
        }
        STRESS_CHECK(t, uiSys.SimulationTickCount() == 65u);
        uiActiveFp = uiSys.ComputeStateFingerprint();
        STRESS_CHECK(t, uiActiveFp != uiFpAtPauseStart);

        // Phase 3: Resume World for 35 ticks -> bit-for-bit identical to continuous unpaused refWorldSys!
        for (uint32_t s = 26u; s <= 60u; ++s) {
            const nova::vfx::Vec3 p(10.0f + static_cast<float>(s) * 2.0f, 20.0f, 0.0f);
            STRESS_CHECK(t, worldSys.SetEffectTransform(hWorld.Value(), p).IsOk());
            STRESS_CHECK(t, refWorldSys.SetEffectTransform(hRef.Value(), p).IsOk());
            STRESS_CHECK(t, worldSys.StepFixed(1u, kDt).IsOk());
            STRESS_CHECK(t, refWorldSys.StepFixed(1u, kDt).IsOk());
        }
        resumedWorldFp = worldSys.ComputeStateFingerprint();
        STRESS_CHECK(t, worldSys.SimulationTickCount() == 60u);
        STRESS_CHECK(t, resumedWorldFp == refWorldSys.ComputeStateFingerprint());

        // Phase 4: Per-emitter SetEffectEmitting(false) drains gracefully, resume has 0 backlog spike.
        const ParticleBufferSoA* wBuf = worldSys.TryGetParticleBuffer(hWorld.Value(), 0u);
        STRESS_CHECK(t, wBuf != nullptr && wBuf->aliveCount > 0u);
        const uint64_t spawnedBeforeMute = wBuf->totalSpawned;
        STRESS_CHECK(t, worldSys.SetEffectEmitting(hWorld.Value(), false).IsOk());
        STRESS_CHECK(t, worldSys.StepFixed(60u, kDt).IsOk()); // 1.0s > max lifetime 0.8s -> full drain
        STRESS_CHECK(t, wBuf->totalSpawned == spawnedBeforeMute);
        STRESS_CHECK(t, wBuf->aliveCount == 0u);

        STRESS_CHECK(t, worldSys.SetEffectEmitting(hWorld.Value(), true).IsOk());
        STRESS_CHECK(t, worldSys.StepFixed(1u, kDt).IsOk()); // 90/s * (1/60s) = 1.5 -> at most 2 particles, no spike!
        const uint64_t spawnedOnResume = wBuf->totalSpawned - spawnedBeforeMute;
        STRESS_CHECK(t, spawnedOnResume >= 1u && spawnedOnResume <= 2u);

        // Multi-world switch isolation.
        worldSys.SetActiveWorld(2u, /*destroyPreviousWorldEffects=*/false);
        STRESS_CHECK(t, worldSys.ActiveWorldKey() == 2u);
        STRESS_CHECK(t, wBuf->aliveCount == 0u);
        STRESS_CHECK(t, worldSys.TryGetRibbonTrail(hWorld.Value(), 0u)->points.IsEmpty());
    }

    // 3B. World-Space vs Local-Space Emitter Migration + Floating-Origin Shift (2D).
    float maxWorldRibbonJump = 0.0f;
    {
        EmitterDesc wsDesc;
        wsDesc.emitterId = 3200u;
        wsDesc.simulation.maxParticles = 64u;
        wsDesc.simulation.localSpace = false;
        wsDesc.simulation.seed = UINT64_C(0xABCD0001);
        wsDesc.attributeMask = Attr_Default2D;
        wsDesc.spawnRate = 60.0f; // Exactly 1 particle per tick at dt=1/60
        wsDesc.lifetimeMin = 2.0f;
        wsDesc.lifetimeMax = 2.0f;
        wsDesc.initShape.kind = InitShapeKind::Point;
        wsDesc.velocityMin = nova::vfx::Vec3(6.0f, 0.0f, 0.0f);
        wsDesc.velocityMax = nova::vfx::Vec3(6.0f, 0.0f, 0.0f);
        wsDesc.defaultZDepth = 0.5f;
        wsDesc.ribbon.enabled = true;
        wsDesc.ribbon.maxPoints = 32u;
        wsDesc.ribbon.pointLifetime = 5.0f;
        wsDesc.ribbon.minVertexDistance = 0.5f;
        wsDesc.ribbon.zDepth = 0.25f;
        wsDesc.outputCount = 2u;
        wsDesc.outputs[0].type = OutputType::CanvasQuad;
        wsDesc.outputs[1].type = OutputType::CanvasTrail;

        EmitterDesc lsDesc = wsDesc;
        lsDesc.emitterId = 3201u;
        lsDesc.simulation.localSpace = true;

        const Result<CompiledEmitter> compWs = CompileEmitter(wsDesc);
        const Result<CompiledEmitter> compLs = CompileEmitter(lsDesc);
        STRESS_CHECK(t, compWs.IsOk() && compLs.IsOk());

        VfxSystem sys;
        STRESS_CHECK(t, sys.Initialize(alloc, caps, 8u).IsOk());
        sys.SetActiveWorld(1u);
        CaptureQuadOutput2D quadOut;
        CaptureTrailOutput2D trailOut;
        STRESS_CHECK(t, sys.RegisterOutput(&quadOut).IsOk());
        STRESS_CHECK(t, sys.RegisterOutput(&trailOut).IsOk());

        const nova::vfx::Vec3 startPos(100.0f, 50.0f, 0.0f);
        Result<EffectInstanceHandle> hWs = sys.SpawnEmitter(compWs.Value(), 1u, startPos);
        Result<EffectInstanceHandle> hLs = sys.SpawnEmitter(compLs.Value(), 1u, startPos);
        // Also spawn a sentinel emitter in world 2 to prove ShiftOrigin(1, delta) does not touch world 2.
        Result<EffectInstanceHandle> hOtherWorld = sys.SpawnEmitter(compWs.Value(), 2u, nova::vfx::Vec3{500.0f, 500.0f, 0.0f});
        STRESS_CHECK(t, hWs.IsOk() && hLs.IsOk() && hOtherWorld.IsOk());

        // Emit 5 particles while moving smoothly by (+2, 0, 0) per tick.
        nova::vfx::Vec3 curPos = startPos;
        for (uint32_t s = 0u; s < 5u; ++s) {
            curPos.x += 2.0f;
            STRESS_CHECK(t, sys.SetEffectTransform(hWs.Value(), curPos).IsOk());
            STRESS_CHECK(t, sys.SetEffectTransform(hLs.Value(), curPos).IsOk());
            STRESS_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
        }

        const ParticleBufferSoA* wsBuf = sys.TryGetParticleBuffer(hWs.Value(), 0u);
        const ParticleBufferSoA* lsBuf = sys.TryGetParticleBuffer(hLs.Value(), 0u);
        const RibbonTrailBuffer* wsTrail = sys.TryGetRibbonTrail(hWs.Value(), 0u);
        const RibbonTrailBuffer* lsTrail = sys.TryGetRibbonTrail(hLs.Value(), 0u);
        STRESS_CHECK(t, wsBuf != nullptr && lsBuf != nullptr && wsTrail != nullptr && lsTrail != nullptr);
        STRESS_CHECK(t, wsBuf->aliveCount == 5u && lsBuf->aliveCount == 5u);

        // Move host transform by a jump (+320, -160, 0) and step 1 tick:
        // World-space old particles stay near x~102..110 while new particle #5 spawns at curPos.x=430!
        // Local-space particles all stay in local x~0..0.5, so extracted world coords move coherently to ~430!
        curPos = curPos + nova::vfx::Vec3(320.0f, -160.0f, 0.0f);
        STRESS_CHECK(t, sys.SetEffectTransform(hWs.Value(), curPos).IsOk());
        STRESS_CHECK(t, sys.SetEffectTransform(hLs.Value(), curPos).IsOk());
        STRESS_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
        STRESS_CHECK(t, wsBuf->aliveCount == 6u && lsBuf->aliveCount == 6u);
        STRESS_CHECK(t, wsBuf->positions.Data()[0].x < 120.0f);
        STRESS_CHECK(t, ApproxEq(wsBuf->positions.Data()[5].x, curPos.x, 1e-3f));
        STRESS_CHECK(t, lsBuf->positions.Data()[0].x < 2.0f && ApproxEq(lsBuf->positions.Data()[5].x, 0.0f, 1e-5f));

        // Verify extraction resolves local-space particles into shifted host world space.
        Capture2DUserData capBeforeShift;
        RenderExtractionContext extCtx{1u, 1u, 1u, &capBeforeShift};
        STRESS_CHECK(t, sys.Extract(extCtx).IsOk());
        uint32_t localNearNewHost = 0u;
        uint32_t worldStillOld = 0u;
        for (size_t i = 0u; i < capBeforeShift.particleCount; ++i) {
            const CapturedParticle2D& cp = capBeforeShift.particles[i];
            if (cp.localSpace) {
                if (cp.resolvedWorldPos.x >= curPos.x - 1.0f && cp.resolvedWorldPos.x <= curPos.x + 2.0f) {
                    ++localNearNewHost;
                }
            } else if (cp.resolvedWorldPos.x < 120.0f) {
                ++worldStillOld;
            }
        }
        STRESS_CHECK(t, localNearNewHost == 6u && worldStillOld == 5u);

        // Snapshot exact positions before large floating-origin shift.
        FixedArray<nova::vfx::Vec3, 6u> wsPosBefore{};
        FixedArray<nova::vfx::Vec3, 6u> lsPosBefore{};
        for (uint32_t i = 0u; i < 6u; ++i) {
            wsPosBefore[i] = wsBuf->positions.Data()[i];
            lsPosBefore[i] = lsBuf->positions.Data()[i];
        }
        const size_t wsTrailCountBefore = wsTrail->points.Size();
        const nova::vfx::Vec3 wsTrailNewestBefore = wsTrail->points.Data()[wsTrailCountBefore - 1u].position;
        const nova::vfx::Vec3 lsTrailNewestBefore = lsTrail->points.Data()[lsTrail->points.Size() - 1u].position;

        // Non-finite ShiftOrigin must be ignored.
        const uint64_t fpBeforeBadShift = sys.ComputeStateFingerprint();
        sys.ShiftOrigin(1u, nova::vfx::Vec3(nanf(""), 0.0f, 0.0f));
        sys.ShiftOrigin(1u, nova::vfx::Vec3(INFINITY, 0.0f, 0.0f));
        STRESS_CHECK(t, sys.ComputeStateFingerprint() == fpBeforeBadShift);

        // Apply exact power-of-two floating-origin shift delta = (-4096, +2048, -1024).
        const nova::vfx::Vec3 delta(-4096.0f, 2048.0f, -1024.0f);
        sys.ShiftOrigin(1u, delta);
        curPos += delta;

        // World-space particles & ribbon points shifted by exact delta; local-space raw buffers bit-identical!
        for (uint32_t i = 0u; i < 6u; ++i) {
            const nova::vfx::Vec3 wp = wsBuf->positions.Data()[i];
            STRESS_CHECK(t, ApproxEq(wp.x - wsPosBefore[i].x, delta.x, 1e-5f));
            STRESS_CHECK(t, ApproxEq(wp.y - wsPosBefore[i].y, delta.y, 1e-5f));
            STRESS_CHECK(t, ApproxEq(wp.z - wsPosBefore[i].z, delta.z, 1e-5f));

            const nova::vfx::Vec3 lp = lsBuf->positions.Data()[i];
            STRESS_CHECK(t, CanonicalFloatBits(lp.x) == CanonicalFloatBits(lsPosBefore[i].x));
            STRESS_CHECK(t, CanonicalFloatBits(lp.y) == CanonicalFloatBits(lsPosBefore[i].y));
            STRESS_CHECK(t, CanonicalFloatBits(lp.z) == CanonicalFloatBits(lsPosBefore[i].z));
        }
        const nova::vfx::Vec3 wsTrailNewestAfter = wsTrail->points.Data()[wsTrailCountBefore - 1u].position;
        STRESS_CHECK(t, ApproxEq(wsTrailNewestAfter.x - wsTrailNewestBefore.x, delta.x, 1e-5f));
        STRESS_CHECK(t, ApproxEq(wsTrailNewestAfter.y - wsTrailNewestBefore.y, delta.y, 1e-5f));
        STRESS_CHECK(t, ApproxEq(wsTrailNewestAfter.z - wsTrailNewestBefore.z, delta.z, 1e-5f));
        STRESS_CHECK(t, ApproxEq(wsTrail->lastAnchor.x - wsTrailNewestBefore.x, delta.x, 1e-5f));

        // Local-space ribbon unchanged in local buffer.
        const nova::vfx::Vec3 lsTrailNewestAfter = lsTrail->points.Data()[lsTrail->points.Size() - 1u].position;
        STRESS_CHECK(t, CanonicalFloatBits(lsTrailNewestAfter.x) == CanonicalFloatBits(lsTrailNewestBefore.x));

        // Continue moving smoothly by (+2, 0, 0) per tick for 10 ticks after origin shift:
        // verify zero cross-screen streak on world-space ribbon and exact emission at shifted origin!
        const size_t idxPrePostShiftBoundary = wsTrail->points.Size() - 1u;
        for (uint32_t s = 0u; s < 10u; ++s) {
            curPos.x += 2.0f;
            STRESS_CHECK(t, sys.SetEffectTransform(hWs.Value(), curPos).IsOk());
            STRESS_CHECK(t, sys.SetEffectTransform(hLs.Value(), curPos).IsOk());
            STRESS_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
        }
        STRESS_CHECK(t, wsBuf->aliveCount == 16u && lsBuf->aliveCount == 16u);
        STRESS_CHECK(t, ApproxEq(wsBuf->positions.Data()[15].x, curPos.x, 1e-3f));
        STRESS_CHECK(t, ApproxEq(lsBuf->positions.Data()[15].x, 0.0f, 1e-5f));

        // Check every ribbon segment across the post-shift boundary has length ~2.0 (NOT ~4096!).
        for (size_t i = idxPrePostShiftBoundary + 1u; i < wsTrail->points.Size(); ++i) {
            const nova::vfx::Vec3 a = wsTrail->points.Data()[i - 1u].position;
            const nova::vfx::Vec3 b = wsTrail->points.Data()[i].position;
            const float dx = b.x - a.x;
            const float dy = b.y - a.y;
            const float dz = b.z - a.z;
            const float dist = sqrtf(dx * dx + dy * dy + dz * dz);
            if (dist > maxWorldRibbonJump) {
                maxWorldRibbonJump = dist;
            }
        }
        STRESS_CHECK(t, maxWorldRibbonJump > 1.5f && maxWorldRibbonJump < 2.5f);

        // Verify post-shift extraction of local-space particles matches shifted host world position.
        Capture2DUserData capAfterShift;
        RenderExtractionContext extAfter{1u, 1u, 2u, &capAfterShift};
        STRESS_CHECK(t, sys.Extract(extAfter).IsOk());
        uint32_t localAfterShiftValid = 0u;
        for (size_t i = 0u; i < capAfterShift.particleCount; ++i) {
            const CapturedParticle2D& cp = capAfterShift.particles[i];
            if (cp.localSpace && cp.resolvedWorldPos.x >= curPos.x - 1.0f && cp.resolvedWorldPos.x <= curPos.x + 3.0f &&
                ApproxEq(cp.resolvedWorldPos.y, curPos.y, 1e-3f)) {
                ++localAfterShiftValid;
            }
        }
        STRESS_CHECK(t, localAfterShiftValid == 16u);
        groupHash.MixU64(sys.ComputeStateFingerprint());
    }

    // 3C. Two-phase PrepareFixedStep / CommitPreparedStep 60-cycle zero-alloc stress,
    //     DiscardPreparedStep rollback parity, single-publish guard, and device-restore emitter survival.
    {
        EmitterDesc tpDesc;
        tpDesc.emitterId = 3300u;
        tpDesc.simulation.maxParticles = 128u;
        tpDesc.simulation.localSpace = false;
        tpDesc.simulation.seed = UINT64_C(0x51A6E001);
        tpDesc.attributeMask = Attr_Default2D;
        tpDesc.spawnRate = 120.0f;
        tpDesc.burstCount = 1u;
        tpDesc.bursts[0] = BurstEntry{0.0f, 8u, 1u, 0.0f};
        tpDesc.lifetimeMin = 0.5f;
        tpDesc.lifetimeMax = 0.8f;
        tpDesc.alphaOverLife.keyCount = 2u;
        tpDesc.alphaOverLife.interpMode = CurveInterpMode::SmoothStep;
        tpDesc.alphaOverLife.keys[0] = AlphaKey{0.0f, 1.0f};
        tpDesc.alphaOverLife.keys[1] = AlphaKey{1.0f, 0.0f};
        tpDesc.ribbon.enabled = true;
        tpDesc.ribbon.maxPoints = 32u;
        tpDesc.ribbon.pointLifetime = 0.8f;
        tpDesc.ribbon.minVertexDistance = 0.5f;
        tpDesc.outputCount = 2u;
        tpDesc.outputs[0].type = OutputType::CanvasQuad;
        tpDesc.outputs[0].blendMode = static_cast<uint8_t>(BlendMode::PremultipliedAlpha);
        tpDesc.outputs[1].type = OutputType::CanvasTrail;
        tpDesc.outputs[1].blendMode = static_cast<uint8_t>(BlendMode::PremultipliedAlpha);

        const Result<CompiledEmitter> compTp = CompileEmitter(tpDesc);
        STRESS_CHECK(t, compTp.IsOk());

        VfxSystem sysTp;
        VfxSystem sysRef;
        STRESS_CHECK(t, sysTp.Initialize(alloc, caps, 4u).IsOk());
        STRESS_CHECK(t, sysRef.Initialize(alloc, caps, 4u).IsOk());
        sysTp.SetActiveWorld(1u);
        sysRef.SetActiveWorld(1u);

        const Result<EffectInstanceHandle> hTp = sysTp.SpawnEmitter(compTp.Value(), 1u, nova::vfx::Vec3{0.0f, 0.0f, 0.0f});
        const Result<EffectInstanceHandle> hRef = sysRef.SpawnEmitter(compTp.Value(), 1u, nova::vfx::Vec3{0.0f, 0.0f, 0.0f});
        STRESS_CHECK(t, hTp.IsOk() && hRef.IsOk());

        // Warmup staging pools on ticks 1..2.
        for (uint64_t tick = 1u; tick <= 2u; ++tick) {
            const nova::vfx::Vec3 p(static_cast<float>(tick) * 2.0f, 0.0f, 0.0f);
            STRESS_CHECK(t, sysTp.StageEffectTransform(hTp.Value(), p).IsOk());
            STRESS_CHECK(t, sysTp.PrepareFixedStep(tick, kDt).IsOk() && sysTp.CommitPreparedStep());
            STRESS_CHECK(t, sysRef.SetEffectTransform(hRef.Value(), p).IsOk() && sysRef.StepFixed(1u, kDt).IsOk());
        }

        // Measure 60 consecutive two-phase cycles: MUST incur 0 heap allocations and 0 frees!
        const uint64_t allocsBefore60 = heap.TotalAllocationCount();
        const uint64_t freesBefore60 = heap.TotalDeallocationCount();
        for (uint64_t tick = 3u; tick <= 62u; ++tick) {
            const nova::vfx::Vec3 p(static_cast<float>(tick) * 2.0f, 0.0f, 0.0f);
            STRESS_CHECK(t, sysTp.StageEffectTransform(hTp.Value(), p).IsOk());
            STRESS_CHECK(t, sysTp.PrepareFixedStep(tick, kDt).IsOk());
            STRESS_CHECK(t, sysTp.CommitPreparedStep());
            STRESS_CHECK(t, !sysTp.CommitPreparedStep()); // Duplicate commit rejected
            STRESS_CHECK(t, sysRef.SetEffectTransform(hRef.Value(), p).IsOk() && sysRef.StepFixed(1u, kDt).IsOk());
        }
        STRESS_CHECK(t, heap.TotalAllocationCount() == allocsBefore60);
        STRESS_CHECK(t, heap.TotalDeallocationCount() == freesBefore60);
        STRESS_CHECK(t, sysTp.ComputeStateFingerprint() == sysRef.ComputeStateFingerprint());

        // DiscardPreparedStep rollback byte-parity + retry + duplicate tick rejection.
        const uint64_t fpBeforeDiscard = sysTp.ComputeStateFingerprint();
        STRESS_CHECK(t, sysTp.PrepareFixedStep(62u, kDt).Code() == ErrorCode::AlreadyExists);
        STRESS_CHECK(t, sysTp.PrepareFixedStep(63u, kDt).IsOk());
        sysTp.DiscardPreparedStep();
        STRESS_CHECK(t, sysTp.ComputeStateFingerprint() == fpBeforeDiscard);
        STRESS_CHECK(t, sysTp.PrepareFixedStep(63u, kDt).IsOk() && sysTp.CommitPreparedStep());

        // Device-loss suspension + restore preserves active particles & ribbon without duplicate emissions.
        const ParticleBufferSoA* pb = sysTp.TryGetParticleBuffer(hTp.Value(), 0u);
        const RibbonTrailBuffer* rb = sysTp.TryGetRibbonTrail(hTp.Value(), 0u);
        STRESS_CHECK(t, pb != nullptr && pb->aliveCount > 0u && rb != nullptr && rb->points.Size() > 2u);
        const uint64_t spawnedAtLoss = pb->totalSpawned;
        sysTp.SetEmissionSuspended(true);
        STRESS_CHECK(t, sysTp.PrepareFixedStep(63u, kDt).Code() == ErrorCode::AlreadyExists);
        STRESS_CHECK(t, sysTp.PrepareFixedStep(64u, kDt).IsOk() && sysTp.CommitPreparedStep());
        pb = sysTp.TryGetParticleBuffer(hTp.Value(), 0u);
        STRESS_CHECK(t, pb != nullptr && pb->totalSpawned == spawnedAtLoss && pb->aliveCount > 0u);
        sysTp.SetEmissionSuspended(false);
        STRESS_CHECK(t, sysTp.PrepareFixedStep(65u, kDt).IsOk() && sysTp.CommitPreparedStep());
        pb = sysTp.TryGetParticleBuffer(hTp.Value(), 0u);
        STRESS_CHECK(t, pb != nullptr && pb->totalSpawned > spawnedAtLoss);
        groupHash.MixU64(sysTp.ComputeStateFingerprint());
    }

    groupHash.MixU64(pausedWorldFp);
    groupHash.MixU64(resumedWorldFp);
    groupHash.MixU64(uiActiveFp);

    STRESS_CHECK(t, heap.ActiveBytes() == startActiveBytes && heap.ActiveCount() == startActiveCount);
    printf("STRESS_G3 pause_parity=1 ui_isolated=1 ws_ribbon_max_jump=%.3f hash=%016" PRIx64 "\n",
           static_cast<double>(maxWorldRibbonJump), groupHash.value);
}

// ============================================================================
// Group 4: 100K Particles Update Step P95 Performance Benchmark
// ============================================================================
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
void TestGroup4_Benchmark100KParticlesP95(TestState& t, HeapAllocator& heap) noexcept {
    const AllocatorContext alloc = heap.Context();
    const rhi::DeviceCaps caps = rhi::NullDevice::NullCaps();
    const uint64_t startActiveBytes = heap.ActiveBytes();
    const uint64_t startActiveCount = heap.ActiveCount();

    constexpr uint32_t kTargetParticles = 100000u;
    constexpr uint32_t kWarmupSteps = 32u; // 0.53s > lifetimeMin 0.50s -> steady-state churn active
    constexpr uint32_t kMeasureSteps = 60u;
    constexpr float kDt = 1.0f / 60.0f;

    EmitterDesc benchDesc;
    benchDesc.emitterId = 4000u;
    benchDesc.simulation.maxParticles = kTargetParticles;
    benchDesc.simulation.localSpace = false;
    benchDesc.simulation.simMode = SimMode::CpuOnly;
    benchDesc.simulation.dimensionMode = 2u;
    benchDesc.simulation.seed = UINT64_C(0x100000B3EC400001);
    benchDesc.simulation.streamId = 99u;
    benchDesc.attributeMask =
        Attr_Position | Attr_Velocity | Attr_Color | Attr_Age | Attr_Lifetime | Attr_Size | Attr_Rotation | Attr_SubUV;
    benchDesc.spawnRate = 150000.0f; // Keeps pool pinned at 100,000 while dying particles swap-remove & respawn
    benchDesc.burstCount = 1u;
    benchDesc.bursts[0] = BurstEntry{0.0f, kTargetParticles, 1u, 0.0f};
    benchDesc.lifetimeMin = 0.50f;
    benchDesc.lifetimeMax = 1.50f;
    benchDesc.initShape.kind = InitShapeKind::Circle;
    benchDesc.initShape.radius = 25.0f;
    benchDesc.velocityMin = nova::vfx::Vec3(-20.0f, -10.0f, 0.0f);
    benchDesc.velocityMax = nova::vfx::Vec3(20.0f, 40.0f, 0.0f);
    benchDesc.radialSpeedMin = 2.0f;
    benchDesc.radialSpeedMax = 12.0f;
    benchDesc.initialSizeMin = Vec2(2.0f, 2.0f);
    benchDesc.initialSizeMax = Vec2(6.0f, 6.0f);
    benchDesc.angularVelocity = 1.25f;
    benchDesc.gravity = nova::vfx::Vec3(0.0f, -9.81f, 0.0f);
    benchDesc.drag = 0.15f;
    benchDesc.sizeOverLife.keys[0] = SizeKey{0.0f, Vec2(2.0f, 2.0f)};
    benchDesc.sizeOverLife.keys[1] = SizeKey{0.4f, Vec2(5.0f, 5.0f)};
    benchDesc.sizeOverLife.keys[2] = SizeKey{1.0f, Vec2(0.5f, 0.5f)};
    benchDesc.sizeOverLife.keyCount = 3u;
    benchDesc.colorOverLife.keys[0] = ColorKey{0.0f, PackRGBA8(255u, 240u, 180u, 255u)};
    benchDesc.colorOverLife.keys[1] = ColorKey{0.6f, PackRGBA8(255u, 120u, 30u, 200u)};
    benchDesc.colorOverLife.keys[2] = ColorKey{1.0f, PackRGBA8(80u, 20u, 10u, 0u)};
    benchDesc.colorOverLife.keyCount = 3u;
    benchDesc.subUv.columns = 4u;
    benchDesc.subUv.rows = 4u;
    benchDesc.subUv.frameCount = 16u;
    benchDesc.subUv.fps = 0.0f;
    benchDesc.subUv.loop = true;

    uint64_t finalFp = 0u;
    uint64_t killed = 0u;
    uint64_t spawned = 0u;
    uint64_t dropped = 0u;
    uint64_t hotAllocs = 0u;
    uint64_t hotFrees = 0u;
    uint32_t alive = 0u;
    FixedArray<uint64_t, kMeasureSteps> samplesNs{};

    {
        const Result<CompiledEmitter> compiled = CompileEmitter(benchDesc);
        STRESS_CHECK(t, compiled.IsOk());

        VfxSystem sys;
        STRESS_CHECK(t, sys.Initialize(alloc, caps, 4u).IsOk());
        sys.SetActiveWorld(1u);
        Result<EffectInstanceHandle> h = sys.SpawnEmitter(compiled.Value(), 1u, nova::vfx::Vec3{0.0f, 0.0f, 0.0f});
        STRESS_CHECK(t, h.IsOk());

        // Warmup to populate all 100,000 slots and enter steady-state churn.
        STRESS_CHECK(t, sys.StepFixed(kWarmupSteps, kDt).IsOk());
        const ParticleBufferSoA* buf = sys.TryGetParticleBuffer(h.Value(), 0u);
        STRESS_CHECK(t, buf != nullptr && buf->aliveCount == kTargetParticles);

        const uint64_t allocsBefore = heap.TotalAllocationCount();
        const uint64_t freesBefore = heap.TotalDeallocationCount();
        HostClock clock;

        for (uint32_t s = 0u; s < kMeasureSteps; ++s) {
            const uint64_t t0 = clock.NowNs();
            STRESS_CHECK(t, sys.StepFixed(1u, kDt).IsOk());
            const uint64_t t1 = clock.NowNs();
            samplesNs[s] = (t1 >= t0) ? (t1 - t0) : 0u;
        }

        hotAllocs = heap.TotalAllocationCount() - allocsBefore;
        hotFrees = heap.TotalDeallocationCount() - freesBefore;
        STRESS_CHECK(t, hotAllocs == 0u && hotFrees == 0u);

        alive = buf->aliveCount;
        killed = buf->totalKilled;
        spawned = buf->totalSpawned;
        dropped = buf->droppedSpawns;
        STRESS_CHECK(t, alive == kTargetParticles);
        STRESS_CHECK(t, killed > 50000u);
        STRESS_CHECK(t, spawned - killed == alive);
        finalFp = sys.ComputeStateFingerprint();
    }

    STRESS_CHECK(t, heap.ActiveBytes() == startActiveBytes && heap.ActiveCount() == startActiveCount);

    uint64_t sumNs = 0u;
    for (uint32_t s = 0u; s < kMeasureSteps; ++s) {
        sumNs += samplesNs[s];
    }
    SortU64Ascending(samplesNs.Data(), kMeasureSteps);

    const uint64_t minNs = samplesNs[0u];
    const uint64_t p50Ns = samplesNs[(kMeasureSteps * 50u) / 100u];
    // Nearest-rank P95: ceil(0.95 * 60) - 1 = 57 - 1 = 56
    const uint64_t p95Ns = samplesNs[(kMeasureSteps * 95u + 99u) / 100u - 1u];
    // Nearest-rank P99: ceil(0.99 * 60) - 1 = 60 - 1 = 59
    const uint64_t p99Ns = samplesNs[(kMeasureSteps * 99u + 99u) / 100u - 1u];
    const uint64_t maxNs = samplesNs[kMeasureSteps - 1u];
    const double meanMs = (static_cast<double>(sumNs) / static_cast<double>(kMeasureSteps)) * 1e-6;
    const double minMs = static_cast<double>(minNs) * 1e-6;
    const double p50Ms = static_cast<double>(p50Ns) * 1e-6;
    const double p95Ms = static_cast<double>(p95Ns) * 1e-6;
    const double p99Ms = static_cast<double>(p99Ns) * 1e-6;
    const double maxMs = static_cast<double>(maxNs) * 1e-6;
    const double mpps = (meanMs > 0.0) ? (static_cast<double>(kTargetParticles) / (meanMs * 1000.0)) : 0.0;

    STRESS_CHECK(t, p95Ns > 0u);

    // Line 1: Strictly deterministic state & churn counters (cross-target SHA-256 verified).
    printf("STRESS_G4_STATE particles=%u steps=%u hot_allocs=%" PRIu64 " hot_frees=%" PRIu64 " killed=%" PRIu64
           " spawned=%" PRIu64 " dropped=%" PRIu64 " hash=%016" PRIx64 "\n",
           alive, kMeasureSteps, hotAllocs, hotFrees, killed, spawned, dropped, finalFp);
    // Line 2: Host-measured latency percentiles (parsed & verified per target).
    printf("STRESS_G4_PERF min_ms=%.3f p50_ms=%.3f p95_ms=%.3f p99_ms=%.3f max_ms=%.3f mean_ms=%.3f mpps=%.2f\n",
           minMs, p50Ms, p95Ms, p99Ms, maxMs, meanMs, mpps);
}

} // namespace

int main() {
    nova::HeapAllocator heap;
    TestState state;

    TestGroup1_PoolSaturationAndOomGracefulCap(state, heap);
    TestGroup2_BurstAndSubEmitterCrossTargetDeterminism(state, heap);
    TestGroup3_PauseResumeClockIsolationAndOriginRebase(state, heap);
    TestGroup4_Benchmark100KParticlesP95(state, heap);

    const uint64_t leaks = heap.ActiveCount() + heap.ActiveBytes() + heap.InvalidDeallocationCount() +
                           heap.CrossContextDeallocationCount();
    STRESS_CHECK(state, leaks == 0u);

    printf("VFX_STRESS_SUMMARY groups=4 checks=%u failures=%u leaks=%" PRIu64 "\n", state.checks, state.failures,
           leaks);
    return (state.failures == 0u && leaks == 0u) ? 0 : 1;
}
