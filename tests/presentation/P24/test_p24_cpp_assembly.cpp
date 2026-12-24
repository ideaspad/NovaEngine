// P24 Enhanced Profile Combined C++20 Assembly Test (ADR-0012 zero-STL).
// Verifies P19 (Compute routing + CanvasComputeOutput2D) + P16/P03 (Spine bridge enabled/disabled gate)
// together under both NOVA_ENABLE_SPINE=1 (enhanced) and NOVA_ENABLE_SPINE=0 (common-subset).

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

#include "memory/allocator.hpp"
#include "presentation_assembly.hpp"
#include "spine_2d.hpp"
#include "spine_reference_fixture.hpp"
#include "vfx_canvas_output.hpp"
#include "vfx_compute.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::compute;

// -----------------------------------------------------------------------------
// Compile-time ABI, Layout, Enum & Wire-Constant Invariants (ADR-0012)
// -----------------------------------------------------------------------------
namespace pres = nova::runtime2d::presentation;

static_assert(sizeof(pres::PresentationAssetKind) == 2u &&
              std::is_same_v<std::underlying_type_t<pres::PresentationAssetKind>, uint16_t>);
static_assert(sizeof(pres::EffectExecutionMode) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::EffectExecutionMode>, uint8_t>);
static_assert(sizeof(pres::EffectResolvedPlan) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::EffectResolvedPlan>, uint8_t>);
static_assert(sizeof(pres::EnhancedComputeDrawMode) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::EnhancedComputeDrawMode>, uint8_t>);
static_assert(sizeof(pres::EnhancedRoutingRejectReason) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::EnhancedRoutingRejectReason>, uint8_t>);
static_assert(sizeof(pres::PresentationQualityTier) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::PresentationQualityTier>, uint8_t>);
static_assert(sizeof(pres::DivergenceStage) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::DivergenceStage>, uint8_t>);
static_assert(sizeof(pres::StagedCommandKind) == 1u &&
              std::is_same_v<std::underlying_type_t<pres::StagedCommandKind>, uint8_t>);

static_assert(pres::kNpacMagic == 0x4341504Eu && pres::kNpacMajorV1 == 1u && pres::kNpacMinorV1 == 0u);
static_assert(pres::kNpacHeaderBytes == 32u && pres::kNpacRecordBytes == 80u);
static_assert(pres::kMaxEnhancedRoutingGroups == 16u && pres::kV17MaxTotalEncodedOps == 2048u);

static_assert(std::is_trivially_copyable_v<pres::AssetGuid64> && std::is_standard_layout_v<pres::AssetGuid64> &&
              sizeof(pres::AssetGuid64) == 8u && !pres::AssetGuid64{}.IsValid());
static_assert(pres::AssetGuid64::FromHiLo(0x12345678u, 0x9ABCDEF0u).High() == 0x12345678u &&
              pres::AssetGuid64::FromHiLo(0x12345678u, 0x9ABCDEF0u).Low() == 0x9ABCDEF0u);
static_assert(std::is_trivially_copyable_v<pres::PresentationProfileConfig> &&
              std::is_standard_layout_v<pres::PresentationProfileConfig>);
static_assert(std::is_trivially_copyable_v<pres::NpacRecordInfo> && std::is_standard_layout_v<pres::NpacRecordInfo>);
static_assert(std::is_trivially_copyable_v<pres::StagedPresentationCommand> &&
              std::is_standard_layout_v<pres::StagedPresentationCommand>);
static_assert(std::is_trivially_copyable_v<pres::ConfirmedFactRecord> &&
              std::is_standard_layout_v<pres::ConfirmedFactRecord>);
static_assert(std::is_trivially_copyable_v<pres::BatchCommitReceipt> &&
              std::is_standard_layout_v<pres::BatchCommitReceipt>);
static_assert(std::is_trivially_copyable_v<pres::FirstDivergenceReport> &&
              std::is_standard_layout_v<pres::FirstDivergenceReport>);
static_assert(std::is_trivially_copyable_v<pres::EnhancedRoutingCapabilities> &&
              std::is_standard_layout_v<pres::EnhancedRoutingCapabilities>);
static_assert(std::is_trivially_copyable_v<pres::EnhancedGroupRoutingInput> &&
              std::is_standard_layout_v<pres::EnhancedGroupRoutingInput>);
static_assert(std::is_trivially_copyable_v<pres::EnhancedGroupRoutingDecision> &&
              std::is_standard_layout_v<pres::EnhancedGroupRoutingDecision>);
static_assert(std::is_trivially_copyable_v<pres::EnhancedEffectRoutingReport> &&
              std::is_standard_layout_v<pres::EnhancedEffectRoutingReport>);
static_assert(std::is_trivially_copyable_v<pres::QualityTierEffectBudget> &&
              std::is_standard_layout_v<pres::QualityTierEffectBudget>);
static_assert(std::is_trivially_copyable_v<pres::ComputeDrawConsumptionEvidence> &&
              std::is_standard_layout_v<pres::ComputeDrawConsumptionEvidence>);
static_assert(std::is_trivially_copyable_v<ComputeDeviceCapabilities> &&
              std::is_standard_layout_v<ComputeDeviceCapabilities>);
static_assert(std::is_trivially_copyable_v<ComputeEmitterPlanInput> &&
              std::is_standard_layout_v<ComputeEmitterPlanInput>);
static_assert(std::is_trivially_copyable_v<ComputeOutputCommonKey> &&
              std::is_standard_layout_v<ComputeOutputCommonKey>);
static_assert(std::is_trivially_copyable_v<StatePageLayout> && std::is_standard_layout_v<StatePageLayout>);
static_assert(!std::is_copy_constructible_v<pres::PresentationAssemblySession> &&
              !std::is_copy_assignable_v<pres::PresentationAssemblySession>);

uint64_t gFailures = 0u;
uint64_t gChecks = 0u;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (gChecks < UINT64_MAX) {
        ++gChecks;
    }
    if (!cond) {
        printf("[P24-CPP FAIL] line %d: %s\n", line, expr);
        if (gFailures < UINT64_MAX) {
            ++gFailures;
        }
    }
}

struct FailingAllocator {
    HeapAllocator* backing = nullptr;
    uint64_t remainingSuccesses = 0u;
    uint64_t instanceId = 0u;

    static void* Alloc(void* state, size_t sizeBytes, size_t alignment) noexcept {
        FailingAllocator* self = static_cast<FailingAllocator*>(state);
        if (self->remainingSuccesses == 0u) {
            return nullptr;
        }
        --self->remainingSuccesses;
        return self->backing->Allocate(sizeBytes, alignment);
    }

    static bool Free(void* state, void* ptr, size_t sizeBytes, size_t alignment) noexcept {
        FailingAllocator* self = static_cast<FailingAllocator*>(state);
        return self->backing->Deallocate(ptr, sizeBytes, alignment);
    }

    [[nodiscard]] AllocatorContext Context() noexcept {
        return AllocatorContext{this, &Alloc, &Free, instanceId};
    }
};

#define P24_CHECK(expr) CheckImpl((expr), #expr, __LINE__)

[[nodiscard]] ComputeDeviceCapabilities MakeWebGL2Caps() noexcept {
    ComputeDeviceCapabilities c{};
    c.backend = rhi::BackendType::WebGL2;
    c.profile = rhi::GraphicsProfile::WebWebGL2;
    c.tier = rhi::DeviceTier::Tier0;
    c.deviceGeneration = 1u;
    c.supportsAnalyticGpu = true;
    c.pipelinesVerified = true;
    return c;
}

[[nodiscard]] ComputeDeviceCapabilities MakeVerifiedD3D12Caps(bool indirect) noexcept {
    ComputeDeviceCapabilities c{};
    c.backend = rhi::BackendType::D3D12;
    c.profile = rhi::GraphicsProfile::WindowsD3D12;
    c.tier = rhi::DeviceTier::Tier2;
    c.deviceGeneration = 1u;
    c.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
    c.queueSupportsComputeAndGraphics = true;
    c.maxWorkgroupSizeX = 1024u;
    c.maxWorkgroupSizeY = 1024u;
    c.maxWorkgroupSizeZ = 64u;
    c.maxWorkgroupInvocations = 1024u;
    c.maxSharedMemoryBytes = 32768u;
    c.maxDispatchGroupsX = 65535u;
    c.maxComputeStorageBuffersWrite = 8u;
    c.maxVertexStorageBuffersRead = 8u;
    c.maxStorageBufferBindingSize = 134217728u;
    c.minStorageBufferOffsetAlignment = 256u;
    c.maxDrawInstances = 65536u;
    c.supportsAnalyticGpu = true;
    c.supportsDirectInstancedComputeDraw = true;
    c.supportsSingleDrawIndexedIndirect = indirect;
    c.supportsAsyncCompletionSummary = true;
    c.pipelinesVerified = true;
    c.recoveryHistorySupported = true;
    c.computeKernelVariantAvailable = true;
    return c;
}

void TestP19FourNodeRoutingMatrix() noexcept {
    // Canonical V01 4-node effect: {10 halo}, {20 smoke + 30 death sparks}, {40 trail}.
    ComputeEmitterPlanInput nodes[4]{};
    nodes[0].emitterId = 10u;
    nodes[0].maxParticles = 1u;
    nodes[0].analyticEligible = true;
    nodes[0].requiresStatefulHistory = false;

    nodes[1].emitterId = 20u;
    nodes[1].maxParticles = 1u;
    nodes[1].analyticEligible = false;
    nodes[1].requiresStatefulHistory = true;

    nodes[2].emitterId = 30u;
    nodes[2].maxParticles = 2u;
    nodes[2].deathParentEmitterId = 20u;
    nodes[2].analyticEligible = false;
    nodes[2].requiresStatefulHistory = true;

    nodes[3].emitterId = 40u;
    nodes[3].maxParticles = 1u;
    nodes[3].analyticEligible = false;
    nodes[3].requiresStatefulHistory = true;
    nodes[3].hasTrailHistory = true;

    const Result<ComputeGroupGraphResult> graphRes =
        BuildComputeDependencyGroups(Span<const ComputeEmitterPlanInput>(nodes, 4u));
    P24_CHECK(graphRes.IsOk());
    if (graphRes.IsErr()) {
        return;
    }
    const ComputeGroupGraphResult& graph = graphRes.Value();
    P24_CHECK(graph.groupCount == 3u);
    P24_CHECK(graph.groups[0].memberCount == 1u && graph.groups[0].memberEmitterIds[0] == 10u);
    P24_CHECK(graph.groups[1].memberCount == 2u && graph.groups[1].memberEmitterIds[0] == 20u &&
              graph.groups[1].memberEmitterIds[1] == 30u);
    P24_CHECK(graph.groups[2].memberCount == 1u && graph.groups[2].memberEmitterIds[0] == 40u);

    // 1. WebGL2 Auto -> G10 AnalyticGpu, G20+30 Cpu, G40 Cpu.
    const ComputeDeviceCapabilities webgl2 = MakeWebGL2Caps();
    const Result<ComputeEffectPlanReport> webAuto = SelectComputeEffectPlan(graph, webgl2, SimMode::Auto);
    P24_CHECK(webAuto.IsOk());
    if (webAuto.IsOk()) {
        P24_CHECK(webAuto.Value().groupDecisions[0].selectedPath == ComputeExecutionPath::AnalyticGpu);
        P24_CHECK(webAuto.Value().groupDecisions[1].selectedPath == ComputeExecutionPath::Cpu);
        P24_CHECK(webAuto.Value().groupDecisions[2].selectedPath == ComputeExecutionPath::Cpu);
    }

    // 2. WebGL2 ForceGpu -> whole-instance rejection with UnsupportedPlatform!
    const Result<ComputeEffectPlanReport> webForce = SelectComputeEffectPlan(graph, webgl2, SimMode::ForceGpu);
    P24_CHECK(webForce.IsErr());
    P24_CHECK(webForce.Code() == ErrorCode::UnsupportedPlatform);

    // 3. Verified D3D12 (Indirect) Auto & ForceGpu -> G10 AnalyticGpu, G20+30 & G40 ComputeGpu (SingleIndexedIndirect).
    const ComputeDeviceCapabilities d3dInd = MakeVerifiedD3D12Caps(true);
    const Result<ComputeEffectPlanReport> d3dForce = SelectComputeEffectPlan(graph, d3dInd, SimMode::ForceGpu);
    P24_CHECK(d3dForce.IsOk());
    if (d3dForce.IsOk()) {
        P24_CHECK(d3dForce.Value().groupDecisions[0].selectedPath == ComputeExecutionPath::AnalyticGpu);
        P24_CHECK(d3dForce.Value().groupDecisions[1].selectedPath == ComputeExecutionPath::ComputeGpu);
        P24_CHECK(d3dForce.Value().groupDecisions[1].drawMode == ComputeDrawMode::SingleIndexedIndirect);
        P24_CHECK(d3dForce.Value().groupDecisions[2].selectedPath == ComputeExecutionPath::ComputeGpu);
        P24_CHECK(d3dForce.Value().groupDecisions[2].drawMode == ComputeDrawMode::SingleIndexedIndirect);
    }

    // 4. Verified D3D12 (Direct-only) -> ComputeGpu DirectInstanced (never inferred from MultiDrawIndirect).
    const ComputeDeviceCapabilities d3dDir = MakeVerifiedD3D12Caps(false);
    const Result<ComputeEffectPlanReport> d3dDirRes = SelectComputeEffectPlan(graph, d3dDir, SimMode::ForceGpu);
    P24_CHECK(d3dDirRes.IsOk());
    if (d3dDirRes.IsOk()) {
        P24_CHECK(d3dDirRes.Value().groupDecisions[1].selectedPath == ComputeExecutionPath::ComputeGpu);
        P24_CHECK(d3dDirRes.Value().groupDecisions[1].drawMode == ComputeDrawMode::DirectInstanced);
    }

    // 5. CpuOnly on D3D12 -> all 3 groups Cpu.
    const Result<ComputeEffectPlanReport> cpuOnly = SelectComputeEffectPlan(graph, d3dInd, SimMode::CpuOnly);
    P24_CHECK(cpuOnly.IsOk());
    if (cpuOnly.IsOk()) {
        for (uint32_t i = 0u; i < 3u; ++i) {
            P24_CHECK(cpuOnly.Value().groupDecisions[i].selectedPath == ComputeExecutionPath::Cpu);
        }
    }

    // 6. Unverified Compute pipeline (hardware flags present, pipelinesVerified=false) -> ForceGpu REJECTED!
    ComputeDeviceCapabilities unverified = d3dInd;
    unverified.pipelinesVerified = false;
    const Result<ComputeEffectPlanReport> unverForce = SelectComputeEffectPlan(graph, unverified, SimMode::ForceGpu);
    P24_CHECK(unverForce.IsErr());
    P24_CHECK(unverForce.Code() == ErrorCode::UnsupportedPlatform);
}

void TestCanvasComputeOutputAntiSpoofing(AllocatorContext alloc) noexcept {
    runtime2d::CanvasComputeOutput2D out;
    P24_CHECK(out.Initialize(alloc, 4u).IsOk());

    const Result<StatePageLayout> layoutRes = ComputeStatePageLayout(16u);
    P24_CHECK(layoutRes.IsOk());
    if (layoutRes.IsErr()) {
        return;
    }

    ComputeOutputCommonKey key{};
    key.worldKey = 1u;
    key.instanceId = 1u;
    key.playGeneration = 1u;
    key.deviceGeneration = 1u;
    key.layoutDigest = layoutRes.Value().layoutDigest;

    const rhi::BufferHandle stateBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 1u, 1u);
    const rhi::BufferHandle visBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 2u, 1u);
    const rhi::BufferHandle indBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 3u, 1u);

    runtime2d::VfxComputeCanvasSubmission sub{};
    sub.expectedLayoutDigest = layoutRes.Value().layoutDigest;
    sub.preferIndirectDraw = true;
    sub.directDraw = BuildComputeDirectDrawDescriptor(
        key, stateBuf, 0u, layoutRes.Value().alignedPageStrideBytes, layoutRes.Value().alignedPageStrideBytes, visBuf,
        0u, 64u, 64u, 16u, 4u, true);
    sub.indirectDraw = BuildComputeIndirectDrawDescriptor(sub.directDraw, indBuf, 0u, 20u, 16u, 4u, true);

    runtime2d::VfxCanvasExtractionContext ctx{};
    ctx.computeCaps = MakeWebGL2Caps();
    runtime2d::VfxComputeCanvasResult res{};

    // WebGL2 Auto MUST report Cpu (never spoof ComputeGpu!).
    sub.requestedMode = SimMode::Auto;
    P24_CHECK(out.RecordCompute(sub, ctx, nullptr, res).IsOk());
    P24_CHECK(res.resolvedPath == runtime2d::VfxExecutionPath::Cpu);
    P24_CHECK(ctx.computeFallbackToCpuCount == 1u);
    P24_CHECK(ctx.computeDirectDrawsSubmitted == 0u && ctx.computeIndirectDrawsSubmitted == 0u);

    // WebGL2 ForceGpu MUST fail with UnsupportedPlatform.
    sub.requestedMode = SimMode::ForceGpu;
    P24_CHECK(out.RecordCompute(sub, ctx, nullptr, res).Code() == ErrorCode::UnsupportedPlatform);
    P24_CHECK(ctx.computeForceGpuRejectedCount == 1u);

    // Verified D3D12 ForceGpu records ComputeGpu SingleIndexedIndirect.
    ctx.computeCaps = MakeVerifiedD3D12Caps(true);
    P24_CHECK(out.RecordCompute(sub, ctx, nullptr, res).IsOk());
    P24_CHECK(res.resolvedPath == runtime2d::VfxExecutionPath::ComputeGpu);
    P24_CHECK(res.drawMode == ComputeDrawMode::SingleIndexedIndirect);
    P24_CHECK(res.vertexStageConsumedComputeOutput);
    P24_CHECK(ctx.computeIndirectDrawsSubmitted == 1u);

    // Missing compute shader variant under ForceGpu -> fail-closed (UnsupportedPlatform / MissingKernelVariant)!
    sub.hasComputeShaderVariant = false;
    sub.requestedMode = SimMode::ForceGpu;
    P24_CHECK(out.RecordCompute(sub, ctx, nullptr, res).Code() == ErrorCode::UnsupportedPlatform);
    P24_CHECK(res.exclusionReason == ComputeExclusionReason::MissingKernelVariant);
    P24_CHECK(!res.vertexStageConsumedComputeOutput);

    // Missing compute shader variant under Auto with CPU equivalent -> explicit fallback (never claims Compute!).
    sub.requestedMode = SimMode::Auto;
    sub.hasEquivalentCpuPath = true;
    P24_CHECK(out.RecordCompute(sub, ctx, nullptr, res).IsOk());
    P24_CHECK(res.resolvedPath == runtime2d::VfxExecutionPath::Cpu);
    P24_CHECK(!res.vertexStageConsumedComputeOutput);

    // Missing compute shader variant under Auto WITHOUT CPU equivalent -> fail-closed!
    sub.hasEquivalentCpuPath = false;
    P24_CHECK(out.RecordCompute(sub, ctx, nullptr, res).Code() == ErrorCode::UnsupportedPlatform);
    sub.hasEquivalentCpuPath = true;
    sub.hasComputeShaderVariant = true;

    // Tampered/spoofed capabilities (WebGL2 claiming Compute or D3D12+WebWebGL2 profile) -> InvalidArgument!
    {
        runtime2d::VfxCanvasExtractionContext spoofCtx{};
        spoofCtx.computeCaps = MakeWebGL2Caps();
        spoofCtx.computeCaps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
        spoofCtx.computeCaps.supportsDirectInstancedComputeDraw = true;
        sub.requestedMode = SimMode::Auto;
        P24_CHECK(out.RecordCompute(sub, spoofCtx, nullptr, res).Code() == ErrorCode::InvalidArgument);
        P24_CHECK(res.exclusionReason == ComputeExclusionReason::TamperedCapability);

        ComputeDeviceCapabilities mismatchCaps = MakeVerifiedD3D12Caps(true);
        mismatchCaps.profile = rhi::GraphicsProfile::WebWebGL2;
        P24_CHECK(ValidateComputeCapabilitiesIntegrity(mismatchCaps).Code() == ErrorCode::InvalidArgument);
    }
}

void TestSpineAdmissionAndGate(AllocatorContext alloc) noexcept {
#if NOVA_ENABLE_SPINE
    nova::spine::SpinePrivateBridge priv;
    P24_CHECK(nova::spine::SpinePrivateBridge::IsCompileTimeEnabled());
    P24_CHECK(priv.Initialize(alloc).IsOk());

    const nova::spine::SpineAdmissionInfo adm = priv.AdmissionInfo();
    P24_CHECK(adm.compileTimeEnabled);

    nova::spine_2d::P03SpinePrivateAdapter adapter(&priv, false);
    nova::spine_2d::SpineBridge2D bridge;
    P24_CHECK(bridge.Initialize(alloc, &adapter).IsOk());
    const nova::spine_2d::SpineBridgeCapabilities caps = bridge.QueryCapabilities();
    P24_CHECK(!caps.supportsScreenBlend);

#    if defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
    P24_CHECK(adm.officialVendorAdmitted);
    P24_CHECK(caps.runtimeMode == nova::spine_2d::SpineRuntimeMode::OfficialSpineCpp42);
    // Load canonical official Spine 4.2.43 SPN1 hero through live official spine-cpp 4.2!
    FixedArray<uint8_t, 4096u> spn1Buf{};
    const Result<size_t> built = nova::spine::BuildCanonicalSpine42Spn1(
        Span<uint8_t>(spn1Buf.Data(), spn1Buf.Size()),
        nova::spine::kSpn1CapTwoColorTint | nova::spine::kSpn1CapSequence | nova::spine::kSpn1CapClipping, true, true);
    P24_CHECK(built.IsOk());
    if (built.IsOk()) {
        nova::spine::Spn1DeclaredDependency deps[2]{};
        deps[0].guid = UINT64_C(0x0000000000000021);
        deps[0].catalogKind = 1u;
        deps[1].guid = UINT64_C(0x0000000000000022);
        deps[1].catalogKind = 1u;
        rhi::TextureHandle pageTex[2]{
            rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u),
            rhi::MakeHandle<rhi::TextureTag>(2u, 1u, 1u),
        };
        nova::spine_2d::SpineAssetLoadRequest loadReq{};
        loadReq.assetGuid = UINT64_C(0x0000000000000011);
        loadReq.assetVersion = 1u;
        loadReq.spn1Bytes = Span<const uint8_t>(spn1Buf.Data(), built.Value());
        loadReq.hasNbl1Envelope = true;
        loadReq.declaredDependencies = Span<const nova::spine::Spn1DeclaredDependency>(deps, 2u);
        loadReq.pageTextures = Span<const rhi::TextureHandle>(pageTex, 2u);
        loadReq.unitsToPixels = 2.0f;
        P24_CHECK(bridge.LoadAsset(loadReq).IsOk());
    }
#    else
    P24_CHECK(!adm.officialVendorAdmitted);
    P24_CHECK(caps.runtimeMode == nova::spine_2d::SpineRuntimeMode::MockPrivateBridge);
    P24_CHECK(caps.runtimeMode != nova::spine_2d::SpineRuntimeMode::OfficialSpineCpp42);
#    endif

    bridge.Shutdown();
    priv.Shutdown();
#else
    nova::spine::SpinePrivateBridge disabledGate;
    P24_CHECK(!nova::spine::SpinePrivateBridge::IsCompileTimeEnabled());
    P24_CHECK(disabledGate.AdmissionInfo().backendKind == nova::spine::SpineRuntimeBackendKind::Disabled);

    nova::spine_2d::P03SpinePrivateAdapter adapter(&disabledGate);
    nova::spine_2d::SpineBridge2D bridge;
    P24_CHECK(bridge.Initialize(alloc, &adapter).IsOk());
    P24_CHECK(bridge.QueryCapabilities().runtimeMode == nova::spine_2d::SpineRuntimeMode::Disabled);

    nova::spine_2d::SpineAssetLoadRequest req{};
    req.assetGuid = UINT64_C(0x0000000000000011);
    req.assetVersion = 1u;
    const Result<void> loadRes = bridge.LoadAsset(req);
    P24_CHECK(loadRes.IsErr() && loadRes.Code() == ErrorCode::UnsupportedPlatform);
    bridge.Shutdown();
#endif
}

void TestPresentationAssemblyEnhancedRouting(AllocatorContext alloc) noexcept {
    using namespace nova::runtime2d::presentation;

    // Canonical 4-node V01 dependency groups: G10 halo, G20_30 smoke+sparks, G40 trail.
    EnhancedGroupRoutingInput groups[3]{};
    groups[0].groupId = 10u;
    groups[0].analyticEligible = true;
    groups[0].hasAnalyticVariant = true;
    groups[0].hasComputeVariant = true;

    groups[1].groupId = 20u;
    groups[1].analyticEligible = false;
    groups[1].requiresStatefulOrCascade = true;
    groups[1].hasComputeVariant = true;

    groups[2].groupId = 40u;
    groups[2].analyticEligible = false;
    groups[2].requiresStatefulOrCascade = true;
    groups[2].requiresTrailHistory = true;
    groups[2].hasComputeVariant = true;

    // 1. Common-subset session (enableCompute=false, enableSpine=false) on WebGL2.
    PresentationProfileConfig commonCfg{};
    commonCfg.enableCompute = false;
    commonCfg.enableSpine = false;
    commonCfg.shippingProfile = true;

    PresentationAssemblySession commonSession;
    P24_CHECK(commonSession.Initialize(alloc, commonCfg).IsOk());

    EnhancedRoutingCapabilities webCaps{};
    webCaps.backendSupportsCompute = false;
    webCaps.hasAnalyticGpu = true;
    webCaps.analyticPipelinesVerified = true;

    EnhancedEffectRoutingRequest req{};
    req.assetGuid = AssetGuid64{UINT64_C(0xab00000000000001)};
    req.requestedMode = EffectExecutionMode::Auto;
    req.groups = Span<const EnhancedGroupRoutingInput>(groups, 3u);

    const Result<EnhancedEffectRoutingReport> webAuto = commonSession.EvaluateEnhancedEffectRouting(req, webCaps);
    P24_CHECK(webAuto.IsOk());
    if (webAuto.IsOk()) {
        P24_CHECK(webAuto.Value().accepted);
        P24_CHECK(!webAuto.Value().anyGroupExecutedCompute);
        P24_CHECK(!webAuto.Value().liveComputeHardwareVerified);
        P24_CHECK(webAuto.Value().groupDecisions[0].selectedPlan == EffectResolvedPlan::AnalyticGpu);
        P24_CHECK(webAuto.Value().groupDecisions[1].selectedPlan == EffectResolvedPlan::CpuReference);
        P24_CHECK(webAuto.Value().groupDecisions[1].fellBackToCpu);
        P24_CHECK(webAuto.Value().groupDecisions[2].selectedPlan == EffectResolvedPlan::CpuReference);
    }

    // ForceGpu on WebGL2 -> rejected (UnsupportedPlatform).
    req.requestedMode = EffectExecutionMode::ForceGpu;
    const Result<EnhancedEffectRoutingReport> webForce = commonSession.EvaluateEnhancedEffectRouting(req, webCaps);
    P24_CHECK(webForce.IsErr() && webForce.Code() == ErrorCode::UnsupportedPlatform);

    // ForceGpu with CPU-only fallback asset -> STILL rejected!
    req.explicitFallbackAssetGuid = AssetGuid64{UINT64_C(0xab00000000000002)};
    req.allowFallbackSwitch = true;
    req.fallbackSupportsCpu = true;
    req.fallbackSupportsAnalyticGpu = false;
    P24_CHECK(commonSession.EvaluateEnhancedEffectRouting(req, webCaps).IsErr());

    // ForceGpu with explicit Analytic GPU fallback asset -> accepted with usedFallbackAsset=true!
    req.fallbackSupportsAnalyticGpu = true;
    const Result<EnhancedEffectRoutingReport> fbGpu = commonSession.EvaluateEnhancedEffectRouting(req, webCaps);
    P24_CHECK(fbGpu.IsOk());
    if (fbGpu.IsOk()) {
        P24_CHECK(fbGpu.Value().usedFallbackAsset);
        P24_CHECK(fbGpu.Value().activeAssetGuid == req.explicitFallbackAssetGuid);
        P24_CHECK(fbGpu.Value().groupDecisions[0].selectedPlan == EffectResolvedPlan::AnalyticGpu);
        P24_CHECK(!fbGpu.Value().anyGroupExecutedCompute);
    }

    // Spine required in common-subset -> rejected!
    req.allowFallbackSwitch = false;
    req.requestedMode = EffectExecutionMode::Auto;
    req.requiresSpine = true;
    P24_CHECK(commonSession.EvaluateEnhancedEffectRouting(req, webCaps).Code() == ErrorCode::UnsupportedPlatform);
    commonSession.Shutdown();

    // 2. Enhanced session (enableCompute=true, enableSpine=true) on verified D3D12.
    PresentationProfileConfig enhCfg{};
    enhCfg.enableCompute = true;
    enhCfg.enableSpine = true;
    enhCfg.shippingProfile = true;

    PresentationAssemblySession enhSession;
    P24_CHECK(enhSession.Initialize(alloc, enhCfg).IsOk());

    EnhancedRoutingCapabilities d3dCaps{};
    d3dCaps.backendSupportsCompute = true;
    d3dCaps.hasComputeAndStorage = true;
    d3dCaps.hasVertexStorageRead = true;
    d3dCaps.computePipelinesVerified = true;
    d3dCaps.hasAsyncCompletionReceipt = true;
    d3dCaps.supportsSingleDrawIndexedIndirect = true;
    d3dCaps.hasAnalyticGpu = true;
    d3dCaps.analyticPipelinesVerified = true;
    d3dCaps.spineBridgeAvailable = true;
    d3dCaps.officialSpineVendorAdmitted = false; // Honest MockPrivateBridge!
    d3dCaps.spineMajor = 4u;
    d3dCaps.spineMinor = 2u;

    req.requestedMode = EffectExecutionMode::ForceGpu;
    req.requiresSpine = true;
    req.requireOfficialSpineVendor = false;
    req.spinePagesReady = true;
    const Result<EnhancedEffectRoutingReport> enhForce = enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps);
    P24_CHECK(enhForce.IsOk());
    if (enhForce.IsOk()) {
        P24_CHECK(enhForce.Value().anyGroupExecutedCompute);
        P24_CHECK(!enhForce.Value().liveComputeHardwareVerified); // Never spoofed!
        P24_CHECK(!enhForce.Value().officialSpineVendorAdmitted);
        P24_CHECK(enhForce.Value().groupDecisions[0].selectedPlan == EffectResolvedPlan::AnalyticGpu);
        P24_CHECK(enhForce.Value().groupDecisions[1].selectedPlan == EffectResolvedPlan::ComputeGpu);
        P24_CHECK(enhForce.Value().groupDecisions[1].drawMode == EnhancedComputeDrawMode::SingleIndexedIndirect);
        P24_CHECK(enhForce.Value().groupDecisions[2].selectedPlan == EffectResolvedPlan::ComputeGpu);
    }

    // Requiring official Spine 4.2 vendor runtime against MockPrivateBridge -> rejected honestly!
    req.requireOfficialSpineVendor = true;
    P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps).Code() == ErrorCode::UnsupportedPlatform);

    // Admitting official Spine 4.2 vendor runtime -> accepted with officialSpineVendorAdmitted == true!
    d3dCaps.officialSpineVendorAdmitted = true;
    const Result<EnhancedEffectRoutingReport> enhOfficial = enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps);
    P24_CHECK(enhOfficial.IsOk());
    if (enhOfficial.IsOk()) {
        P24_CHECK(enhOfficial.Value().officialSpineVendorAdmitted);
        P24_CHECK(enhOfficial.Value().anyGroupExecutedCompute);
    }
    d3dCaps.officialSpineVendorAdmitted = false;

    // Missing Spine atlas page -> MissingDependency!
    req.requireOfficialSpineVendor = false;
    req.spinePagesReady = false;
    P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps).Code() == ErrorCode::MissingDependency);
    req.spinePagesReady = true;

    // Unverified Compute pipeline -> ForceGpu rejected even when enableCompute=true!
    d3dCaps.computePipelinesVerified = false;
    P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps).Code() == ErrorCode::UnsupportedPlatform);

    // DeviceLost -> rejected with DeviceLost!
    d3dCaps.computePipelinesVerified = true;
    d3dCaps.deviceLost = true;
    P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps).Code() == ErrorCode::DeviceLost);
    d3dCaps.deviceLost = false;

    // TD-025 runtime profile passthrough: ConfigureRuntimeProfile updates enableSpine/enableCompute cleanly!
    {
        PresentationProfileConfig toggleCfg = enhCfg;
        toggleCfg.enableCompute = false;
        P24_CHECK(enhSession.ConfigureRuntimeProfile(toggleCfg).IsOk());
        P24_CHECK(!enhSession.ActiveProfileConfig().enableCompute);
        // With Compute disabled via ConfigureRuntimeProfile, ForceGpu on stateful groups MUST fail closed!
        req.requestedMode = EffectExecutionMode::ForceGpu;
        P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps).Code() == ErrorCode::UnsupportedPlatform);

        // Re-enable Compute -> ForceGpu succeeds again!
        toggleCfg.enableCompute = true;
        P24_CHECK(enhSession.ConfigureRuntimeProfile(toggleCfg).IsOk());
        P24_CHECK(enhSession.ActiveProfileConfig().enableCompute);
        P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, d3dCaps).IsOk());
    }

    // Tampered capabilities rejected in EvaluateEnhancedEffectRouting!
    {
        EnhancedRoutingCapabilities spoofCaps = d3dCaps;
        spoofCaps.backend = rhi::BackendType::WebGL2;
        spoofCaps.graphicsProfile = rhi::GraphicsProfile::WebWebGL2;
        P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, spoofCaps).Code() == ErrorCode::InvalidArgument);

        EnhancedRoutingCapabilities spineSpoof = d3dCaps;
        spineSpoof.officialSpineVendorAdmitted = true;
        spineSpoof.spineMinor = 3u;
        P24_CHECK(enhSession.EvaluateEnhancedEffectRouting(req, spineSpoof).Code() == ErrorCode::InvalidArgument);
    }

    // Quality tier switch + replay budget scaling (High -> Medium -> Low -> Minimal) preserves logic fingerprint!
    {
        const uint64_t fpBefore = enhSession.HeadlessLogicFingerprint();
        const Result<QualityTierEffectBudget> bHigh = ComputeQualityTierEffectBudget(
            PresentationQualityTier::High, 64u, 32u, true, EffectResolvedPlan::ComputeGpu,
            EnhancedComputeDrawMode::SingleIndexedIndirect);
        const Result<QualityTierEffectBudget> bMed = ComputeQualityTierEffectBudget(
            PresentationQualityTier::Medium, 64u, 32u, true, EffectResolvedPlan::ComputeGpu,
            EnhancedComputeDrawMode::SingleIndexedIndirect);
        const Result<QualityTierEffectBudget> bLow = ComputeQualityTierEffectBudget(
            PresentationQualityTier::Low, 64u, 32u, true, EffectResolvedPlan::ComputeGpu,
            EnhancedComputeDrawMode::SingleIndexedIndirect);
        const Result<QualityTierEffectBudget> bMin = ComputeQualityTierEffectBudget(
            PresentationQualityTier::Minimal, 64u, 32u, true, EffectResolvedPlan::ComputeGpu,
            EnhancedComputeDrawMode::SingleIndexedIndirect);
        P24_CHECK(bHigh.IsOk() && bMed.IsOk() && bLow.IsOk() && bMin.IsOk());
        if (bHigh.IsOk() && bMed.IsOk() && bLow.IsOk() && bMin.IsOk()) {
            P24_CHECK(bHigh.Value().scaledBurstCount == 32u);
            P24_CHECK(bMed.Value().scaledBurstCount == 24u);
            P24_CHECK(bLow.Value().scaledBurstCount == 16u);
            P24_CHECK(bMin.Value().scaledBurstCount == 8u);
            P24_CHECK(bMin.Value().estimatedStateBytes < bHigh.Value().estimatedStateBytes);
        }
        P24_CHECK(enhSession.HeadlessLogicFingerprint() == fpBefore);
    }

    enhSession.Shutdown();
}

void TestComputeDrawEvidenceAndBoundaries() noexcept {
    using namespace nova::runtime2d::presentation;

    // 1. Valid ComputeDirect & ComputeIndirect evidence pass; anti-spoofing cases fail closed.
    ComputeDrawConsumptionEvidence ev{};
    ev.declaredBackend = rhi::BackendType::D3D12;
    ev.actualBackend = rhi::BackendType::D3D12;
    ev.claimedPlan = EffectResolvedPlan::ComputeGpu;
    ev.actualPlan = EffectResolvedPlan::ComputeGpu;
    ev.drawMode = EnhancedComputeDrawMode::SingleIndexedIndirect;
    ev.computeDispatchCount = 4u;
    ev.indirectDrawCount = 1u;
    ev.storageBarrierVerified = true;
    ev.drawConsumesWrittenStatePage = true;
    ev.indirectArgsVerified = true;
    ev.cpuSyncReadbackDriven = false;
    ev.renderedPixelHash = UINT64_C(0x123456789ABCDEF0);
    ev.deviceGeneration = 1u;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(ev).IsOk());

    ComputeDrawConsumptionEvidence directEv = ev;
    directEv.drawMode = EnhancedComputeDrawMode::DirectInstanced;
    directEv.indirectDrawCount = 0u;
    directEv.directDrawCount = 1u;
    directEv.indirectArgsVerified = false;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(directEv).IsOk());

    // CPU fallback masquerading as ComputeGpu -> rejected!
    ComputeDrawConsumptionEvidence cpuSpoof = ev;
    cpuSpoof.actualPlan = EffectResolvedPlan::CpuReference;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(cpuSpoof).IsErr());

    // AnalyticGpu masquerading as ComputeGpu -> rejected!
    ComputeDrawConsumptionEvidence analyticSpoof = ev;
    analyticSpoof.actualPlan = EffectResolvedPlan::AnalyticGpu;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(analyticSpoof).IsErr());

    // Missing barrier / disconnected draw / CPU sync readback / zero dispatch / unverified indirect -> rejected!
    ComputeDrawConsumptionEvidence noBarrier = ev;
    noBarrier.storageBarrierVerified = false;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(noBarrier).IsErr());

    ComputeDrawConsumptionEvidence disconn = ev;
    disconn.drawConsumesWrittenStatePage = false;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(disconn).IsErr());

    ComputeDrawConsumptionEvidence syncRead = ev;
    syncRead.cpuSyncReadbackDriven = true;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(syncRead).IsErr());

    ComputeDrawConsumptionEvidence zeroDispatch = ev;
    zeroDispatch.computeDispatchCount = 0u;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(zeroDispatch).IsErr());

    ComputeDrawConsumptionEvidence unverifiedIndirect = ev;
    unverifiedIndirect.indirectArgsVerified = false;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(unverifiedIndirect).IsErr());

    // Silent backend switch (Vulkan -> WebGL2/GLES3 ESSL) & WebGL2 Compute claim -> rejected!
    ComputeDrawConsumptionEvidence vkToEssl = ev;
    vkToEssl.declaredBackend = rhi::BackendType::Vulkan;
    vkToEssl.actualBackend = rhi::BackendType::WebGL2;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(vkToEssl).IsErr());

    ComputeDrawConsumptionEvidence webCompute = ev;
    webCompute.declaredBackend = rhi::BackendType::WebGL2;
    webCompute.actualBackend = rhi::BackendType::WebGL2;
    P24_CHECK(ValidateComputeDrawConsumptionEvidence(webCompute).IsErr());

    // 2. Op-table capacity boundary & overflow guards (2048 OK, 2049 & uint32 overflow rejected).
    const Result<uint32_t> opExact = ValidateEncodedOpTableCapacity(1024u, 256u, 64u, 704u);
    P24_CHECK(opExact.IsOk() && opExact.Value() == 2048u);
    P24_CHECK(ValidateEncodedOpTableCapacity(1024u, 256u, 64u, 705u).Code() == ErrorCode::OutOfCapacity);
    P24_CHECK(ValidateEncodedOpTableCapacity(UINT32_MAX, 1u, 0u, 0u).Code() == ErrorCode::OutOfCapacity);
    P24_CHECK(ValidateEncodedOpTableCapacity(2049u, 0u, 0u, 0u).Code() == ErrorCode::OutOfCapacity);

    // 3. QualityTierEffectBudget negative & critical-visibility floor checks.
    P24_CHECK(ComputeQualityTierEffectBudget(PresentationQualityTier::High, 0u, 4u, true,
                                             EffectResolvedPlan::ComputeGpu)
                  .IsErr());
    P24_CHECK(ComputeQualityTierEffectBudget(PresentationQualityTier::High, 64u, 4u, true,
                                             EffectResolvedPlan::Rejected)
                  .IsErr());
    const Result<QualityTierEffectBudget> minCrit = ComputeQualityTierEffectBudget(
        PresentationQualityTier::Minimal, 1u, 1u, true, EffectResolvedPlan::CpuReference);
    P24_CHECK(minCrit.IsOk() && minCrit.Value().scaledMaxParticles >= 1u);

    // 4. SHA-256 hex parser, retired ADR-0020 field check, and 7-stage divergence comparator.
    LayoutDigest32 parsed{};
    P24_CHECK(ParseSha256Hex(StringView("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"), parsed));
    P24_CHECK(!ParseSha256Hex(StringView("0123"), parsed));
    P24_CHECK(!ParseSha256Hex(StringView("zzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzzz"), parsed));
    P24_CHECK(CheckNoRetiredAnimationFields(StringView("{\"projectName\":\"clean\"}")).IsOk());
    P24_CHECK(CheckNoRetiredAnimationFields(StringView("{\"animJson\":\"legacy\"}")).Code() ==
              ErrorCode::IncompatibleContent);

    FixedArray<uint64_t, 7> expDigests{1u, 2u, 3u, 4u, 5u, 6u, 7u};
    FixedArray<uint64_t, 7> actDigests{1u, 2u, 3u, 4u, 5u, 6u, 7u};
    P24_CHECK(!CompareStageDigests(expDigests, actDigests).HasDivergence());
    actDigests[3] = 999u;
    const FirstDivergenceReport div = CompareStageDigests(expDigests, actDigests);
    P24_CHECK(div.HasDivergence() && div.stage == DivergenceStage::OrderedSegments && div.expectedDigest == 4u &&
              div.actualDigest == 999u);
}

void TestOomRollbackAndShippingPurity(AllocatorContext alloc) noexcept {
    using namespace nova::runtime2d::presentation;

    // 1. CanvasComputeOutput2D OOM during Initialize fails cleanly with 0 leaks.
    {
        HeapAllocator localHeap;
        FailingAllocator oom{&localHeap, 0u, NextAllocatorInstanceId()};
        runtime2d::CanvasComputeOutput2D out;
        P24_CHECK(out.Initialize(oom.Context(), 4u).IsErr());
        P24_CHECK(localHeap.ActiveBytes() == 0u && localHeap.ActiveCount() == 0u);
    }

    // 2. PresentationAssemblySession empty-catalog Shipping purity, zero-GUID rejection & atomic batch rollback.
    {
        PresentationProfileConfig shipCfg{};
        shipCfg.explicitEmptyCatalog = true;
        shipCfg.enableCompute = false;
        shipCfg.enableSpine = false;
        shipCfg.shippingProfile = true;

        PresentationAssemblySession session;
        P24_CHECK(session.Initialize(alloc, shipCfg).IsOk());
        P24_CHECK(session.MountExplicitEmptyCatalog().IsOk());
        P24_CHECK(session.IsExplicitEmptyCatalog() && !session.HasResidentExtensionPools() &&
                  session.ResidentExtensionPoolCount() == 0u);
        P24_CHECK(session.LookupRootByGuidHiLo(0u, 0u).Code() == ErrorCode::InvalidArgument);

        // Atomic CommitFixedStepBatch rollback on invalid command preserves HeadlessLogicFingerprint().
        const uint64_t fpBefore = session.HeadlessLogicFingerprint();
        StagedPresentationCommand badCmds[2]{};
        badCmds[0].kind = StagedCommandKind::Scene;
        badCmds[0].targetWorldKey = 1u;
        badCmds[0].payloadHash32 = 42u;
        badCmds[1].kind = StagedCommandKind::Scene;
        badCmds[1].targetWorldKey = 1u;
        badCmds[1].requiresDeclaredAsset = true;
        badCmds[1].assetGuid = AssetGuid64{UINT64_C(0x1111)}; // Undeclared in empty catalog -> must reject batch!
        const Result<BatchCommitReceipt> badBatch =
            session.CommitFixedStepBatch(1u, 1u, 1u, Span<const StagedPresentationCommand>(badCmds, 2u), false);
        P24_CHECK(badBatch.IsErr());
        P24_CHECK(session.HeadlessLogicFingerprint() == fpBefore);
        P24_CHECK(session.TotalFactsCommitted() == 0u);

        // Display pool full never alters HeadlessLogicFingerprint().
        const Result<BatchCommitReceipt> okNormal =
            session.CommitFixedStepBatch(1u, 1u, 1u, Span<const StagedPresentationCommand>(badCmds, 1u), false);
        P24_CHECK(okNormal.IsOk() && session.TotalFactsCommitted() == 1u);
        const uint64_t fpNormal = session.HeadlessLogicFingerprint();
        session.Shutdown();

        PresentationAssemblySession sessionFull;
        P24_CHECK(sessionFull.Initialize(alloc, shipCfg).IsOk());
        P24_CHECK(sessionFull.MountExplicitEmptyCatalog().IsOk());
        const Result<BatchCommitReceipt> okFull =
            sessionFull.CommitFixedStepBatch(1u, 1u, 1u, Span<const StagedPresentationCommand>(badCmds, 1u), true);
        P24_CHECK(okFull.IsOk() && sessionFull.HeadlessLogicFingerprint() == fpNormal);
        sessionFull.Shutdown();
    }

    // 3. OOM during PresentationAssemblySession CommitFixedStepBatch fails closed with 0 leaks.
    {
        HeapAllocator localHeap;
        FailingAllocator oom{&localHeap, 0u, NextAllocatorInstanceId()};
        PresentationProfileConfig cfg{};
        cfg.explicitEmptyCatalog = true;
        PresentationAssemblySession session;
        if (session.Initialize(oom.Context(), cfg).IsOk() && session.MountExplicitEmptyCatalog().IsOk()) {
            const uint64_t fpBefore = session.HeadlessLogicFingerprint();
            StagedPresentationCommand cmd{};
            cmd.kind = StagedCommandKind::Scene;
            cmd.targetWorldKey = 1u;
            cmd.payloadHash32 = 7u;
            const Result<BatchCommitReceipt> res =
                session.CommitFixedStepBatch(1u, 1u, 1u, Span<const StagedPresentationCommand>(&cmd, 1u), false);
            P24_CHECK(res.IsErr());
            P24_CHECK(session.HeadlessLogicFingerprint() == fpBefore);
            session.Shutdown();
        }
        P24_CHECK(localHeap.ActiveBytes() == 0u && localHeap.ActiveCount() == 0u);
    }
}

} // namespace

int main() {
    HeapAllocator heap;
    {
        TestP19FourNodeRoutingMatrix();
        TestCanvasComputeOutputAntiSpoofing(heap.Context());
        TestSpineAdmissionAndGate(heap.Context());
        TestPresentationAssemblyEnhancedRouting(heap.Context());
        TestComputeDrawEvidenceAndBoundaries();
        TestOomRollbackAndShippingPurity(heap.Context());
    }
    P24_CHECK(heap.ActiveBytes() == 0u);
    P24_CHECK(heap.ActiveCount() == 0u);

#if NOVA_ENABLE_SPINE && defined(NOVA_SPINE_VENDOR_RUNTIME) && NOVA_SPINE_VENDOR_RUNTIME
    const char* modeLabel = "ENHANCED (NOVA_ENABLE_SPINE=ON, OfficialSpineCpp42)";
#elif NOVA_ENABLE_SPINE
    const char* modeLabel = "ENHANCED (NOVA_ENABLE_SPINE=ON, MockPrivateBridge)";
#else
    const char* modeLabel = "COMMON-SUBSET (NOVA_ENABLE_SPINE=OFF, zero-Spine gate)";
#endif

    if (gFailures != 0u) {
        printf("[P24-CPP FAIL] %s: %llu failure(s) out of %llu checks\n", modeLabel,
               static_cast<unsigned long long>(gFailures), static_cast<unsigned long long>(gChecks));
        return 1;
    }
    printf("[P24-CPP PASS] %s: %llu/%llu checks passed, 0 leaks\n", modeLabel,
           static_cast<unsigned long long>(gChecks), static_cast<unsigned long long>(gChecks));
    return 0;
}
