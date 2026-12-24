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
int gChecks = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    ++gChecks;
    if (!cond) {
        printf("[FAIL] line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

[[nodiscard]] bool NearF32(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

// Helper: builds a 5-emitter hybrid effect spanning 3 dependency groups:
//   Group 0: {10}           -> Analytic GPU sparks (maxParticles=128)
//   Group 1: {20, 30, 35}   -> 2-level stateful cascade (20 -> 30 -> 35)
//   Group 2: {40}           -> Stateful Compute GPU trail (maxParticles=64, trailCap=32)
void FillHybridFiveEmitterPlanInputs(FixedArray<ComputeEmitterPlanInput, 5>& out) noexcept {
    // 10: Analytic sparks
    out[0u] = ComputeEmitterPlanInput{};
    out[0u].emitterId = 10u;
    out[0u].maxParticles = 128u;
    out[0u].analyticEligible = true;
    out[0u].requiresStatefulHistory = false;
    out[0u].cpuEquivalentAvailable = true;

    // 20: Cascade root (depth 0)
    out[1u] = ComputeEmitterPlanInput{};
    out[1u].emitterId = 20u;
    out[1u].maxParticles = 32u;
    out[1u].analyticEligible = false;
    out[1u].requiresStatefulHistory = true;
    out[1u].cpuEquivalentAvailable = true;

    // 30: Cascade level-1 child of 20 (depth 1)
    out[2u] = ComputeEmitterPlanInput{};
    out[2u].emitterId = 30u;
    out[2u].maxParticles = 64u;
    out[2u].deathParentEmitterId = 20u;
    out[2u].deathSpawnCount = 2u;
    out[2u].analyticEligible = false;
    out[2u].requiresStatefulHistory = true;
    out[2u].cpuEquivalentAvailable = true;

    // 35: Cascade level-2 grandchild of 30 (depth 2)
    out[3u] = ComputeEmitterPlanInput{};
    out[3u].emitterId = 35u;
    out[3u].maxParticles = 128u;
    out[3u].deathParentEmitterId = 30u;
    out[3u].deathSpawnCount = 2u;
    out[3u].analyticEligible = false;
    out[3u].requiresStatefulHistory = true;
    out[3u].cpuEquivalentAvailable = true;

    // 40: Stateful trail emitter
    out[4u] = ComputeEmitterPlanInput{};
    out[4u].emitterId = 40u;
    out[4u].maxParticles = 64u;
    out[4u].analyticEligible = false;
    out[4u].requiresStatefulHistory = true;
    out[4u].hasTrailHistory = true;
    out[4u].trailCapacity = 32u;
    out[4u].cpuEquivalentAvailable = true;
}

// ============================================================================
// Suite 1: Hybrid Multi-Group Execution Planning & Cross-Group Budget Aggregation
// ============================================================================
void TestHybridMultiGroupPlanningAndCanonicalOrder() noexcept {
    FixedArray<ComputeEmitterPlanInput, 5> ordered{};
    FillHybridFiveEmitterPlanInputs(ordered);

    // Shuffled emitter order must produce identical canonical groupIds & scheduleDigest!
    FixedArray<ComputeEmitterPlanInput, 5> shuffled{};
    shuffled[0u] = ordered[4u]; // 40
    shuffled[1u] = ordered[3u]; // 35 (depth 2)
    shuffled[2u] = ordered[0u]; // 10
    shuffled[3u] = ordered[2u]; // 30 (depth 1)
    shuffled[4u] = ordered[1u]; // 20 (depth 0)

    const Result<ComputeGroupGraphResult> gOrderedRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(ordered.Data(), 5u));
    const Result<ComputeGroupGraphResult> gShuffledRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(shuffled.Data(), 5u));
    CHECK(gOrderedRes.IsOk() && gShuffledRes.IsOk());

    const ComputeGroupGraphResult& gOrd = gOrderedRes.Value();
    const ComputeGroupGraphResult& gShuf = gShuffledRes.Value();

    CHECK(gOrd.groupCount == 3u && gShuf.groupCount == 3u);
    CHECK(gOrd.maxEffectCascadeDepth == 2u && gShuf.maxEffectCascadeDepth == 2u);
    // Canonical group ordering by minEmitterId: Group 0 = {10}, Group 1 = {20, 30, 35}, Group 2 = {40}.
    CHECK(gOrd.groups[0u].minEmitterId == 10u && gShuf.groups[0u].minEmitterId == 10u);
    CHECK(gOrd.groups[1u].minEmitterId == 20u && gShuf.groups[1u].minEmitterId == 20u);
    CHECK(gOrd.groups[2u].minEmitterId == 40u && gShuf.groups[2u].minEmitterId == 40u);
    // Within Group 1, members are canonically ordered by (cascadeDepth, emitterId): 20 -> 30 -> 35.
    CHECK(gOrd.groups[1u].memberCount == 3u);
    CHECK(gOrd.groups[1u].memberEmitterIds[0u] == 20u);
    CHECK(gOrd.groups[1u].memberEmitterIds[1u] == 30u);
    CHECK(gOrd.groups[1u].memberEmitterIds[2u] == 35u);
    CHECK(gShuf.groups[1u].memberEmitterIds[0u] == 20u);
    CHECK(gShuf.groups[1u].memberEmitterIds[1u] == 30u);
    CHECK(gShuf.groups[1u].memberEmitterIds[2u] == 35u);

    const ComputeDeviceCapabilities d3d12 = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
    const Result<ComputeHybridExecutionSchedule> sOrd =
        BuildHybridExecutionSchedule(gOrd, d3d12, SimMode::Auto);
    const Result<ComputeHybridExecutionSchedule> sShuf =
        BuildHybridExecutionSchedule(gShuf, d3d12, SimMode::Auto);
    CHECK(sOrd.IsOk() && sShuf.IsOk());
    CHECK(sOrd.Value().scheduleDigest == sShuf.Value().scheduleDigest);
    CHECK(sOrd.Value().valid && sOrd.Value().isHybrid);
    CHECK(sOrd.Value().budget.totalAnalyticGpuGroups == 1u);
    CHECK(sOrd.Value().budget.totalComputeGpuGroups == 2u);
    CHECK(sOrd.Value().budget.totalCpuFallbackGroups == 0u);
    CHECK(sOrd.Value().budget.totalAnalyticBirthPageBytes > 0u);
    CHECK(sOrd.Value().budget.totalGpuStorageBytes > 0u);
    CHECK(sOrd.Value().budget.totalTrailStorageBytes > 0u);
    CHECK(sOrd.Value().budget.totalComputeDispatches > 0u);
    CHECK(sOrd.Value().budget.totalIndirectDrawCalls == 4u); // 3 cascade emitters + 1 trail emitter
    CHECK(sOrd.Value().budget.totalAnalyticDrawCalls == 1u);
    CHECK(sOrd.Value().budget.totalBarrierPhases > 0u);

    // Verify phase ordering and cascade sync steps for depth 1 & depth 2 inside the schedule.
    bool sawUpload = false;
    bool sawCascadeL1 = false;
    bool sawCascadeL2 = false;
    bool sawTrail = false;
    bool sawAnalytic = false;
    bool sawDraw = false;
    bool sawDrain = false;
    uint8_t prevPhase = 0u;
    for (uint32_t i = 0u; i < sOrd.Value().stepCount; ++i) {
        const ComputeScheduleStep& st = sOrd.Value().steps[i];
        CHECK(st.stepOrder == i);
        // Phases are monotonically non-decreasing (except within ComputeSimulate/Cascade/Trail block per group).
        if (st.phase == ComputeSchedulePhase::UploadParams) {
            sawUpload = true;
        } else if (st.phase == ComputeSchedulePhase::ComputeCascadeSync && st.cascadeDepthLevel == 1u) {
            sawCascadeL1 = true;
        } else if (st.phase == ComputeSchedulePhase::ComputeCascadeSync && st.cascadeDepthLevel == 2u) {
            sawCascadeL2 = true;
        } else if (st.phase == ComputeSchedulePhase::ComputeTrailUpdate) {
            sawTrail = true;
        } else if (st.phase == ComputeSchedulePhase::AnalyticVertexEval) {
            sawAnalytic = true;
        } else if (st.phase == ComputeSchedulePhase::DrawSubmit) {
            sawDraw = true;
        } else if (st.phase == ComputeSchedulePhase::DrainSummaryReadback) {
            sawDrain = true;
        }
        CHECK(static_cast<uint8_t>(st.phase) >= prevPhase);
        prevPhase = static_cast<uint8_t>(st.phase);
    }
    CHECK(sawUpload && sawCascadeL1 && sawCascadeL2 && sawTrail && sawAnalytic && sawDraw && sawDrain);

    // 3-way Hybrid plan (AnalyticGpu + ComputeGpu + Cpu) under Auto via storage budget cap on Group 2:
    ComputeEffectBudgetLimits threeWayCap{};
    // Allow Analytic (Group 0) + Compute cascade (Group 1), but NOT Compute trail (Group 2).
    threeWayCap.maxTotalStorageBytes =
        sOrd.Value().budget.totalAnalyticBirthPageBytes + gOrd.groups[1u].estimatedTotalGpuBytes;
    const Result<ComputeHybridExecutionSchedule> threeWay =
        BuildHybridExecutionSchedule(gOrd, d3d12, SimMode::Auto, ComputeRecoveryPolicy::Continuous, threeWayCap);
    CHECK(threeWay.IsOk());
    CHECK(threeWay.Value().isHybrid);
    CHECK(threeWay.Value().planReport.diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
    CHECK(threeWay.Value().planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::AnalyticGpu);
    CHECK(threeWay.Value().planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::ComputeGpu);
    CHECK(threeWay.Value().planReport.groupDecisions[2u].selectedPath == ComputeExecutionPath::Cpu);
    CHECK(threeWay.Value().planReport.groupDecisions[2u].computeExclusion ==
          ComputeExclusionReason::EffectStorageBudgetExceeded);
    CHECK(threeWay.Value().budget.totalAnalyticGpuGroups == 1u);
    CHECK(threeWay.Value().budget.totalComputeGpuGroups == 1u);
    CHECK(threeWay.Value().budget.totalCpuFallbackGroups == 1u);
}

// ============================================================================
// Suite 2: Multi-Level Cascades, Fan-Out Budget Caps, Cycle Rejection & Runtime Execution
// ============================================================================
void TestCascadesCyclesFanOutAndRuntime(AllocatorContext alloc) noexcept {
    // 2a. Cycle rejection: self-loop, 2-cycle, 3-cycle, and root->cycle.
    {
        ComputeEmitterPlanInput selfLoop[1]{};
        selfLoop[0u].emitterId = 10u;
        selfLoop[0u].deathParentEmitterId = 10u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(selfLoop, 1u)).Code() ==
              ErrorCode::CyclicDependency);
    }
    {
        ComputeEmitterPlanInput twoCycle[2]{};
        twoCycle[0u].emitterId = 10u;
        twoCycle[0u].deathParentEmitterId = 20u;
        twoCycle[1u].emitterId = 20u;
        twoCycle[1u].deathParentEmitterId = 10u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(twoCycle, 2u)).Code() ==
              ErrorCode::CyclicDependency);
    }
    {
        ComputeEmitterPlanInput threeCycle[3]{};
        threeCycle[0u].emitterId = 10u;
        threeCycle[0u].deathParentEmitterId = 30u;
        threeCycle[1u].emitterId = 20u;
        threeCycle[1u].deathParentEmitterId = 10u;
        threeCycle[2u].emitterId = 30u;
        threeCycle[2u].deathParentEmitterId = 20u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(threeCycle, 3u)).Code() ==
              ErrorCode::CyclicDependency);
    }
    {
        ComputeEmitterPlanInput tailCycle[4]{};
        tailCycle[0u].emitterId = 1u;
        tailCycle[1u].emitterId = 2u;
        tailCycle[1u].deathParentEmitterId = 4u;
        tailCycle[2u].emitterId = 3u;
        tailCycle[2u].deathParentEmitterId = 2u;
        tailCycle[3u].emitterId = 4u;
        tailCycle[3u].deathParentEmitterId = 3u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(tailCycle, 4u)).Code() ==
              ErrorCode::CyclicDependency);
    }

    // 2b. Depth > 2 rejection (4-node chain depth=3) and fan-out caps.
    {
        ComputeEmitterPlanInput depth3[4]{};
        for (uint32_t i = 0u; i < 4u; ++i) {
            depth3[i].emitterId = (i + 1u) * 10u;
            depth3[i].maxParticles = 16u;
            depth3[i].deathParentEmitterId = i == 0u ? 0u : i * 10u;
            depth3[i].deathSpawnCount = 1u;
        }
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(depth3, 4u)).Code() ==
              ErrorCode::QuotaExceeded);
    }
    {
        // Fan-out: parent 10 -> children 20, 21, 22 (3 direct children).
        ComputeEmitterPlanInput fan[4]{};
        fan[0u].emitterId = 10u;
        fan[0u].maxParticles = 10u;
        for (uint32_t c = 1u; c <= 3u; ++c) {
            fan[c].emitterId = 20u + c - 1u;
            fan[c].maxParticles = 20u;
            fan[c].deathParentEmitterId = 10u;
            fan[c].deathSpawnCount = 4u; // 10 * 4 * 3 = 120 worst-case fan-out
        }
        ComputeGraphBuildOptions fanChildCap{};
        fanChildCap.maxFanOutChildrenPerParent = 2u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(fan, 4u), fanChildCap).Code() ==
              ErrorCode::QuotaExceeded);

        ComputeGraphBuildOptions fanBudgetCap{};
        fanBudgetCap.maxCascadeFanOutBudgetPerStep = 64u;
        CHECK(BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(fan, 4u), fanBudgetCap).Code() ==
              ErrorCode::QuotaExceeded);

        ComputeGraphBuildOptions fanOk{};
        fanOk.maxFanOutChildrenPerParent = 4u;
        fanOk.maxCascadeFanOutBudgetPerStep = 256u;
        const Result<ComputeGroupGraphResult> okGraph =
            BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(fan, 4u), fanOk);
        CHECK(okGraph.IsOk());
        CHECK(okGraph.Value().groupCount == 1u);
        CHECK(okGraph.Value().emitterFanOutCount[0u] == 3u);
        CHECK(okGraph.Value().totalEstimatedCascadeFanOut == 120u);
    }

    // 2c. Full Runtime Execution of 2-Level Cascade + Fan-Out:
    //   Root 100 (depth 0, life 10 steps, vel=(10,0))
    //     -> Child A 200 (depth 1, spawnCount=1, life 10 steps, inheritVel=0.5, baseVel=(0,4))
    //     -> Child B 201 (depth 1, spawnCount=2, life 5 steps, inheritVel=1.0, baseVel=(0,-2))
    //     -> Grandchild C 300 (depth 2, parent=200, spawnCount=3, life 5 steps, inheritVel=1.0, baseVel=(1,1))
    FixedArray<ComputeEmitterRuntimeDesc, 4> rtEmitters{};
    {
        ComputeEmitterRuntimeDesc r{};
        r.emitterId = 100u;
        r.maxParticles = 4u;
        r.burstCount = 1u;
        r.bursts[0u] = ComputeBurstSpec{0.0f, 1u, 1u, 0.0f};
        r.lifetimeSeconds = 0.1f; // 10 steps at 100 Hz
        r.initialVelocity = Vec2(10.0f, 0.0f);
        rtEmitters[0u] = r;

        ComputeEmitterRuntimeDesc cA{};
        cA.emitterId = 200u;
        cA.maxParticles = 4u;
        cA.deathParentEmitterId = 100u;
        cA.deathSpawnCount = 1u;
        cA.deathInheritVelocity = 0.5f;
        cA.lifetimeSeconds = 0.1f; // 10 steps
        cA.initialVelocity = Vec2(0.0f, 4.0f);
        rtEmitters[1u] = cA;

        ComputeEmitterRuntimeDesc cB{};
        cB.emitterId = 201u;
        cB.maxParticles = 4u;
        cB.deathParentEmitterId = 100u;
        cB.deathSpawnCount = 2u;
        cB.deathInheritVelocity = 1.0f;
        cB.lifetimeSeconds = 0.05f; // 5 steps
        cB.initialVelocity = Vec2(0.0f, -2.0f);
        rtEmitters[2u] = cB;

        ComputeEmitterRuntimeDesc gc{};
        gc.emitterId = 300u;
        gc.maxParticles = 8u;
        gc.deathParentEmitterId = 200u;
        gc.deathSpawnCount = 3u;
        gc.deathInheritVelocity = 1.0f;
        gc.lifetimeSeconds = 0.05f; // 5 steps
        gc.initialVelocity = Vec2(1.0f, 1.0f);
        rtEmitters[3u] = gc;
    }

    ComputeEffectRuntimeDesc eff{};
    eff.assetGuid = UINT64_C(0xc180000000000001);
    eff.worldKey = 500u;
    eff.instanceId = 10u;
    eff.playGeneration = 1u;
    eff.stepHz = 100u;
    eff.requestedMode = SimMode::ForceGpu;
    eff.emitters = Span<const ComputeEmitterRuntimeDesc>(rtEmitters.Data(), 4u);

    const ComputeDeviceCapabilities d3d12 = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
    ComputeParticleRuntime rt;
    CHECK(rt.Initialize(alloc, eff, d3d12).IsOk());
    CHECK(rt.GroupGraph().groupCount == 1u);
    CHECK(rt.GroupGraph().maxEffectCascadeDepth == 2u);
    CHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());
    CHECK(rt.TryGetCommittedPage(100u)->ReadHeader().aliveCount == 1u);

    for (uint64_t step = 1u; step <= 26u; ++step) {
        const ComputeAnchorSample anc{step, Vec2(0.0f, 0.0f)};
        CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());

        if (step == 10u) {
            // Root 100 died at step 10 -> BOTH fan-out children 200 (1 particle) & 201 (2 particles) spawned!
            CHECK(rt.TryGetCommittedPage(100u)->ReadHeader().aliveCount == 0u);
            CHECK(rt.TryGetCommittedPage(200u)->ReadHeader().aliveCount == 1u);
            CHECK(rt.TryGetCommittedPage(201u)->ReadHeader().aliveCount == 2u);
            CHECK(rt.TryGetCommittedPage(300u)->ReadHeader().aliveCount == 0u);
            // Child 200 inherited 0.5 * (10,0) + (0,4) = (5, 4), age 0 (birthStep 10).
            const ComputeParticleRecord pA = rt.TryGetCommittedPage(200u)->ReadParticle(0u);
            CHECK(pA.birthStep == 10u && NearF32(pA.velocity.x, 5.0f) && NearF32(pA.velocity.y, 4.0f));
            // Child 201 inherited 1.0 * (10,0) + (0,-2) = (10, -2), age 0 (birthStep 10).
            const ComputeParticleRecord pB = rt.TryGetCommittedPage(201u)->ReadParticle(0u);
            CHECK(pB.birthStep == 10u && NearF32(pB.velocity.x, 10.0f) && NearF32(pB.velocity.y, -2.0f));
        } else if (step == 15u) {
            // Child 201 (life 5 steps) expired at step 15; Child 200 still alive.
            CHECK(rt.TryGetCommittedPage(201u)->ReadHeader().aliveCount == 0u);
            CHECK(rt.TryGetCommittedPage(200u)->ReadHeader().aliveCount == 1u);
        } else if (step == 20u) {
            // Child 200 expired at step 20 -> Level-2 Grandchild 300 spawned 3 particles!
            CHECK(rt.TryGetCommittedPage(200u)->ReadHeader().aliveCount == 0u);
            CHECK(rt.TryGetCommittedPage(300u)->ReadHeader().aliveCount == 3u);
            // Grandchild 300 inherited 1.0 * (5, 4) + (1, 1) = (6, 5), birthStep 20!
            const ComputeParticleRecord pGC = rt.TryGetCommittedPage(300u)->ReadParticle(0u);
            CHECK(pGC.birthStep == 20u && NearF32(pGC.velocity.x, 6.0f) && NearF32(pGC.velocity.y, 5.0f));
        } else if (step == 25u) {
            // Grandchild 300 expires at step 25 -> entire 2-level cascade group drains at step 25!
            CHECK(rt.TryGetCommittedPage(300u)->ReadHeader().aliveCount == 0u);
            CHECK(rt.DrainCoordinator().GroupLatch(0u).latched);
            CHECK(rt.DrainCoordinator().GroupLatch(0u).firstDrainStep == 25u);
        }
    }
    CHECK(rt.TotalAcceptedForEmitter(100u) == 1u);
    CHECK(rt.TotalAcceptedForEmitter(200u) == 1u);
    CHECK(rt.TotalAcceptedForEmitter(201u) == 2u);
    CHECK(rt.TotalAcceptedForEmitter(300u) == 3u);
}

// ============================================================================
// Suite 3: Budget Saturation & ForceGpu Fail-Closed Rejection
// ============================================================================
void TestBudgetSaturationAndForceGpuFailClosed(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterPlanInput, 5> inputs{};
    FillHybridFiveEmitterPlanInputs(inputs);
    const Result<ComputeGroupGraphResult> gRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(inputs.Data(), 5u));
    CHECK(gRes.IsOk());
    const ComputeGroupGraphResult& graph = gRes.Value();
    const ComputeDeviceCapabilities d3d12 = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);

    // 3a. Storage budget saturation -> ForceGpu MUST fail closed (0 partial publish, 0 CPU fallback); Auto degrades!
    {
        ComputeEffectBudgetLimits lim{};
        lim.maxTotalStorageBytes = 1024u; // Far too small for Compute groups
        const Result<ComputeHybridExecutionSchedule> forceRes =
            BuildHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(forceRes.Code() == ErrorCode::UnsupportedPlatform);

        const ComputeHybridExecutionSchedule forceEval =
            EvaluateHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(!forceEval.valid && !forceEval.planReport.supported && forceEval.stepCount == 0u);
        CHECK(forceEval.planReport.diagnostic == CapabilityDiagnosticCode::UnsupportedCapability);
        for (uint32_t g = 0u; g < graph.groupCount; ++g) {
            CHECK(forceEval.planReport.groupDecisions[g].selectedPath == ComputeExecutionPath::None);
            CHECK(!forceEval.planReport.groupDecisions[g].supported);
        }
        CHECK(forceEval.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::EffectStorageBudgetExceeded);

        // Under Auto, falls back cleanly to Cpu with exact exclusion reasons.
        const Result<ComputeHybridExecutionSchedule> autoRes =
            BuildHybridExecutionSchedule(graph, d3d12, SimMode::Auto, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(autoRes.IsOk());
        CHECK(autoRes.Value().planReport.diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
        CHECK(autoRes.Value().planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::Cpu);
    }

    // 3b. Dispatch budget saturation -> DispatchBudgetExceeded + ForceGpu fail-closed.
    {
        ComputeEffectBudgetLimits lim{};
        lim.maxTotalDispatchesPerSubstep = 4u;
        const ComputeHybridExecutionSchedule forceEval =
            EvaluateHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(!forceEval.valid && !forceEval.planReport.supported);
        CHECK(forceEval.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::DispatchBudgetExceeded);
    }

    // 3c. Barrier phase budget saturation -> BarrierPhaseBudgetExceeded + ForceGpu fail-closed.
    {
        ComputeEffectBudgetLimits lim{};
        lim.maxTotalBarrierPhases = 3u;
        const ComputeHybridExecutionSchedule forceEval =
            EvaluateHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(!forceEval.valid && !forceEval.planReport.supported);
        CHECK(forceEval.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::BarrierPhaseBudgetExceeded);
    }

    // 3d. Cascade fan-out budget saturation -> CascadeFanOutBudgetExceeded + ForceGpu fail-closed.
    {
        ComputeEffectBudgetLimits lim{};
        lim.maxCascadeFanOutPerStep = 10u; // Group 1 has 32*2 + 64*2 = 192 fan-out
        const ComputeHybridExecutionSchedule forceEval =
            EvaluateHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(!forceEval.valid && !forceEval.planReport.supported);
        CHECK(forceEval.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::CascadeFanOutBudgetExceeded);
    }

    // 3e. GPU particle budget saturation -> GpuParticleBudgetExceeded + ForceGpu fail-closed.
    {
        ComputeEffectBudgetLimits lim{};
        lim.maxTotalGpuParticles = 150u; // Group 0 takes 128 -> Group 1 (224) exceeds 150
        const ComputeHybridExecutionSchedule forceEval =
            EvaluateHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(!forceEval.valid && !forceEval.planReport.supported);
        CHECK(forceEval.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::GpuParticleBudgetExceeded);
    }

    // 3f. Indirect draw budget saturation -> clean downgrade to DirectInstanced (still valid under ForceGpu!).
    {
        ComputeEffectBudgetLimits lim{};
        lim.maxTotalIndirectDraws = 3u; // Group 1 uses 3 indirect draws -> Group 2 downgrades to DirectInstanced!
        const Result<ComputeHybridExecutionSchedule> res =
            BuildHybridExecutionSchedule(graph, d3d12, SimMode::ForceGpu, ComputeRecoveryPolicy::Continuous, lim);
        CHECK(res.IsOk());
        CHECK(res.Value().planReport.groupDecisions[1u].drawMode == ComputeDrawMode::SingleIndexedIndirect);
        CHECK(res.Value().planReport.groupDecisions[2u].selectedPath == ComputeExecutionPath::ComputeGpu);
        CHECK(res.Value().planReport.groupDecisions[2u].drawMode == ComputeDrawMode::DirectInstanced);
        CHECK(res.Value().planReport.groupDecisions[2u].indirectExclusion ==
              ComputeExclusionReason::IndirectDrawBudgetExceeded);
        CHECK(res.Value().budget.totalIndirectDrawCalls == 3u);
        CHECK(res.Value().budget.totalDirectDrawCalls == 1u);
    }

    // 3g. ComputeParticleRuntime::Initialize rejects ForceGpu when budgetLimits saturate!
    {
        FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
        FillCanonicalFourNodeEffectDescs(descs);
        ComputeEffectRuntimeDesc eff{};
        eff.assetGuid = UINT64_C(0xc180000000000002);
        eff.worldKey = 600u;
        eff.instanceId = 1u;
        eff.playGeneration = 1u;
        eff.stepHz = 120u;
        eff.requestedMode = SimMode::ForceGpu;
        eff.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);
        eff.budgetLimits.maxTotalDispatchesPerSubstep = 2u;

        ComputeParticleRuntime rt;
        CHECK(rt.Initialize(alloc, eff, d3d12).Code() == ErrorCode::UnsupportedPlatform);
        CHECK(!rt.IsInitialized());
    }
}

// ============================================================================
// Suite 4: Cross-Backend Capability Parity Matrix (D3D12, Vulkan Classic/Enhanced, Metal, WebGL2)
// ============================================================================
void TestFourBackendCapabilityParityMatrix() noexcept {
    FixedArray<ComputeEmitterPlanInput, 5> inputs{};
    FillHybridFiveEmitterPlanInputs(inputs);
    const Result<ComputeGroupGraphResult> gRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(inputs.Data(), 5u));
    CHECK(gRes.IsOk());
    const ComputeGroupGraphResult& graph = gRes.Value();

    // 4a. SimMode::Auto across all 5 targets (4 backend families, Vulkan classic + enhanced):
    {
        const Result<ComputeBackendParityMatrix> matRes =
            EvaluateDefaultBackendParityMatrix(graph, SimMode::Auto);
        CHECK(matRes.IsOk());
        const ComputeBackendParityMatrix& mat = matRes.Value();
        CHECK(ValidateBackendParityMatrix(mat).IsOk());
        CHECK(mat.entryCount == 5u);
        CHECK(mat.computeBackendsPathParity);
        CHECK(mat.vulkanClassicDirectOnlyVerified);
        CHECK(mat.webgl2ComputeExcludedVerified);
        CHECK(mat.forceGpuFailClosedVerified);

        const ComputeBackendMatrixEntry* d3d = mat.FindTarget(ComputeBackendTarget::D3D12);
        const ComputeBackendMatrixEntry* vkC = mat.FindTarget(ComputeBackendTarget::VulkanClassic);
        const ComputeBackendMatrixEntry* vkE = mat.FindTarget(ComputeBackendTarget::VulkanEnhanced);
        const ComputeBackendMatrixEntry* mtl = mat.FindTarget(ComputeBackendTarget::Metal);
        const ComputeBackendMatrixEntry* gl2 = mat.FindTarget(ComputeBackendTarget::WebGL2);
        CHECK(d3d != nullptr && vkC != nullptr && vkE != nullptr && mtl != nullptr && gl2 != nullptr);

        // D3D12, VulkanEnhanced, Metal: AnalyticGpu(0) + ComputeGpu/SingleIndexedIndirect(1,2).
        const ComputeBackendMatrixEntry* enhanced[3] = {d3d, vkE, mtl};
        for (uint32_t i = 0u; i < 3u; ++i) {
            CHECK(enhanced[i]->schedule.valid);
            CHECK(enhanced[i]->schedule.planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::AnalyticGpu);
            CHECK(enhanced[i]->schedule.planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::ComputeGpu);
            CHECK(enhanced[i]->schedule.planReport.groupDecisions[1u].drawMode ==
                  ComputeDrawMode::SingleIndexedIndirect);
            CHECK(enhanced[i]->schedule.planReport.groupDecisions[2u].selectedPath == ComputeExecutionPath::ComputeGpu);
            CHECK(enhanced[i]->schedule.planReport.groupDecisions[2u].drawMode ==
                  ComputeDrawMode::SingleIndexedIndirect);
        }

        // VulkanClassic: identical execution paths, DirectInstanced + explicit SingleIndirectNotSupported!
        CHECK(vkC->schedule.valid);
        CHECK(vkC->schedule.planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::AnalyticGpu);
        CHECK(vkC->schedule.planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::ComputeGpu);
        CHECK(vkC->schedule.planReport.groupDecisions[1u].drawMode == ComputeDrawMode::DirectInstanced);
        CHECK(vkC->schedule.planReport.groupDecisions[1u].indirectExclusion ==
              ComputeExclusionReason::SingleIndirectNotSupported);
        CHECK(vkC->schedule.planReport.groupDecisions[2u].drawMode == ComputeDrawMode::DirectInstanced);
        CHECK(vkC->schedule.budget.totalIndirectDrawCalls == 0u);
        CHECK(vkC->schedule.budget.totalDirectDrawCalls == 4u);

        // WebGL2: AnalyticGpu(0) + Cpu fallback(1,2) with exact UnsupportedBackend exclusion + missing Compute|StorageBuffer.
        CHECK(gl2->schedule.valid && gl2->schedule.isHybrid);
        CHECK(gl2->schedule.planReport.diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
        CHECK(gl2->schedule.planReport.groupDecisions[0u].selectedPath == ComputeExecutionPath::AnalyticGpu);
        CHECK(gl2->schedule.planReport.groupDecisions[1u].selectedPath == ComputeExecutionPath::Cpu);
        CHECK(gl2->schedule.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::UnsupportedBackend);
        CHECK(gl2->schedule.planReport.groupDecisions[2u].selectedPath == ComputeExecutionPath::Cpu);
        CHECK(gl2->schedule.planReport.groupDecisions[2u].computeExclusion ==
              ComputeExclusionReason::UnsupportedBackend);
        CHECK(rhi::HasFeature(gl2->schedule.planReport.missingFeatures, rhi::Feature::Compute));
        CHECK(rhi::HasFeature(gl2->schedule.planReport.missingFeatures, rhi::Feature::StorageBuffer));
    }

    // 4b. SimMode::ForceGpu across all 5 targets:
    //     D3D12 / VulkanClassic / VulkanEnhanced / Metal PASS with zero Cpu;
    //     WebGL2 FAILS CLOSED with zero partial publish!
    {
        const Result<ComputeBackendParityMatrix> matRes =
            EvaluateDefaultBackendParityMatrix(graph, SimMode::ForceGpu);
        CHECK(matRes.IsOk());
        const ComputeBackendParityMatrix& mat = matRes.Value();
        CHECK(ValidateBackendParityMatrix(mat).IsOk());
        CHECK(mat.computeBackendsPathParity);
        CHECK(mat.forceGpuFailClosedVerified);

        CHECK(mat.FindTarget(ComputeBackendTarget::D3D12)->schedule.valid);
        CHECK(mat.FindTarget(ComputeBackendTarget::VulkanClassic)->schedule.valid);
        CHECK(mat.FindTarget(ComputeBackendTarget::VulkanEnhanced)->schedule.valid);
        CHECK(mat.FindTarget(ComputeBackendTarget::Metal)->schedule.valid);

        const ComputeBackendMatrixEntry* gl2 = mat.FindTarget(ComputeBackendTarget::WebGL2);
        CHECK(!gl2->schedule.valid && !gl2->schedule.planReport.supported);
        CHECK(gl2->schedule.stepCount == 0u);
        for (uint32_t g = 0u; g < graph.groupCount; ++g) {
            CHECK(gl2->schedule.planReport.groupDecisions[g].selectedPath == ComputeExecutionPath::None);
        }
        CHECK(gl2->schedule.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::UnsupportedBackend);
    }

    // 4c. Analytic-only effect succeeds under ForceGpu on ALL 5 targets (including WebGL2!).
    {
        ComputeEmitterPlanInput analyticOnly[1]{};
        analyticOnly[0u].emitterId = 7u;
        analyticOnly[0u].maxParticles = 64u;
        analyticOnly[0u].analyticEligible = true;
        analyticOnly[0u].requiresStatefulHistory = false;
        const Result<ComputeGroupGraphResult> aGraph =
            BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(analyticOnly, 1u));
        CHECK(aGraph.IsOk());
        const Result<ComputeBackendParityMatrix> aMat =
            EvaluateDefaultBackendParityMatrix(aGraph.Value(), SimMode::ForceGpu);
        CHECK(aMat.IsOk() && ValidateBackendParityMatrix(aMat.Value()).IsOk());
        for (uint32_t i = 0u; i < aMat.Value().entryCount; ++i) {
            CHECK(aMat.Value().entries[i].schedule.valid);
            CHECK(aMat.Value().entries[i].schedule.planReport.groupDecisions[0u].selectedPath ==
                  ComputeExecutionPath::AnalyticGpu);
        }
    }

    // 4d. Tampered capability auditing: spoofed WebGL2 claiming Compute is caught as TamperedCapability!
    {
        ComputeBackendTarget targets[2] = {ComputeBackendTarget::D3D12, ComputeBackendTarget::WebGL2};
        ComputeDeviceCapabilities caps[2] = {
            MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12),
            MakeReferenceBackendCapabilities(ComputeBackendTarget::WebGL2),
        };
        caps[1u].features = rhi::Feature::Compute | rhi::Feature::StorageBuffer; // Tampered!
        caps[1u].supportsDirectInstancedComputeDraw = true;

        const Result<ComputeBackendParityMatrix> tMat = EvaluateCustomBackendParityMatrix(
            graph, Span<const ComputeBackendTarget>(targets, 2u), Span<const ComputeDeviceCapabilities>(caps, 2u),
            SimMode::ForceGpu);
        CHECK(tMat.IsOk());
        CHECK(ValidateBackendParityMatrix(tMat.Value()).IsOk());
        const ComputeBackendMatrixEntry* gl2 = tMat.Value().FindTarget(ComputeBackendTarget::WebGL2);
        CHECK(!gl2->capabilitiesIntegrityValid);
        CHECK(!gl2->schedule.valid);
        CHECK(gl2->schedule.planReport.diagnostic == CapabilityDiagnosticCode::InvalidConfig);
        CHECK(gl2->schedule.planReport.groupDecisions[1u].computeExclusion ==
              ComputeExclusionReason::TamperedCapability);
    }
}

// ============================================================================
// Suite 5: Multi-Emitter Trail Isolation & Drain Slot-Reuse Guards (Delayed Completion & Failed Draw)
// ============================================================================
void TestMultiEmitterTrailAndStaleSlotReuseGuards(AllocatorContext alloc) noexcept {
    // 5a. Interleaved multi-emitter trail page: expiry & rolling eviction never corrupt sibling emitter's chain,
    //     and Stretch UV stays [0, 1] independently per emitter!
    {
        ComputeTrailConfig cfg{};
        cfg.mode = ComputeTrailMode::TrailPerParticle;
        cfg.uvMode = ComputeTrailUvMode::Stretch;
        cfg.capacity = 8u;
        cfg.minSpacing = 1.0f;
        cfg.pointLifetimeSeconds = 0.05f; // 5 steps at 100 Hz
        cfg.defaultWidth = 2.0f;

        ComputeTrailHistoryPage page;
        CHECK(page.Initialize(alloc, cfg, 0.01f).IsOk());

        // Reject invalid zero identities.
        CHECK(page.AppendTrailSample(0u, 1u, 40u, 1u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).Code() ==
              ErrorCode::InvalidArgument);
        CHECK(page.AppendTrailSample(1u, 0u, 40u, 1u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).Code() ==
              ErrorCode::InvalidArgument);

        // Interleave Emitter 40 (arc len 4) and Emitter 41 (arc len 20):
        // Step 0: E40(0,0), E41(0,10)
        // Step 1: E40(2,0), E41(10,10)
        // Step 2: E40(4,0), E41(20,10)
        CHECK(page.AppendTrailSample(1u, 1u, 40u, 10u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
        CHECK(page.AppendTrailSample(1u, 1u, 41u, 20u, 1u, Vec2(0.0f, 10.0f), 2.0f, 0xFF00FFFFu).IsOk());
        CHECK(page.AppendTrailSample(1u, 1u, 40u, 10u, 2u, Vec2(2.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
        CHECK(page.AppendTrailSample(1u, 1u, 41u, 20u, 2u, Vec2(10.0f, 10.0f), 2.0f, 0xFF00FFFFu).IsOk());
        CHECK(page.AppendTrailSample(1u, 1u, 40u, 10u, 3u, Vec2(4.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
        CHECK(page.AppendTrailSample(1u, 1u, 41u, 20u, 3u, Vec2(20.0f, 10.0f), 2.0f, 0xFF00FFFFu).IsOk());

        CHECK(page.LivePointCountForEmitter(40u) == 3u);
        CHECK(page.LivePointCountForEmitter(41u) == 3u);

        // Verify per-emitter strip filtering & independent Stretch UVs [0..1] (E40 ends at u=1.0, NOT 4/20=0.2!).
        ComputeTrailStripOutput strip40;
        ComputeTrailStripOutput strip41;
        CHECK(strip40.Initialize(alloc).IsOk() && strip41.Initialize(alloc).IsOk());
        CHECK(page.BuildStripForEmitterViewport(40u, ComputeViewportRect2D{}, 100u, strip40).IsOk());
        CHECK(page.BuildStripForEmitterViewport(41u, ComputeViewportRect2D{}, 100u, strip41).IsOk());
        CHECK(strip40.qualifiedSegmentCount == 2u && strip40.triangleCount == 4u);
        CHECK(strip41.qualifiedSegmentCount == 2u && strip41.triangleCount == 4u);
        CHECK(NearF32(strip40.vertices[strip40.vertices.Size() - 1u].u, 1.0f));
        CHECK(NearF32(strip41.vertices[strip41.vertices.Size() - 1u].u, 1.0f));

        // Step 5 expires ONLY E40's first point (sampleStep=0, expireStep=5).
        // E41's first point (sampleStep=1, expireStep=6) MUST remain completely unbroken with 2 segments!
        page.ExpireAtStep(5u);
        CHECK(page.LivePointCountForEmitter(40u) == 2u);
        CHECK(page.LivePointCountForEmitter(41u) == 3u);
        CHECK(page.BuildStripForEmitterViewport(40u, ComputeViewportRect2D{}, 100u, strip40).IsOk());
        CHECK(page.BuildStripForEmitterViewport(41u, ComputeViewportRect2D{}, 100u, strip41).IsOk());
        CHECK(strip40.qualifiedSegmentCount == 1u);
        CHECK(strip41.qualifiedSegmentCount == 2u); // Sibling emitter unbroken!

        // PlayGeneration stale record detection & purge:
        CHECK(page.AppendTrailSample(1u, 2u, 40u, 99u, 5u, Vec2(50.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
        CHECK(page.HasStalePlayGenerationRecords(2u));
        CHECK(page.LivePointCountForPlayGeneration(1u) == 5u);
        CHECK(page.LivePointCountForPlayGeneration(2u) == 1u);
        CHECK(page.PurgeStalePlayGenerations(2u) == 5u);
        CHECK(!page.HasStalePlayGenerationRecords(2u));
        CHECK(page.LivePointCount() == 1u);
    }

    // 5b. Multi-emitter effect instance: prevent stale slot reuse on delayed completion AND failed draw after dispatch!
    {
        FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
        FillCanonicalFourNodeEffectDescs(descs);
        ComputeEffectRuntimeDesc eff{};
        eff.assetGuid = UINT64_C(0xc180000000000005);
        eff.worldKey = 700u;
        eff.instanceId = 7u;
        eff.playGeneration = 1u;
        eff.stepHz = 120u;
        eff.requestedMode = SimMode::ForceGpu;
        eff.asyncSummaryRingCapacity = 2u; // Tight ring to force delayed summary retry across 3 groups!
        eff.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

        const ComputeDeviceCapabilities d3d12 = MakeReferenceBackendCapabilities(ComputeBackendTarget::D3D12);
        ComputeParticleRuntime rt;
        CHECK(rt.Initialize(alloc, eff, d3d12).IsOk());
        CHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

        // Advance to step 31.
        for (uint64_t s = 1u; s <= 31u; ++s) {
            const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
            CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
        }

        // Case 1: While running -> slot reuse blocked with GroupStillRunning.
        const SlotReuseSafetyReport runningSafety = rt.CheckSlotReuseSafety(UINT64_MAX);
        CHECK(!runningSafety.safeToReuse && runningSafety.blockReason == SlotReuseBlockReason::GroupStillRunning);
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, UINT64_MAX).Code() == ErrorCode::InvalidState);

        // Case 2: Failed draw AFTER compute dispatch at step 32 (PresentPending) ->
        //         BOTH ReplayWithNewPlayGeneration AND TryReuseSlotWithFenceCheck MUST refuse reuse!
        const ComputeAnchorSample anc32{32u, Vec2(32.0f, 0.0f)};
        ComputeRoundFaultInjection fPres{};
        fPres.failPresentAfterSubmit = true;
        const Result<ComputeRoundResult> r32 =
            rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc32, 1u), fPres);
        CHECK(r32.IsOk() && r32.Value().simulationCommitted && !r32.Value().presentationSucceeded);
        const uint64_t digest32 = rt.ComputeCommittedStateDigest();

        const SlotReuseSafetyReport drawFailSafety = rt.CheckSlotReuseSafety(UINT64_MAX);
        CHECK(!drawFailSafety.safeToReuse && drawFailSafety.blockReason == SlotReuseBlockReason::PostDispatchDrawFailed);
        CHECK(rt.ReplayWithNewPlayGeneration(2u).Code() == ErrorCode::InvalidState);
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, UINT64_MAX).Code() == ErrorCode::InvalidState);
        // State remained untouched (zero corruption on rejected reuse!).
        CHECK(rt.CommittedStep() == 32u && rt.ComputeCommittedStateDigest() == digest32);

        // Retry presentation only -> resolves failure without re-simulating!
        CHECK(rt.RetryPresentationOnly().IsOk());
        CHECK(rt.CommittedStep() == 32u && rt.ComputeCommittedStateDigest() == digest32);

        // Case 3: Atomic ExtractForViewport failure on multi-emitter trail budget overflow leaves 0 partial draws!
        ComputeViewportOutput vpOut;
        CHECK(vpOut.Initialize(alloc).IsOk());
        ComputeViewportRequest tinyTrailBudgetReq{};
        tinyTrailBudgetReq.trailTriangleBudget = 1u; // Trail emitter (index 3) needs many triangles -> fails atomically!
        CHECK(rt.ExtractForViewport(tinyTrailBudgetReq, vpOut).Code() == ErrorCode::OutOfCapacity);
        CHECK(vpOut.emitterDraws.IsEmpty());

        // Advance to step 92 (all 3 groups drain: group 2 at 74, group 0 at 90, group 1 at 92).
        for (uint64_t s = 33u; s <= 92u; ++s) {
            const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
            CHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
        }
        const uint64_t lastSubmitFence = rt.LastSubmitId();

        // Case 4: Delayed completion (fence has NOT yet reached lastSubmitFence) -> slot reuse MUST be blocked!
        const SlotReuseSafetyReport delayedSafety = rt.CheckSlotReuseSafety(lastSubmitFence - 1u);
        CHECK(!delayedSafety.safeToReuse);
        CHECK(delayedSafety.blockReason == SlotReuseBlockReason::PendingAsyncSummaryInFlight ||
              delayedSafety.blockReason == SlotReuseBlockReason::PendingSummaryRetry);
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, lastSubmitFence - 1u).Code() == ErrorCode::InvalidState);

        // Poll fence to drain first batch of summaries, retry pending summary if ring was tight, and complete!
        uint64_t completedStep = 0u;
        bool completed = rt.PollDrainCompletion(lastSubmitFence, completedStep, true);
        if (!completed) {
            // Second poll after retry enqueued remaining group summary.
            completed = rt.PollDrainCompletion(lastSubmitFence, completedStep, true);
        }
        CHECK(completed && completedStep == 92u);

        // Now fence has completed and all groups confirmed drain -> slot reuse is SAFE!
        const SlotReuseSafetyReport safeRep = rt.CheckSlotReuseSafety(lastSubmitFence);
        CHECK(safeRep.safeToReuse && safeRep.blockReason == SlotReuseBlockReason::Safe);
        CHECK(rt.TryReuseSlotWithFenceCheck(2u, lastSubmitFence, 2u).IsOk());
        CHECK(rt.ActiveQualityTier() == 2u);
        CHECK(rt.CommittedStep() == 0u);
        CHECK(rt.DrainCoordinator().ActivePlayGeneration() == 2u);

        // Late stale ticket from playGeneration=1 arrives after reuse -> rejected with zero notifications!
        AsyncSummaryTicket lateTicket{};
        lateTicket.deviceGeneration = 1u;
        lateTicket.worldKey = 700u;
        lateTicket.instanceId = 7u;
        lateTicket.playGeneration = 1u;
        lateTicket.payload = ComputeCompletionSummary{1u, 1u, 90u, lastSubmitFence, 1u, 0u, 92u};
        uint64_t staleStep = 0u;
        CHECK(!rt.MutableDrainCoordinator().ConsumeSummaryTicket(lateTicket, staleStep));
        CHECK(rt.DrainCoordinator().Counters().stalePlayGenRejected >= 1u);
        CHECK(rt.DrainCoordinator().Counters().completionNotificationsDispatched == 1u);
    }
}

// ============================================================================
// Suite 6: Wave 3 Dynamic Override Uniform Packing & Validation
// ============================================================================
void TestDynamicOverrideUniformPackingAndValidation() noexcept {
    // 6a. Exact std140/cbuffer ABI sizes & legacy offset preservation.
    CHECK(sizeof(ComputeSimUniformsGpu) == 128u);
    CHECK(alignof(ComputeSimUniformsGpu) == 16u);
    CHECK(sizeof(ComputeDrawUniformsGpu) == 96u);
    CHECK(alignof(ComputeDrawUniformsGpu) == 16u);

    // 6b. Default overrides pack neutrally without enabling override flag bits.
    ComputeEmitterSimParams simParams{};
    simParams.emitterId = 42u;
    simParams.playGeneration = 3u;
    simParams.stepDt = 1.0f / 120.0f;
    simParams.gravity = Vec2(0.0f, 9.8f);
    simParams.drag = 0.25f;
    simParams.speedLimit = 200.0f;

    ComputeViewportRect2D vp{};
    vp.enabled = true;
    vp.minX = 10.0f;
    vp.minY = 20.0f;
    vp.maxX = 650.0f;
    vp.maxY = 500.0f;

    ComputeDynamicOverrides defOv{};
    CHECK(defOv.IsDefault());
    CHECK(ValidateComputeDynamicOverrides(defOv).IsOk());

    ComputeSimUniformsGpu simU{};
    CHECK(PackComputeSimUniforms(simParams, defOv, 128u, UINT64_C(0x0000000200000007), 64u, 4u, 12u, 2u, vp, simU)
              .IsOk());
    CHECK(simU.capacity == 128u);
    CHECK(simU.substepLow == 7u && simU.substepHigh == 2u);
    CHECK(simU.workgroupSize == 64u && simU.flags == 4u && simU.spawnRequestCount == 12u && simU.blockCount == 2u);
    CHECK(simU.tintColorRGBA == 0xFFFFFFFFu);
    CHECK(NearF32(simU.uniformScale, 1.0f));
    CHECK(NearF32(simU.emissionRateScale, 1.0f));
    CHECK(simU.simSpaceFlags == ComputeSimSpace_World);

    // 6c. Non-default overrides set exact bits in both SimUniforms and DrawUniforms.
    ComputeDynamicOverrides activeOv{};
    activeOv.tintColorRGBA = 0x804080FFu; // R=255, G=128, B=64, A=128
    activeOv.uniformScale = 2.5f;
    activeOv.emissionRateScale = 0.5f;
    activeOv.simSpaceFlags = ComputeSimSpace_Local;
    activeOv.localSpaceOrigin = Vec2(100.0f, -50.0f);
    CHECK(!activeOv.IsDefault());
    CHECK(ValidateComputeDynamicOverrides(activeOv).IsOk());

    CHECK(PackComputeSimUniforms(simParams, activeOv, 64u, 15u, 64u, 0u, 10u, 1u, vp, simU).IsOk());
    CHECK(simU.tintColorRGBA == 0x804080FFu);
    CHECK(NearF32(simU.uniformScale, 2.5f));
    CHECK(NearF32(simU.emissionRateScale, 0.5f));
    CHECK((simU.simSpaceFlags & ComputeSimSpace_Local) != 0u);
    CHECK((simU.simSpaceFlags & ComputeSimFlag_TintOverride) != 0u);
    CHECK((simU.simSpaceFlags & ComputeSimFlag_UniformScaleOverride) != 0u);
    CHECK((simU.simSpaceFlags & ComputeSimFlag_EmissionRateScaleOverride) != 0u);
    CHECK(NearF32(simU.localSpaceOriginX, 100.0f) && NearF32(simU.localSpaceOriginY, -50.0f));

    ComputeDrawUniformsGpu drawU{};
    CHECK(PackComputeDrawUniforms(vp, true, 32u, 15u, 1.0f / 120.0f, 42u, UINT64_C(0x1122334455667788), activeOv,
                                  ComputeStretchBillboardConfig{}, ComputeFlipbookConfig{}, drawU)
              .IsOk());
    CHECK(NearF32(drawU.viewportOriginX, 10.0f) && NearF32(drawU.viewportOriginY, 20.0f));
    CHECK(NearF32(drawU.viewportSizeX, 640.0f) && NearF32(drawU.viewportSizeY, 480.0f));
    CHECK(drawU.useVisibleIndices == 1u && drawU.visibleCountOverride == 32u && drawU.substepLow == 15u);
    CHECK(drawU.tintColorRGBA == 0x804080FFu);
    CHECK(NearF32(drawU.uniformScale, 2.5f));
    CHECK(NearF32(drawU.emissionRateScale, 0.5f));
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_TintOverride) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_UniformScale) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_LocalSpace) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_VelocityStretch) == 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_Flipbook) == 0u);
    CHECK(NearF32(drawU.localSpaceOriginX, 100.0f) && NearF32(drawU.localSpaceOriginY, -50.0f));
    CHECK(drawU.instanceSeedLow == 0x55667788u && drawU.instanceSeedHigh == 0x11223344u);

    // 6d. Spawn scaling & RGBA8 tint modulation parity helpers.
    CHECK(ScaleComputeSpawnCount(10u, 0.5f, true) == 5u);
    CHECK(ScaleComputeSpawnCount(10u, 0.0f, true) == 0u);
    CHECK(ScaleComputeSpawnCount(10u, 2.0f, true) == 10u); // Clamped to buffer request count (no GPU OOB)
    CHECK(ScaleComputeSpawnCount(10u, 0.0f, false) == 10u);
    // Modulate (200, 100, 50, 255) by (255, 128, 0, 128) -> (200, 50, 0, 128).
    const uint32_t modColor = ModulateComputeColorRGBA8(0xFF3264C8u, 0x800080FFu);
    CHECK((modColor & 0xFFu) == 200u);
    CHECK(((modColor >> 8u) & 0xFFu) == 50u);
    CHECK(((modColor >> 16u) & 0xFFu) == 0u);
    CHECK(((modColor >> 24u) & 0xFFu) == 128u);

    // 6e. Invalid override validation rejections (NaN, <=0 uniformScale, <0 rateScale, unknown simSpaceFlags).
    const float nanVal = nanf("");
    {
        ComputeDynamicOverrides bad = defOv;
        bad.uniformScale = 0.0f;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
        bad.uniformScale = -1.0f;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
        bad.uniformScale = nanVal;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
    }
    {
        ComputeDynamicOverrides bad = defOv;
        bad.emissionRateScale = -0.1f;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
        bad.emissionRateScale = nanVal;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
    }
    {
        ComputeDynamicOverrides bad = defOv;
        bad.simSpaceFlags = 0x8000u;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
    }
    {
        ComputeDynamicOverrides bad = defOv;
        bad.localSpaceOrigin.x = nanVal;
        CHECK(ValidateComputeDynamicOverrides(bad).Code() == ErrorCode::InvalidArgument);
    }
    // Zero-area viewport rejected cleanly by PackComputeDrawUniforms.
    {
        ComputeViewportRect2D badVp = vp;
        badVp.maxX = badVp.minX;
        CHECK(PackComputeDrawUniforms(badVp, false, 0u, 0u, 1.0f / 60.0f, 1u, 1u, defOv,
                                      ComputeStretchBillboardConfig{}, ComputeFlipbookConfig{}, drawU)
                  .Code() == ErrorCode::InvalidArgument);
    }
}

// ============================================================================
// Suite 7: Wave 3 Stretch Billboard & Flipbook Atlas Math / Edge Clamping
// ============================================================================
void TestStretchBillboardAndFlipbookParity() noexcept {
    // 7a. Stretch billboard: velocity alignment, maxStretch clamp, uniformScale, and zero-speed fallback.
    ComputeStretchBillboardConfig stretch{};
    stretch.enabled = true;
    stretch.lengthScale = 1.5f;
    stretch.speedScale = 0.1f;
    stretch.maxStretch = 4.0f;
    CHECK(ValidateComputeStretchBillboard(stretch).IsOk());

    // Speed = |(30, 40)| = 50 -> raw stretch = 1.5 + 5.0 = 6.5 -> clamped to maxStretch = 4.0.
    // Base size (4, 2) * uniformScale 2.0 = (8, 4) -> stretched size = (32, 4), axis = (0.6, 0.8).
    const ComputeStretchEvalResult fast =
        EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(30.0f, 40.0f), 1.23f, 2.0f, stretch);
    CHECK(fast.velocityAligned);
    CHECK(NearF32(fast.stretchFactor, 4.0f));
    CHECK(NearF32(fast.effectiveSize.x, 32.0f) && NearF32(fast.effectiveSize.y, 4.0f));
    CHECK(NearF32(fast.axisCos, 0.6f) && NearF32(fast.axisSin, 0.8f));

    // Unclamped moderate velocity: speed = |(10, 0)| = 10 -> stretch = 1.5 + 1.0 = 2.5 < maxStretch 4.0.
    const ComputeStretchEvalResult med =
        EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(10.0f, 0.0f), 0.5f, 1.0f, stretch);
    CHECK(med.velocityAligned);
    CHECK(NearF32(med.stretchFactor, 2.5f));
    CHECK(NearF32(med.effectiveSize.x, 10.0f) && NearF32(med.effectiveSize.y, 2.0f));
    CHECK(NearF32(med.axisCos, 1.0f) && NearF32(med.axisSin, 0.0f));

    // Zero-speed & sub-epsilon safe fallback: keeps particle fallbackRotationRad without NaN/div0!
    const float fallbackAngle = 0.75f;
    const ComputeStretchEvalResult zeroVel =
        EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(0.0f, 0.0f), fallbackAngle, 1.0f, stretch);
    CHECK(!zeroVel.velocityAligned);
    CHECK(NearF32(zeroVel.stretchFactor, 1.5f));
    CHECK(NearF32(zeroVel.effectiveSize.x, 6.0f) && NearF32(zeroVel.effectiveSize.y, 2.0f));
    CHECK(NearF32(zeroVel.axisCos, cosf(fallbackAngle)) && NearF32(zeroVel.axisSin, sinf(fallbackAngle)));

    const ComputeStretchEvalResult tinyVel =
        EvaluateComputeStretchBillboard(Vec2(4.0f, 2.0f), Vec2(1e-7f, -1e-7f), fallbackAngle, 1.0f, stretch);
    CHECK(!tinyVel.velocityAligned);
    CHECK(isfinite(tinyVel.axisCos) != 0 && isfinite(tinyVel.axisSin) != 0);
    CHECK(NearF32(tinyVel.axisCos, cosf(fallbackAngle)) && NearF32(tinyVel.axisSin, sinf(fallbackAngle)));

    // Invalid stretch configs rejected.
    {
        ComputeStretchBillboardConfig bad = stretch;
        bad.lengthScale = -0.5f;
        CHECK(ValidateComputeStretchBillboard(bad).Code() == ErrorCode::InvalidArgument);
        bad = stretch;
        bad.speedScale = -1.0f;
        CHECK(ValidateComputeStretchBillboard(bad).Code() == ErrorCode::InvalidArgument);
        bad = stretch;
        bad.maxStretch = nanf("");
        CHECK(ValidateComputeStretchBillboard(bad).Code() == ErrorCode::InvalidArgument);
    }

    // 7b. Flipbook atlas UV stepping: age-normalized mode, FPS loop vs clamp, startFrame, randomStart, UV clamping.
    ComputeFlipbookConfig fbAge{};
    fbAge.cols = 4u;
    fbAge.rows = 2u;
    fbAge.frameCount = 6u;
    fbAge.startFrame = 1u; // Cells 1..6 out of 8 (col=1..3 row=0, col=0..2 row=1)
    fbAge.fps = 0.0f;      // Age-normalized mode
    fbAge.loop = false;
    CHECK(ValidateComputeFlipbook(fbAge).IsOk());

    // u=0.0 -> localFrame=0 -> cell=1 -> (col=1, row=0) -> u:[0.25, 0.50], v:[0.0, 0.5].
    const ComputeFlipbookEvalResult f0 = EvaluateComputeFlipbook(fbAge, 0.0f, 0.0f, 1u, 7u, 0u);
    CHECK(f0.active && f0.frameIndex == 0u && f0.cellIndex == 1u && f0.col == 1u && f0.row == 0u);
    CHECK(NearF32(f0.uvMin.x, 0.25f) && NearF32(f0.uvMin.y, 0.0f));
    CHECK(NearF32(f0.uvMax.x, 0.50f) && NearF32(f0.uvMax.y, 0.5f));

    // u=0.5 -> floor(0.5 * 6) = 3 -> cell=4 -> (col=0, row=1) -> u:[0.0, 0.25], v:[0.5, 1.0].
    const ComputeFlipbookEvalResult fMid = EvaluateComputeFlipbook(fbAge, 0.5f, 0.5f, 1u, 7u, 0u);
    CHECK(fMid.active && fMid.frameIndex == 3u && fMid.cellIndex == 4u && fMid.col == 0u && fMid.row == 1u);
    CHECK(NearF32(fMid.uvMin.x, 0.0f) && NearF32(fMid.uvMin.y, 0.5f));
    CHECK(NearF32(fMid.uvMax.x, 0.25f) && NearF32(fMid.uvMax.y, 1.0f));

    // u=1.0 and u=1.5 clamp safely to last frame (localFrame=5, cell=6, col=2, row=1).
    const ComputeFlipbookEvalResult fEnd = EvaluateComputeFlipbook(fbAge, 1.5f, 1.5f, 1u, 7u, 0u);
    CHECK(fEnd.active && fEnd.frameIndex == 5u && fEnd.cellIndex == 6u && fEnd.col == 2u && fEnd.row == 1u);

    // Out-of-range corner UV is clamped cleanly to cell bounds.
    const Vec2 uvClampLo = ApplyComputeFlipbookUv(fMid, Vec2(-0.5f, -1.0f));
    const Vec2 uvClampHi = ApplyComputeFlipbookUv(fMid, Vec2(2.0f, 3.0f));
    CHECK(NearF32(uvClampLo.x, 0.0f) && NearF32(uvClampLo.y, 0.5f));
    CHECK(NearF32(uvClampHi.x, 0.25f) && NearF32(uvClampHi.y, 1.0f));

    // FPS mode with loop=true vs loop=false: 10 fps, 4 frames, age=0.55s -> rawFrame=5.
    ComputeFlipbookConfig fbFps{};
    fbFps.cols = 2u;
    fbFps.rows = 2u;
    fbFps.frameCount = 4u;
    fbFps.fps = 10.0f;
    fbFps.loop = true;
    const ComputeFlipbookEvalResult fLoop = EvaluateComputeFlipbook(fbFps, 0.55f, 0.0f, 1u, 7u, 0u);
    CHECK(fLoop.active && fLoop.frameIndex == 1u && fLoop.col == 1u && fLoop.row == 0u);

    fbFps.loop = false;
    const ComputeFlipbookEvalResult fClamp = EvaluateComputeFlipbook(fbFps, 0.55f, 0.0f, 1u, 7u, 0u);
    CHECK(fClamp.active && fClamp.frameIndex == 3u && fClamp.col == 1u && fClamp.row == 1u);

    // Deterministic random start frame via RNG channel 17.
    fbFps.loop = true;
    fbFps.randomStartFrame = true;
    const uint32_t expectedRnd = ComputeChannelRandomU32(99u, 7u, 5u, kComputeRngChannelFlipbookStart) % 4u;
    const ComputeFlipbookEvalResult fRnd = EvaluateComputeFlipbook(fbFps, 0.0f, 0.0f, 99u, 7u, 5u);
    CHECK(fRnd.active && fRnd.frameIndex == expectedRnd);

    // PackComputeDrawUniforms packs stretch + flipbook bits & packed cols/rows/frames/start cleanly.
    ComputeViewportRect2D vp{};
    vp.enabled = true;
    vp.minX = 0.0f;
    vp.minY = 0.0f;
    vp.maxX = 128.0f;
    vp.maxY = 128.0f;
    ComputeDrawUniformsGpu drawU{};
    CHECK(PackComputeDrawUniforms(vp, false, 0u, 10u, 1.0f / 60.0f, 7u, 99u, ComputeDynamicOverrides{}, stretch,
                                  fbFps, drawU)
              .IsOk());
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_VelocityStretch) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_Flipbook) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_FlipbookLoop) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_FlipbookUseFps) != 0u);
    CHECK((drawU.drawFeatureFlags & ComputeDrawFeature_FlipbookRandomStart) != 0u);
    CHECK(NearF32(drawU.stretchLengthScale, 1.5f));
    CHECK(NearF32(drawU.stretchSpeedScale, 0.1f));
    CHECK(NearF32(drawU.stretchMaxStretch, 4.0f));
    CHECK(NearF32(drawU.flipbookFps, 10.0f));
    CHECK((drawU.flipbookColsRows & 0xFFFFu) == 2u && ((drawU.flipbookColsRows >> 16u) & 0xFFFFu) == 2u);
    CHECK((drawU.flipbookFramesStart & 0xFFFFu) == 4u && ((drawU.flipbookFramesStart >> 16u) & 0xFFFFu) == 0u);

    // Invalid flipbook configs rejected.
    {
        ComputeFlipbookConfig bad{};
        bad.cols = 0u;
        CHECK(ValidateComputeFlipbook(bad).Code() == ErrorCode::InvalidArgument);
        bad = ComputeFlipbookConfig{2u, 2u, 5u, 0u, 0.0f, true, false};
        CHECK(ValidateComputeFlipbook(bad).Code() == ErrorCode::InvalidArgument);
        bad = ComputeFlipbookConfig{2u, 2u, 4u, 4u, 0.0f, true, false};
        CHECK(ValidateComputeFlipbook(bad).Code() == ErrorCode::InvalidArgument);
        bad = ComputeFlipbookConfig{2u, 2u, 4u, 0u, -1.0f, true, false};
        CHECK(ValidateComputeFlipbook(bad).Code() == ErrorCode::InvalidArgument);
    }
}

// ============================================================================
// Suite 8: Wave 3 2-Level Death-Cascade Dispatch Parameters & Fan-Out Clamping
// ============================================================================
void TestTwoLevelCascadeDispatchBounds() noexcept {
    // 8a. Valid 2-level cascade (Level 1 + Level 2) with queue cap, shared fan-out cap, and child capacity cap.
    ComputeCascadeLevelInput inputs[2]{};
    // Level 1: 80 incoming deaths -> clamped to queue cap 64; 64 * 3 = 192 requested -> clamped to per-level cap 120;
    //          child capacity 100 -> 100 accepted, 20 pool-dropped, dispatchGroupsX = ceil(100/64) = 2.
    inputs[0u].cascadeDepth = 1u;
    inputs[0u].parentEmitterId = 100u;
    inputs[0u].childEmitterId = 200u;
    inputs[0u].incomingDeathEventCount = 80u;
    inputs[0u].spawnCountPerDeath = 3u;
    inputs[0u].childRemainingCapacity = 100u;
    inputs[0u].inheritVelocity = 0.5f;

    // Level 2: 40 incoming deaths -> 40 * 4 = 160 requested -> remaining total fan-out is (150 - 120) = 30!
    //          clamped to 30, child capacity 64 -> 30 accepted, 130 fan-out dropped, dispatchGroupsX = ceil(30/64) = 1.
    inputs[1u].cascadeDepth = 2u;
    inputs[1u].parentEmitterId = 200u;
    inputs[1u].childEmitterId = 300u;
    inputs[1u].incomingDeathEventCount = 40u;
    inputs[1u].spawnCountPerDeath = 4u;
    inputs[1u].childRemainingCapacity = 64u;
    inputs[1u].inheritVelocity = 1.0f;

    ComputeCascadeDispatchLimits limits{};
    limits.maxDepth = 2u;
    limits.maxQueueEventsPerLevel = 64u;
    limits.maxFanOutPerLevel = 120u;
    limits.maxTotalFanOutPerStep = 150u;
    limits.workgroupSizeX = 64u;

    ComputeCascadeDispatchPlan plan{};
    CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(inputs, 2u), limits, plan).IsOk());
    CHECK(plan.levelCount == 2u);
    CHECK(plan.anyLevelClamped);

    const ComputeCascadeLevelDispatchParams& l1 = plan.levels[0u];
    CHECK(l1.cascadeDepth == 1u && l1.boundedDeathEventCount == 64u && l1.droppedQueueEvents == 16u);
    CHECK(l1.rawRequestedChildren == 192u && l1.fanOutClampedChildren == 120u && l1.droppedFanOutChildren == 72u);
    CHECK(l1.acceptedChildren == 100u && l1.droppedPoolFullChildren == 20u && l1.dispatchGroupsX == 2u && l1.clamped);

    const ComputeCascadeLevelDispatchParams& l2 = plan.levels[1u];
    CHECK(l2.cascadeDepth == 2u && l2.boundedDeathEventCount == 40u && l2.droppedQueueEvents == 0u);
    CHECK(l2.effectiveFanOutCap == 30u && l2.rawRequestedChildren == 160u && l2.fanOutClampedChildren == 30u);
    CHECK(l2.droppedFanOutChildren == 130u && l2.acceptedChildren == 30u && l2.droppedPoolFullChildren == 0u);
    CHECK(l2.dispatchGroupsX == 1u && l2.clamped);

    CHECK(plan.totalAcceptedChildren == 130u);
    CHECK(plan.totalDroppedFanOutChildren == 202u);
    CHECK(plan.totalDroppedPoolFullChildren == 20u);
    CHECK(plan.totalDispatchGroups == 3u);

    // Pack Level 2 into ComputeSimUniformsGpu + ComputeDispatchRecord.
    ComputeEmitterSimParams simP{};
    simP.emitterId = 300u;
    simP.playGeneration = 1u;
    ComputeSimUniformsGpu cascadeSimU{};
    CHECK(PackComputeSimUniforms(simP, ComputeDynamicOverrides{}, 64u, 20u, 64u, 8u, 0u, 1u, ComputeViewportRect2D{},
                                 cascadeSimU, &l2)
              .IsOk());
    CHECK((cascadeSimU.simSpaceFlags & ComputeSimFlag_CascadeEnabled) != 0u);
    CHECK(cascadeSimU.cascadeDepth == 2u && cascadeSimU.cascadeMaxDepth == 2u);
    CHECK(cascadeSimU.cascadeSpawnCount == 4u && cascadeSimU.cascadeMaxFanOut == 30u);
    CHECK(cascadeSimU.cascadeChildEmitterId == 300u && cascadeSimU.spawnRequestCount == 40u);
    CHECK(NearF32(cascadeSimU.cascadeInheritVel, 1.0f));

    const ComputeDispatchRecord rec2 = BuildCascadeLevelDispatchRecord(l2, 1u, 20u);
    CHECK(rec2.passKind == ComputeKernelPassKind::CascadeEmit);
    CHECK(rec2.emitterId == 300u && rec2.dispatchGroupsX == 1u && rec2.activeItems == 30u && rec2.outsideRenderPass);

    // 8b. Overflow-safe huge spawnCountPerDeath clamps cleanly without u32 wraparound.
    {
        ComputeCascadeLevelInput huge[1]{};
        huge[0u].cascadeDepth = 1u;
        huge[0u].parentEmitterId = 10u;
        huge[0u].childEmitterId = 20u;
        huge[0u].incomingDeathEventCount = 64u;
        huge[0u].spawnCountPerDeath = 0x40000000u;
        huge[0u].childRemainingCapacity = 1000u;

        ComputeCascadeDispatchPlan hugePlan{};
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(huge, 1u), limits, hugePlan)
                  .IsOk());
        CHECK(hugePlan.levels[0u].fanOutClampedChildren == 120u);
        CHECK(hugePlan.levels[0u].acceptedChildren == 120u);
        CHECK(hugePlan.levels[0u].clamped);
    }

    // 8c. Rejections: depth > 2, >2 levels, depth 0, non-monotonic order, self-parent, bad limits.
    {
        ComputeCascadeLevelInput badDepth[1]{};
        badDepth[0u] = inputs[0u];
        badDepth[0u].cascadeDepth = 3u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(badDepth, 1u), limits, plan)
                  .Code() == ErrorCode::QuotaExceeded);

        badDepth[0u].cascadeDepth = 0u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(badDepth, 1u), limits, plan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeLevelInput threeLevels[3]{inputs[0u], inputs[1u], inputs[1u]};
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(threeLevels, 3u), limits, plan)
                  .Code() == ErrorCode::QuotaExceeded);

        ComputeCascadeLevelInput reversed[2]{inputs[1u], inputs[0u]};
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(reversed, 2u), limits, plan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeLevelInput selfParent[1]{inputs[0u]};
        selfParent[0u].childEmitterId = selfParent[0u].parentEmitterId;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(selfParent, 1u), limits, plan)
                  .Code() == ErrorCode::InvalidArgument);

        ComputeCascadeDispatchLimits badLim = limits;
        badLim.maxDepth = 3u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(inputs, 1u), badLim, plan)
                  .Code() == ErrorCode::QuotaExceeded);

        badLim = limits;
        badLim.workgroupSizeX = 48u;
        CHECK(BuildTwoLevelCascadeDispatchPlan(Span<const ComputeCascadeLevelInput>(inputs, 1u), badLim, plan)
                  .Code() == ErrorCode::InvalidArgument);
    }
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();

    {
        TestHybridMultiGroupPlanningAndCanonicalOrder();
        TestCascadesCyclesFanOutAndRuntime(alloc);
        TestBudgetSaturationAndForceGpuFailClosed(alloc);
        TestFourBackendCapabilityParityMatrix();
        TestMultiEmitterTrailAndStaleSlotReuseGuards(alloc);
        TestDynamicOverrideUniformPackingAndValidation();
        TestStretchBillboardAndFlipbookParity();
        TestTwoLevelCascadeDispatchBounds();
    }
    CHECK(heap.ActiveBytes() == 0u);

    if (gFailures != 0) {
        printf("C18 VFX COMPUTE PLAN TESTS FAILED: %d failure(s) out of %d checks\n", gFailures, gChecks);
        return 1;
    }
    printf("C18 VFX COMPUTE PLAN TESTS PASSED (8/8 suites, %d checks, 0 failures, 0 leaks)\n", gChecks);
    return 0;
}
