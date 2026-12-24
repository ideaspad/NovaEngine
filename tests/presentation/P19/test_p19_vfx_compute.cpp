#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "memory/allocator.hpp"
#include "vfx_compute.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::compute;

int gFailures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        printf("[FAIL] line %d: %s\n", line, expr);
        ++gFailures;
    }
}

template <typename T>
[[nodiscard]] bool ResizeTestArray(Array<T>& arr, size_t count) noexcept {
    arr.Clear();
    if (count > arr.Capacity() && !arr.Reserve(count)) {
        return false;
    }
    for (size_t i = 0u; i < count; ++i) {
        if (!arr.TryEmplaceBack()) {
            return false;
        }
    }
    return true;
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

[[nodiscard]] bool NearF32(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] ComputeDeviceCapabilities MakeCapableComputeDevice(
    rhi::BackendType backend = rhi::BackendType::D3D12,
    rhi::GraphicsProfile profile = rhi::GraphicsProfile::WindowsD3D12,
    bool withIndirect = true, uint64_t deviceGen = 1u) noexcept {
    ComputeDeviceCapabilities caps{};
    caps.backend = backend;
    caps.profile = profile;
    caps.tier = rhi::DeviceTier::Tier2;
    caps.deviceGeneration = deviceGen;
    caps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
    caps.queueSupportsComputeAndGraphics = true;
    caps.maxWorkgroupSizeX = 256u;
    caps.maxWorkgroupSizeY = 256u;
    caps.maxWorkgroupSizeZ = 64u;
    caps.maxWorkgroupInvocations = 256u;
    caps.maxSharedMemoryBytes = 16384u;
    caps.maxDispatchGroupsX = 65535u;
    caps.maxComputeStorageBuffersWrite = 8u;
    caps.maxVertexStorageBuffersRead = 8u;
    caps.maxStorageBufferBindingSize = UINT64_C(64) * 1024u * 1024u;
    caps.minStorageBufferOffsetAlignment = 256u;
    caps.maxDrawInstances = 65536u;
    caps.supportsAnalyticGpu = true;
    caps.supportsDirectInstancedComputeDraw = true;
    caps.supportsSingleDrawIndexedIndirect = withIndirect;
    caps.supportsAsyncCompletionSummary = true;
    caps.pipelinesVerified = true;
    caps.recoveryHistorySupported = true;
    caps.computeKernelVariantAvailable = true;
    return caps;
}

// ============================================================================
// Test 1: Resident State Page Layout, Checked 64-bit Math, Quantize, & Channel RNG
// ============================================================================
void TestStatePageLayoutAndRng() noexcept {
    // Reference capacity=128 layout from docs/architecture/presentation/particle-compute.md §3.
    const Result<StatePageLayout> baseRes = ComputeStatePageLayout(128u, StateColumn_Base, 256u, 1u);
    CHECK(baseRes.IsOk());
    if (baseRes.IsOk()) {
        const StatePageLayout& l = baseRes.Value();
        CHECK(l.headerOffset == 0u);
        CHECK(l.positionOffset == 64u);
        CHECK(l.velocityOffset == 1088u);
        CHECK(l.lifetimeExpireOffset == 2112u);
        CHECK(l.birthSeqOffset == 3136u);
        CHECK(l.rotationAngVelOffset == 4160u);
        CHECK(l.sizeOffset == 5184u);
        CHECK(l.colorOffset == 6208u);
        CHECK(l.birthStepOffset == 6720u);
        CHECK(l.basePageBytes == 7744u);
        CHECK(l.alignedPageStrideBytes == 7936u);
    }

    const Result<StatePageLayout> bothCustomRes =
        ComputeStatePageLayout(128u, StateColumn_Custom1 | StateColumn_Custom2, 256u, 1u);
    CHECK(bothCustomRes.IsOk());
    if (bothCustomRes.IsOk()) {
        const StatePageLayout& l = bothCustomRes.Value();
        CHECK(l.custom1Offset == 7744u);
        CHECK(l.custom2Offset == 9792u);
        CHECK(l.basePageBytes == 11840u);
        CHECK(l.alignedPageStrideBytes == 12032u);
        CHECK(l.layoutDigest != baseRes.Value().layoutDigest);
    }

    // Custom2 alone starts right after BirthStep (7744) and yields a distinct layout digest.
    const Result<StatePageLayout> custom2OnlyRes = ComputeStatePageLayout(128u, StateColumn_Custom2, 256u, 1u);
    CHECK(custom2OnlyRes.IsOk());
    if (custom2OnlyRes.IsOk()) {
        const StatePageLayout& l = custom2OnlyRes.Value();
        CHECK(!l.HasCustom1() && l.HasCustom2());
        CHECK(l.custom2Offset == 7744u);
        CHECK(l.basePageBytes == 9792u);
        CHECK(l.layoutDigest != baseRes.Value().layoutDigest);
        CHECK(l.layoutDigest != bothCustomRes.Value().layoutDigest);
    }

    // Invalid inputs & overflow checks.
    CHECK(ComputeStatePageLayout(0u).IsErr());
    CHECK(ComputeStatePageLayout(128u, 0x100u).IsErr());
    CHECK(ComputeStatePageLayout(128u, StateColumn_Base, 192u).IsErr());
    CHECK(ComputeStatePageLayout(0x40000000u, StateColumn_AllKnown, 256u).Code() == ErrorCode::SizeOverflow);

    uint64_t overflowOut = 0u;
    CHECK(!CheckAddU64(UINT64_MAX, 1u, overflowOut));
    CHECK(!CheckMulU64(UINT64_MAX / 2u + 2u, 2u, overflowOut));
    CHECK(!CheckByteRangeU64(8u, 1u, UINT64_MAX));

    // Expire step delta quantization & u32 overflow rejection.
    const Result<uint32_t> q30 = QuantizeExpireStepDelta(0.25f, 1.0f / 120.0f);
    CHECK(q30.IsOk() && q30.Value() == 30u);
    const Result<uint32_t> q90 = QuantizeExpireStepDelta(0.75f, 1.0f / 120.0f);
    CHECK(q90.IsOk() && q90.Value() == 90u);
    CHECK(QuantizeExpireStepDelta(0.0f, 1.0f / 120.0f).IsErr());
    CHECK(QuantizeExpireStepDelta(1.0e20f, 1.0f / 120.0f).Code() == ErrorCode::Overflow);

    // Channel RNG canonical vector (vfx.md §4.2): words [1,0,7,0,0,0,1] -> 0x937b451d.
    const uint32_t rngVec = ComputeChannelRandomU32(1u, 7u, 0u, 1u);
    CHECK(rngVec == 0x937b451du);
    const float xi = ComputeChannelRandom01(1u, 7u, 0u, 1u);
    CHECK(xi >= 0.0f && xi < 1.0f);
}

// ============================================================================
// Test 2: Hierarchical Workgroup Exclusive Prefix Scan (0, 4, 65/wg64, 130/wg64, 4100/wg64)
// ============================================================================
void TestHierarchicalPrefixScan(AllocatorContext alloc) noexcept {
    // Empty input.
    {
        Array<uint32_t> prefix(alloc);
        const Result<uint32_t> total = KernelExclusivePrefixScan(Span<const uint32_t>{}, 64u, alloc, prefix);
        CHECK(total.IsOk() && total.Value() == 0u && prefix.IsEmpty());
    }

    // Canonical 4-element aliveBits [1, 0, 1, 0] -> exclusive prefix [0, 1, 1, 2], total 2.
    {
        const uint32_t bits[4] = {1u, 0u, 1u, 0u};
        Array<uint32_t> prefix(alloc);
        const Result<uint32_t> total = KernelExclusivePrefixScan(Span<const uint32_t>(bits, 4u), 64u, alloc, prefix);
        CHECK(total.IsOk() && total.Value() == 2u);
        CHECK(prefix.Size() == 4u && prefix[0u] == 0u && prefix[1u] == 1u && prefix[2u] == 1u && prefix[3u] == 2u);
    }

    // 65 elements with wgSize 64 (2 groups, tail has 1 active lane; verify both sides & last element).
    {
        Array<uint32_t> bits(alloc);
        CHECK(ResizeTestArray(bits, 65u));
        for (uint32_t i = 0u; i < 65u; ++i) {
            bits[i] = (i == 0u || i == 31u || i == 63u || i == 64u) ? 1u : 0u;
        }
        Array<uint32_t> prefix(alloc);
        uint32_t passes = 0u;
        const Result<uint32_t> total = KernelExclusivePrefixScan(bits.AsSpan(), 64u, alloc, prefix, &passes);
        CHECK(total.IsOk() && total.Value() == 4u && passes == 2u);
        CHECK(prefix[0u] == 0u && prefix[31u] == 1u && prefix[63u] == 2u && prefix[64u] == 3u);
    }

    // 130 elements with wgSize 64 (3 groups, last group has 2 active lanes per particle-compute.md §4.2).
    {
        Array<uint32_t> bits(alloc);
        CHECK(ResizeTestArray(bits, 130u));
        uint32_t expected = 0u;
        for (uint32_t i = 0u; i < 130u; ++i) {
            bits[i] = (i % 3u == 0u) ? 1u : 0u;
            expected += bits[i];
        }
        Array<uint32_t> prefix(alloc);
        const Result<uint32_t> total = KernelExclusivePrefixScan(bits.AsSpan(), 64u, alloc, prefix);
        CHECK(total.IsOk() && total.Value() == expected);
        uint32_t run = 0u;
        for (uint32_t i = 0u; i < 130u; ++i) {
            CHECK(prefix[i] == run);
            run += bits[i];
        }
    }

    // Multi-level recursion: 4100 elements with wgSize 64 -> 65 groups -> 2 level-2 groups -> 3 passes.
    {
        Array<uint32_t> bits(alloc);
        CHECK(ResizeTestArray(bits, 4100u));
        uint32_t expected = 0u;
        for (uint32_t i = 0u; i < 4100u; ++i) {
            bits[i] = (i & 1u);
            expected += bits[i];
        }
        Array<uint32_t> prefix(alloc);
        uint32_t passes = 0u;
        const Result<uint32_t> total = KernelExclusivePrefixScan(bits.AsSpan(), 64u, alloc, prefix, &passes);
        CHECK(total.IsOk() && total.Value() == expected && passes == 3u);
        CHECK(prefix[4099u] == expected - 1u);
    }
}

// ============================================================================
// Test 3: Canonical P19.a Compaction (alive 1010, cap 4, +3 new -> 0,2,4,5) & Child Handoff
// ============================================================================
void TestCanonicalCompactionAndCascadeHandoff(AllocatorContext alloc) noexcept {
    // particle-compute.md §6:
    // Cap 4, step-start birthSeq 0,1,2,3; aliveBits 1,0,1,0; exclusive prefix 0,1,1,2;
    // +3 new spawns -> step-end birthSeq 0,2,4,5, dropped=1, nextBirthSeq=6, new age=0;
    // 2 death events routed to independent empty child pool in exact order 1,3, stepped only on next substep.
    const Result<StatePageLayout> layoutRes = ComputeStatePageLayout(4u, StateColumn_Base, 256u, 1u);
    CHECK(layoutRes.IsOk());
    const StatePageLayout layout = layoutRes.Value();

    StatePageBuffer parentRead;
    StatePageBuffer parentWrite;
    StatePageBuffer childWrite;
    CHECK(parentRead.Allocate(alloc, layout).IsOk());
    CHECK(parentWrite.Allocate(alloc, layout).IsOk());
    CHECK(childWrite.Allocate(alloc, layout).IsOk());

    StatePageHeader hdr{};
    hdr.aliveCount = 4u;
    hdr.capacity = 4u;
    hdr.SetNextBirthSeq(4u);
    hdr.SetSubstepIndex(10u);
    parentRead.WriteHeader(hdr);

    // Slots 0 & 2 live (expireStepDelta=20), slots 1 & 3 expire at step 11 (expireStepDelta=11, birthStep=0).
    for (uint32_t i = 0u; i < 4u; ++i) {
        ComputeParticleRecord r{};
        r.position = Vec2(static_cast<float>(i * 10u), 0.0f);
        r.velocity = Vec2(1.0f, 0.0f);
        r.lifetime = (i == 0u || i == 2u) ? 2.0f : 1.1f;
        r.expireStepDelta = (i == 0u || i == 2u) ? 20u : 11u;
        r.birthSeq = static_cast<uint64_t>(i);
        r.birthStep = 0u;
        parentRead.WriteParticle(i, r);
    }

    ComputeEmitterSimParams params{};
    params.emitterId = 20u;
    params.stepDt = 0.1f;
    params.emitDeathEvents = true;
    params.deathChildEmitterId = 30u;
    params.deathSpawnCount = 1u;
    params.deathInheritVelocity = 0.5f;

    Array<uint32_t> aliveBits(alloc);
    Array<ComputeParticleRecord> staging(alloc);
    Array<ComputeDeathEvent> deaths(alloc);
    const Result<uint32_t> survRes = KernelAgeAndMark(parentRead, params, 11u, aliveBits, staging, deaths);
    CHECK(survRes.IsOk() && survRes.Value() == 2u);
    CHECK(aliveBits.Size() == 4u && aliveBits[0u] == 1u && aliveBits[1u] == 0u && aliveBits[2u] == 1u &&
          aliveBits[3u] == 0u);
    CHECK(deaths.Size() == 2u && deaths[0u].parentBirthSeq == 1u && deaths[1u].parentBirthSeq == 3u);

    Array<uint32_t> prefix(alloc);
    const Result<uint32_t> scanRes = KernelExclusivePrefixScan(aliveBits.AsSpan(), 64u, alloc, prefix);
    CHECK(scanRes.IsOk() && scanRes.Value() == 2u);
    CHECK(prefix[0u] == 0u && prefix[1u] == 1u && prefix[2u] == 1u && prefix[3u] == 2u);

    const Result<uint32_t> compRes =
        KernelStableCompact(parentRead, aliveBits.AsSpan(), prefix.AsSpan(), staging.AsSpan(), 11u, parentWrite);
    CHECK(compRes.IsOk() && compRes.Value() == 2u);

    ComputeSpawnRequest newSpawns[3]{};
    for (uint32_t k = 0u; k < 3u; ++k) {
        newSpawns[k].position = Vec2(100.0f + static_cast<float>(k), 0.0f);
        newSpawns[k].velocity = Vec2(5.0f, 0.0f);
        newSpawns[k].lifetime = 1.0f;
        newSpawns[k].expireStepDelta = 10u;
    }
    uint64_t dropped = 0u;
    const Result<uint32_t> emitRes = KernelNormalEmit(parentWrite, Span<const ComputeSpawnRequest>(newSpawns, 3u), 11u, dropped);
    CHECK(emitRes.IsOk() && emitRes.Value() == 2u);
    CHECK(dropped == 1u);

    const StatePageHeader endHdr = parentWrite.ReadHeader();
    CHECK(endHdr.aliveCount == 4u);
    CHECK(endHdr.NextBirthSeq() == 6u);
    CHECK(endHdr.StepDropped() == 1u);
    CHECK(parentWrite.ReadParticle(0u).birthSeq == 0u);
    CHECK(parentWrite.ReadParticle(1u).birthSeq == 2u);
    CHECK(parentWrite.ReadParticle(2u).birthSeq == 4u);
    CHECK(parentWrite.ReadParticle(3u).birthSeq == 5u);
    // Newly spawned particles have birthStep == 11 (age 0) and were NOT integrated at step 11.
    CHECK(parentWrite.ReadParticle(2u).birthStep == 11u && NearF32(parentWrite.ReadParticle(2u).position.x, 100.0f));
    CHECK(parentWrite.ReadParticle(3u).birthStep == 11u && NearF32(parentWrite.ReadParticle(3u).position.x, 101.0f));

    // Route the 2 death events (1, 3) to independent empty child pool.
    ComputeChildSpawnTemplate childTmpl{};
    childTmpl.lifetime = 1.0f;
    childTmpl.expireStepDelta = 10u;
    childTmpl.baseVelocity = Vec2(6.0f, 0.0f);
    ComputeCascadeStats cStats{};
    const Result<uint32_t> childSpawned = KernelCascadeCollectAndEmit(
        deaths.AsSpan(), 30u, childTmpl, ComputeCascadeLimits{}, 11u, alloc, childWrite, cStats);
    CHECK(childSpawned.IsOk() && childSpawned.Value() == 2u);
    CHECK(childWrite.ReadHeader().aliveCount == 2u);
    // Child 0 inherited parent 1 pos (10,0), child 1 inherited parent 3 pos (30,0), both age 0 (birthStep 11).
    CHECK(NearF32(childWrite.ReadParticle(0u).position.x, 10.0f) && childWrite.ReadParticle(0u).birthStep == 11u);
    CHECK(NearF32(childWrite.ReadParticle(1u).position.x, 30.0f) && childWrite.ReadParticle(1u).birthStep == 11u);
    CHECK(NearF32(childWrite.ReadParticle(0u).velocity.x, 6.5f));

    // 64-bit birthSeq wrap preflight check must reject overflow.
    CHECK(PreflightBirthSequenceNoWrap(UINT64_MAX - 1u, 2u).Code() == ErrorCode::Overflow);
    CHECK(PreflightBirthSequenceNoWrap(UINT64_MAX - 2u, 2u).IsOk());
}

// ============================================================================
// Test 4: Dependency Group Locking (20+30) & ForceGpu Rejection on Unsupported Backends
// ============================================================================
void TestDependencyGroupLockAndForceGpuRejection() noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);

    FixedArray<ComputeEmitterPlanInput, 4> inputs{};
    for (uint32_t i = 0u; i < 4u; ++i) {
        inputs[i].emitterId = descs[i].emitterId;
        inputs[i].maxParticles = descs[i].maxParticles;
        inputs[i].deathParentEmitterId = descs[i].deathParentEmitterId;
        inputs[i].analyticEligible = descs[i].analyticEligible;
        inputs[i].requiresStatefulHistory = descs[i].requiresStatefulHistory;
        inputs[i].hasTrailHistory = descs[i].hasTrail;
        inputs[i].cpuEquivalentAvailable = true;
    }

    const Result<ComputeGroupGraphResult> graphRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(inputs.Data(), 4u));
    CHECK(graphRes.IsOk());
    const ComputeGroupGraphResult& graph = graphRes.Value();
    // 3 groups: {10}, {20, 30}, {40}.
    CHECK(graph.groupCount == 3u);
    CHECK(graph.emitterToGroup[1u] == graph.emitterToGroup[2u]); // 20 and 30 locked in same group!
    CHECK(graph.emitterToGroup[0u] != graph.emitterToGroup[1u]);
    CHECK(graph.emitterToGroup[3u] != graph.emitterToGroup[1u]);

    // Reject unknown parent 99, self-loop, cycle, and depth > 2.
    {
        FixedArray<ComputeEmitterPlanInput, 4> badParent = inputs;
        badParent[2u].deathParentEmitterId = 99u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(badParent.Data(), 4u)).Code() ==
              ErrorCode::MissingDependency);
    }
    {
        FixedArray<ComputeEmitterPlanInput, 4> cycle = inputs;
        cycle[1u].deathParentEmitterId = 30u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(cycle.Data(), 4u)).Code() ==
              ErrorCode::CyclicDependency);
    }
    {
        ComputeEmitterPlanInput chain[4]{};
        chain[0u].emitterId = 1u;
        chain[1u].emitterId = 2u;
        chain[1u].deathParentEmitterId = 1u;
        chain[2u].emitterId = 3u;
        chain[2u].deathParentEmitterId = 2u;
        chain[3u].emitterId = 4u;
        chain[3u].deathParentEmitterId = 3u; // depth 3 > kMaxCascadeDepth (2)
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(chain, 4u)).Code() ==
              ErrorCode::QuotaExceeded);
    }

    // ForceGpu on WebGL2 -> MUST reject ENTIRE effect with UnsupportedPlatform & UnsupportedCapability.
    ComputeDeviceCapabilities webgl2Caps{};
    webgl2Caps.backend = rhi::BackendType::WebGL2;
    webgl2Caps.profile = rhi::GraphicsProfile::WebWebGL2;
    webgl2Caps.supportsAnalyticGpu = true; // Even if node 10 halo can run analytic, 20+30 cannot!
    const Result<ComputeEffectPlanReport> webglForce = SelectComputeEffectPlan(graph, webgl2Caps, SimMode::ForceGpu);
    CHECK(webglForce.Code() == ErrorCode::UnsupportedPlatform);
    const ComputeEffectPlanReport webglEval = EvaluateComputeEffectPlan(graph, webgl2Caps, SimMode::ForceGpu);
    CHECK(!webglEval.supported && webglEval.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);
    // Zero partial publish: even group 0 (halo) must NOT be published on ForceGpu rejection.
    CHECK(webglEval.groupDecisions[0u].selectedPath == ComputeExecutionPath::None);
    CHECK(webglEval.groupDecisions[1u].computeExclusion == ComputeExclusionReason::UnsupportedBackend);

    // ForceGpu on Android GLES3 -> MUST reject ENTIRE effect.
    ComputeDeviceCapabilities gles3Caps = webgl2Caps;
    gles3Caps.profile = rhi::GraphicsProfile::AndroidGLES3;
    CHECK(SelectComputeEffectPlan(graph, gles3Caps, SimMode::ForceGpu).Code() == ErrorCode::UnsupportedPlatform);

    // Auto on WebGL2 -> node 10 uses AnalyticGpu, groups 20+30 and 40 fall back cleanly to Cpu.
    const Result<ComputeEffectPlanReport> webglAuto = SelectComputeEffectPlan(graph, webgl2Caps, SimMode::Auto);
    CHECK(webglAuto.IsOk() && webglAuto.Value().diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
    CHECK(webglAuto.Value().groupDecisions[0u].selectedPath == ComputeExecutionPath::AnalyticGpu);
    CHECK(webglAuto.Value().groupDecisions[1u].selectedPath == ComputeExecutionPath::Cpu);
    CHECK(webglAuto.Value().groupDecisions[2u].selectedPath == ComputeExecutionPath::Cpu);

    // Missing async completion summary -> ForceGpu MUST reject Compute (particle-runtime.md §4.2).
    ComputeDeviceCapabilities noSummaryCaps = MakeCapableComputeDevice();
    noSummaryCaps.supportsAsyncCompletionSummary = false;
    const ComputeEffectPlanReport noSumEval = EvaluateComputeEffectPlan(graph, noSummaryCaps, SimMode::ForceGpu);
    CHECK(!noSumEval.supported);
    CHECK(noSumEval.groupDecisions[1u].computeExclusion == ComputeExclusionReason::MissingAsyncCompletionSummary);

    // Direct-only Compute (supportsSingleDrawIndexedIndirect == false, even if MultiDrawIndirect bit were set!)
    ComputeDeviceCapabilities directOnlyCaps = MakeCapableComputeDevice(
        rhi::BackendType::Vulkan, rhi::GraphicsProfile::AndroidVulkan, false);
    directOnlyCaps.features = directOnlyCaps.features | rhi::Feature::MultiDrawIndirect; // MUST NOT infer single indirect!
    const Result<ComputeEffectPlanReport> directPlan = SelectComputeEffectPlan(graph, directOnlyCaps, SimMode::ForceGpu);
    CHECK(directPlan.IsOk());
    CHECK(directPlan.Value().groupDecisions[1u].selectedPath == ComputeExecutionPath::ComputeGpu);
    CHECK(directPlan.Value().groupDecisions[1u].drawMode == ComputeDrawMode::DirectInstanced);
    CHECK(directPlan.Value().groupDecisions[1u].indirectExclusion == ComputeExclusionReason::SingleIndirectNotSupported);

    // Full D3D12 / Metal / Vulkan 1.1+ with single indirect -> ComputeGpu + SingleIndexedIndirect.
    const ComputeDeviceCapabilities fullCaps = MakeCapableComputeDevice();
    const Result<ComputeEffectPlanReport> fullPlan = SelectComputeEffectPlan(graph, fullCaps, SimMode::ForceGpu);
    CHECK(fullPlan.IsOk());
    CHECK(fullPlan.Value().groupDecisions[1u].selectedPath == ComputeExecutionPath::ComputeGpu);
    CHECK(fullPlan.Value().groupDecisions[1u].drawMode == ComputeDrawMode::SingleIndexedIndirect);

    // Auto with NO CPU equivalent on unsupported device -> MUST fail cleanly (no silent drop).
    FixedArray<ComputeEmitterPlanInput, 4> noCpuInputs = inputs;
    noCpuInputs[1u].cpuEquivalentAvailable = false;
    const Result<ComputeGroupGraphResult> noCpuGraph =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(noCpuInputs.Data(), 4u));
    CHECK(noCpuGraph.IsOk());
    CHECK(SelectComputeEffectPlan(noCpuGraph.Value(), webgl2Caps, SimMode::Auto).Code() ==
          ErrorCode::UnsupportedPlatform);
}

// ============================================================================
// Test 5: V01 4-Node Effect Exact Trajectory (Steps 0,2,31,32,33,44,45,46,59,60,62,89,90,92 + 0/1/4 substeps)
// ============================================================================
void TestFourNodeEffectExactTrajectory(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);

    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000001);
    effDesc.worldKey = 100u;
    effDesc.instanceId = 1u;
    effDesc.playGeneration = 1u;
    effDesc.seed = 424242u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    const ComputeDeviceCapabilities caps = MakeCapableComputeDevice();

    // Run A: Single-step execution from step 0 to step 92.
    ComputeParticleRuntime rtSingle;
    CHECK(rtSingle.Initialize(alloc, effDesc, caps).IsOk());
    CHECK(rtSingle.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

    // Step 0: halo (10) and trail (40) spawned.
    CHECK(rtSingle.TryGetCommittedPage(10u)->ReadHeader().aliveCount == 1u);
    CHECK(rtSingle.TryGetCommittedPage(20u)->ReadHeader().aliveCount == 0u);
    CHECK(rtSingle.TryGetCommittedPage(30u)->ReadHeader().aliveCount == 0u);
    CHECK(rtSingle.TryGetCommittedPage(40u)->ReadHeader().aliveCount == 1u);

    uint64_t digestStep33Single = 0u;
    for (uint64_t step = 1u; step <= 92u; ++step) {
        const ComputeAnchorSample anc{step, Vec2(static_cast<float>(step), 0.0f)}; // 120 * (step / 120) == step
        const Result<ComputeRoundResult> rr =
            rtSingle.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u));
        CHECK(rr.IsOk() && rr.Value().endStep == step);

        if (step == 2u) {
            // Smoke birthSeq 0 born at X=1.5, age 0.
            const StatePageBuffer* smoke = rtSingle.TryGetCommittedPage(20u);
            CHECK(smoke->ReadHeader().aliveCount == 1u);
            const ComputeParticleRecord p = smoke->ReadParticle(0u);
            CHECK(p.birthSeq == 0u && p.birthStep == 2u && NearF32(p.position.x, 1.5f) && NearF32(p.position.y, 0.0f));
        } else if (step == 31u) {
            // Smoke last-alive pose at (1.5, -2.9).
            const ComputeParticleRecord p = rtSingle.TryGetCommittedPage(20u)->ReadParticle(0u);
            CHECK(p.birthSeq == 0u && NearF32(p.position.x, 1.5f) && NearF32(p.position.y, -2.9f));
        } else if (step == 32u) {
            // Smoke 0 expires -> slot freed -> burst 2 accepts birthSeq 1 at X=31.5, drops 1.
            const StatePageBuffer* smoke = rtSingle.TryGetCommittedPage(20u);
            CHECK(smoke->ReadHeader().aliveCount == 1u);
            CHECK(smoke->ReadParticle(0u).birthSeq == 1u && NearF32(smoke->ReadParticle(0u).position.x, 31.5f));
            CHECK(rtSingle.TotalDroppedForEmitter(20u) == 1u);

            // Sparks (30): 2 sparks born from OLD smoke pose (1.5, -2.9), vel (6, -6), age 0 (NOT stepped yet!).
            const StatePageBuffer* sparks = rtSingle.TryGetCommittedPage(30u);
            CHECK(sparks->ReadHeader().aliveCount == 2u);
            for (uint32_t k = 0u; k < 2u; ++k) {
                const ComputeParticleRecord sp = sparks->ReadParticle(k);
                CHECK(sp.birthSeq == k && sp.birthStep == 32u);
                CHECK(NearF32(sp.position.x, 1.5f) && NearF32(sp.position.y, -2.9f));
                CHECK(NearF32(sp.velocity.x, 6.0f) && NearF32(sp.velocity.y, -6.0f));
            }

            // Zero-step redraw after step 32 must NOT mutate state or emit duplicates.
            const uint64_t digestBeforeZero = rtSingle.ComputeCommittedStateDigest();
            const Result<ComputeRoundResult> zeroRes = rtSingle.AdvanceSubsteps(0u, Span<const ComputeAnchorSample>{});
            CHECK(zeroRes.IsOk() && zeroRes.Value().substepsExecuted == 0u);
            CHECK(rtSingle.ComputeCommittedStateDigest() == digestBeforeZero);
        } else if (step == 33u) {
            // Sparks stepped once: (1.55, -2.95).
            const StatePageBuffer* sparks = rtSingle.TryGetCommittedPage(30u);
            CHECK(sparks->ReadHeader().aliveCount == 2u);
            CHECK(NearF32(sparks->ReadParticle(0u).position.x, 1.55f) &&
                  NearF32(sparks->ReadParticle(0u).position.y, -2.95f));
            digestStep33Single = rtSingle.ComputeCommittedStateDigest();
        } else if (step == 44u || step == 45u || step == 46u) {
            const ComputeParticleRecord halo = rtSingle.TryGetCommittedPage(10u)->ReadParticle(0u);
            const uint8_t alphaByte = UnpackA(halo.colorRGBA);
            const float expectedAlpha = (step == 45u) ? 1.0f : (44.0f / 45.0f);
            const uint8_t expectedByte = static_cast<uint8_t>(255.0f * expectedAlpha + 0.5f);
            CHECK(alphaByte == expectedByte);
            if (step == 45u) {
                CHECK(NearF32(halo.rotation, 0.75f, 1e-4f));
            }
        } else if (step == 60u) {
            // Trail source (40) dies, surviving history tail retained!
            CHECK(rtSingle.TryGetCommittedPage(40u)->ReadHeader().aliveCount == 0u);
            CHECK(rtSingle.TryGetCommittedTrail(40u)->LivePointCount() > 0u);
        } else if (step == 62u) {
            // First sparks expire, second smoke dies, spark slots reused with birthSeq 2, 3; total dropped still 1.
            CHECK(rtSingle.TryGetCommittedPage(20u)->ReadHeader().aliveCount == 0u);
            const StatePageBuffer* sparks = rtSingle.TryGetCommittedPage(30u);
            CHECK(sparks->ReadHeader().aliveCount == 2u);
            CHECK(sparks->ReadParticle(0u).birthSeq == 2u && sparks->ReadParticle(1u).birthSeq == 3u);
            CHECK(NearF32(sparks->ReadParticle(0u).position.x, 31.5f) &&
                  NearF32(sparks->ReadParticle(0u).position.y, -2.9f));
            CHECK(rtSingle.TotalDroppedForEmitter(20u) == 1u);
        } else if (step == 90u) {
            // Halo ends at step 90, sparks still alive!
            CHECK(rtSingle.TryGetCommittedPage(10u)->ReadHeader().aliveCount == 0u);
            CHECK(rtSingle.TryGetCommittedPage(30u)->ReadHeader().aliveCount == 2u);
            CHECK(rtSingle.DrainCoordinator().GroupLatch(0u).latched &&
                  rtSingle.DrainCoordinator().GroupLatch(0u).firstDrainStep == 90u);
            CHECK(!rtSingle.DrainCoordinator().GroupLatch(1u).latched);
        } else if (step == 92u) {
            // All particles & trail expired, drain latched at 92, total accepted [1, 2, 4, 1].
            CHECK(rtSingle.TryGetCommittedPage(30u)->ReadHeader().aliveCount == 0u);
            CHECK(rtSingle.TryGetCommittedTrail(40u)->LivePointCount() == 0u);
            CHECK(rtSingle.TotalAcceptedForEmitter(10u) == 1u);
            CHECK(rtSingle.TotalAcceptedForEmitter(20u) == 2u);
            CHECK(rtSingle.TotalAcceptedForEmitter(30u) == 4u);
            CHECK(rtSingle.TotalAcceptedForEmitter(40u) == 1u);
            CHECK(rtSingle.DrainCoordinator().GroupLatch(1u).latched &&
                  rtSingle.DrainCoordinator().GroupLatch(1u).firstDrainStep == 92u);
        }
    }

    // Run B: Batched 4-substep round (29 -> 33 in ONE commit) MUST align bit-for-bit with single-step at step 33!
    ComputeParticleRuntime rtBatched;
    CHECK(rtBatched.Initialize(alloc, effDesc, caps).IsOk());
    CHECK(rtBatched.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    for (uint64_t s = 1u; s <= 29u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        CHECK(rtBatched.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }
    const ComputeAnchorSample batchAnchors[4] = {
        {30u, Vec2(30.0f, 0.0f)},
        {31u, Vec2(31.0f, 0.0f)},
        {32u, Vec2(32.0f, 0.0f)},
        {33u, Vec2(33.0f, 0.0f)},
    };
    const Result<ComputeRoundResult> batchRes =
        rtBatched.AdvanceSubsteps(4u, Span<const ComputeAnchorSample>(batchAnchors, 4u));
    CHECK(batchRes.IsOk() && batchRes.Value().substepsExecuted == 4u && batchRes.Value().endStep == 33u);
    CHECK(rtBatched.ComputeCommittedStateDigest() == digestStep33Single);
}

// ============================================================================
// Test 6: Cascade & Event Limit Injection (65 events, depth 3, quota, pool full)
// ============================================================================
void TestCascadeLimitInjection(AllocatorContext alloc) noexcept {
    const Result<StatePageLayout> layoutRes = ComputeStatePageLayout(64u);
    CHECK(layoutRes.IsOk());
    StatePageBuffer childPage;
    CHECK(childPage.Allocate(alloc, layoutRes.Value()).IsOk());

    Array<ComputeDeathEvent> events(alloc);
    CHECK(events.Reserve(66u));
    // 65 valid depth-1 events + 1 illegal depth-3 event.
    for (uint32_t i = 0u; i < 65u; ++i) {
        ComputeDeathEvent ev{};
        ev.parentEmitterId = 20u;
        ev.childEmitterId = 30u;
        ev.parentBirthSeq = i;
        ev.childDepth = 1u;
        ev.spawnCount = 1u;
        (void)events.TryPushBack(ev);
    }
    ComputeDeathEvent deepEv{};
    deepEv.parentEmitterId = 20u;
    deepEv.childEmitterId = 30u;
    deepEv.parentBirthSeq = 999u;
    deepEv.childDepth = 3u; // > kMaxCascadeDepth (2)
    deepEv.spawnCount = 1u;
    (void)events.TryPushBack(deepEv);

    ComputeChildSpawnTemplate tmpl{};
    ComputeCascadeLimits limits{};
    limits.maxQueueEvents = 64u;
    limits.maxDepth = 2u;
    limits.maxStepQuota = 64u;
    ComputeCascadeStats stats{};

    const Result<uint32_t> spawned =
        KernelCascadeCollectAndEmit(events.AsSpan(), 30u, tmpl, limits, 10u, alloc, childPage, stats);
    CHECK(spawned.IsOk() && spawned.Value() == 64u);
    CHECK(stats.eventsAccepted == 64u);
    CHECK(stats.droppedQueueCap == 1u);
    CHECK(stats.droppedDepthCap == 1u);
    CHECK(stats.droppedPoolFull == 0u);

    // Next step on full pool (cap 64): events accepted by queue, dropped by pool cap without advancing nextBirthSeq!
    const uint64_t seqBeforeFull = childPage.ReadHeader().NextBirthSeq();
    ComputeDeathEvent extraEv{};
    extraEv.parentEmitterId = 20u;
    extraEv.childEmitterId = 30u;
    extraEv.parentBirthSeq = 700u;
    extraEv.childDepth = 1u;
    extraEv.spawnCount = 3u;
    const Result<uint32_t> fullRes = KernelCascadeCollectAndEmit(
        Span<const ComputeDeathEvent>(&extraEv, 1u), 30u, tmpl, limits, 11u, alloc, childPage, stats);
    CHECK(fullRes.IsOk() && fullRes.Value() == 0u);
    CHECK(stats.droppedPoolFull == 3u);
    CHECK(childPage.ReadHeader().NextBirthSeq() == seqBeforeFull);

    // Atomic preflight-before-mutate regression (#123):
    // nextSeq = UINT64_MAX - 1, event 0 spawns 2 children (fits individually), event 1 spawns 2 children (wraps!).
    // Must fail with Overflow leaving childWritePage & stats completely unmutated!
    {
        StatePageBuffer wrapPage;
        CHECK(wrapPage.Allocate(alloc, layoutRes.Value()).IsOk());
        StatePageHeader wh = wrapPage.ReadHeader();
        wh.aliveCount = 0u;
        wh.SetNextBirthSeq(UINT64_MAX - 1u);
        wrapPage.WriteHeader(wh);

        ComputeDeathEvent twoEvs[2]{};
        twoEvs[0u].parentEmitterId = 20u;
        twoEvs[0u].childEmitterId = 30u;
        twoEvs[0u].parentBirthSeq = 1u;
        twoEvs[0u].childDepth = 1u;
        twoEvs[0u].spawnCount = 2u;
        twoEvs[1u] = twoEvs[0u];
        twoEvs[1u].parentBirthSeq = 2u;

        ComputeCascadeStats wrapStats{};
        const Result<uint32_t> wrapRes = KernelCascadeCollectAndEmit(
            Span<const ComputeDeathEvent>(twoEvs, 2u), 30u, tmpl, limits, 12u, alloc, wrapPage, wrapStats);
        CHECK(wrapRes.Code() == ErrorCode::Overflow);
        CHECK(wrapPage.ReadHeader().aliveCount == 0u);
        CHECK(wrapPage.ReadHeader().NextBirthSeq() == UINT64_MAX - 1u);
        CHECK(wrapStats.eventsCollected == 0u && wrapStats.eventsAccepted == 0u && wrapStats.childrenSpawned == 0u);
    }
}

// ============================================================================
// Test 7: Multi-Viewport Visible List, Full-Cull Recovery, Mirror UI, & Stable Sort
// ============================================================================
void TestMultiViewportAndStableSort(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000001);
    effDesc.worldKey = 200u;
    effDesc.instanceId = 2u;
    effDesc.playGeneration = 1u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, effDesc, MakeCapableComputeDevice()).IsOk());
    CHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

    // Advance to step 33.
    for (uint64_t s = 1u; s <= 33u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }
    const uint64_t digestAt33 = rt.ComputeCommittedStateDigest();

    // Viewport 1 sees everything; Viewport 2 is completely off-screen; Mirror UI reads same committed state.
    ComputeViewportOutput vp1Out;
    ComputeViewportOutput vp2Out;
    ComputeViewportOutput mirrorOut;
    CHECK(vp1Out.Initialize(alloc).IsOk());
    CHECK(vp2Out.Initialize(alloc).IsOk());
    CHECK(mirrorOut.Initialize(alloc).IsOk());

    ComputeViewportRequest req1{};
    req1.viewportId = 1u;
    req1.viewport = ComputeViewportRect2D{-100.0f, -100.0f, 200.0f, 200.0f, true};

    ComputeViewportRequest req2{};
    req2.viewportId = 2u;
    req2.viewport = ComputeViewportRect2D{5000.0f, 5000.0f, 5100.0f, 5100.0f, true};

    ComputeViewportRequest reqMirror = req1;
    reqMirror.viewportId = 3u;
    reqMirror.isMirrorUi = true;

    CHECK(rt.ExtractForViewport(req1, vp1Out).IsOk());
    CHECK(rt.ExtractForViewport(req2, vp2Out).IsOk());
    CHECK(rt.ExtractForViewport(reqMirror, mirrorOut).IsOk());

    // Extraction MUST be pure read-only (simulation digest unchanged).
    CHECK(rt.ComputeCommittedStateDigest() == digestAt33);
    // Viewport 1 & Mirror UI see the 2 sparks (emitter index 2); Viewport 2 sees 0 and writes indirect instanceCount=0.
    CHECK(vp1Out.emitterDraws[2u].visibleList.visibleCount == 2u);
    CHECK(mirrorOut.emitterDraws[2u].visibleList.visibleCount == 2u);
    CHECK(vp2Out.emitterDraws[2u].visibleList.visibleCount == 0u);
    CHECK(vp2Out.emitterDraws[2u].indirectDraw.args.instanceCount == 0u);

    // Move Viewport 2 back onto the effect -> sees exact 2 sparks with zero ghost count.
    req2.viewport = req1.viewport;
    CHECK(rt.ExtractForViewport(req2, vp2Out).IsOk());
    CHECK(vp2Out.emitterDraws[2u].visibleList.visibleCount == 2u);
    CHECK(vp2Out.emitterDraws[2u].indirectDraw.args.instanceCount == 2u);

    // Stable sort check: two equal-age particles preserve original birth order.
    const Result<StatePageLayout> lRes = ComputeStatePageLayout(4u);
    CHECK(lRes.IsOk());
    StatePageBuffer sortPage;
    CHECK(sortPage.Allocate(alloc, lRes.Value()).IsOk());
    StatePageHeader sh = sortPage.ReadHeader();
    sh.aliveCount = 3u;
    sortPage.WriteHeader(sh);
    ComputeParticleRecord r0{};
    r0.birthSeq = 10u;
    r0.birthStep = 5u; // age 5
    ComputeParticleRecord r1{};
    r1.birthSeq = 11u;
    r1.birthStep = 8u; // age 2
    ComputeParticleRecord r2{};
    r2.birthSeq = 12u;
    r2.birthStep = 5u; // age 5 (tie with r0)
    sortPage.WriteParticle(0u, r0);
    sortPage.WriteParticle(1u, r1);
    sortPage.WriteParticle(2u, r2);

    ComputeVisibleListResult visRes;
    CHECK(visRes.Initialize(alloc, 4u).IsOk());
    CHECK(KernelBuildVisibleList(sortPage, ComputeViewportRect2D{}, Vec2(0.0f, 0.0f), false, 10u, 0.1f,
                                 ComputeVisibleSortMode::AgeAscending, 64u, alloc, visRes)
              .IsOk());
    CHECK(visRes.visibleCount == 3u);
    // Ascending age: slot 1 (age 2), then slot 0 (age 5, birthSeq 10), then slot 2 (age 5, birthSeq 12).
    CHECK(visRes.visibleIndices[0u] == 1u && visRes.visibleIndices[1u] == 0u && visRes.visibleIndices[2u] == 2u);
}

// ============================================================================
// Test 8: V07 Trail/Ribbon History, P15 Strip Integration, Breaks & Atomic Budget
// ============================================================================
void TestTrailRibbonAndP15StripIntegration(AllocatorContext alloc) noexcept {
    // 8a: Straight T-point trail -> 2*(T-1) triangles, continuous arc-length UV across tail expiry,
    // 2 viewports share single sample count, and viewport-crossing segment is retained even when endpoints are outside.
    ComputeTrailConfig cfg{};
    cfg.mode = ComputeTrailMode::TrailPerParticle;
    cfg.uvMode = ComputeTrailUvMode::TileArcLength;
    cfg.capacity = 16u;
    cfg.minSpacing = 1.0f;
    cfg.pointLifetimeSeconds = 0.05f; // 6 steps at 120 Hz
    cfg.defaultWidth = 2.0f;
    cfg.uvTilePeriod = 2.0f;

    ComputeTrailHistoryPage trail;
    CHECK(trail.Initialize(alloc, cfg, 1.0f / 120.0f).IsOk());
    for (uint32_t i = 0u; i < 5u; ++i) {
        const Result<bool> a = trail.AppendTrailSample(1u, 1u, 40u, 100u, i, Vec2(static_cast<float>(i * 2u), 0.0f),
                                                       2.0f, 0xFFFFFFFFu);
        CHECK(a.IsOk() && a.Value());
    }
    const uint64_t samplesBeforeExtract = trail.Counters().samplesAppended;
    CHECK(samplesBeforeExtract == 5u);

    ComputeTrailStripOutput stripVp1;
    ComputeTrailStripOutput stripVp2;
    CHECK(stripVp1.Initialize(alloc).IsOk());
    CHECK(stripVp2.Initialize(alloc).IsOk());
    CHECK(trail.BuildStripForViewport(ComputeViewportRect2D{}, 100u, stripVp1).IsOk());
    // Straight T=5 points -> 4 segments -> 2*(5-1) = 8 triangles, indirect (3, 8, 0, 0, 0).
    CHECK(stripVp1.triangleCount == 8u);
    CHECK(stripVp1.indirectTriangleArgs.indexCount == 3u && stripVp1.indirectTriangleArgs.instanceCount == 8u);
    // Viewport spanning [3.5, 4.5] (padded by halfW=1 -> [2.5, 5.5]) crosses segments (2,0)-(4,0) and (4,0)-(6,0).
    CHECK(trail.BuildStripForViewport(ComputeViewportRect2D{3.5f, -1.0f, 4.5f, 1.0f, true}, 100u, stripVp2).IsOk());
    CHECK(stripVp2.visibleSegmentCount == 2u && stripVp2.triangleCount == 4u);
    // Viewport spanning [2.5, 3.5] with halfW=1 -> [1.5, 4.5]: test long single segment crossing viewport when BOTH
    // endpoints (0,0) and (10,0) are strictly outside [4.5, 5.5] (padded [3.5, 6.5])!
    {
        ComputeTrailHistoryPage crossTrail;
        CHECK(crossTrail.Initialize(alloc, cfg, 1.0f / 120.0f).IsOk());
        CHECK(crossTrail.AppendTrailSample(1u, 1u, 40u, 200u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
        CHECK(crossTrail.AppendTrailSample(1u, 1u, 40u, 200u, 1u, Vec2(10.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
        ComputeTrailStripOutput crossOut;
        CHECK(crossOut.Initialize(alloc).IsOk());
        CHECK(crossTrail.BuildStripForViewport(ComputeViewportRect2D{4.5f, -1.0f, 5.5f, 1.0f, true}, 100u, crossOut).IsOk());
        CHECK(crossOut.visibleSegmentCount == 1u && crossOut.triangleCount == 2u);
    }
    // Single-sample multi-viewport invariant: extraction NEVER adds samples!
    CHECK(trail.Counters().samplesAppended == samplesBeforeExtract);

    // Expire oldest point at step 6: remaining points keep their original arc-length UV (no jump!).
    trail.ExpireAtStep(6u);
    CHECK(trail.LivePointCount() == 4u);
    CHECK(trail.BuildStripForViewport(ComputeViewportRect2D{}, 100u, stripVp1).IsOk());
    CHECK(stripVp1.triangleCount == 6u);
    // Point at x=2 had cumulativeArcLength=2.0 -> U = 2.0 / 2.0 = 1.0 (NOT reset to 0.0!).
    CHECK(NearF32(stripVp1.vertices[0u].u, 1.0f));

    // Slot reuse with new ownerBirthSeq 101 MUST NOT cross-link to old particle 100!
    CHECK(trail.AppendTrailSample(1u, 1u, 40u, 101u, 7u, Vec2(20.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(trail.BuildStripForViewport(ComputeViewportRect2D{}, 100u, stripVp1).IsOk());
    CHECK(stripVp1.triangleCount == 6u); // Still only 3 segments from birthSeq 100; 101 has 1 point and did NOT link to 100!

    // Atomic budget overflow: budget 4 triangles when 6 needed -> reject atomically with 0 partial triangles!
    const Result<void> budgetFail = trail.BuildStripForViewport(ComputeViewportRect2D{}, 4u, stripVp1);
    CHECK(budgetFail.Code() == ErrorCode::OutOfCapacity);
    CHECK(stripVp1.budgetExceeded && stripVp1.triangles.IsEmpty() && stripVp1.vertices.IsEmpty());

    // Export P15 points works cleanly.
    Array<ComputeTrailP15Point> p15Pts(alloc);
    CHECK(trail.ExportP15Points(p15Pts).IsOk() && p15Pts.Size() == trail.LivePointCount());

    // 8b: Ribbon chain break test (particle-compute.md §5.1):
    // Segments A->B, C->D: removing B MUST leave ONLY C->D, NEVER A->C!
    ComputeTrailConfig ribCfg{};
    ribCfg.mode = ComputeTrailMode::RibbonChain;
    ribCfg.capacity = 16u;
    ribCfg.pointLifetimeSeconds = 1.0f;
    ComputeTrailHistoryPage ribbon;
    CHECK(ribbon.Initialize(alloc, ribCfg, 1.0f / 60.0f).IsOk());
    CHECK(ribbon.AppendRibbonPoint(1u, 1u, 40u, 1u, 1u, kNoPredecessorBirthSeq, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(ribbon.AppendRibbonPoint(1u, 1u, 40u, 1u, 2u, 1u, 1u, Vec2(2.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk()); // A->B
    CHECK(ribbon.AppendRibbonPoint(1u, 1u, 40u, 1u, 3u, kNoPredecessorBirthSeq, 2u, Vec2(4.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(ribbon.AppendRibbonPoint(1u, 1u, 40u, 1u, 4u, 3u, 3u, Vec2(6.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk()); // C->D

    ribbon.RemoveParticleRecords(1u, 1u, 40u, 2u); // Remove B!
    ComputeTrailStripOutput ribStrip;
    CHECK(ribStrip.Initialize(alloc).IsOk());
    CHECK(ribbon.BuildStripForViewport(ComputeViewportRect2D{}, 100u, ribStrip).IsOk());
    CHECK(ribStrip.qualifiedSegmentCount == 1u && ribStrip.triangleCount == 2u); // ONLY C->D!
    CHECK(NearF32(ribStrip.vertices[0u].x, 4.0f) && NearF32(ribStrip.vertices[2u].x, 6.0f));
}

// ============================================================================
// Test 9: Drain Latch, 2-Round Delayed Async Confirmation, Dedup, Cancel & Device Rebuild
// ============================================================================
void TestDrainLatchDelayedConfirmationAndDedup(AllocatorContext alloc) noexcept {
    // particle-runtime.md §4 counterexample:
    // 4-node effect advances 89 -> 93 in ONE 4-substep submit crossing step 92.
    // Fill summary ring for 2 rounds while window hidden -> status Unknown until receipt ->
    // delivered ONCE with completionStep == 92; duplicate summary, 2x zero-step redraw,
    // slot reuse + late summary, and device rebuild produce ZERO extra notifications!
    DrainCompletionCoordinator coord;
    // Ring capacity 2 (3 groups -> fills immediately, forcing delayed confirmation across rounds!).
    CHECK(coord.Initialize(100u, 1u, 1u, 1u, 3u, 2u).IsOk());

    // Step 89: group 0 still alive (no latch), group 2 already drained at 74.
    coord.RecordGroupSubstep(2u, DrainCheckInputs{74u, false, false, false, 0u, 0u, 0u});
    // Visibility flags (offscreen, zero alpha, zero visible segments) MUST NOT trigger latch when particles alive!
    coord.RecordGroupSubstep(0u, DrainCheckInputs{89u, false, false, false, 1u, 0u, 0u, true, true, true});
    CHECK(!coord.GroupLatch(0u).latched);

    // Single 4-substep submit covering 90, 91, 92, 93:
    coord.RecordGroupSubstep(0u, DrainCheckInputs{90u, false, false, false, 0u, 0u, 0u});
    coord.RecordGroupSubstep(1u, DrainCheckInputs{90u, false, false, false, 2u, 0u, 0u});
    coord.RecordGroupSubstep(1u, DrainCheckInputs{91u, false, false, false, 2u, 0u, 0u});
    coord.RecordGroupSubstep(1u, DrainCheckInputs{92u, false, false, false, 0u, 0u, 0u});
    // Step 93 MUST preserve firstDrainStep == 92!
    coord.RecordGroupSubstep(1u, DrainCheckInputs{93u, false, false, false, 0u, 0u, 0u});

    CHECK(coord.GroupLatch(0u).firstDrainStep == 90u);
    CHECK(coord.GroupLatch(1u).firstDrainStep == 92u);
    CHECK(coord.GroupLatch(2u).firstDrainStep == 74u);
    CHECK(coord.Status() == InstanceCompletionStatus::UnknownPendingReceipt);

    // Round 1 submit: ring cap=2 accepts groups 0 & 1, delays group 2 (ring full!).
    coord.TrySubmitSummaries(10u, 100u, rhi::SubmissionToken{100u, 1u});
    CHECK(coord.Counters().summariesDelayedRingFull == 1u);
    CHECK(coord.HasPendingSummaryRetry());

    // Round 2 (window hidden, fence not yet 100): retry still sees ring full (2nd delayed round!).
    coord.TrySubmitSummaries(11u, 100u, rhi::SubmissionToken{100u, 1u});
    CHECK(coord.Counters().summariesDelayedRingFull >= 2u);
    uint64_t completedStep = 0u;
    CHECK(!coord.PollAndConsume(1u, 99u, completedStep));
    CHECK(coord.Status() == InstanceCompletionStatus::UnknownPendingReceipt);
    CHECK(coord.Counters().completionNotificationsDispatched == 0u);

    // Fence 100 completes -> consumes groups 0 & 1, frees ring -> zero-step retry submits group 2!
    CHECK(!coord.PollAndConsume(1u, 100u, completedStep));
    CHECK(coord.Counters().completionNotificationsDispatched == 0u); // Still waiting for group 2!
    coord.TrySubmitSummaries(12u, 101u, rhi::SubmissionToken{101u, 1u});
    CHECK(!coord.HasPendingSummaryRetry());

    // Fence 101 completes -> group 2 arrives -> single completion notification at max(90, 92, 74) = 92!
    CHECK(coord.PollAndConsume(1u, 101u, completedStep));
    CHECK(completedStep == 92u);
    CHECK(coord.Status() == InstanceCompletionStatus::Completed);
    CHECK(coord.Counters().completionNotificationsDispatched == 1u);

    // Duplicate delivery of identical summary -> 0 extra notifications.
    AsyncSummaryTicket dup{};
    dup.deviceGeneration = 1u;
    dup.worldKey = 100u;
    dup.instanceId = 1u;
    dup.playGeneration = 1u;
    dup.payload = ComputeCompletionSummary{1u, 1u, 10u, 100u, 1u, 0u, 92u};
    CHECK(!coord.ConsumeSummaryTicket(dup, completedStep));
    CHECK(coord.Counters().completionNotificationsDispatched == 1u);
    CHECK(coord.Counters().deduplicatedSummaries == 1u);

    // Device loss + rebuild MUST NOT reset completionDispatched or re-fire notification!
    coord.OnDeviceLost();
    coord.OnDeviceRebuilt(2u);
    // Stale old deviceGen ticket rejected:
    CHECK(!coord.ConsumeSummaryTicket(dup, completedStep));
    CHECK(coord.Counters().staleDeviceGenRejected == 1u);
    // New deviceGen duplicate summary also deduplicated:
    dup.deviceGeneration = 2u;
    CHECK(!coord.ConsumeSummaryTicket(dup, completedStep));
    CHECK(coord.Counters().completionNotificationsDispatched == 1u);

    // Slot reuse with playGeneration=2 + late summary from playGeneration=1 -> rejected, 0 notifications!
    CHECK(coord.ResetForNewPlayGeneration(100u, 1u, 2u, 2u, 1u).IsOk());
    AsyncSummaryTicket lateOldPlay = dup;
    lateOldPlay.playGeneration = 1u;
    lateOldPlay.payload.playGeneration = 1u;
    CHECK(!coord.ConsumeSummaryTicket(lateOldPlay, completedStep));
    CHECK(coord.Counters().stalePlayGenRejected == 1u);
    CHECK(coord.Counters().completionNotificationsDispatched == 1u);

    // Cancel BEFORE arrival -> 0 notifications!
    DrainCompletionCoordinator cancelCoord;
    CHECK(cancelCoord.Initialize(100u, 9u, 1u, 1u, 1u, 4u).IsOk());
    cancelCoord.RecordGroupSubstep(0u, DrainCheckInputs{10u, false, false, false, 0u, 0u, 0u});
    cancelCoord.TrySubmitSummaries(1u, 1u, rhi::SubmissionToken{1u, 1u});
    cancelCoord.Cancel();
    CHECK(!cancelCoord.PollAndConsume(1u, 1u, completedStep));
    CHECK(cancelCoord.Status() == InstanceCompletionStatus::Canceled);
    CHECK(cancelCoord.Counters().completionNotificationsDispatched == 0u);
    CHECK(cancelCoord.Counters().canceledSuppressed == 1u);

    // AsyncSummaryRing::InvalidateDeviceGeneration mixed-generation FIFO compaction regression (#123):
    {
        AsyncSummaryRing mixRing;
        CHECK(mixRing.Initialize(4u).IsOk());
        CHECK(mixRing.TryEnqueue(1u, 100u, 1u, ComputeCompletionSummary{0u, 1u, 1u, 10u, 1u, 0u, 10u},
                                 rhi::SubmissionToken{10u, 1u}));
        CHECK(mixRing.TryEnqueue(2u, 100u, 1u, ComputeCompletionSummary{1u, 1u, 2u, 20u, 1u, 0u, 20u},
                                 rhi::SubmissionToken{20u, 2u}));
        CHECK(mixRing.TryEnqueue(1u, 100u, 1u, ComputeCompletionSummary{2u, 1u, 3u, 30u, 1u, 0u, 30u},
                                 rhi::SubmissionToken{30u, 1u}));
        CHECK(mixRing.TryEnqueue(2u, 100u, 1u, ComputeCompletionSummary{3u, 1u, 4u, 40u, 1u, 0u, 40u},
                                 rhi::SubmissionToken{40u, 2u}));

        CHECK(mixRing.InvalidateDeviceGeneration(1u) == 2u);
        CHECK(mixRing.OccupiedCount() == 2u);
        mixRing.MarkFenceCompleted(2u, 40u);

        AsyncSummaryTicket t0{};
        AsyncSummaryTicket t1{};
        AsyncSummaryTicket t2{};
        CHECK(mixRing.TryPopReadable(t0) && t0.deviceGeneration == 2u && t0.submitId == 20u);
        CHECK(mixRing.TryPopReadable(t1) && t1.deviceGeneration == 2u && t1.submitId == 40u);
        CHECK(!mixRing.TryPopReadable(t2));
        CHECK(mixRing.OccupiedCount() == 0u);
    }
    (void)alloc;
}

// ============================================================================
// Test 10: Direct/Indirect Draw Preflight, Barriers & Fault Recovery D/E (Step 31->33)
// ============================================================================
void TestDrawPreflightBarriersAndFaultRecovery(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000001);
    effDesc.worldKey = 300u;
    effDesc.instanceId = 3u;
    effDesc.playGeneration = 1u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.recoveryPolicy = ComputeRecoveryPolicy::Continuous;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    const ComputeDeviceCapabilities capsGen1 = MakeCapableComputeDevice(
        rhi::BackendType::D3D12, rhi::GraphicsProfile::WindowsD3D12, true, 1u);

    // Fault-free reference runtime up to step 33.
    ComputeParticleRuntime rtRef;
    CHECK(rtRef.Initialize(alloc, effDesc, capsGen1).IsOk());
    CHECK(rtRef.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    for (uint64_t s = 1u; s <= 33u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        CHECK(rtRef.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }
    const uint64_t refDigest33 = rtRef.ComputeCommittedStateDigest();

    // Verify all required compute barriers & outside-render-pass dispatches were recorded.
    bool sawTransferToCompute = false;
    bool sawComputeToCompute = false;
    bool sawComputeToVs = false;
    bool sawComputeToIndirect = false;
    bool sawComputeToTransfer = false;
    bool sawTransferToHost = false;
    for (size_t i = 0u; i < rtRef.LastRoundBarriers().Size(); ++i) {
        const ComputeBarrierRecord& b = rtRef.LastRoundBarriers()[i];
        if (b.srcStage == ComputeStageMask::Transfer && b.dstStage == ComputeStageMask::ComputeShader) {
            sawTransferToCompute = true;
        }
        if (b.srcStage == ComputeStageMask::ComputeShader && b.dstStage == ComputeStageMask::ComputeShader) {
            sawComputeToCompute = true;
        }
        if (b.srcStage == ComputeStageMask::ComputeShader && b.dstStage == ComputeStageMask::VertexShader) {
            sawComputeToVs = true;
        }
        if (b.srcStage == ComputeStageMask::ComputeShader && b.dstStage == ComputeStageMask::DrawIndirect &&
            b.dstAccess == ComputeAccessMask::IndirectRead) {
            sawComputeToIndirect = true;
        }
        if (b.srcStage == ComputeStageMask::ComputeShader && b.dstStage == ComputeStageMask::Transfer) {
            sawComputeToTransfer = true;
        }
        if (b.srcStage == ComputeStageMask::Transfer && b.dstStage == ComputeStageMask::Host &&
            b.dstAccess == ComputeAccessMask::HostRead) {
            sawTransferToHost = true;
        }
    }
    CHECK(sawTransferToCompute && sawComputeToCompute && sawComputeToVs && sawComputeToIndirect &&
          sawComputeToTransfer && sawTransferToHost);
    for (size_t i = 0u; i < rtRef.LastRoundDispatches().Size(); ++i) {
        CHECK(rtRef.LastRoundDispatches()[i].outsideRenderPass);
    }

    // Fault-injected runtime: reach step 31, then inject:
    // (a) Fail BEFORE submit on step 32 -> committed stays 31 -> retry succeeds!
    // (b) Fail PRESENT AFTER submit on step 32 -> committed is 32, PresentPending ->
    //     another AdvanceSubsteps is rejected, RetryPresentationOnly succeeds without double-sim!
    // (c) Device Lost at step 32 -> last pipeline rebuild fails (stays DeviceLost) ->
    //     retry rebuild on deviceGen 2 succeeds -> replays bounded history to 32 ->
    //     step 33 matches fault-free refDigest33 bit-for-bit!
    ComputeParticleRuntime rtFault;
    CHECK(rtFault.Initialize(alloc, effDesc, capsGen1).IsOk());
    CHECK(rtFault.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    for (uint64_t s = 1u; s <= 31u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        CHECK(rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }
    const uint64_t digest31 = rtFault.ComputeCommittedStateDigest();

    // (a) Fail before submit on step 32:
    const ComputeAnchorSample anc32{32u, Vec2(32.0f, 0.0f)};
    ComputeRoundFaultInjection fPre{};
    fPre.failBeforeSubmit = true;
    CHECK(rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc32, 1u), fPre).IsErr());
    CHECK(rtFault.CommittedStep() == 31u && rtFault.ComputeCommittedStateDigest() == digest31);

    // (b) Retry step 32 with Present failure after submit:
    ComputeRoundFaultInjection fPres{};
    fPres.failPresentAfterSubmit = true;
    const Result<ComputeRoundResult> r32 =
        rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc32, 1u), fPres);
    CHECK(r32.IsOk() && r32.Value().simulationCommitted && !r32.Value().presentationSucceeded);
    CHECK(rtFault.CommittedStep() == 32u && rtFault.DeviceState() == ComputeRuntimeDeviceState::PresentPending);
    // Re-advancing before RetryPresentationOnly is rejected (prevents double-sim!).
    const ComputeAnchorSample anc33{33u, Vec2(33.0f, 0.0f)};
    CHECK(rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc33, 1u)).IsErr());
    CHECK(rtFault.RetryPresentationOnly().IsOk() && rtFault.DeviceState() == ComputeRuntimeDeviceState::Ready);

    // (c) Device Lost at step 32 -> fail last pipeline rebuild -> retry rebuild on deviceGen 2 -> step 33!
    rtFault.MarkDeviceLost();
    CHECK(rtFault.DeviceState() == ComputeRuntimeDeviceState::DeviceLost);
    ComputeViewportOutput lostOut;
    CHECK(lostOut.Initialize(alloc).IsOk());
    CHECK(rtFault.ExtractForViewport(ComputeViewportRequest{}, lostOut).Code() == ErrorCode::DeviceLost);

    const ComputeDeviceCapabilities capsGen2 = MakeCapableComputeDevice(
        rhi::BackendType::D3D12, rhi::GraphicsProfile::WindowsD3D12, true, 2u);
    CHECK(rtFault.RebuildAndRecover(capsGen2, true).Code() == ErrorCode::CompileFailed);
    CHECK(rtFault.DeviceState() == ComputeRuntimeDeviceState::DeviceLost);

    CHECK(rtFault.RebuildAndRecover(capsGen2, false).IsOk());
    CHECK(rtFault.DeviceState() == ComputeRuntimeDeviceState::Ready && rtFault.ActiveDeviceGeneration() == 2u);
    CHECK(rtFault.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc33, 1u)).IsOk());
    CHECK(rtFault.ComputeCommittedStateDigest() == refDigest33);

    // Draw descriptor preflight failure vectors (missing barrier, OOB 20B indirect args, wrong layoutDigest,
    // misaligned offset, and indirect on direct-only device).
    ComputeViewportOutput vpOut;
    CHECK(vpOut.Initialize(alloc).IsOk());
    ComputeRoundFaultInjection fNoVsBar{};
    fNoVsBar.omitVsReadBarrier = true;
    CHECK(rtFault.ExtractForViewport(ComputeViewportRequest{}, vpOut, fNoVsBar).Code() == ErrorCode::InvalidState);

    ComputeRoundFaultInjection fNoIndBar{};
    fNoIndBar.omitIndirectBarrier = true;
    CHECK(rtFault.ExtractForViewport(ComputeViewportRequest{}, vpOut, fNoIndBar).Code() == ErrorCode::InvalidState);

    CHECK(rtFault.ExtractForViewport(ComputeViewportRequest{}, vpOut).IsOk());
    ComputeIndirectDrawDescriptor badInd = vpOut.emitterDraws[1u].indirectDraw;
    const uint64_t expectedDigest = badInd.direct.key.layoutDigest;
    CHECK(PreflightComputeIndirectDraw(badInd, capsGen2, expectedDigest).IsOk());

    // Wrong layoutDigest -> rejected.
    CHECK(PreflightComputeIndirectDraw(badInd, capsGen2, expectedDigest ^ 1u).Code() == ErrorCode::IncompatibleContent);
    // OOB 20-byte indirect args range -> rejected.
    ComputeIndirectDrawDescriptor oobInd = badInd;
    oobInd.indirectArgsOffsetBytes = 4u; // 4 + 20 = 24 > 20!
    CHECK(PreflightComputeIndirectDraw(oobInd, capsGen2, expectedDigest).Code() == ErrorCode::OutOfCapacity);
    // Misaligned storage buffer offset -> rejected.
    ComputeIndirectDrawDescriptor misalignInd = badInd;
    misalignInd.direct.statePageOffsetBytes = 128u; // not multiple of 256
    CHECK(PreflightComputeIndirectDraw(misalignInd, capsGen2, expectedDigest).Code() == ErrorCode::InvalidAlignment);
    // Direct-only device rejects indirect draw descriptor.
    ComputeDeviceCapabilities directOnlyGen2 = capsGen2;
    directOnlyGen2.supportsSingleDrawIndexedIndirect = false;
    CHECK(PreflightComputeIndirectDraw(badInd, directOnlyGen2, expectedDigest).Code() == ErrorCode::UnsupportedPlatform);
}

// ============================================================================
// Test 11: Backend Parity Matrix, Tampered Capability Rejection & Budget Saturation
// ============================================================================
void CheckBackendParityAuto(const ComputeGroupGraphResult& graph, uint64_t& outDigest) noexcept {
    const Result<ComputeBackendParityMatrix> autoMat = EvaluateDefaultBackendParityMatrix(
        graph, SimMode::Auto, ComputeRecoveryPolicy::Continuous, ComputeEffectBudgetLimits{}, 1u);
    CHECK(autoMat.IsOk());
    if (autoMat.IsOk()) {
        const ComputeBackendParityMatrix& m = autoMat.Value();
        outDigest = m.matrixDigest;
        CHECK(m.entryCount == 5u);
        CHECK(ValidateBackendParityMatrix(m).IsOk());
        CHECK(m.computeBackendsPathParity);
        CHECK(m.vulkanClassicDirectOnlyVerified);
        CHECK(m.webgl2ComputeExcludedVerified);

        const ComputeBackendMatrixEntry* d3d = m.FindTarget(ComputeBackendTarget::D3D12);
        const ComputeBackendMatrixEntry* vkClassic = m.FindTarget(ComputeBackendTarget::VulkanClassic);
        const ComputeBackendMatrixEntry* vkEnh = m.FindTarget(ComputeBackendTarget::VulkanEnhanced);
        const ComputeBackendMatrixEntry* mtl = m.FindTarget(ComputeBackendTarget::Metal);
        const ComputeBackendMatrixEntry* webgl = m.FindTarget(ComputeBackendTarget::WebGL2);
        CHECK(d3d != nullptr && vkClassic != nullptr && vkEnh != nullptr && mtl != nullptr && webgl != nullptr);
        if (d3d != nullptr && vkClassic != nullptr && vkEnh != nullptr && mtl != nullptr && webgl != nullptr) {
            CHECK(d3d->schedule.valid && d3d->schedule.planReport.groupDecisions[1u].drawMode ==
                                             ComputeDrawMode::SingleIndexedIndirect);
            CHECK(vkEnh->schedule.valid && vkEnh->schedule.planReport.groupDecisions[1u].drawMode ==
                                               ComputeDrawMode::SingleIndexedIndirect);
            CHECK(mtl->schedule.valid && mtl->schedule.planReport.groupDecisions[1u].drawMode ==
                                             ComputeDrawMode::SingleIndexedIndirect);
            CHECK(vkClassic->schedule.valid && vkClassic->schedule.planReport.groupDecisions[1u].drawMode ==
                                                   ComputeDrawMode::DirectInstanced);
            CHECK(vkClassic->schedule.planReport.groupDecisions[1u].indirectExclusion ==
                  ComputeExclusionReason::SingleIndirectNotSupported);
            CHECK(webgl->schedule.valid && webgl->schedule.isHybrid);
            CHECK(webgl->schedule.planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::AnalyticGpu);
            CHECK(webgl->schedule.planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::Cpu);
            CHECK(webgl->schedule.planReport.groupDecisions[1u].computeExclusion ==
                  ComputeExclusionReason::UnsupportedBackend);
            CHECK(webgl->schedule.planReport.groupDecisions[2u].selectedPath == ComputeExecutionPath::Cpu);
        }
    }
}

void CheckBackendParityForceGpu(const ComputeGroupGraphResult& graph) noexcept {
    const Result<ComputeBackendParityMatrix> forceMat = EvaluateDefaultBackendParityMatrix(
        graph, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, ComputeEffectBudgetLimits{}, 1u);
    CHECK(forceMat.IsOk());
    if (forceMat.IsOk()) {
        const ComputeBackendParityMatrix& fm = forceMat.Value();
        CHECK(ValidateBackendParityMatrix(fm).IsOk());
        CHECK(fm.forceGpuFailClosedVerified);
        const ComputeBackendMatrixEntry* webgl = fm.FindTarget(ComputeBackendTarget::WebGL2);
        CHECK(webgl != nullptr && !webgl->schedule.valid && !webgl->schedule.planReport.supported);
        if (webgl != nullptr) {
            // Zero partial publish under ForceGpu rejection.
            CHECK(webgl->schedule.planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::None);
            CHECK(webgl->schedule.planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::None);
            CHECK(webgl->schedule.planReport.groupDecisions[2u].selectedPath == ComputeExecutionPath::None);
        }
    }
}

void CheckBudgetSaturationAuto(const ComputeGroupGraphResult& graph, const ComputeDeviceCapabilities& d3dCaps,
                               uint64_t& outDigest) noexcept {
    ComputeEffectBudgetLimits tightStorage{};
    tightStorage.maxTotalStorageBytes = 512u;
    const Result<ComputeHybridExecutionSchedule> autoSat =
        BuildHybridExecutionSchedule(graph, d3dCaps, SimMode::Auto, ComputeRecoveryPolicy::Continuous, tightStorage);
    CHECK(autoSat.IsOk());
    if (autoSat.IsOk()) {
        outDigest = autoSat.Value().scheduleDigest;
        CHECK(autoSat.Value().isHybrid);
        CHECK(autoSat.Value().budget.totalAnalyticGpuGroups == 1u);
        CHECK(autoSat.Value().budget.totalCpuFallbackGroups >= 2u);
        CHECK(autoSat.Value().planReport.diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
        CHECK(autoSat.Value().planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::EffectStorageBudgetExceeded);
    }
}

void TestBackendParityMatrixAndBudgetSaturation() noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    FixedArray<ComputeEmitterPlanInput, 4> inputs{};
    for (uint32_t i = 0u; i < 4u; ++i) {
        inputs[i].emitterId = descs[i].emitterId;
        inputs[i].maxParticles = descs[i].maxParticles;
        inputs[i].deathParentEmitterId = descs[i].deathParentEmitterId;
        inputs[i].analyticEligible = descs[i].analyticEligible;
        inputs[i].requiresStatefulHistory = descs[i].requiresStatefulHistory || descs[i].hasTrail;
        inputs[i].hasTrailHistory = descs[i].hasTrail;
        inputs[i].cpuEquivalentAvailable = true;
        inputs[i].deathSpawnCount = descs[i].deathSpawnCount;
        inputs[i].trailCapacity = descs[i].hasTrail ? descs[i].trailConfig.capacity : 0u;
    }

    const Result<ComputeGroupGraphResult> graphRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(inputs.Data(), 4u));
    CHECK(graphRes.IsOk());
    const ComputeGroupGraphResult& graph = graphRes.Value();

    // 11a: Canonical 5-target parity matrix under Auto (determinism) & ForceGpu.
    uint64_t matDigestA = 0u;
    uint64_t matDigestB = 0u;
    CheckBackendParityAuto(graph, matDigestA);
    CheckBackendParityAuto(graph, matDigestB);
    CHECK(matDigestA != 0u && matDigestA == matDigestB);
    CheckBackendParityForceGpu(graph);

    // 11b: Tampered / spoofed capabilities must fail integrity check cleanly.
    {
        ComputeDeviceCapabilities spoofWebgl = MakeReferenceBackendCapabilities(ComputeBackendTarget::WebGL2);
        spoofWebgl.features = rhi::Feature::Compute;
        CHECK(ValidateComputeCapabilitiesIntegrity(spoofWebgl).IsErr());
        CHECK(BuildHybridExecutionSchedule(graph, spoofWebgl, SimMode::Auto).IsErr());

        ComputeDeviceCapabilities mismatchProfile = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
        mismatchProfile.profile = rhi::GraphicsProfile::WebWebGL2;
        CHECK(ValidateComputeCapabilitiesIntegrity(mismatchProfile).IsErr());

        ComputeDeviceCapabilities badIndirect = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
        badIndirect.supportsDirectInstancedComputeDraw = false;
        badIndirect.supportsSingleDrawIndexedIndirect = true;
        CHECK(ValidateComputeCapabilitiesIntegrity(badIndirect).IsErr());

        ComputeDeviceCapabilities badAlign = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
        badAlign.minStorageBufferOffsetAlignment = 48u; // non-power-of-two
        const ComputeEffectPlanReport badAlignEval = EvaluateComputeEffectPlan(graph, badAlign, SimMode::ForceGpu);
        CHECK(!badAlignEval.supported &&
              badAlignEval.groupDecisions[1u].computeExclusion == ComputeExclusionReason::InvalidOffsetAlignment);
    }

    // 11c: Cross-group budget saturation: Auto degrades cleanly; ForceGpu fails closed with zero partial publish.
    {
        const ComputeDeviceCapabilities d3dCaps = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
        {
            const Result<ComputeHybridExecutionSchedule> unlimRes =
                BuildHybridExecutionSchedule(graph, d3dCaps, SimMode::Auto);
            CHECK(unlimRes.IsOk() && unlimRes.Value().budget.totalGpuStorageBytes > 0u);
        }

        uint64_t satDigestA = 0u;
        uint64_t satDigestB = 0u;
        CheckBudgetSaturationAuto(graph, d3dCaps, satDigestA);
        CheckBudgetSaturationAuto(graph, d3dCaps, satDigestB);
        CHECK(satDigestA != 0u && satDigestA == satDigestB);

        // Same tight storage budget under ForceGpu -> fails closed with UnsupportedPlatform & zero partial publish!
        ComputeEffectBudgetLimits tightStorage{};
        tightStorage.maxTotalStorageBytes = 512u;
        {
            const Result<ComputeHybridExecutionSchedule> forceSat = BuildHybridExecutionSchedule(
                graph, d3dCaps, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, tightStorage);
            CHECK(forceSat.Code() == ErrorCode::UnsupportedPlatform);
        }
        {
            const ComputeHybridExecutionSchedule forceEval = EvaluateHybridExecutionSchedule(
                graph, d3dCaps, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, tightStorage);
            CHECK(!forceEval.valid && !forceEval.planReport.supported);
            CHECK(forceEval.planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::None);
            CHECK(forceEval.planReport.groupDecisions[1u].computeExclusion ==
                  ComputeExclusionReason::EffectStorageBudgetExceeded);
        }

        // Indirect draw budget cap == 1 -> group with 2 indirect draws downgrades cleanly to DirectInstanced!
        ComputeEffectBudgetLimits tightInd{};
        tightInd.maxTotalIndirectDraws = 1u;
        const Result<ComputeHybridExecutionSchedule> indDowngrade = BuildHybridExecutionSchedule(
            graph, d3dCaps, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, tightInd);
        CHECK(indDowngrade.IsOk());
        if (indDowngrade.IsOk()) {
            CHECK(indDowngrade.Value().planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::ComputeGpu);
            CHECK(indDowngrade.Value().planReport.groupDecisions[1u].drawMode == ComputeDrawMode::DirectInstanced);
            CHECK(indDowngrade.Value().planReport.groupDecisions[1u].indirectExclusion ==
                  ComputeExclusionReason::IndirectDrawBudgetExceeded);
            CHECK(indDowngrade.Value().budget.totalIndirectDrawCalls <= 1u);
        }
    }
}

// ============================================================================
// Test 12: Transactional Dynamic Overrides, Stretch Billboard, Flipbook & Packed Uniforms
// ============================================================================
void TestTransactionalOverridesStretchFlipbookAndUniforms(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000012);
    effDesc.worldKey = 400u;
    effDesc.instanceId = 12u;
    effDesc.playGeneration = 1u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, effDesc, MakeCapableComputeDevice()).IsOk());
    CHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

    const uint64_t initialRev = rt.InstanceConfigRevision();
    CHECK(!rt.HasStagedInstanceConfig());

    // 12a: Invalid override / stretch / flipbook inputs must reject without mutating staged or committed state.
    const float nanVal = static_cast<float>(NAN);
    const float infVal = static_cast<float>(INFINITY);
    {
        ComputeDynamicOverrides badOv{};
        badOv.uniformScale = -1.0f;
        CHECK(rt.SetInstanceDynamicOverrides(badOv).IsErr());
        badOv = ComputeDynamicOverrides{};
        badOv.uniformScale = nanVal;
        CHECK(rt.SetInstanceDynamicOverrides(badOv).IsErr());
        badOv = ComputeDynamicOverrides{};
        badOv.emissionRateScale = -0.25f;
        CHECK(rt.SetInstanceDynamicOverrides(badOv).IsErr());
        badOv = ComputeDynamicOverrides{};
        badOv.emissionRateScale = infVal;
        CHECK(rt.SetInstanceDynamicOverrides(badOv).IsErr());
        badOv = ComputeDynamicOverrides{};
        badOv.simSpaceFlags = 0x80000000u; // unknown flag bit
        CHECK(rt.SetInstanceDynamicOverrides(badOv).IsErr());

        ComputeStretchBillboardConfig badStretch{};
        badStretch.enabled = true;
        badStretch.lengthScale = -0.5f;
        CHECK(rt.SetInstanceStretchBillboard(badStretch).IsErr());
        badStretch = ComputeStretchBillboardConfig{};
        badStretch.enabled = true;
        badStretch.speedScale = nanVal;
        CHECK(rt.SetInstanceStretchBillboard(badStretch).IsErr());
        badStretch = ComputeStretchBillboardConfig{};
        badStretch.enabled = true;
        badStretch.maxStretch = -2.0f;
        CHECK(rt.SetInstanceStretchBillboard(badStretch).IsErr());

        ComputeFlipbookConfig badFb{};
        badFb.cols = 0u;
        badFb.rows = 2u;
        CHECK(rt.SetInstanceFlipbook(badFb).IsErr());
        badFb = ComputeFlipbookConfig{};
        badFb.cols = 2u;
        badFb.rows = 0u;
        CHECK(rt.SetInstanceFlipbook(badFb).IsErr());
        badFb = ComputeFlipbookConfig{};
        badFb.cols = 2u;
        badFb.rows = 2u;
        badFb.fps = -5.0f;
        CHECK(rt.SetInstanceFlipbook(badFb).IsErr());
        badFb.fps = nanVal;
        CHECK(rt.SetInstanceFlipbook(badFb).IsErr());

        CHECK(!rt.HasStagedInstanceConfig());
        CHECK(rt.InstanceConfigRevision() == initialRev);
    }

    // 12b: Stage valid overrides + stretch + flipbook -> invisible to committed & zero-step until commit; rollback cleanly!
    ComputeDynamicOverrides ov{};
    ov.tintColorRGBA = 0x80C0E0FFu;
    ov.uniformScale = 2.5f;
    ov.emissionRateScale = 1.5f;
    ov.simSpaceFlags = ComputeSimSpace_Local | ComputeSimFlag_TintOverride | ComputeSimFlag_UniformScaleOverride |
                       ComputeSimFlag_EmissionRateScaleOverride;
    ov.localSpaceOrigin = Vec2(12.0f, -4.0f);

    ComputeStretchBillboardConfig stretch{};
    stretch.enabled = true;
    stretch.lengthScale = 1.25f;
    stretch.speedScale = 0.5f;
    stretch.maxStretch = 4.0f;

    ComputeFlipbookConfig flipbook{};
    flipbook.cols = 4u;
    flipbook.rows = 2u;
    flipbook.frameCount = 8u;
    flipbook.startFrame = 0u;
    flipbook.fps = 12.0f;
    flipbook.loop = true;
    flipbook.randomStartFrame = true;

    CHECK(rt.SetInstanceDynamicOverrides(ov).IsOk());
    CHECK(rt.SetInstanceStretchBillboard(stretch).IsOk());
    CHECK(rt.SetInstanceFlipbook(flipbook).IsOk());
    CHECK(rt.HasStagedInstanceConfig());
    CHECK(rt.CommittedDynamicOverrides().IsDefault());
    CHECK(rt.InstanceConfigRevision() == initialRev);

    // Zero-step redraw MUST NOT publish staged config!
    CHECK(rt.AdvanceSubsteps(0u, Span<const ComputeAnchorSample>{}).IsOk());
    CHECK(rt.HasStagedInstanceConfig());
    CHECK(rt.CommittedDynamicOverrides().IsDefault());

    // Rollback discards staged mutations cleanly.
    rt.RollbackInstanceConfig();
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == initialRev);
    CHECK(rt.CommittedDynamicOverrides().IsDefault());

    // Re-stage and inject pre-submit step failure -> committed step & config remain untouched!
    CHECK(rt.SetInstanceDynamicOverrides(ov).IsOk());
    CHECK(rt.SetInstanceStretchBillboard(stretch).IsOk());
    CHECK(rt.SetInstanceFlipbook(flipbook).IsOk());
    const ComputeAnchorSample anc1{1u, Vec2(1.0f, 0.0f)};
    ComputeRoundFaultInjection fPre{};
    fPre.failBeforeSubmit = true;
    CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc1, 1u), fPre).IsErr());
    CHECK(rt.CommittedStep() == 0u);
    CHECK(rt.CommittedDynamicOverrides().IsDefault());

    // Explicit commit publishes overrides and bumps revision; packed uniform snapshots reflect values!
    CHECK(rt.CommitInstanceConfig().IsOk());
    CHECK(!rt.HasStagedInstanceConfig());
    CHECK(rt.InstanceConfigRevision() == initialRev + 1u);
    CHECK(rt.CommittedDynamicOverrides().tintColorRGBA == 0x80C0E0FFu);
    CHECK(NearF32(rt.CommittedDynamicOverrides().uniformScale, 2.5f));
    CHECK(rt.CommittedStretchBillboard().enabled);
    CHECK(rt.CommittedFlipbook().cols == 4u && rt.CommittedFlipbook().rows == 2u);

    CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc1, 1u)).IsOk());
    const ComputeEmitterUniformSnapshot* emSnap = rt.TryGetEmitterUniformSnapshot(20u);
    CHECK(emSnap != nullptr);
    if (emSnap != nullptr) {
        CHECK(emSnap->simUniforms.tintColorRGBA == 0x80C0E0FFu);
        CHECK(NearF32(emSnap->simUniforms.uniformScale, 2.5f));
        CHECK(NearF32(emSnap->simUniforms.emissionRateScale, 1.5f));
        CHECK(emSnap->drawUniforms.tintColorRGBA == 0x80C0E0FFu);
        CHECK((emSnap->drawUniforms.drawFeatureFlags & ComputeDrawFeature_VelocityStretch) != 0u);
        CHECK((emSnap->drawUniforms.drawFeatureFlags & ComputeDrawFeature_Flipbook) != 0u);
        CHECK((emSnap->drawUniforms.drawFeatureFlags & ComputeDrawFeature_FlipbookLoop) != 0u);
        CHECK((emSnap->drawUniforms.drawFeatureFlags & ComputeDrawFeature_FlipbookUseFps) != 0u);
        CHECK((emSnap->drawUniforms.drawFeatureFlags & ComputeDrawFeature_FlipbookRandomStart) != 0u);
        CHECK(NearF32(emSnap->drawUniforms.stretchLengthScale, 1.25f));
    }
    ComputeGroupUniformSnapshot grpSnap{};
    ComputeViewportRequest vpReq{};
    vpReq.viewport = ComputeViewportRect2D{-50.0f, -25.0f, 150.0f, 75.0f, true};
    CHECK(rt.PackGroupDrawUniformsForViewport(1u, vpReq, grpSnap).IsOk());
    CHECK(grpSnap.memberCount == 2u);
    CHECK(NearF32(grpSnap.drawUniforms[0u].viewportOriginX, -50.0f));
    CHECK(NearF32(grpSnap.drawUniforms[0u].viewportSizeX, 200.0f));

    // 12c: Reference math evaluators for Stretch Billboard & Flipbook (bounds, clamping, determinism).
    {
        ComputeStretchBillboardConfig dis{};
        dis.enabled = false;
        const ComputeStretchEvalResult rDis =
            EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(10.0f, 0.0f), 0.0f, 2.0f, dis);
        CHECK(!rDis.velocityAligned && NearF32(rDis.stretchFactor, 1.0f));
        CHECK(NearF32(rDis.effectiveSize.x, 8.0f) && NearF32(rDis.effectiveSize.y, 4.0f));

        // Speed = 5 -> stretch = 1.25 + 5*0.5 = 3.75 <= maxStretch(4.0), velocity (3,4) -> cos=0.6, sin=0.8.
        const ComputeStretchEvalResult rVel =
            EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(3.0f, 4.0f), 0.0f, 1.0f, stretch);
        CHECK(rVel.velocityAligned && NearF32(rVel.stretchFactor, 3.75f));
        CHECK(NearF32(rVel.axisCos, 0.6f) && NearF32(rVel.axisSin, 0.8f));
        CHECK(NearF32(rVel.effectiveSize.x, 15.0f) && NearF32(rVel.effectiveSize.y, 2.0f));

        // High speed clamped to maxStretch = 4.0.
        const ComputeStretchEvalResult rClamp =
            EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(100.0f, 0.0f), 0.0f, 1.0f, stretch);
        CHECK(NearF32(rClamp.stretchFactor, 4.0f) && NearF32(rClamp.effectiveSize.x, 16.0f));

        // Zero speed falls back to fallbackRotationRad without NaN.
        const ComputeStretchEvalResult rZero =
            EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(0.0f, 0.0f), 0.0f, 1.0f, stretch);
        CHECK(!rZero.velocityAligned && NearF32(rZero.axisCos, 1.0f) && NearF32(rZero.axisSin, 0.0f));

        // Flipbook invalid/1x1 fail-closed & loop vs non-loop & deterministic randomStartFrame & UV clamping.
        ComputeFlipbookConfig fb1x1{};
        CHECK(!EvaluateComputeFlipbook(fb1x1, 0.5f, 0.5f, 1u, 1u, 0u).active);
        ComputeFlipbookConfig fbZero{};
        fbZero.cols = 0u;
        CHECK(!EvaluateComputeFlipbook(fbZero, 0.5f, 0.5f, 1u, 1u, 0u).active);

        ComputeFlipbookConfig fbNoLoop{};
        fbNoLoop.cols = 4u;
        fbNoLoop.rows = 2u;
        fbNoLoop.frameCount = 6u;
        fbNoLoop.startFrame = 1u;
        fbNoLoop.fps = 10.0f;
        fbNoLoop.loop = false;
        const ComputeFlipbookEvalResult fPast = EvaluateComputeFlipbook(fbNoLoop, 5.0f, 1.0f, 1u, 20u, 3u);
        CHECK(fPast.active && fPast.frameIndex == 5u && fPast.cellIndex == 6u && fPast.col == 2u && fPast.row == 1u);

        const ComputeFlipbookEvalResult fRndA = EvaluateComputeFlipbook(flipbook, 0.25f, 0.25f, 777u, 20u, 9u);
        const ComputeFlipbookEvalResult fRndB = EvaluateComputeFlipbook(flipbook, 0.25f, 0.25f, 777u, 20u, 9u);
        CHECK(fRndA.active && fRndA.cellIndex == fRndB.cellIndex);
        const Vec2 uvLow = ApplyComputeFlipbookUv(fRndA, Vec2(-0.5f, -0.5f));
        const Vec2 uvHigh = ApplyComputeFlipbookUv(fRndA, Vec2(1.5f, 1.5f));
        CHECK(NearF32(uvLow.x, fRndA.uvMin.x) && NearF32(uvLow.y, fRndA.uvMin.y));
        CHECK(NearF32(uvHigh.x, fRndA.uvMax.x) && NearF32(uvHigh.y, fRndA.uvMax.y));
        CHECK(uvLow.x >= 0.0f && uvHigh.x <= 1.0f && uvLow.y >= 0.0f && uvHigh.y <= 1.0f);
    }
}

// ============================================================================
// Test 13: 2-Level Cascade Dispatch Plan Bounds & Invalid Input Rejections
// ============================================================================
void TestTwoLevelCascadeDispatchPlanAndBounds(AllocatorContext alloc) noexcept {
    // Valid 2-level cascade (depth 1: 10->20, depth 2: 20->30) exercising queue cap, fan-out cap & pool cap.
    ComputeCascadeLevelInput levels[2]{};
    levels[0u].cascadeDepth = 1u;
    levels[0u].parentEmitterId = 10u;
    levels[0u].childEmitterId = 20u;
    levels[0u].incomingDeathEventCount = 80u; // > maxQueueEventsPerLevel (64) -> drops 16 events
    levels[0u].spawnCountPerDeath = 4u;       // 64 * 4 = 256 -> clamped by maxFanOutPerLevel (100)
    levels[0u].childRemainingCapacity = 90u;  // 100 -> clamped to 90 by pool capacity (drops 10 pool)
    levels[0u].inheritVelocity = 0.5f;

    levels[1u].cascadeDepth = 2u;
    levels[1u].parentEmitterId = 20u;
    levels[1u].childEmitterId = 30u;
    levels[1u].incomingDeathEventCount = 30u;
    levels[1u].spawnCountPerDeath = 3u;       // 90 requested, remaining total fan-out = 120 - 100 = 20
    levels[1u].childRemainingCapacity = 64u;
    levels[1u].inheritVelocity = 0.25f;

    ComputeCascadeDispatchLimits lim{};
    lim.maxDepth = 2u;
    lim.maxQueueEventsPerLevel = 64u;
    lim.maxFanOutPerLevel = 100u;
    lim.maxTotalFanOutPerStep = 120u;
    lim.workgroupSizeX = 64u;

    ComputeCascadeDispatchPlan plan{};
    CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(levels, 2u), lim, plan).IsOk());
    CHECK(plan.levelCount == 2u && plan.anyLevelClamped);
    CHECK(plan.levels[0u].boundedDeathEventCount == 64u && plan.levels[0u].droppedQueueEvents == 16u);
    CHECK(plan.levels[0u].fanOutClampedChildren == 100u && plan.levels[0u].droppedFanOutChildren == 156u);
    CHECK(plan.levels[0u].acceptedChildren == 90u && plan.levels[0u].droppedPoolFullChildren == 10u);
    CHECK(plan.levels[0u].dispatchGroupsX == 2u); // ceil(90/64) == 2
    CHECK(plan.levels[1u].fanOutClampedChildren == 20u && plan.levels[1u].acceptedChildren == 20u);
    CHECK(plan.levels[1u].dispatchGroupsX == 1u);
    CHECK(plan.totalAcceptedChildren == 110u && plan.totalDispatchGroups == 3u);

    const ComputeDispatchRecord rec = BuildCascadeLevelDispatchRecord(plan.levels[0u], 1u, 32u);
    CHECK(rec.passKind == ComputeKernelPassKind::CascadeEmit && rec.outsideRenderPass);
    CHECK(rec.emitterId == 20u && rec.activeItems == 90u && rec.dispatchGroupsX == 2u);

    // Empty input produces clean 0-level plan; invalid cascade level inputs & limits rejected cleanly.
    {
        ComputeCascadeDispatchPlan badPlan{};
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>{}, lim, badPlan).IsOk());
        CHECK(badPlan.levelCount == 0u && badPlan.totalAcceptedChildren == 0u);

        ComputeCascadeDispatchLimits badWgLim = lim;
        badWgLim.workgroupSizeX = 48u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(levels, 1u), badWgLim, badPlan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeLevelInput badDepth0 = levels[0u];
        badDepth0.cascadeDepth = 0u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(&badDepth0, 1u), lim, badPlan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeLevelInput badDepth3 = levels[0u];
        badDepth3.cascadeDepth = 3u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(&badDepth3, 1u), lim, badPlan)
                  .Code() == ErrorCode::QuotaExceeded);

        ComputeCascadeLevelInput nonIncreasing[2] = {levels[0u], levels[0u]};
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(nonIncreasing, 2u), lim, badPlan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeLevelInput selfParent = levels[0u];
        selfParent.childEmitterId = selfParent.parentEmitterId;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(&selfParent, 1u), lim, badPlan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeLevelInput nanInherit = levels[0u];
        nanInherit.inheritVelocity = static_cast<float>(NAN);
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(&nanInherit, 1u), lim, badPlan)
                  .Code() == ErrorCode::InvalidArgument);
    }

    // Runtime SetCascadeDispatchLimits validation preserves existing limits on failure.
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000013);
    effDesc.worldKey = 410u;
    effDesc.instanceId = 13u;
    effDesc.playGeneration = 1u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, effDesc, MakeCapableComputeDevice()).IsOk());
    CHECK(rt.SetCascadeDispatchLimits(lim).IsOk());
    CHECK(rt.CascadeDispatchLimits().maxTotalFanOutPerStep == 120u);
    ComputeCascadeDispatchLimits badLim = lim;
    badLim.maxDepth = 3u;
    CHECK(rt.SetCascadeDispatchLimits(badLim).IsErr());
    badLim = lim;
    badLim.maxQueueEventsPerLevel = 0u;
    CHECK(rt.SetCascadeDispatchLimits(badLim).IsErr());
    badLim = lim;
    badLim.workgroupSizeX = 48u;
    CHECK(rt.SetCascadeDispatchLimits(badLim).IsErr());
    CHECK(rt.CascadeDispatchLimits().maxTotalFanOutPerStep == 120u);
}

// ============================================================================
// Test 14: Slot Reuse Safety, Quality Tiers & Cross-Instance Bit-Exact Determinism
// ============================================================================
void TestSlotReuseSafetyQualityTiersAndDeterminism(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000014);
    effDesc.worldKey = 420u;
    effDesc.instanceId = 14u;
    effDesc.playGeneration = 1u;
    effDesc.seed = 424242u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    const ComputeDeviceCapabilities caps = MakeCapableComputeDevice();

    // 14a: Cross-instance bit-exact determinism across 45 substeps.
    {
        ComputeParticleRuntime rtA;
        ComputeParticleRuntime rtB;
        CHECK(rtA.Initialize(alloc, effDesc, caps).IsOk());
        CHECK(rtB.Initialize(alloc, effDesc, caps).IsOk());
        CHECK(rtA.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
        CHECK(rtB.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
        CHECK(rtA.ComputeCommittedStateDigest() == rtB.ComputeCommittedStateDigest());
        for (uint64_t s = 1u; s <= 45u; ++s) {
            const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
            CHECK(rtA.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
            CHECK(rtB.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
            if (s == 2u || s == 32u || s == 33u || s == 45u) {
                CHECK(rtA.ComputeCommittedStateDigest() == rtB.ComputeCommittedStateDigest());
            }
        }
    }

    // 14b: Guarded slot reuse across running, in-flight summary, completed, PresentPending, DeviceLost & Cancel.
    {
        ComputeParticleRuntime rt;
        CHECK(rt.Initialize(alloc, effDesc, caps).IsOk());
        CHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

        // Still running -> unsafe to reuse!
        const SlotReuseSafetyReport runRep = rt.CheckSlotReuseSafety(1000u);
        CHECK(!runRep.safeToReuse && runRep.blockReason == SlotReuseBlockReason::GroupStillRunning);
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, 1000u, 3u).Code() == ErrorCode::InvalidState);

        // Advance to step 92 (all drained), keep fence below submitId so summary stays in-flight!
        uint64_t lastSubmitId = 0u;
        for (uint64_t s = 1u; s <= 92u; ++s) {
            const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
            const Result<ComputeRoundResult> rr = rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u));
            CHECK(rr.IsOk());
            if (rr.IsOk()) {
                lastSubmitId = rr.Value().submitId;
            }
        }
        const SlotReuseSafetyReport inflightRep = rt.CheckSlotReuseSafety(0u);
        CHECK(!inflightRep.safeToReuse);
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, 0u, 2u).Code() == ErrorCode::InvalidState);

        // Complete fence & poll completion -> transitions once to Completed at step 92!
        uint64_t compStep = 0u;
        const uint64_t retiredFence = lastSubmitId + 100u;
        bool notified = false;
        for (uint32_t tries = 0u; tries < 4u && !notified; ++tries) {
            notified = rt.PollDrainCompletion(retiredFence, compStep, true);
        }
        CHECK(notified && compStep == 92u);

        const SlotReuseSafetyReport readyRep = rt.CheckSlotReuseSafety(retiredFence);
        CHECK(readyRep.safeToReuse && readyRep.blockReason == SlotReuseBlockReason::Safe);

        // Reuse slot with playGeneration=2 and qualityTier=1 (Low = 50% emission scale).
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, retiredFence, 1u).IsOk());
        CHECK(rt.ActiveQualityTier() == 1u);
        CHECK(rt.CommittedStep() == 0u);
        CHECK(rt.DrainCoordinator().ActivePlayGeneration() == 2u);

        // Late summary ticket from playGeneration=1 must be rejected cleanly with 0 extra notifications!
        AsyncSummaryTicket staleOldPlay{};
        staleOldPlay.deviceGeneration = 1u;
        staleOldPlay.worldKey = effDesc.worldKey;
        staleOldPlay.instanceId = effDesc.instanceId;
        staleOldPlay.playGeneration = 1u;
        staleOldPlay.payload = ComputeCompletionSummary{0u, 1u, 1u, 1u, 1u, 0u, 92u};
        uint64_t ignoredStep = 0u;
        CHECK(!rt.MutableDrainCoordinator().ConsumeSummaryTicket(staleOldPlay, ignoredStep));
        CHECK(rt.DrainCoordinator().Counters().stalePlayGenRejected >= 1u);

        // PresentPending & DeviceLost must refuse replay/reuse!
        CHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
        const ComputeAnchorSample anc1{1u, Vec2(1.0f, 0.0f)};
        ComputeRoundFaultInjection fPres{};
        fPres.failPresentAfterSubmit = true;
        CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc1, 1u), fPres).IsOk());
        CHECK(rt.DeviceState() == ComputeRuntimeDeviceState::PresentPending);
        CHECK(!rt.CheckSlotReuseSafety(retiredFence + 100u).safeToReuse);
        CHECK(rt.ReplayWithNewPlayGeneration(3u, 3u).Code() == ErrorCode::InvalidState);
        CHECK(rt.RetryPresentationOnly().IsOk());

        rt.MarkDeviceLost();
        CHECK(!rt.CheckSlotReuseSafety(retiredFence + 100u).safeToReuse);
        CHECK(rt.ReplayWithNewPlayGeneration(3u, 3u).Code() == ErrorCode::DeviceLost);
        CHECK(rt.RebuildAndRecover(MakeCapableComputeDevice(rhi::BackendType::D3D12, rhi::GraphicsProfile::WindowsD3D12,
                                                            true, 2u),
                                   false)
                  .IsOk());

        // Cancel before drain allows safe slot reuse once fence retires, with 0 extra notifications.
        const uint64_t notifsBeforeCancel = rt.DrainCoordinator().Counters().completionNotificationsDispatched;
        rt.Cancel();
        CHECK(rt.CheckSlotReuseSafety(retiredFence + 1000u).safeToReuse);
        CHECK(rt.TryReuseSlotWithFenceCheck(3u, retiredFence + 1000u, 0u).IsOk());
        CHECK(rt.ActiveQualityTier() == 0u);
        CHECK(rt.DrainCoordinator().Counters().completionNotificationsDispatched == notifsBeforeCancel);
    }
}

// ============================================================================
// Test 15: Multi-Emitter / PlayGen Trail Isolation, Eviction, Breaks & Invalid Inputs
// ============================================================================
void TestTrailMultiEmitterIsolationEvictionAndInvalidInputs(AllocatorContext alloc) noexcept {
    // 15a: Multi-emitter & playGeneration isolation + stale playGen purge.
    ComputeTrailConfig cfg{};
    cfg.mode = ComputeTrailMode::TrailPerParticle;
    cfg.uvMode = ComputeTrailUvMode::TileArcLength;
    cfg.capacity = 16u;
    cfg.minSpacing = 1.0f;
    cfg.pointLifetimeSeconds = 1.0f;
    cfg.defaultWidth = 2.0f;
    cfg.uvTilePeriod = 2.0f;
    cfg.allowRollingEviction = true;

    ComputeTrailHistoryPage page;
    CHECK(page.Initialize(alloc, cfg, 1.0f / 60.0f).IsOk());
    // Emitter 40, playGen 1 (2 points -> 1 segment = 2 tris)
    CHECK(page.AppendTrailSample(1u, 1u, 40u, 10u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(page.AppendTrailSample(1u, 1u, 40u, 10u, 1u, Vec2(3.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    // Emitter 41, playGen 1 (3 points -> 2 segments = 4 tris)
    CHECK(page.AppendTrailSample(1u, 1u, 41u, 20u, 0u, Vec2(0.0f, 10.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(page.AppendTrailSample(1u, 1u, 41u, 20u, 1u, Vec2(3.0f, 10.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(page.AppendTrailSample(1u, 1u, 41u, 20u, 2u, Vec2(6.0f, 10.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    // Emitter 40, playGen 2 (2 points -> 1 segment = 2 tris)
    CHECK(page.AppendTrailSample(1u, 2u, 40u, 10u, 3u, Vec2(0.0f, 20.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(page.AppendTrailSample(1u, 2u, 40u, 10u, 4u, Vec2(3.0f, 20.0f), 2.0f, 0xFFFFFFFFu).IsOk());

    CHECK(page.LivePointCountForEmitter(40u) == 4u);
    CHECK(page.LivePointCountForEmitter(41u) == 3u);
    CHECK(page.LivePointCountForPlayGeneration(1u) == 5u);
    CHECK(page.LivePointCountForPlayGeneration(2u) == 2u);
    CHECK(page.HasStalePlayGenerationRecords(2u));

    ComputeTrailStripOutput out40;
    ComputeTrailStripOutput out41;
    CHECK(out40.Initialize(alloc).IsOk() && out41.Initialize(alloc).IsOk());
    CHECK(page.BuildStripForEmitterViewport(40u, ComputeViewportRect2D{}, 100u, out40).IsOk());
    CHECK(page.BuildStripForEmitterViewport(41u, ComputeViewportRect2D{}, 100u, out41).IsOk());
    // PlayGen 1 (2 pts -> 1 seg) and PlayGen 2 (2 pts -> 1 seg) on emitter 40 must NOT cross-link -> 2 segs = 4 tris!
    CHECK(out40.qualifiedSegmentCount == 2u && out40.triangleCount == 4u);
    CHECK(out41.qualifiedSegmentCount == 2u && out41.triangleCount == 4u);

    // Purge stale playGen != 2 -> removes 5 records, leaves only emitter 40 playGen 2!
    CHECK(page.PurgeStalePlayGenerations(2u) == 5u);
    CHECK(!page.HasStalePlayGenerationRecords(2u));
    CHECK(page.LivePointCount() == 2u && page.LivePointCountForEmitter(41u) == 0u);

    // 15b: Non-finite coords rejected, below-minSpacing skipped, MarkBreakAll prevents teleport bridge.
    const Result<bool> nanRes =
        page.AppendTrailSample(1u, 2u, 40u, 10u, 5u, Vec2(static_cast<float>(NAN), 0.0f), 2.0f, 0xFFFFFFFFu);
    CHECK(nanRes.IsErr() && page.Counters().nonFiniteRejected == 1u);
    const Result<bool> infRes =
        page.AppendTrailSample(1u, 2u, 40u, 10u, 5u, Vec2(static_cast<float>(INFINITY), 0.0f), 2.0f, 0xFFFFFFFFu);
    CHECK(infRes.IsErr() && page.Counters().nonFiniteRejected == 2u);

    // Exact zero-length duplicate point skipped with zeroLengthSkipped; below-minSpacing skipped cleanly.
    const Result<bool> dupZeroRes =
        page.AppendTrailSample(1u, 2u, 40u, 10u, 5u, Vec2(3.0f, 20.0f), 2.0f, 0xFFFFFFFFu);
    CHECK(dupZeroRes.IsOk() && !dupZeroRes.Value() && page.Counters().zeroLengthSkipped == 1u);
    const Result<bool> tinyRes =
        page.AppendTrailSample(1u, 2u, 40u, 10u, 5u, Vec2(3.2f, 20.0f), 2.0f, 0xFFFFFFFFu);
    CHECK(tinyRes.IsOk() && !tinyRes.Value() && page.LivePointCount() == 2u);

    // Teleport with MarkBreakAll -> starts new disconnected segment!
    page.MarkBreakAll();
    CHECK(page.AppendTrailSample(1u, 2u, 40u, 10u, 6u, Vec2(100.0f, 20.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(page.AppendTrailSample(1u, 2u, 40u, 10u, 7u, Vec2(103.0f, 20.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    CHECK(page.BuildStripForEmitterViewport(40u, ComputeViewportRect2D{}, 100u, out40).IsOk());
    CHECK(out40.qualifiedSegmentCount == 2u && out40.triangleCount == 4u); // (0..3) and (100..103), NEVER 3->100!

    // CopyFrom + ComputeDigest parity.
    ComputeTrailHistoryPage pageCopy;
    CHECK(pageCopy.Initialize(alloc, cfg, 1.0f / 60.0f).IsOk());
    CHECK(pageCopy.CopyFrom(page).IsOk());
    CHECK(pageCopy.ComputeDigest() == page.ComputeDigest());

    // 15c: Rolling eviction vs non-evicting capacity overflow.
    {
        ComputeTrailConfig evCfg = cfg;
        evCfg.capacity = 4u;
        evCfg.allowRollingEviction = true;
        ComputeTrailHistoryPage evPage;
        CHECK(evPage.Initialize(alloc, evCfg, 1.0f / 60.0f).IsOk());
        for (uint32_t i = 0u; i < 6u; ++i) {
            CHECK(evPage.AppendTrailSample(1u, 1u, 40u, 1u, i, Vec2(static_cast<float>(i * 2u), 0.0f), 2.0f,
                                           0xFFFFFFFFu)
                      .IsOk());
        }
        CHECK(evPage.LivePointCount() == 4u && evPage.Counters().samplesEvicted == 2u);
        ComputeTrailStripOutput evOut;
        CHECK(evOut.Initialize(alloc).IsOk());
        CHECK(evPage.BuildStripForViewport(ComputeViewportRect2D{}, 100u, evOut).IsOk());
        CHECK(evOut.triangleCount == 6u); // 4 points -> 3 segments -> 6 tris

        ComputeTrailConfig capCfg = evCfg;
        capCfg.allowRollingEviction = false;
        ComputeTrailHistoryPage capPage;
        CHECK(capPage.Initialize(alloc, capCfg, 1.0f / 60.0f).IsOk());
        for (uint32_t i = 0u; i < 4u; ++i) {
            CHECK(capPage.AppendTrailSample(1u, 1u, 40u, 1u, i, Vec2(static_cast<float>(i * 2u), 0.0f), 2.0f,
                                            0xFFFFFFFFu)
                      .IsOk());
        }
        const Result<bool> ovRes = capPage.AppendTrailSample(1u, 1u, 40u, 1u, 4u, Vec2(8.0f, 0.0f), 2.0f, 0xFFFFFFFFu);
        CHECK(ovRes.Code() == ErrorCode::OutOfCapacity);
        CHECK(capPage.LivePointCount() == 4u && capPage.Counters().capacityOverflowCount == 1u);
    }
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();

    {
        TestStatePageLayoutAndRng();
        TestHierarchicalPrefixScan(alloc);
        TestCanonicalCompactionAndCascadeHandoff(alloc);
        TestDependencyGroupLockAndForceGpuRejection();
        TestFourNodeEffectExactTrajectory(alloc);
        TestCascadeLimitInjection(alloc);
        TestMultiViewportAndStableSort(alloc);
        TestTrailRibbonAndP15StripIntegration(alloc);
        TestDrainLatchDelayedConfirmationAndDedup(alloc);
        TestDrawPreflightBarriersAndFaultRecovery(alloc);
        TestBackendParityMatrixAndBudgetSaturation();
        TestTransactionalOverridesStretchFlipbookAndUniforms(alloc);
        TestTwoLevelCascadeDispatchPlanAndBounds(alloc);
        TestSlotReuseSafetyQualityTiersAndDeterminism(alloc);
        TestTrailMultiEmitterIsolationEvictionAndInvalidInputs(alloc);
    }
    CHECK(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);

    if (gFailures != 0) {
        printf("P19 VFX COMPUTE TESTS FAILED: %d failure(s)\n", gFailures);
        return 1;
    }
    printf("P19 VFX COMPUTE TESTS PASSED (15/15 suites, 0 failures, 0 leaks)\n");
    return 0;
}
