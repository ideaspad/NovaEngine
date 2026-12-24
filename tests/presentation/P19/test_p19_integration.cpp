#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "compute_p15_bridge.hpp"
#include "compute/compute_types.hpp"
#include "memory/allocator.hpp"
#include "vfx_canvas_output.hpp"
#include "vfx_compute.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::compute;
using namespace nova::render::geometry;

int gFailures = 0;

void CheckImpl(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        printf("[FAIL] integration line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define ICHECK(expr) CheckImpl((expr), #expr, __LINE__)

// Compile-time bit-exact parity assertions between P18 (nova::rhi::compute) and P19 (nova::vfx::compute).
static_assert(static_cast<uint64_t>(nova::vfx::compute::ComputeStageMask::DrawIndirect) ==
                  static_cast<uint64_t>(nova::rhi::compute::ComputeStageMask::DrawIndirect),
              "P18/P19 DrawIndirect stage bit mismatch");
static_assert(static_cast<uint64_t>(nova::vfx::compute::ComputeAccessMask::HostRead) ==
                  static_cast<uint64_t>(nova::rhi::compute::ComputeAccessMask::HostRead),
              "P18/P19 HostRead access bit mismatch");
static_assert(sizeof(nova::vfx::compute::DrawIndexedIndirectArgs) == nova::rhi::compute::kDrawIndexedIndirectArgsSize,
              "P18/P19 20B DrawIndexedIndirectArgs size mismatch");
static_assert(sizeof(nova::vfx::compute::DrawIndexedIndirectArgs) == sizeof(nova::rhi::compute::DrawIndexedIndirectArgs),
              "P18/P19 DrawIndexedIndirectArgs struct size mismatch");

void TestP18ComputeInterop() noexcept {
    const Result<StatePageLayout> p19Base = ComputeStatePageLayout(128u, StateColumn_Base, 256u, 1u);
    const Result<StatePageLayout> p19Full =
        ComputeStatePageLayout(128u, StateColumn_Custom1 | StateColumn_Custom2, 256u, 1u);
    ICHECK(p19Base.IsOk() && p19Full.IsOk());

    const Result<nova::rhi::compute::ComputeSoAPageLayout> p18Base =
        nova::rhi::compute::BuildComputeSoAPageLayout(128u, false, false, 256u);
    const Result<nova::rhi::compute::ComputeSoAPageLayout> p18Full =
        nova::rhi::compute::BuildComputeSoAPageLayout(128u, true, true, 256u);
    ICHECK(p18Base.IsOk() && p18Full.IsOk());

    if (p19Base.IsOk() && p18Base.IsOk()) {
        ICHECK(p19Base.Value().basePageBytes == p18Base.Value().rawPageBytes);
        ICHECK(p19Base.Value().alignedPageStrideBytes == p18Base.Value().alignedPageStride);
        ICHECK(p19Base.Value().positionOffset == p18Base.Value().positionOffset);
        ICHECK(p19Base.Value().velocityOffset == p18Base.Value().velocityOffset);
        ICHECK(p19Base.Value().birthStepOffset == p18Base.Value().birthStepOffset);
    }
    if (p19Full.IsOk() && p18Full.IsOk()) {
        ICHECK(p19Full.Value().basePageBytes == p18Full.Value().rawPageBytes);
        ICHECK(p19Full.Value().alignedPageStrideBytes == p18Full.Value().alignedPageStride);
        ICHECK(p19Full.Value().custom1Offset == p18Full.Value().custom1Offset);
        ICHECK(p19Full.Value().custom2Offset == p18Full.Value().custom2Offset);
    }
}

void TestP15GeometryTrailRibbonParity(AllocatorContext alloc) noexcept {
    // 1. Straight 5-point trail: P19 ComputeTrailHistoryPage vs P15 StripMeshGenerator2D::ExtractPolyline -> both 8 tris!
    ComputeTrailConfig cfg{};
    cfg.mode = ComputeTrailMode::TrailPerParticle;
    cfg.uvMode = ComputeTrailUvMode::TileArcLength;
    cfg.capacity = 16u;
    cfg.minSpacing = 1.0f;
    cfg.pointLifetimeSeconds = 1.0f;
    cfg.defaultWidth = 2.0f;
    cfg.uvTilePeriod = 2.0f;

    ComputeTrailHistoryPage p19Trail;
    ICHECK(p19Trail.Initialize(alloc, cfg, 1.0f / 60.0f).IsOk());
    for (uint32_t i = 0u; i < 5u; ++i) {
        ICHECK(p19Trail.AppendTrailSample(1u, 1u, 40u, 10u, i, Vec2(static_cast<float>(i * 2u), 0.0f), 2.0f,
                                          0xFFFFFFFFu)
                   .IsOk());
    }

    ComputeTrailStripOutput p19Strip;
    ICHECK(p19Strip.Initialize(alloc).IsOk());
    ICHECK(p19Trail.BuildStripForViewport(ComputeViewportRect2D{}, 100u, p19Strip).IsOk());
    ICHECK(p19Strip.triangleCount == 8u);

    Array<PolylinePoint> p15Poly(alloc);
    ICHECK(ConvertComputeTrailToP15Polyline(p19Trail, p15Poly).IsOk());
    ICHECK(p15Poly.Size() == 5u);

    MemoryGeometrySink p15Sink;
    ICHECK(p15Sink.Initialize(alloc).IsOk());
    StripStyle style{};
    style.widthStart = 2.0f;
    style.widthEnd = 2.0f;
    style.uvMode = StripUvMode::Tile;
    style.tilePeriod = 2.0f;
    const Result<StripExtractionStats> p15Stats = StripMeshGenerator2D::ExtractPolyline(
        alloc, p15Sink, p15Poly.AsSpan(), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f,
        GeometrySubmitMeta{});
    ICHECK(p15Stats.IsOk());
    if (p15Stats.IsOk()) {
        ICHECK(p15Stats.Value().totalIndices == static_cast<uint64_t>(p19Strip.triangleCount) * 3u);
    }

    // 2. Two independent particle ribbons (birthSeq 100 & 200): P15 ExtractParticleRibbons isolates them cleanly.
    ComputeTrailHistoryPage p19Multi;
    ICHECK(p19Multi.Initialize(alloc, cfg, 1.0f / 60.0f).IsOk());
    ICHECK(p19Multi.AppendTrailSample(1u, 1u, 40u, 100u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    ICHECK(p19Multi.AppendTrailSample(1u, 1u, 40u, 200u, 0u, Vec2(0.0f, 10.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    ICHECK(p19Multi.AppendTrailSample(1u, 1u, 40u, 100u, 1u, Vec2(4.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    ICHECK(p19Multi.AppendTrailSample(1u, 1u, 40u, 200u, 1u, Vec2(4.0f, 10.0f), 2.0f, 0xFFFFFFFFu).IsOk());

    ComputeTrailStripOutput p19MultiStrip;
    ICHECK(p19MultiStrip.Initialize(alloc).IsOk());
    ICHECK(p19Multi.BuildStripForViewport(ComputeViewportRect2D{}, 100u, p19MultiStrip).IsOk());
    ICHECK(p19MultiStrip.qualifiedSegmentCount == 2u && p19MultiStrip.triangleCount == 4u);

    Array<ParticleRibbonSample> p15Ribbons(alloc);
    ICHECK(ConvertComputeRibbonToP15Samples(p19Multi, 2u, 1.0f / 60.0f, p15Ribbons).IsOk());
    MemoryGeometrySink p15RibSink;
    ICHECK(p15RibSink.Initialize(alloc).IsOk());
    RibbonGroupingOptions grpOpts{};
    grpOpts.isolateByParentBirthSeq = true;
    const Result<StripExtractionStats> p15RibStats = StripMeshGenerator2D::ExtractParticleRibbons(
        alloc, p15RibSink, p15Ribbons.AsSpan(), grpOpts, style, Transform2D::Identity(), Transform2D::Identity(), 1.0f,
        GeometrySubmitMeta{});
    ICHECK(p15RibStats.IsOk());
    if (p15RibStats.IsOk()) {
        ICHECK(p15RibStats.Value().totalIndices == static_cast<uint64_t>(p19MultiStrip.triangleCount) * 3u);
    }
}

void TestCanvasComputeOutput2D(AllocatorContext alloc) noexcept {
    runtime2d::CanvasComputeOutput2D canvasCompute;
    ICHECK(canvasCompute.Initialize(alloc, 8u).IsOk());

    runtime2d::VfxCanvasExtractionContext ctx{};
    ctx.computeCaps.backend = rhi::BackendType::WebGL2;
    ctx.computeCaps.profile = rhi::GraphicsProfile::WebWebGL2;
    ctx.computeCaps.deviceGeneration = 1u;

    const Result<StatePageLayout> layoutRes = ComputeStatePageLayout(16u);
    ICHECK(layoutRes.IsOk());
    const uint64_t digest = layoutRes.Value().layoutDigest;

    ComputeOutputCommonKey key{};
    key.worldKey = 1u;
    key.instanceId = 1u;
    key.playGeneration = 1u;
    key.deviceGeneration = 1u;
    key.layoutDigest = digest;

    const rhi::BufferHandle stateBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 1u, 1u);
    const rhi::BufferHandle visBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 2u, 1u);
    const rhi::BufferHandle indBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 3u, 1u);

    runtime2d::VfxComputeCanvasSubmission sub{};
    sub.expectedLayoutDigest = digest;
    sub.requestedMode = SimMode::ForceGpu;
    sub.preferIndirectDraw = true;
    sub.directDraw = BuildComputeDirectDrawDescriptor(
        key, stateBuf, 0u, layoutRes.Value().alignedPageStrideBytes, layoutRes.Value().alignedPageStrideBytes, visBuf,
        0u, 64u, 64u, 16u, 5u, true);
    sub.indirectDraw = BuildComputeIndirectDrawDescriptor(sub.directDraw, indBuf, 0u, 20u, 16u, 5u, true);

    // 1. ForceGpu on WebGL2 -> rejected with UnsupportedPlatform!
    runtime2d::VfxComputeCanvasResult outRes{};
    ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::UnsupportedPlatform);
    ICHECK(ctx.computeForceGpuRejectedCount == 1u);
    ICHECK(ctx.lastComputeExclusion == ComputeExclusionReason::UnsupportedBackend);

    // 2. Auto on WebGL2 -> falls back cleanly to Cpu!
    sub.requestedMode = SimMode::Auto;
    ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).IsOk());
    ICHECK(outRes.resolvedPath == runtime2d::VfxExecutionPath::Cpu);
    ICHECK(ctx.computeFallbackToCpuCount == 1u);

    // 3. Capable D3D12 device with Direct + SingleIndirect -> records Indirect draw cleanly!
    ctx.computeCaps.backend = rhi::BackendType::D3D12;
    ctx.computeCaps.profile = rhi::GraphicsProfile::WindowsD3D12;
    ctx.computeCaps.features = rhi::Feature::Compute | rhi::Feature::StorageBuffer;
    ctx.computeCaps.queueSupportsComputeAndGraphics = true;
    ctx.computeCaps.supportsDirectInstancedComputeDraw = true;
    ctx.computeCaps.supportsSingleDrawIndexedIndirect = true;
    ctx.computeCaps.supportsAsyncCompletionSummary = true;
    ctx.computeCaps.pipelinesVerified = true;
    ctx.computeCaps.computeKernelVariantAvailable = true;
    ctx.computeCaps.minStorageBufferOffsetAlignment = 256u;
    ctx.computeCaps.maxDrawInstances = 65536u;

    sub.requestedMode = SimMode::ForceGpu;
    sub.isTrailStrip = true;
    sub.stateUploadBytes = 256u;
    ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).IsOk());
    ICHECK(outRes.resolvedPath == runtime2d::VfxExecutionPath::ComputeGpu);
    ICHECK(outRes.drawMode == ComputeDrawMode::SingleIndexedIndirect);
    ICHECK(outRes.instancesSubmitted == 5u);
    ICHECK(ctx.computeIndirectDrawsSubmitted == 1u && ctx.computeTrailDrawsSubmitted == 1u);
    ICHECK(ctx.TotalUploadBytes() == 256u);

    // 4. Direct-only device (supportsSingleDrawIndexedIndirect = false) -> records DirectInstanced & empty vertex cost!
    ctx.computeCaps.supportsSingleDrawIndexedIndirect = false;
    sub.isTrailStrip = false;
    ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).IsOk());
    ICHECK(outRes.drawMode == ComputeDrawMode::DirectInstanced);
    ICHECK(outRes.instancesSubmitted == 16u && outRes.emptyInstanceVertexCost == 11u);
    ICHECK(ctx.computeDirectDrawsSubmitted == 1u && ctx.computeEmptyInstanceVertexCost == 11u);

    // 4b. Preflight regressions (#123): statePageSizeBytes < 64, visibleSizeBytes == 0,
    // drawInstanceUpperBound == 0, and drawInstanceUpperBound > maxDrawInstances must reject upfront!
    {
        const uint32_t directCountBefore = ctx.computeDirectDrawsSubmitted;
        runtime2d::VfxComputeCanvasSubmission badSub = sub;
        badSub.directDraw.statePageSizeBytes = 32u;
        ICHECK(canvasCompute.RecordCompute(badSub, ctx, nullptr, outRes).Code() == ErrorCode::OutOfCapacity);

        badSub = sub;
        badSub.directDraw.visibleSizeBytes = 0u;
        ICHECK(canvasCompute.RecordCompute(badSub, ctx, nullptr, outRes).Code() == ErrorCode::OutOfCapacity);

        badSub = sub;
        badSub.directDraw.drawInstanceUpperBound = 0u;
        ICHECK(canvasCompute.RecordCompute(badSub, ctx, nullptr, outRes).Code() == ErrorCode::OutOfCapacity);

        badSub = sub;
        badSub.directDraw.drawInstanceUpperBound = ctx.computeCaps.maxDrawInstances + 1u;
        ICHECK(canvasCompute.RecordCompute(badSub, ctx, nullptr, outRes).Code() == ErrorCode::OutOfCapacity);

        ICHECK(ctx.computeDirectDrawsSubmitted == directCountBefore);
    }

    // 5. Missing VS barrier & deviceLost rejected cleanly!
    sub.directDraw.hasStateWriteToVsReadBarrier = false;
    ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::InvalidState);
    sub.directDraw.hasStateWriteToVsReadBarrier = true;
    ctx.deviceLost = true;
    ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::DeviceLost);
}

[[nodiscard]] bool NearF32(float a, float b, float eps = 1e-4f) noexcept {
    return fabsf(a - b) <= eps;
}

[[nodiscard]] ComputeDeviceCapabilities MakeCapableD3D12Caps(uint64_t deviceGen = 1u, bool withIndirect = true) noexcept {
    ComputeDeviceCapabilities caps{};
    caps.backend = rhi::BackendType::D3D12;
    caps.profile = rhi::GraphicsProfile::WindowsD3D12;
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

void TestCanvasComputeCapabilitiesTamperAndVariantGates(AllocatorContext alloc) noexcept {
    runtime2d::CanvasComputeOutput2D canvasCompute;
    ICHECK(canvasCompute.Initialize(alloc, 8u).IsOk());

    const Result<StatePageLayout> layoutRes = ComputeStatePageLayout(16u);
    ICHECK(layoutRes.IsOk());
    const uint64_t digest = layoutRes.Value().layoutDigest;

    ComputeOutputCommonKey key{};
    key.worldKey = 1u;
    key.instanceId = 2u;
    key.playGeneration = 1u;
    key.deviceGeneration = 1u;
    key.layoutDigest = digest;

    const rhi::BufferHandle stateBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 11u, 1u);
    const rhi::BufferHandle visBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 12u, 1u);
    const rhi::BufferHandle indBuf = rhi::MakeHandle<rhi::BufferTag>(1u, 13u, 1u);

    runtime2d::VfxComputeCanvasSubmission baseSub{};
    baseSub.expectedLayoutDigest = digest;
    baseSub.requestedMode = SimMode::ForceGpu;
    baseSub.preferIndirectDraw = true;
    baseSub.hasComputeShaderVariant = true;
    baseSub.directDraw = BuildComputeDirectDrawDescriptor(
        key, stateBuf, 0u, layoutRes.Value().alignedPageStrideBytes, layoutRes.Value().alignedPageStrideBytes, visBuf,
        0u, 64u, 64u, 16u, 4u, true);
    baseSub.indirectDraw = BuildComputeIndirectDrawDescriptor(baseSub.directDraw, indBuf, 0u, 20u, 16u, 4u, true);

    // 1. Tampered capability rejections (even under SimMode::Auto!).
    {
        runtime2d::VfxCanvasExtractionContext ctx{};
        ctx.computeCaps.backend = rhi::BackendType::WebGL2;
        ctx.computeCaps.profile = rhi::GraphicsProfile::WebWebGL2;
        ctx.computeCaps.features = rhi::Feature::Compute; // Spoofed!
        runtime2d::VfxComputeCanvasSubmission sub = baseSub;
        sub.requestedMode = SimMode::Auto;
        runtime2d::VfxComputeCanvasResult outRes{};
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);
        ICHECK(outRes.exclusionReason == ComputeExclusionReason::TamperedCapability);
        ICHECK(ctx.lastComputeExclusion == ComputeExclusionReason::TamperedCapability);

        // Backend/profile mismatch.
        ctx.computeCaps = MakeCapableD3D12Caps(1u, true);
        ctx.computeCaps.profile = rhi::GraphicsProfile::WebWebGL2;
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);
        ICHECK(outRes.exclusionReason == ComputeExclusionReason::TamperedCapability);

        // Indirect without DirectInstanced.
        ctx.computeCaps = MakeCapableD3D12Caps(1u, true);
        ctx.computeCaps.supportsDirectInstancedComputeDraw = false;
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);
        ICHECK(outRes.exclusionReason == ComputeExclusionReason::TamperedCapability);

        // Non-power-of-two offset alignment.
        ctx.computeCaps = MakeCapableD3D12Caps(1u, true);
        ctx.computeCaps.minStorageBufferOffsetAlignment = 96u;
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);
    }

    // 2. CpuOnly bypasses GPU compute cleanly without incrementing fallback/reject counters.
    {
        runtime2d::VfxCanvasExtractionContext ctx{};
        ctx.computeCaps = MakeCapableD3D12Caps(1u, true);
        runtime2d::VfxComputeCanvasSubmission sub = baseSub;
        sub.requestedMode = SimMode::CpuOnly;
        runtime2d::VfxComputeCanvasResult outRes{};
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).IsOk());
        ICHECK(outRes.resolvedPath == runtime2d::VfxExecutionPath::Cpu);
        ICHECK(outRes.drawMode == ComputeDrawMode::None);
        ICHECK(!outRes.vertexStageConsumedComputeOutput);
        ICHECK(ctx.computeDirectDrawsSubmitted == 0u && ctx.computeIndirectDrawsSubmitted == 0u);
    }

    // 3. Missing compute shader variant: ForceGpu rejects, Auto falls back if CPU equiv exists, else rejects!
    {
        runtime2d::VfxCanvasExtractionContext ctx{};
        ctx.computeCaps = MakeCapableD3D12Caps(1u, true);
        runtime2d::VfxComputeCanvasSubmission sub = baseSub;
        sub.hasComputeShaderVariant = false;
        sub.requestedMode = SimMode::ForceGpu;
        runtime2d::VfxComputeCanvasResult outRes{};
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::UnsupportedPlatform);
        ICHECK(outRes.exclusionReason == ComputeExclusionReason::MissingKernelVariant);
        ICHECK(ctx.computeForceGpuRejectedCount == 1u);

        sub.requestedMode = SimMode::Auto;
        sub.hasEquivalentCpuPath = true;
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).IsOk());
        ICHECK(outRes.resolvedPath == runtime2d::VfxExecutionPath::Cpu);
        ICHECK(ctx.computeFallbackToCpuCount == 1u);

        sub.hasEquivalentCpuPath = false;
        ICHECK(canvasCompute.RecordCompute(sub, ctx, nullptr, outRes).Code() == ErrorCode::UnsupportedPlatform);
    }

    // 4. Preflight rejections: deviceGeneration, layoutDigest, handles, alignment, indirect barrier/bounds/args.
    {
        runtime2d::VfxCanvasExtractionContext ctx{};
        ctx.computeCaps = MakeCapableD3D12Caps(1u, true);
        runtime2d::VfxComputeCanvasResult outRes{};

        runtime2d::VfxComputeCanvasSubmission bad = baseSub;
        bad.directDraw.key.deviceGeneration = 2u;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::VersionMismatch);

        bad = baseSub;
        bad.expectedLayoutDigest = digest ^ 1u;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::IncompatibleContent);

        bad = baseSub;
        bad.directDraw.statePageBuffer = rhi::BufferHandle{};
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::InvalidHandle);

        bad = baseSub;
        bad.directDraw.statePageOffsetBytes = 128u;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::InvalidAlignment);

        bad = baseSub;
        bad.indirectDraw.hasComputeToIndirectBarrier = false;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::InvalidState);

        bad = baseSub;
        bad.indirectDraw.indirectArgsOffsetBytes = 4u; // 4 + 20 > 20
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::OutOfCapacity);

        bad = baseSub;
        bad.indirectDraw.args.instanceCount = bad.indirectDraw.visibleCapacity + 1u;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);

        bad = baseSub;
        bad.indirectDraw.args.vertexOffset = 1;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);

        bad = baseSub;
        bad.indirectDraw.args.firstInstance = 1u;
        ICHECK(canvasCompute.RecordCompute(bad, ctx, nullptr, outRes).Code() == ErrorCode::InvalidArgument);

        ICHECK(ctx.computeIndirectDrawsSubmitted == 0u && ctx.computeDirectDrawsSubmitted == 0u);
    }
}

struct MockDeviceResolverState {
    uint32_t epoch = 2u;
    bool failPipeline = false;
};

Result<rhi::TextureHandle> MockResolveTex(void* ud, StringView /*key*/, OutputType /*t*/) noexcept {
    auto* st = static_cast<MockDeviceResolverState*>(ud);
    return Result<rhi::TextureHandle>::Success(rhi::MakeHandle<rhi::TextureTag>(st->epoch, 1u, 1u));
}

Result<rhi::SamplerHandle> MockResolveSamp(void* ud, StringView /*key*/, OutputType /*t*/) noexcept {
    auto* st = static_cast<MockDeviceResolverState*>(ud);
    return Result<rhi::SamplerHandle>::Success(rhi::MakeHandle<rhi::SamplerTag>(st->epoch, 1u, 1u));
}

Result<rhi::RenderPipelineHandle> MockResolvePipe(void* ud, StringView /*key*/, OutputType /*t*/) noexcept {
    auto* st = static_cast<MockDeviceResolverState*>(ud);
    if (st->failPipeline) {
        return Result<rhi::RenderPipelineHandle>::Failure(
            Error{ErrorCode::CompileFailed, StringView("MockResolver"), StringView("simulated pipeline rebuild fail"), 1u});
    }
    return Result<rhi::RenderPipelineHandle>::Success(rhi::MakeHandle<rhi::RenderPipelineTag>(st->epoch, 1u, 1u));
}

void TestRuntime2DToCanvasComputeEndToEnd(AllocatorContext alloc) noexcept {
    FixedArray<ComputeEmitterRuntimeDesc, 4> descs{};
    FillCanonicalFourNodeEffectDescs(descs);
    ComputeEffectRuntimeDesc effDesc{};
    effDesc.assetGuid = UINT64_C(0xab00000000000099);
    effDesc.worldKey = 700u;
    effDesc.instanceId = 77u;
    effDesc.playGeneration = 1u;
    effDesc.seed = 424242u;
    effDesc.stepHz = 120u;
    effDesc.requestedMode = SimMode::ForceGpu;
    effDesc.emitters = Span<const ComputeEmitterRuntimeDesc>(descs.Data(), 4u);

    const ComputeDeviceCapabilities capsGen1 = MakeCapableD3D12Caps(1u, true);
    ComputeParticleRuntime rt;
    ICHECK(rt.Initialize(alloc, effDesc, capsGen1).IsOk());
    ICHECK(rt.InitializeStepZero(Vec2(0.0f, 0.0f)).IsOk());

    for (uint64_t s = 1u; s <= 33u; ++s) {
        const ComputeAnchorSample anc{s, Vec2(static_cast<float>(s), 0.0f)};
        ICHECK(rt.AdvanceSubsteps(1u, Span<const ComputeAnchorSample>(&anc, 1u)).IsOk());
    }

    runtime2d::VfxOutputResourceSet resSet;
    ICHECK(resSet.Initialize(alloc, 1u).IsOk());

    runtime2d::CanvasComputeOutput2D canvasCompute;
    ICHECK(canvasCompute.Initialize(alloc, 8u).IsOk());

    runtime2d::VfxCanvasExtractionContext ctx{};
    ctx.computeCaps = capsGen1;
    ctx.outputSet = &resSet;

    // Extract sparks (index 2) for Viewport 1 (visible: 2 sparks) and Viewport 2 (offscreen: 0 sparks).
    ComputeViewportOutput vpVis;
    ComputeViewportOutput vpCull;
    ICHECK(vpVis.Initialize(alloc).IsOk() && vpCull.Initialize(alloc).IsOk());

    ComputeViewportRequest reqVis{};
    reqVis.viewportId = 1u;
    reqVis.viewport = ComputeViewportRect2D{-100.0f, -100.0f, 200.0f, 200.0f, true};
    ComputeViewportRequest reqCull{};
    reqCull.viewportId = 2u;
    reqCull.viewport = ComputeViewportRect2D{5000.0f, 5000.0f, 5100.0f, 5100.0f, true};

    ICHECK(rt.ExtractForViewport(reqVis, vpVis).IsOk());
    ICHECK(rt.ExtractForViewport(reqCull, vpCull).IsOk());

    const ComputeEmitterViewportDraw& sparksVis = vpVis.emitterDraws[2u];
    const ComputeEmitterViewportDraw& sparksCull = vpCull.emitterDraws[2u];

    runtime2d::VfxComputeCanvasSubmission subVis{};
    subVis.expectedLayoutDigest = sparksVis.directDraw.key.layoutDigest;
    subVis.requestedMode = SimMode::ForceGpu;
    subVis.preferIndirectDraw = true;
    subVis.directDraw = sparksVis.directDraw;
    subVis.indirectDraw = sparksVis.indirectDraw;

    runtime2d::VfxComputeCanvasResult outRes{};
    ICHECK(canvasCompute.RecordCompute(subVis, ctx, nullptr, outRes).IsOk());
    ICHECK(outRes.resolvedPath == runtime2d::VfxExecutionPath::ComputeGpu);
    ICHECK(outRes.drawMode == ComputeDrawMode::SingleIndexedIndirect);
    ICHECK(outRes.instancesSubmitted == 2u && outRes.vertexStageConsumedComputeOutput);

    // Offscreen viewport submits 0 instances cleanly (zero ghost instances).
    runtime2d::VfxComputeCanvasSubmission subCull = subVis;
    subCull.directDraw = sparksCull.directDraw;
    subCull.indirectDraw = sparksCull.indirectDraw;
    ICHECK(canvasCompute.RecordCompute(subCull, ctx, nullptr, outRes).IsOk());
    ICHECK(outRes.instancesSubmitted == 0u);

    // Device lost on VfxOutputResourceSet blocks RecordCompute; failed rebuild stays DeviceLost;
    // successful gen-2 rebuild rejects stale gen-1 submission and accepts recovered gen-2 runtime submission!
    resSet.MarkDeviceLost(nullptr);
    ICHECK(canvasCompute.RecordCompute(subVis, ctx, nullptr, outRes).Code() == ErrorCode::DeviceLost);
    ICHECK(ctx.outputsSkippedDeviceLost == 1u);

    MockDeviceResolverState resolverSt{};
    resolverSt.epoch = 2u;
    resolverSt.failPipeline = true;
    runtime2d::VfxOutputDeviceResolver resolver{&resolverSt, &MockResolveTex, &MockResolveSamp, &MockResolvePipe};
    runtime2d::VfxOutputFallbackKeys fbKeys{};
    ICHECK(resSet.StageRebuild(2u, fbKeys, Span<const runtime2d::VfxOutputBindingSpec>{}, resolver).Code() ==
           ErrorCode::CompileFailed);
    ICHECK(resSet.IsDeviceLost());

    resolverSt.failPipeline = false;
    ICHECK(resSet.StageRebuild(2u, fbKeys, Span<const runtime2d::VfxOutputBindingSpec>{}, resolver).IsOk());
    ICHECK(resSet.CommitRebuildAtFrameBoundary(nullptr).IsOk());
    ICHECK(!resSet.IsDeviceLost() && resSet.ActiveDeviceGeneration() == 2u);

    // Stale gen-1 submission against gen-2 outputSet rejected!
    ICHECK(canvasCompute.RecordCompute(subVis, ctx, nullptr, outRes).Code() == ErrorCode::DeviceLost);

    // Recover ComputeParticleRuntime to gen-2 and verify gen-2 submission succeeds cleanly!
    const ComputeDeviceCapabilities capsGen2 = MakeCapableD3D12Caps(2u, true);
    rt.MarkDeviceLost();
    ICHECK(rt.RebuildAndRecover(capsGen2, false).IsOk());
    ctx.computeCaps = capsGen2;

    ComputeViewportOutput vpGen2;
    ICHECK(vpGen2.Initialize(alloc).IsOk());
    ICHECK(rt.ExtractForViewport(reqVis, vpGen2).IsOk());
    subVis.directDraw = vpGen2.emitterDraws[2u].directDraw;
    subVis.indirectDraw = vpGen2.emitterDraws[2u].indirectDraw;
    subVis.expectedLayoutDigest = subVis.directDraw.key.layoutDigest;
    ICHECK(canvasCompute.RecordCompute(subVis, ctx, nullptr, outRes).IsOk());
    ICHECK(outRes.instancesSubmitted == 2u && outRes.resolvedPath == runtime2d::VfxExecutionPath::ComputeGpu);
}

void TestVfxRuntimeOverrideTableAndFlipbookParity(AllocatorContext alloc) noexcept {
    // 1. Transactional VfxRuntimeOverrideTable stage -> rollback -> commit -> burst consume -> remove.
    runtime2d::VfxRuntimeOverrideTable table;
    ICHECK(table.Initialize(alloc, 8u).IsOk());

    runtime2d::VfxRuntimeParamOverride badOv{};
    badOv.instanceId = 0u; // invalid
    ICHECK(table.StageOverride(badOv).IsErr());
    badOv.instanceId = 1u;
    badOv.playGeneration = 1u;
    badOv.uniformScale = -2.0f;
    ICHECK(table.StageOverride(badOv).IsErr());
    badOv.uniformScale = static_cast<float>(NAN);
    ICHECK(table.StageOverride(badOv).IsErr());

    runtime2d::VfxRuntimeParamOverride ov{};
    ov.instanceId = 55u;
    ov.playGeneration = 2u;
    ov.emitterIndex = 1u;
    ov.tintColorRGBA = 0xFF804020u;
    ov.uniformScale = 1.75f;
    ov.emissionRateScale = 0.5f;
    ov.simSpace = runtime2d::VfxSimSpaceOverride::ForceLocal;
    ICHECK(table.StageOverride(ov).IsOk());
    ICHECK(table.HasStagedChanges() && table.FindCommitted(55u, 2u, 1u) == nullptr);
    table.RollbackStaged();
    ICHECK(!table.HasStagedChanges() && table.CommitRevision() == 0u);

    ICHECK(table.StageOverride(ov).IsOk());
    ICHECK(table.StageExplicitBurst(55u, 2u, 1u, 7u).IsOk());
    const Result<uint32_t> committed = table.CommitStaged();
    ICHECK(committed.IsOk() && committed.Value() == 1u && table.CommitRevision() == 1u);
    const runtime2d::VfxRuntimeParamOverride* found = table.FindCommitted(55u, 2u, 1u);
    ICHECK(found != nullptr && found->tintColorRGBA == 0xFF804020u && NearF32(found->uniformScale, 1.75f));
    ICHECK(table.ConsumeExplicitBurst(55u, 2u, 1u) == 7u);
    ICHECK(table.ConsumeExplicitBurst(55u, 2u, 1u) == 0u);
    table.RemoveInstance(55u, 2u);
    ICHECK(table.FindCommitted(55u, 2u, 1u) == nullptr && table.CommittedCount() == 0u);

    // 2. Cross-layer bit-consistent flipbook parity between Runtime2D and P19 Compute!
    runtime2d::VfxFlipbookParams fb{};
    fb.cols = 4u;
    fb.rows = 2u;
    fb.frameCount = 8u;
    fb.startFrame = 0u;
    fb.fps = 10.0f;
    fb.useFps = true;
    fb.loop = true;
    fb.randomStart = true;
    ICHECK(fb.IsValid() && fb.IsActive());

    const ComputeFlipbookConfig computeFb = fb.ToComputeConfig();
    const runtime2d::VfxFlipbookEvalResult r2dEval =
        runtime2d::EvaluateVfxFlipbook(fb, 0.35f, 0.35f, 12345u, 20u, 7u);
    const ComputeFlipbookEvalResult cmpEval = EvaluateComputeFlipbook(computeFb, 0.35f, 0.35f, 12345u, 20u, 7u);
    ICHECK(r2dEval.active && cmpEval.active);
    ICHECK(r2dEval.frameIndex == cmpEval.frameIndex);
    ICHECK(r2dEval.cellIndex == cmpEval.cellIndex);
    ICHECK(r2dEval.col == cmpEval.col && r2dEval.row == cmpEval.row);
    ICHECK(NearF32(r2dEval.uvMin.x, cmpEval.uvMin.x) && NearF32(r2dEval.uvMin.y, cmpEval.uvMin.y));
    ICHECK(NearF32(r2dEval.uvMax.x, cmpEval.uvMax.x) && NearF32(r2dEval.uvMax.y, cmpEval.uvMax.y));

    // Normalized-age non-looping parity check as well.
    fb.useFps = false;
    fb.fps = 0.0f;
    fb.loop = false;
    fb.randomStart = false;
    const runtime2d::VfxFlipbookEvalResult r2dAge = runtime2d::EvaluateVfxFlipbook(fb, 0.0f, 0.65f, 0u, 1u, 0u);
    const ComputeFlipbookEvalResult cmpAge = EvaluateComputeFlipbook(fb.ToComputeConfig(), 0.0f, 0.65f, 0u, 1u, 0u);
    ICHECK(r2dAge.frameIndex == cmpAge.frameIndex && r2dAge.cellIndex == cmpAge.cellIndex);

    // 3. Stretched billboard config conversion parity.
    runtime2d::VfxStretchedBillboardParams sp{};
    sp.mode = runtime2d::VfxQuadAlignmentMode::VelocityStretched;
    sp.lengthScale = 1.5f;
    sp.velocityStretchScale = 0.25f;
    sp.maxStretchRatio = 6.0f;
    ICHECK(sp.IsEnabled());
    const ComputeStretchBillboardConfig cmpStretch = sp.ToComputeConfig(1.0f);
    ICHECK(cmpStretch.enabled && NearF32(cmpStretch.lengthScale, 1.5f) && NearF32(cmpStretch.speedScale, 0.25f) &&
           NearF32(cmpStretch.maxStretch, 6.0f));
}

void TestP19P15P18MultiLayoutAndTrailDiscontinuityParity(AllocatorContext alloc) noexcept {
    // 1. P18/P19 SoA layout parity across capacities, alignments, and custom columns.
    const uint32_t caps[4] = {1u, 16u, 65u, 1024u};
    const uint32_t aligns[3] = {64u, 256u, 512u};
    for (uint32_t ci = 0u; ci < 4u; ++ci) {
        for (uint32_t ai = 0u; ai < 3u; ++ai) {
            for (uint32_t c1 = 0u; c1 < 2u; ++c1) {
                for (uint32_t c2 = 0u; c2 < 2u; ++c2) {
                    const uint32_t flags = (c1 ? StateColumn_Custom1 : 0u) | (c2 ? StateColumn_Custom2 : 0u);
                    const Result<StatePageLayout> p19 = ComputeStatePageLayout(caps[ci], flags, aligns[ai], 1u);
                    const Result<nova::rhi::compute::ComputeSoAPageLayout> p18 =
                        nova::rhi::compute::BuildComputeSoAPageLayout(caps[ci], c1 != 0u, c2 != 0u, aligns[ai]);
                    ICHECK(p19.IsOk() && p18.IsOk());
                    if (p19.IsOk() && p18.IsOk()) {
                        ICHECK(p19.Value().basePageBytes == p18.Value().rawPageBytes);
                        ICHECK(p19.Value().alignedPageStrideBytes == p18.Value().alignedPageStride);
                        ICHECK(p19.Value().birthStepOffset == p18.Value().birthStepOffset);
                    }
                }
            }
        }
    }

    // 2. Trail discontinuity (forceBreak mid-trail): P19 and P15 both break without bridging!
    ComputeTrailConfig cfg{};
    cfg.mode = ComputeTrailMode::TrailPerParticle;
    cfg.uvMode = ComputeTrailUvMode::TileArcLength;
    cfg.capacity = 16u;
    cfg.minSpacing = 1.0f;
    cfg.pointLifetimeSeconds = 1.0f;
    cfg.defaultWidth = 2.0f;
    cfg.uvTilePeriod = 2.0f;

    ComputeTrailHistoryPage brokenTrail;
    ICHECK(brokenTrail.Initialize(alloc, cfg, 1.0f / 60.0f).IsOk());
    ICHECK(brokenTrail.AppendTrailSample(1u, 1u, 40u, 10u, 0u, Vec2(0.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    ICHECK(brokenTrail.AppendTrailSample(1u, 1u, 40u, 10u, 1u, Vec2(2.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());
    ICHECK(brokenTrail.AppendTrailSample(1u, 1u, 40u, 10u, 2u, Vec2(20.0f, 0.0f), 2.0f, 0xFFFFFFFFu, 0u, true).IsOk());
    ICHECK(brokenTrail.AppendTrailSample(1u, 1u, 40u, 10u, 3u, Vec2(22.0f, 0.0f), 2.0f, 0xFFFFFFFFu).IsOk());

    ComputeTrailStripOutput p19Strip;
    ICHECK(p19Strip.Initialize(alloc).IsOk());
    ICHECK(brokenTrail.BuildStripForViewport(ComputeViewportRect2D{}, 100u, p19Strip).IsOk());
    ICHECK(p19Strip.qualifiedSegmentCount == 2u && p19Strip.triangleCount == 4u);

    Array<PolylinePoint> p15Poly(alloc);
    ICHECK(ConvertComputeTrailToP15Polyline(brokenTrail, p15Poly).IsOk());
    ICHECK(p15Poly.Size() == 4u && p15Poly[2u].breakBefore);

    MemoryGeometrySink p15Sink;
    ICHECK(p15Sink.Initialize(alloc).IsOk());
    StripStyle style{};
    style.widthStart = 2.0f;
    style.widthEnd = 2.0f;
    style.uvMode = StripUvMode::Tile;
    style.tilePeriod = 2.0f;
    const Result<StripExtractionStats> p15Stats = StripMeshGenerator2D::ExtractPolyline(
        alloc, p15Sink, p15Poly.AsSpan(), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f,
        GeometrySubmitMeta{});
    ICHECK(p15Stats.IsOk());
    if (p15Stats.IsOk()) {
        ICHECK(p15Stats.Value().totalIndices == static_cast<uint64_t>(p19Strip.triangleCount) * 3u);
    }
}

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        TestP18ComputeInterop();
        TestP15GeometryTrailRibbonParity(alloc);
        TestCanvasComputeOutput2D(alloc);
        TestCanvasComputeCapabilitiesTamperAndVariantGates(alloc);
        TestRuntime2DToCanvasComputeEndToEnd(alloc);
        TestVfxRuntimeOverrideTableAndFlipbookParity(alloc);
        TestP19P15P18MultiLayoutAndTrailDiscontinuityParity(alloc);
    }
    ICHECK(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u);
    if (gFailures != 0) {
        printf("P19 INTEGRATION TESTS FAILED: %d failure(s)\n", gFailures);
        return 1;
    }
    printf("P19 INTEGRATION TESTS PASSED (7/7 suites: P15+P18+CanvasComputeOutput2D+Runtime2D+Overrides, 0 failures, 0 leaks)\n");
    return 0;
}
