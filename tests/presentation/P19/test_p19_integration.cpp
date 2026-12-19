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

} // namespace

int main() {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        TestP18ComputeInterop();
        TestP15GeometryTrailRibbonParity(alloc);
        TestCanvasComputeOutput2D(alloc);
    }
    ICHECK(heap.ActiveBytes() == 0u);
    if (gFailures != 0) {
        printf("P19 INTEGRATION TESTS FAILED: %d failure(s)\n", gFailures);
        return 1;
    }
    printf("P19 INTEGRATION TESTS PASSED (P15+P18+CanvasComputeOutput2D, 0 failures, 0 leaks)\n");
    return 0;
}
