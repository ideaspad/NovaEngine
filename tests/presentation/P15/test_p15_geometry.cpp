#include "geometry.hpp"
#include "tests/test_harness.hpp"

#include <cmath>
#include <cstdio>

namespace {

using namespace nova;
using namespace nova::render;
using namespace nova::render::geometry;
using namespace nova::test;

#define P15_CHECK(ctx, expr) (ctx).Check((expr), #expr, __FILE__, __LINE__)

[[nodiscard]] bool ApproxF(float a, float b, float eps = 1e-4f) noexcept {
    return std::fabs(a - b) <= eps;
}

[[nodiscard]] bool ApproxD(double a, double b, double eps = 1e-5) noexcept {
    return std::fabs(a - b) <= eps;
}

// ---- Test 1: DynamicMesh2D atomic set, partial range update, winding flip & GPU ref validation ----
void TestDynamicMeshAndPartialUpdates(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    DynamicMesh2D mesh;
    P15_CHECK(ctx, mesh.Initialize(ac).IsOk());

    // Initial quad: 4 vertices, 2 triangles.
    const Vertex2D initialVerts[4] = {
        {0.0f, 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f},
        {10.0f, 0.0f, 0xFFFFFFFFu, 1.0f, 0.0f},
        {10.0f, 5.0f, 0xFFFFFFFFu, 1.0f, 1.0f},
        {0.0f, 5.0f, 0xFFFFFFFFu, 0.0f, 1.0f},
    };
    const uint16_t initialIdx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    const SubMeshRange subMeshes[1] = {{0u, 6u, 0u, 0u}};

    // Empty vertex array is rejected (must use Clear() explicitly).
    GeometryRejectInfo reject{};
    P15_CHECK(ctx, mesh.SetMeshData(Span<const Vertex2D>{}, rhi::IndexFormat::Uint16,
                                    Span<const uint16_t>(initialIdx, 6u), Span<const uint32_t>{},
                                    Span<const SubMeshRange>(subMeshes, 1u), 1u, &reject)
                       .IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::EmptyGeometry);

    // Out-of-range material slot rejected.
    const SubMeshRange badMatSub[1] = {{0u, 6u, 2u, 0u}};
    P15_CHECK(ctx, mesh.SetMeshData(Span<const Vertex2D>(initialVerts, 4u), rhi::IndexFormat::Uint16,
                                    Span<const uint16_t>(initialIdx, 6u), Span<const uint32_t>{},
                                    Span<const SubMeshRange>(badMatSub, 1u), 2u, &reject)
                       .IsErr());

    // Valid set succeeds.
    P15_CHECK(ctx, mesh.SetMeshData(Span<const Vertex2D>(initialVerts, 4u), rhi::IndexFormat::Uint16,
                                    Span<const uint16_t>(initialIdx, 6u), Span<const uint32_t>{},
                                    Span<const SubMeshRange>(subMeshes, 1u), 2u, &reject)
                       .IsOk());
    P15_CHECK(ctx, mesh.ContentVersion() == 1u);
    P15_CHECK(ctx, mesh.MaxReferencedVertex() == 3u);
    P15_CHECK(ctx, ApproxF(mesh.LocalBounds().size.x, 10.0f));
    P15_CHECK(ctx, ApproxF(mesh.LocalBounds().size.y, 5.0f));
    P15_CHECK(ctx, mesh.SourceMeshBytes() == 4u * 20u + 6u * 2u);

    // Sequential partial patches: later patch overwrites earlier patch; AABB shrinks when extreme vertex moves inward.
    const Vertex2D patch1[1] = {{20.0f, 0.0f, 0xFF0000FFu, 1.0f, 0.0f}};
    const Vertex2D patch2[2] = {
        {6.0f, 0.0f, 0xFF00FF00u, 1.0f, 0.0f},
        {6.0f, 5.0f, 0xFF00FF00u, 1.0f, 1.0f},
    };
    const VertexRangePatch patches[2] = {
        {1u, Span<const Vertex2D>(patch1, 1u)},
        {1u, Span<const Vertex2D>(patch2, 2u)},
    };
    DynamicMeshUpdate upd{};
    upd.expectedSourceVersion = 1u;
    upd.vertexPatches = Span<const VertexRangePatch>(patches, 2u);
    P15_CHECK(ctx, mesh.ApplyPartialUpdate(upd, 2u, &reject).IsOk());
    P15_CHECK(ctx, mesh.ContentVersion() == 2u);
    P15_CHECK(ctx, ApproxF(mesh.Vertices()[1].x, 6.0f));
    P15_CHECK(ctx, mesh.Vertices()[1].colorRGBA == 0xFF00FF00u);
    P15_CHECK(ctx, ApproxF(mesh.LocalBounds().size.x, 6.0f));

    // Version mismatch or NaN patch atomically rejected, preserving version 2 and vertices!
    DynamicMeshUpdate badVer = upd;
    badVer.expectedSourceVersion = 1u;
    P15_CHECK(ctx, mesh.ApplyPartialUpdate(badVer, 2u, &reject).IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::VersionMismatch);
    P15_CHECK(ctx, mesh.ContentVersion() == 2u);

    const Vertex2D nanVert[1] = {{std::numeric_limits<float>::quiet_NaN(), 0.0f, 0xFFFFFFFFu, 0.0f, 0.0f}};
    const VertexRangePatch nanPatch[1] = {{0u, Span<const Vertex2D>(nanVert, 1u)}};
    DynamicMeshUpdate badNan{};
    badNan.expectedSourceVersion = 2u;
    badNan.vertexPatches = Span<const VertexRangePatch>(nanPatch, 1u);
    P15_CHECK(ctx, mesh.ApplyPartialUpdate(badNan, 2u, &reject).IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::NonFiniteValue);
    P15_CHECK(ctx, mesh.ContentVersion() == 2u);
    P15_CHECK(ctx, ApproxF(mesh.Vertices()[0].x, 0.0f));

    // Negative-determinant mirror transform flips triangle winding cleanly to preserve positive signed area.
    MemoryGeometrySink sink;
    P15_CHECK(ctx, sink.Initialize(ac).IsOk());
    GeometrySubmitMeta meta{};
    const Transform2D mirrorX = Transform2D::Scaling(Vec2(-1.0f, 1.0f));
    const Result<uint32_t> ext = mesh.ExtractToSink(sink, mirrorX, 1.0f, meta);
    P15_CHECK(ctx, ext.IsOk() && ext.Value() == 1u);
    P15_CHECK(ctx, sink.Indices16().Size() == 6u);
    const Vertex2D& tv0 = sink.Vertices()[sink.Indices16()[0]];
    const Vertex2D& tv1 = sink.Vertices()[sink.Indices16()[1]];
    const Vertex2D& tv2 = sink.Vertices()[sink.Indices16()[2]];
    const float signedArea2 = (tv1.x - tv0.x) * (tv2.y - tv0.y) - (tv1.y - tv0.y) * (tv2.x - tv0.x);
    P15_CHECK(ctx, signedArea2 > 29.0f && signedArea2 < 31.0f);
    P15_CHECK(ctx, ApproxF(tv0.x, 0.0f) && ApproxF(tv0.y, 0.0f));
    P15_CHECK(ctx, ApproxF(tv1.x, -6.0f) && ApproxF(tv1.y, 5.0f));
    P15_CHECK(ctx, ApproxF(tv2.x, -6.0f) && ApproxF(tv2.y, 0.0f));

    // External GPU mesh validation rejects missing barrier / stale device generation / OOB range.
    ExternalGpuMeshRef gpuRef{};
    gpuRef.vertexBuffer.value = 1u;
    gpuRef.indexBuffer.value = 2u;
    gpuRef.producerId = 7u;
    gpuRef.deviceGeneration = 3u;
    gpuRef.vertexStrideBytes = 20u;
    gpuRef.vertexBufferSizeBytes = 200u;
    gpuRef.vertexCount = 4u;
    gpuRef.indexFormat = rhi::IndexFormat::Uint16;
    gpuRef.indexBufferSizeBytes = 12u;
    gpuRef.indexCount = 6u;
    gpuRef.barrierReady = false;
    P15_CHECK(ctx, ValidateExternalGpuMeshRef(gpuRef, 3u, &reject).IsErr());
    gpuRef.barrierReady = true;
    P15_CHECK(ctx, ValidateExternalGpuMeshRef(gpuRef, 4u, &reject).IsErr()); // stale device gen
    P15_CHECK(ctx, ValidateExternalGpuMeshRef(gpuRef, 3u, &reject).IsOk());

    mesh.Clear();
    P15_CHECK(ctx, mesh.IsEmpty());
    sink.ResetFrame();
}

// ---- Test 2: Trail equidistant hand-computed sample (§3.1) ----
void TestTrailEquidistantHandSample(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // Use integer millisecond ticks (exact in double): spacing=2, life=500ms (0.5s).
    // t=0: x=0 -> (0, 0), carry=0
    // t=300: x=3 -> records (2, 200), carry=1
    // t=700: x=7 -> 0 & 2 expire (700-0>=500, 700-200>=500); appends (4, 400) & (6, 600), carry=1
    // stop emitting:
    // t=900: (4, 400) expires -> only (6, 600) remains -> 0 mesh segments
    // t=1100: (6, 600) expires -> empty!
    TrailConfig cfg{};
    cfg.samplingMode = TrailSamplingMode::Equidistant;
    cfg.overflowPolicy = TrailOverflowPolicy::StrictReject;
    cfg.spacing = 2.0;
    cfg.pointLifetime = 500.0;
    cfg.maxPoints = 16u;
    cfg.maxSubstepsPerStep = 16u;

    TrailHistory2D trail;
    P15_CHECK(ctx, trail.Initialize(ac, cfg, 1u, 1u).IsOk());

    P15_CHECK(ctx, trail.StepSample(1u, 0.0, Vec2(0.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 1u);
    P15_CHECK(ctx, ApproxF(trail.PointAt(0u).posA.x, 0.0f));
    P15_CHECK(ctx, ApproxD(trail.CarryDistance(), 0.0));

    P15_CHECK(ctx, trail.StepSample(2u, 300.0, Vec2(3.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 2u);
    P15_CHECK(ctx, ApproxF(trail.PointAt(1u).posA.x, 2.0f));
    P15_CHECK(ctx, ApproxD(trail.PointAt(1u).bornTime, 200.0));
    P15_CHECK(ctx, ApproxD(trail.CarryDistance(), 1.0));

    // Pause freezes aging and ignores samples.
    trail.SetPaused(true);
    P15_CHECK(ctx, trail.StepSample(3u, 5000.0, Vec2(999.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 2u);
    P15_CHECK(ctx, ApproxD(trail.LastTime(), 300.0));
    trail.SetPaused(false);

    // Resume at t=700, x=7 -> 0 and 2 both expire at exact boundary; 4@400 and 6@600 written!
    P15_CHECK(ctx, trail.StepSample(4u, 700.0, Vec2(7.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 2u);
    P15_CHECK(ctx, ApproxF(trail.PointAt(0u).posA.x, 4.0f));
    P15_CHECK(ctx, ApproxD(trail.PointAt(0u).bornTime, 400.0));
    P15_CHECK(ctx, ApproxF(trail.PointAt(1u).posA.x, 6.0f));
    P15_CHECK(ctx, ApproxD(trail.PointAt(1u).bornTime, 600.0));
    P15_CHECK(ctx, ApproxD(trail.CarryDistance(), 1.0));

    // Stop emission -> tail ages out step by step.
    trail.SetEmitting(false);
    P15_CHECK(ctx, trail.StepSample(5u, 900.0, Vec2(10.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 1u);
    P15_CHECK(ctx, ApproxF(trail.PointAt(0u).posA.x, 6.0f));

    // Single surviving point yields 0 triangles on extraction.
    MemoryGeometrySink sink;
    P15_CHECK(ctx, sink.Initialize(ac).IsOk());
    StripStyle style{};
    GeometrySubmitMeta meta{};
    const Result<StripExtractionStats> extOne =
        trail.ExtractToSink(sink, 900.0, style, Transform2D::Identity(), Transform2D::Identity(), 1.0f, meta);
    P15_CHECK(ctx, extOne.IsOk() && extOne.Value().batchCount == 0u);

    P15_CHECK(ctx, trail.StepSample(6u, 1100.0, Vec2(12.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.IsEmpty());
}

// ---- Test 3: V07 Single-sample multi-viewport extraction, detach, local parent detach & slot reuse ----
void TestTrailMultiViewportDetachAndSlotReuse(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // P00 Node 40 trail parameters: capacity=32, spacing=1, life=0.125s, width=2, 120Hz.
    TrailConfig cfg{};
    cfg.space = CoordinateSpace2D::Local;
    cfg.samplingMode = TrailSamplingMode::Equidistant;
    cfg.overflowPolicy = TrailOverflowPolicy::StrictReject;
    cfg.spacing = 1.0;
    cfg.pointLifetime = 0.125;
    cfg.maxPoints = 32u;
    cfg.maxSubstepsPerStep = 8u;

    TrailHistory2D trail;
    P15_CHECK(ctx, trail.Initialize(ac, cfg, 7u, 1u).IsOk());

    // Step 5 frames; duplicate stepSeq=2 must be deduplicated cleanly!
    P15_CHECK(ctx, trail.StepSample(1u, 0.0, Vec2(0.0f, 0.0f)).IsOk());
    P15_CHECK(ctx, trail.StepSample(2u, 0.01, Vec2(2.0f, 0.0f)).IsOk());
    const uint64_t countAfterStep2 = trail.SampleCount();
    P15_CHECK(ctx, trail.StepSample(2u, 0.01, Vec2(99.0f, 0.0f)).IsOk()); // dedup
    P15_CHECK(ctx, trail.SampleCount() == countAfterStep2);
    P15_CHECK(ctx, trail.PointCount() == 3u); // 0, 1, 2

    // Detach from local parent: singular matrix rejected when exact appearance required.
    GeometryRejectInfo reject{};
    const Transform2D singular(0.0f, 0.0f, 10.0f, 0.0f, 0.0f, 20.0f);
    P15_CHECK(ctx, trail.DetachFromLocalParent(singular, true, &reject).IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::SingularTransform);
    P15_CHECK(ctx, trail.Config().space == CoordinateSpace2D::Local);

    // Valid world transform converts entire history + width reference into world space.
    const Transform2D parentWorld(2.0f, 0.0f, 100.0f, 0.0f, 2.0f, 50.0f);
    P15_CHECK(ctx, trail.DetachFromLocalParent(parentWorld, true, &reject).IsOk());
    P15_CHECK(ctx, trail.Config().space == CoordinateSpace2D::World);
    P15_CHECK(ctx, ApproxF(trail.PointAt(0u).posA.x, 100.0f));
    P15_CHECK(ctx, ApproxF(trail.PointAt(0u).posA.y, 50.0f));
    P15_CHECK(ctx, ApproxD(trail.WidthScaleFactor(), 2.0));

    // Explicit teleport detach: old segment and new segment must NOT bridge triangles!
    trail.Detach();
    P15_CHECK(ctx, trail.StepSample(3u, 0.02, Vec2(500.0f, 500.0f)).IsOk());
    P15_CHECK(ctx, trail.StepSample(4u, 0.03, Vec2(502.0f, 500.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 6u);
    P15_CHECK(ctx, trail.PointAt(3u).breakBefore == true);

    // Single-sample multi-viewport extraction (main camera + half-size offscreen target):
    // Swapping extraction order must produce identical outputs and NEVER mutate sampleCount or pointCount!
    const uint64_t samplesBefore = trail.SampleCount();
    const uint32_t ptsBefore = trail.PointCount();
    StripStyle style{};
    style.widthStart = 2.0f;
    style.widthEnd = 2.0f;
    GeometrySubmitMeta meta{};
    TrailTempHeadSample tempHead{};
    tempHead.enabled = true;
    tempHead.posA = Vec2(503.0f, 500.0f);
    tempHead.time = 0.035;

    const Transform2D mainCam = Transform2D::Identity();
    const Transform2D halfRT = Transform2D::Scaling(Vec2(0.5f, 0.5f));

    MemoryGeometrySink sinkMainA, sinkHalfA, sinkMainB, sinkHalfB;
    P15_CHECK(ctx, sinkMainA.Initialize(ac).IsOk());
    P15_CHECK(ctx, sinkHalfA.Initialize(ac).IsOk());
    P15_CHECK(ctx, sinkMainB.Initialize(ac).IsOk());
    P15_CHECK(ctx, sinkHalfB.Initialize(ac).IsOk());

    // Order A: Main then Half
    P15_CHECK(ctx, trail.ExtractToSink(sinkMainA, 0.035, style, Transform2D::Identity(), mainCam, 1.0f, meta,
                                       GeometryBatchLimits{}, &tempHead)
                       .IsOk());
    P15_CHECK(ctx, trail.ExtractToSink(sinkHalfA, 0.035, style, Transform2D::Identity(), halfRT, 1.0f, meta,
                                       GeometryBatchLimits{}, &tempHead)
                       .IsOk());
    // Order B: Half then Main
    P15_CHECK(ctx, trail.ExtractToSink(sinkHalfB, 0.035, style, Transform2D::Identity(), halfRT, 1.0f, meta,
                                       GeometryBatchLimits{}, &tempHead)
                       .IsOk());
    P15_CHECK(ctx, trail.ExtractToSink(sinkMainB, 0.035, style, Transform2D::Identity(), mainCam, 1.0f, meta,
                                       GeometryBatchLimits{}, &tempHead)
                       .IsOk());

    P15_CHECK(ctx, trail.SampleCount() == samplesBefore);
    P15_CHECK(ctx, trail.PointCount() == ptsBefore); // temp head was NOT written back!
    P15_CHECK(ctx, sinkMainA.Vertices().Size() == sinkMainB.Vertices().Size());
    P15_CHECK(ctx, sinkHalfA.Vertices().Size() == sinkHalfB.Vertices().Size());
    // 2 disconnected runs: run 1 has 3 sections (2 quads = 12 indices), run 2 has 4 sections incl tempHead (3 quads = 18 indices) -> 30 indices total (NO bridging quad!).
    P15_CHECK(ctx, sinkMainA.Indices16().Size() == 30u);

    // Exceeding maxSubstepsPerStep under StrictReject rolls back atomically without advancing ring/stepSeq!
    const double carryBeforeFail = trail.CarryDistance();
    P15_CHECK(ctx, trail.StepSample(5u, 0.04, Vec2(600.0f, 500.0f), Vec2{}, 0xFFFFFFFFu, false, 0.0f, 0u, &reject)
                       .IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::QuotaExceeded);
    P15_CHECK(ctx, trail.PointCount() == ptsBefore);
    P15_CHECK(ctx, trail.LastStepSeq() == 4u);
    P15_CHECK(ctx, ApproxD(trail.CarryDistance(), carryBeforeFail));

    // Slot reuse with new generation: old tail is cleared; first point of new occupant NEVER links to old tail!
    trail.ReuseSlot(2u);
    P15_CHECK(ctx, trail.InstanceGeneration() == 2u);
    P15_CHECK(ctx, trail.IsEmpty());
    P15_CHECK(ctx, trail.StepSample(1u, 10.0, Vec2(-50.0f, -50.0f)).IsOk());
    P15_CHECK(ctx, trail.PointCount() == 1u);
    P15_CHECK(ctx, ApproxF(trail.PointAt(0u).posA.x, -50.0f));
    MemoryGeometrySink sinkReused;
    P15_CHECK(ctx, sinkReused.Initialize(ac).IsOk());
    const Result<StripExtractionStats> extReused =
        trail.ExtractToSink(sinkReused, 10.0, style, Transform2D::Identity(), mainCam, 1.0f, meta);
    P15_CHECK(ctx, extReused.IsOk() && extReused.Value().batchCount == 0u); // 1 point -> no cross-link!
}

// ---- Test 4: Particle Ribbon grouping & slot reuse isolation (§3.2) ----
void TestParticleRibbonGrouping(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // Alternating A1, B1, A2, B2 in scrambled input order + recycled slot A1 with new birthSeq=100!
    const ParticleRibbonSample samples[5] = {
        // emitterGen=1, ribbonId=0, parentBirthSeq=10 (A), birthSeq=1
        {1u, 0u, 10u, 1u, 1u, Vec2(0.0f, 0.0f), 2.0f, 0xFF0000FFu, 0.1f, 1.0f, true},
        // parentBirthSeq=20 (B), birthSeq=2
        {1u, 0u, 20u, 2u, 2u, Vec2(0.0f, 100.0f), 2.0f, 0xFF00FF00u, 0.1f, 1.0f, true},
        // parentBirthSeq=10 (A), birthSeq=3
        {1u, 0u, 10u, 3u, 3u, Vec2(10.0f, 0.0f), 2.0f, 0xFF0000FFu, 0.1f, 1.0f, true},
        // parentBirthSeq=20 (B), birthSeq=4
        {1u, 0u, 20u, 4u, 4u, Vec2(10.0f, 100.0f), 2.0f, 0xFF00FF00u, 0.1f, 1.0f, true},
        // Slot reused with NEW parentBirthSeq=30 (A1's old slot), birthSeq=5 -> solitary point, MUST NOT link to A2!
        {1u, 0u, 30u, 5u, 5u, Vec2(500.0f, 500.0f), 2.0f, 0xFFFF0000u, 0.0f, 1.0f, true},
    };

    MemoryGeometrySink sink;
    P15_CHECK(ctx, sink.Initialize(ac).IsOk());
    RibbonGroupingOptions grp{};
    grp.isolateByParentBirthSeq = true;
    StripStyle style{};
    style.widthStart = 2.0f;
    style.widthEnd = 2.0f;
    GeometrySubmitMeta meta{};

    const Result<StripExtractionStats> res = StripMeshGenerator2D::ExtractParticleRibbons(
        ac, sink, Span<const ParticleRibbonSample>(samples, 5u), grp, style, Transform2D::Identity(),
        Transform2D::Identity(), 1.0f, meta);
    P15_CHECK(ctx, res.IsOk());
    // Exactly 2 segments: A1-A2 (4 verts, 6 indices) and B1-B2 (4 verts, 6 indices) -> 8 verts, 12 indices.
    P15_CHECK(ctx, res.Value().totalVertices == 8u);
    P15_CHECK(ctx, res.Value().totalIndices == 12u);
    // Bounds must NOT include (500, 500) from the solitary reused slot!
    P15_CHECK(ctx, res.Value().bounds.End().x < 20.0f);
    P15_CHECK(ctx, res.Value().bounds.End().y < 105.0f);
}

// ---- Test 5: Right-angle join hand-computed sample (§4.1), Beam, Dual-Edge crossover & Simplify ----
void TestStripJoinsUvsBeamAndDualEdge(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // §4.1 Right-angle sample: (0,0), (3,0), (3,4), width=2 (h=1).
    const PolylinePoint pts[3] = {
        {Vec2(0.0f, 0.0f)},
        {Vec2(3.0f, 0.0f)},
        {Vec2(3.0f, 4.0f)},
    };
    GeometrySubmitMeta meta{};

    // Case A: miterLimit=2 -> corner miter points at (2, 1) and (4, -1), Stretch U = 0, 3/7, 1.
    {
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        style.widthStart = 2.0f;
        style.widthEnd = 2.0f;
        style.joinStyle = StripJoinStyle::Miter;
        style.miterLimit = 2.0f;
        style.uvMode = StripUvMode::Stretch;

        const Result<StripExtractionStats> r = StripMeshGenerator2D::ExtractPolyline(
            ac, sink, Span<const PolylinePoint>(pts, 3u), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f,
            meta);
        P15_CHECK(ctx, r.IsOk());
        P15_CHECK(ctx, sink.Vertices().Size() == 6u);
        P15_CHECK(ctx, sink.Indices16().Size() == 12u);
        // Middle cross-section vertices [2] (+n) and [3] (-n):
        P15_CHECK(ctx, ApproxF(sink.Vertices()[2].x, 2.0f) && ApproxF(sink.Vertices()[2].y, 1.0f));
        P15_CHECK(ctx, ApproxF(sink.Vertices()[3].x, 4.0f) && ApproxF(sink.Vertices()[3].y, -1.0f));
        P15_CHECK(ctx, ApproxF(sink.Vertices()[0].u, 0.0f));
        P15_CHECK(ctx, ApproxF(sink.Vertices()[2].u, 3.0f / 7.0f));
        P15_CHECK(ctx, ApproxF(sink.Vertices()[4].u, 1.0f));
        P15_CHECK(ctx, ApproxF(sink.Vertices()[2].v, 0.0f) && ApproxF(sink.Vertices()[3].v, 1.0f));
    }

    // Case B: miterLimit=1.2 -> bevel outer corner at (3, -1) and (4, 0); Tile period 2 -> U = 0, 1.5, 3.5!
    {
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        style.widthStart = 2.0f;
        style.widthEnd = 2.0f;
        style.joinStyle = StripJoinStyle::Miter;
        style.miterLimit = 1.2f;
        style.uvMode = StripUvMode::Tile;
        style.tilePeriod = 2.0f;

        const Result<StripExtractionStats> r = StripMeshGenerator2D::ExtractPolyline(
            ac, sink, Span<const PolylinePoint>(pts, 3u), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f,
            meta);
        P15_CHECK(ctx, r.IsOk());
        bool found3Neg1 = false;
        bool found4Zero = false;
        bool foundInner2One = false;
        bool foundU15 = false;
        bool foundU35 = false;
        for (size_t i = 0u; i < sink.Vertices().Size(); ++i) {
            const Vertex2D& v = sink.Vertices()[i];
            if (ApproxF(v.x, 3.0f) && ApproxF(v.y, -1.0f)) found3Neg1 = true;
            if (ApproxF(v.x, 4.0f) && ApproxF(v.y, 0.0f)) found4Zero = true;
            if (ApproxF(v.x, 2.0f) && ApproxF(v.y, 1.0f)) foundInner2One = true;
            if (ApproxF(v.u, 1.5f)) foundU15 = true;
            if (ApproxF(v.u, 3.5f)) foundU35 = true;
        }
        P15_CHECK(ctx, found3Neg1 && found4Zero && foundInner2One);
        P15_CHECK(ctx, foundU15 && foundU35);
    }

    // Beam: invalid anchor immediately hides output (0 segments).
    {
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        const Result<StripExtractionStats> hidden = StripMeshGenerator2D::ExtractBeam(
            ac, sink, Vec2(0.0f, 0.0f), true, Vec2(10.0f, 0.0f), false, style, Transform2D::Identity(),
            Transform2D::Identity(), 1.0f, meta);
        P15_CHECK(ctx, hidden.IsOk() && hidden.Value().batchCount == 0u);
    }

    // Dual-edge crossover detection splits strip instead of producing twisted bowtie quad.
    {
        const DualEdgePoint sword[4] = {
            {Vec2(0.0f, 0.0f), Vec2(0.0f, 2.0f)},
            {Vec2(2.0f, 0.0f), Vec2(2.0f, 2.0f)},
            // Flipped / crossed!
            {Vec2(4.0f, 2.0f), Vec2(4.0f, 0.0f)},
            {Vec2(6.0f, 2.0f), Vec2(6.0f, 0.0f)},
        };
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        const Result<StripExtractionStats> r = StripMeshGenerator2D::ExtractDualEdgeStrip(
            ac, sink, Span<const DualEdgePoint>(sword, 4u), style, Transform2D::Identity(), Transform2D::Identity(),
            1.0f, meta);
        P15_CHECK(ctx, r.IsOk());
        // Two separate quads (0->1 and 2->3) = 8 verts, 12 indices (crossed 1->2 dropped!).
        P15_CHECK(ctx, r.Value().totalVertices == 8u);
        P15_CHECK(ctx, r.Value().totalIndices == 12u);
    }

    // Polyline simplification preserves keypoints!
    {
        const PolylinePoint dense[5] = {
            {Vec2(0.0f, 0.0f)},
            {Vec2(2.5f, 0.01f)},
            {Vec2(5.0f, 0.01f), 1.0f, 0xFFFFFFFFu, false, true, false}, // explicit keypoint!
            {Vec2(7.5f, 0.01f)},
            {Vec2(10.0f, 0.0f)},
        };
        Array<PolylinePoint> simplified(ac);
        P15_CHECK(ctx, StripMeshGenerator2D::SimplifyPolyline(ac, Span<const PolylinePoint>(dense, 5u), 0.1f,
                                                              simplified)
                           .IsOk());
        P15_CHECK(ctx, simplified.Size() == 3u);
        P15_CHECK(ctx, ApproxF(simplified[1].position.x, 5.0f));
    }

    // TargetPixels width space rejects singular projection cleanly.
    {
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        style.widthSpace = StripWidthSpace::TargetPixels;
        const Transform2D singular(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        GeometryRejectInfo reject{};
        P15_CHECK(ctx, StripMeshGenerator2D::ExtractPolyline(ac, sink, Span<const PolylinePoint>(pts, 3u), style,
                                                             Transform2D::Identity(), singular, 1.0f, meta,
                                                             GeometryBatchLimits{}, &reject)
                           .IsErr());
        P15_CHECK(ctx, reject.kind == GeometryRejectKind::SingularTransform);
    }

    // Closed polyline (square) connects first/last with no caps and duplicates UV seam cleanly.
    {
        const PolylinePoint sq[4] = {
            {Vec2(0.0f, 0.0f)},
            {Vec2(10.0f, 0.0f)},
            {Vec2(10.0f, 10.0f)},
            {Vec2(0.0f, 10.0f)},
        };
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        style.widthStart = 2.0f;
        style.widthEnd = 2.0f;
        style.closed = true;
        style.capStyle = StripCapStyle::Round; // must be ignored on closed loop!
        style.joinStyle = StripJoinStyle::Round;
        const Result<StripExtractionStats> r = StripMeshGenerator2D::ExtractPolyline(
            ac, sink, Span<const PolylinePoint>(sq, 4u), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f,
            meta);
        P15_CHECK(ctx, r.IsOk() && r.Value().totalIndices >= 24u);
    }

    // Near-180 degree foldback breaks cleanly without infinite miter spike.
    {
        const PolylinePoint fold[3] = {
            {Vec2(0.0f, 0.0f)},
            {Vec2(10.0f, 0.0f)},
            {Vec2(0.0f, 0.0001f)},
        };
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        StripStyle style{};
        style.widthStart = 2.0f;
        style.widthEnd = 2.0f;
        style.joinStyle = StripJoinStyle::Miter;
        const Result<StripExtractionStats> r = StripMeshGenerator2D::ExtractPolyline(
            ac, sink, Span<const PolylinePoint>(fold, 3u), style, Transform2D::Identity(), Transform2D::Identity(),
            1.0f, meta);
        P15_CHECK(ctx, r.IsOk());
        for (size_t i = 0u; i < sink.Vertices().Size(); ++i) {
            P15_CHECK(ctx, IsFiniteVertex2D(sink.Vertices()[i]));
            P15_CHECK(ctx, sink.Vertices()[i].x >= -2.0f && sink.Vertices()[i].x <= 12.0f);
        }
    }
}

// ---- Test 6: V07 Cross-index-limit tiled polyline (32,768 sections -> 65,538 verts, 1,703,964 B) & atomic reject ----
void TestCrossIndexLimitAndAtomicCapacity(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // Exact §6.1 geometry.md sample:
    // 32,768 cross-sections -> batch 0 takes 32,767 sections (65,534 verts, 196,596 indices),
    // batch 1 duplicates section 32,767 and appends section 32,768 (4 verts, 6 indices).
    // Total: 65,538 verts, 196,602 uint16 indices, 1,703,964 bytes!
    constexpr uint32_t kSections = 32768u;
    Array<PolylinePoint> longLine(ac);
    P15_CHECK(ctx, longLine.Reserve(kSections));
    for (uint32_t i = 0u; i < kSections; ++i) {
        PolylinePoint pp{};
        pp.position = Vec2(static_cast<float>(i), 0.0f);
        pp.colorRGBA = LerpRGBA8(0xFF0000FFu, 0xFF00FF00u, static_cast<float>(i) / static_cast<float>(kSections - 1u));
        pp.hasExplicitColor = true;
        (void)longLine.TryPushBack(pp);
    }

    StripStyle style{};
    style.widthStart = 2.0f;
    style.widthEnd = 2.0f;
    style.uvMode = StripUvMode::Tile;
    style.tilePeriod = 4.0f;
    GeometrySubmitMeta meta{};

    // 1. Inject budget of 65,536 vertices (40 bytes short of 65,538 verts!) -> MUST fail atomically BEFORE batch 0!
    MemoryGeometrySink tightSink;
    MemoryGeometrySink::Budget tightBudget{};
    tightBudget.maxVertices = 65536u;
    tightBudget.maxIndices16 = 200000u;
    tightBudget.maxPayloadBytes = 65536ull * 20ull + 196602ull * 2ull; // exact 40 B short!
    P15_CHECK(ctx, tightSink.Initialize(ac, tightBudget).IsOk());

    GeometryRejectInfo reject{};
    const Result<StripExtractionStats> failed = StripMeshGenerator2D::ExtractPolyline(
        ac, tightSink, longLine.AsSpan(), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f, meta,
        GeometryBatchLimits{}, &reject);
    P15_CHECK(ctx, failed.IsErr());
    P15_CHECK(ctx, failed.GetError().code == ErrorCode::OutOfCapacity);
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::CapacityExceeded);
    P15_CHECK(ctx, reject.requiredCount == 65538u);
    P15_CHECK(ctx, reject.availableCount == 65536u);
    P15_CHECK(ctx, reject.requiredBytes == 1703964u);
    P15_CHECK(ctx, reject.requiredBytes - reject.availableBytes == 40u);
    // ZERO partial submission!
    P15_CHECK(ctx, tightSink.Segments().IsEmpty());
    P15_CHECK(ctx, tightSink.Vertices().IsEmpty());
    P15_CHECK(ctx, tightSink.Indices16().IsEmpty());

    // 2. Retry with sufficient budget -> succeeds with exact 2 batches, continuous UV & color across seam!
    MemoryGeometrySink::Budget goodBudget = tightBudget;
    goodBudget.maxVertices = 65538u;
    goodBudget.maxPayloadBytes = 1703964u;
    tightSink.SetBudget(goodBudget);

    const Result<StripExtractionStats> ok = StripMeshGenerator2D::ExtractPolyline(
        ac, tightSink, longLine.AsSpan(), style, Transform2D::Identity(), Transform2D::Identity(), 1.0f, meta,
        GeometryBatchLimits{}, &reject);
    P15_CHECK(ctx, ok.IsOk());
    P15_CHECK(ctx, ok.Value().batchCount == 2u);
    P15_CHECK(ctx, ok.Value().totalVertices == 65538u);
    P15_CHECK(ctx, ok.Value().totalIndices == 196602u);
    P15_CHECK(ctx, ok.Value().totalPayloadBytes == 1703964u);
    P15_CHECK(ctx, tightSink.Segments().Size() == 2u);
    P15_CHECK(ctx, tightSink.Segments()[0].vertexCount == 65534u);
    P15_CHECK(ctx, tightSink.Segments()[1].vertexCount == 4u);

    // Verify exact UV & color continuity at the batch seam (last pair of batch 0 == first pair of batch 1).
    const Vertex2D& b0EndL = tightSink.Vertices()[65532u];
    const Vertex2D& b0EndR = tightSink.Vertices()[65533u];
    const Vertex2D& b1StartL = tightSink.Vertices()[65534u];
    const Vertex2D& b1StartR = tightSink.Vertices()[65535u];
    P15_CHECK(ctx, ApproxF(b0EndL.x, b1StartL.x) && ApproxF(b0EndL.y, b1StartL.y));
    P15_CHECK(ctx, ApproxF(b0EndL.u, b1StartL.u) && ApproxF(b0EndL.v, b1StartL.v));
    P15_CHECK(ctx, b0EndL.colorRGBA == b1StartL.colorRGBA);
    P15_CHECK(ctx, ApproxF(b0EndR.u, b1StartR.u) && b0EndR.colorRGBA == b1StartR.colorRGBA);
}

// ---- Test 7: V14 5-point concave polygon ear-clipping, reversal, mirror & bow-tie rejection ----
void TestConcaveEarClippingAndBowTieReject(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // Exact §5.3 & P00 coordinates_and_colorspace.json V14 vector:
    // A(0,0), B(4,0), C(4,4), D(2,2), E(0,4) -> triangles BCD(1,2,3), ABD(0,1,3), ADE(0,3,4), areas 4,4,4, total 12.
    const Vec2 concave[5] = {
        Vec2(0.0f, 0.0f),
        Vec2(4.0f, 0.0f),
        Vec2(4.0f, 4.0f),
        Vec2(2.0f, 2.0f),
        Vec2(0.0f, 4.0f),
    };
    Array<Vec2> cleaned(ac);
    Array<uint32_t> indices(ac);
    TriangulationStats stats{};
    GeometryRejectInfo reject{};

    P15_CHECK(ctx, GeometryTessellator2D::TriangulateSimplePolygon(
                       ac, Span<const Vec2>(concave, 5u), TriangulationOptions{}, cleaned, indices, &stats, &reject)
                       .IsOk());
    P15_CHECK(ctx, cleaned.Size() == 5u);
    P15_CHECK(ctx, stats.triangleCount == 3u);
    P15_CHECK(ctx, indices.Size() == 9u);
    P15_CHECK(ctx, ApproxD(stats.originalArea, 12.0));
    P15_CHECK(ctx, ApproxD(stats.triangulatedArea, 12.0));
    // Exact ear order: (1,2,3), (0,1,3), (0,3,4).
    P15_CHECK(ctx, indices[0] == 1u && indices[1] == 2u && indices[2] == 3u);
    P15_CHECK(ctx, indices[3] == 0u && indices[4] == 1u && indices[5] == 3u);
    P15_CHECK(ctx, indices[6] == 0u && indices[7] == 3u && indices[8] == 4u);

    // Reversed input -> still 3 triangles, area 12!
    const Vec2 reversed[5] = {concave[0], concave[4], concave[3], concave[2], concave[1]};
    P15_CHECK(ctx, GeometryTessellator2D::TriangulateSimplePolygon(
                       ac, Span<const Vec2>(reversed, 5u), TriangulationOptions{}, cleaned, indices, &stats, &reject)
                       .IsOk());
    P15_CHECK(ctx, stats.triangleCount == 3u);
    P15_CHECK(ctx, stats.inputWasReversed == true);
    P15_CHECK(ctx, ApproxD(stats.triangulatedArea, 12.0));

    // Axis-swapped mirror -> 3 triangles, area 12, mirror-consistent coverage!
    Vec2 mirrored[5];
    for (int i = 0; i < 5; ++i) {
        mirrored[i] = Vec2(concave[i].y, concave[i].x);
    }
    P15_CHECK(ctx, GeometryTessellator2D::TriangulateSimplePolygon(
                       ac, Span<const Vec2>(mirrored, 5u), TriangulationOptions{}, cleaned, indices, &stats, &reject)
                       .IsOk());
    P15_CHECK(ctx, stats.triangleCount == 3u);
    P15_CHECK(ctx, ApproxD(stats.triangulatedArea, 12.0));

    // Bow-tie (self-intersecting) -> REJECTED atomically, then valid submission recovers cleanly!
    const Vec2 bowtie[4] = {
        Vec2(0.0f, 0.0f),
        Vec2(4.0f, 4.0f),
        Vec2(4.0f, 0.0f),
        Vec2(0.0f, 4.0f),
    };
    Painter2D painter;
    P15_CHECK(ctx, painter.Initialize(ac).IsOk());
    MemoryGeometrySink sink;
    P15_CHECK(ctx, sink.Initialize(ac).IsOk());
    FillStyle2D fill{};
    GeometrySubmitMeta meta{};

    P15_CHECK(ctx, painter.DrawPolygon(Span<const Vec2>(bowtie, 4u), fill).IsOk());
    P15_CHECK(ctx, painter.Submit(sink, meta, GeometryBatchLimits{}, &reject).IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::SelfIntersecting);
    P15_CHECK(ctx, sink.Segments().IsEmpty());

    // Cancel failed packet and submit valid 5-pt concave -> succeeds!
    painter.Cancel();
    P15_CHECK(ctx, painter.DrawPolygon(Span<const Vec2>(concave, 5u), fill).IsOk());
    const Result<PainterStats> recOk = painter.Submit(sink, meta, GeometryBatchLimits{}, &reject);
    P15_CHECK(ctx, recOk.IsOk());
    P15_CHECK(ctx, recOk.Value().totalVertices == 5u);
    P15_CHECK(ctx, recOk.Value().totalIndices == 9u);

    // Over-quota self-intersection check -> atomic QuotaExceeded rejection!
    TriangulationOptions tinyQuota{};
    tinyQuota.maxIntersectionTests = 1u;
    P15_CHECK(ctx, GeometryTessellator2D::TriangulateSimplePolygon(
                       ac, Span<const Vec2>(concave, 5u), tinyQuota, cleaned, indices, &stats, &reject)
                       .IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::QuotaExceeded);

    // Self-touching vertex on non-adjacent edge -> rejected atomically!
    const Vec2 selfTouch[5] = {
        Vec2(0.0f, 0.0f),
        Vec2(4.0f, 0.0f),
        Vec2(4.0f, 4.0f),
        Vec2(2.0f, 0.0f), // touches edge AB!
        Vec2(0.0f, 4.0f),
    };
    P15_CHECK(ctx, GeometryTessellator2D::TriangulateSimplePolygon(
                       ac, Span<const Vec2>(selfTouch, 5u), TriangulationOptions{}, cleaned, indices, &stats, &reject)
                       .IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::SelfIntersecting);

    // 180-degree overlapping foldback edge -> rejected!
    const Vec2 foldback[4] = {
        Vec2(0.0f, 0.0f),
        Vec2(4.0f, 0.0f),
        Vec2(2.0f, 0.0f),
        Vec2(0.0f, 4.0f),
    };
    P15_CHECK(ctx, GeometryTessellator2D::TriangulateSimplePolygon(
                       ac, Span<const Vec2>(foldback, 4u), TriangulationOptions{}, cleaned, indices, &stats, &reject)
                       .IsErr());
    P15_CHECK(ctx, reject.kind == GeometryRejectKind::SelfIntersecting);
}

// ---- Test 8: V14 Arc/Sector/Ring/RoundedRect/GradientRect, High-DPI vs Half-Size & Cubic S-curve ----
void TestPainterPrimitivesSubdivisionAndGradients(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // §5.2 exact arc subdivision checks:
    // R=100 px, eps=0.25 px -> 45 segments, max sagitta ~0.244 px.
    // Half-size target (scale 0.5 -> R=50 px), eps=0.25 px -> 32 segments, max sagitta ~0.241 px.
    double sag100 = 0.0;
    const Result<uint32_t> n100 = GeometryTessellator2D::ComputeArcSegments(
        100.0, kTwoPiD, Transform2D::Identity(), 0.25, 512u, &sag100);
    P15_CHECK(ctx, n100.IsOk() && n100.Value() == 45u);
    P15_CHECK(ctx, ApproxD(sag100, 0.2436, 0.002));

    double sag50 = 0.0;
    const Result<uint32_t> n50 = GeometryTessellator2D::ComputeArcSegments(
        100.0, kTwoPiD, Transform2D::Scaling(Vec2(0.5f, 0.5f)), 0.25, 512u, &sag50);
    P15_CHECK(ctx, n50.IsOk() && n50.Value() == 32u);
    P15_CHECK(ctx, ApproxD(sag50, 0.2408, 0.002));

    // §5.2 flat cubic S-curve counterexample: x=(0, 9, 1, 10), y=0 -> D=0, E=16 -> MUST subdivide!
    Array<Vec2> bezPts(ac);
    uint32_t quota = 1024u;
    uint32_t splits = 0u;
    P15_CHECK(ctx, GeometryTessellator2D::TessellateCubicBezier(
                       ac, Vec2(0.0f, 0.0f), Vec2(9.0f, 0.0f), Vec2(1.0f, 0.0f), Vec2(10.0f, 0.0f),
                       Transform2D::Identity(), 0.25, 12u, 256u, quota, bezPts, &splits)
                       .IsOk());
    P15_CHECK(ctx, splits > 0u);
    P15_CHECK(ctx, bezPts.Size() > 1u);

    // Coarser tolerance fallback tier when primary tier hits maxArcSegments limit.
    {
        Painter2D painter;
        TessellationBudget budget{};
        budget.primaryTolerancePx = 0.25f;
        budget.fallbackTolerancePx = 1.0f;
        budget.allowFallbackTier = true;
        budget.maxArcSegments = 30u; // R=100 needs 45 at 0.25px (fails), 23 at 1.0px (succeeds!)
        P15_CHECK(ctx, painter.Initialize(ac, budget).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        P15_CHECK(ctx, painter.DrawCircle(Vec2(0.0f, 0.0f), 100.0f, FillStyle2D{}).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        P15_CHECK(ctx, st.IsOk());
        P15_CHECK(ctx, st.Value().actualToleranceTier == 1u);
    }

    // §5.1 Warning zone example: Sector center (10,20), R=40, start=0, sweep=pi/2 -> endpoints (50,20) & (10,60).
    {
        Painter2D painter;
        P15_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());

        P15_CHECK(ctx, painter.DrawSector(Vec2(10.0f, 20.0f), 40.0f, 0.0f, kHalfPiF, FillStyle2D{}).IsOk());
        StrokeStyle2D arcStroke{};
        arcStroke.strip.widthStart = 2.0f;
        arcStroke.strip.widthEnd = 2.0f;
        arcStroke.strip.widthSpace = StripWidthSpace::TargetPixels;
        P15_CHECK(ctx, painter.DrawArc(Vec2(10.0f, 20.0f), 40.0f, 0.0f, kHalfPiF, arcStroke).IsOk());

        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        P15_CHECK(ctx, st.IsOk());
        // Verify sector endpoints (50, 20) and (10, 60) present in generated vertices.
        bool has50_20 = false;
        bool has10_60 = false;
        for (size_t i = 0u; i < sink.Vertices().Size(); ++i) {
            const Vertex2D& v = sink.Vertices()[i];
            if (ApproxF(v.x, 50.0f, 0.05f) && ApproxF(v.y, 20.0f, 0.05f)) has50_20 = true;
            if (ApproxF(v.x, 10.0f, 0.05f) && ApproxF(v.y, 60.0f, 0.05f)) has10_60 = true;
        }
        P15_CHECK(ctx, has50_20 && has10_60);
    }

    // Ring: full circle with outer R=100 (45 segs at eps=0.25) -> exact 2*(45+1)=92 verts, 6*45=270 indices!
    {
        Painter2D painter;
        P15_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        // Invalid ring (inner >= outer) rejected.
        P15_CHECK(ctx, painter.DrawRing(Vec2(0.0f, 0.0f), 50.0f, 50.0f, 0.0f, kTwoPiF, FillStyle2D{}).IsErr());
        P15_CHECK(ctx, painter.DrawRing(Vec2(0.0f, 0.0f), 60.0f, 100.0f, 0.0f, kTwoPiF, FillStyle2D{}).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        P15_CHECK(ctx, st.IsOk());
        P15_CHECK(ctx, st.Value().totalVertices == 92u);
        P15_CHECK(ctx, st.Value().totalIndices == 270u);
    }

    // RoundedRect proportional radius clamping & GradientRect end-cap splitting!
    {
        Painter2D painter;
        P15_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        const FixedArray<float, 4> hugeRadii = {100.0f, 100.0f, 100.0f, 100.0f};
        P15_CHECK(ctx, painter.DrawRoundedRect(Rect2(Vec2(0.0f, 0.0f), Vec2(40.0f, 20.0f)), hugeRadii, FillStyle2D{})
                           .IsOk());
        // Gradient axis covers middle [20..60] of rect [0..100] -> splits into 3 strips!
        P15_CHECK(ctx, painter.DrawGradientRect(Rect2(Vec2(0.0f, 0.0f), Vec2(100.0f, 20.0f)), 0xFF0000FFu, 0xFFFF0000u,
                                                Vec2(20.0f, 10.0f), Vec2(60.0f, 10.0f))
                           .IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        P15_CHECK(ctx, st.IsOk());
        P15_CHECK(ctx, st.Value().totalIndices > 0u);
    }
}

// ---- Test 9: V14 1px AA Fringe, analytical premul sample (§5.3), state machine & GeometryCache2D ----
void TestAAFringeStateMachineAndCache(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    // §5.3 Analytical premultiplied AA coverage sample:
    // premul RGBA (0.4, 0.2, 0.1, 0.5), 0.25 px outside original edge (coverage=0.75), ancestor opacity 0.5
    // -> expected (0.15, 0.075, 0.0375, 0.1875)!
    const PremulColorF eff = EvaluatePremultipliedEdgeColor(PremulColorF{0.4f, 0.2f, 0.1f, 0.5f}, 0.75f, 0.5f);
    P15_CHECK(ctx, ApproxF(eff.r, 0.15f));
    P15_CHECK(ctx, ApproxF(eff.g, 0.075f));
    P15_CHECK(ctx, ApproxF(eff.b, 0.0375f));
    P15_CHECK(ctx, ApproxF(eff.a, 0.1875f));

    // 4-pt square with 1px AA fringe: 4 base verts + 4 outer fringe verts = 8 verts; 6 fill idx + 24 fringe idx = 30 idx!
    {
        const Vec2 sq[4] = {Vec2(10.0f, 10.0f), Vec2(30.0f, 10.0f), Vec2(30.0f, 30.0f), Vec2(10.0f, 30.0f)};
        Painter2D painter;
        P15_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());
        FillStyle2D style{};
        style.colorRGBA = PackRGBA8(102u, 51u, 26u, 128u);
        style.premultipliedColor = true;
        style.aaMode = AAMode2D::Fringe1Px;
        painter.SetAncestorOpacity(0.5f);
        P15_CHECK(ctx, painter.DrawPolygon(Span<const Vec2>(sq, 4u), style).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        P15_CHECK(ctx, st.IsOk());
        P15_CHECK(ctx, st.Value().actualAAMode == AAMode2D::Fringe1Px);
        P15_CHECK(ctx, st.Value().totalVertices == 8u);
        P15_CHECK(ctx, st.Value().totalIndices == 30u);
        // Outer fringe vertices have coverage=0 (colorRGBA==0).
        for (size_t i = 4u; i < 8u; ++i) {
            P15_CHECK(ctx, sink.Vertices()[i].colorRGBA == 0u);
        }
    }

    // Ultra-sharp spike causes AA fringe failure -> whole-path fallback or StrictReject (never single-edge skip!).
    {
        const Vec2 spike[3] = {Vec2(0.0f, 0.0f), Vec2(100.0f, 0.0f), Vec2(100.0f, 0.5f)};
        Painter2D painter;
        P15_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());

        FillStyle2D strictAA{};
        strictAA.aaMode = AAMode2D::Fringe1Px;
        strictAA.aaFallback = AAFallbackPolicy::StrictReject;
        P15_CHECK(ctx, painter.DrawPolygon(Span<const Vec2>(spike, 3u), strictAA).IsOk());
        GeometryRejectInfo reject{};
        P15_CHECK(ctx, painter.Submit(sink, GeometrySubmitMeta{}, GeometryBatchLimits{}, &reject).IsErr());
        P15_CHECK(ctx, sink.Segments().IsEmpty());

        painter.Cancel();
        FillStyle2D msaaFallback{};
        msaaFallback.aaMode = AAMode2D::Fringe1Px;
        msaaFallback.aaFallback = AAFallbackPolicy::FallbackToMsaa;
        P15_CHECK(ctx, painter.DrawPolygon(Span<const Vec2>(spike, 3u), msaaFallback).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        P15_CHECK(ctx, st.IsOk());
        P15_CHECK(ctx, st.Value().actualAAMode == AAMode2D::MsaaFallback);
        P15_CHECK(ctx, st.Value().totalVertices == 3u); // clean whole-path fallback with zero partial fringe!
    }

    // Painter2D state machine checks:
    // - LineTo without MoveTo rejected
    // - BeginPath over unconsumed active path rejected
    // - Open path Fill rejected
    // - Multi-subpath Fill rejected
    // - Unconsumed path at Submit rejected
    {
        Painter2D painter;
        P15_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        P15_CHECK(ctx, sink.Initialize(ac).IsOk());

        P15_CHECK(ctx, painter.LineTo(Vec2(1.0f, 1.0f)).IsErr());
        P15_CHECK(ctx, painter.BeginPath().IsOk());
        P15_CHECK(ctx, painter.MoveTo(Vec2(0.0f, 0.0f)).IsOk());
        P15_CHECK(ctx, painter.LineTo(Vec2(10.0f, 0.0f)).IsOk());
        P15_CHECK(ctx, painter.LineTo(Vec2(10.0f, 10.0f)).IsOk());
        P15_CHECK(ctx, painter.BeginPath().IsErr());        // cannot overwrite unconsumed path
        P15_CHECK(ctx, painter.Fill(FillStyle2D{}).IsErr()); // open path Fill rejected
        P15_CHECK(ctx, painter.Submit(sink, GeometrySubmitMeta{}).IsErr()); // unconsumed path fails Submit

        // Multi-subpath Fill rejected
        P15_CHECK(ctx, painter.ClosePath().IsOk());
        P15_CHECK(ctx, painter.MoveTo(Vec2(20.0f, 20.0f)).IsOk());
        P15_CHECK(ctx, painter.LineTo(Vec2(30.0f, 20.0f)).IsOk());
        P15_CHECK(ctx, painter.LineTo(Vec2(30.0f, 30.0f)).IsOk());
        P15_CHECK(ctx, painter.ClosePath().IsOk());
        P15_CHECK(ctx, painter.Fill(FillStyle2D{}).IsErr());

        painter.Cancel();
        P15_CHECK(ctx, !painter.HasUnconsumedActivePath());
    }

    // GeometryCache2D generation & lease invalidation (§6.2).
    {
        GeometryCache2D cache;
        P15_CHECK(ctx, cache.Initialize(ac, 16u).IsOk());
        GeometryCacheKey key{};
        key.sourceVersion = 1u;
        key.styleVersion = 1u;
        key.deviceGeneration = 5u;
        key.instanceGeneration = 10u;

        GeometryCache2D::Entry entry{};
        entry.key = key;
        entry.targetLeaseToken = 77u;
        entry.vertexCount = 12u;
        P15_CHECK(ctx, cache.Insert(entry).IsOk());
        P15_CHECK(ctx, cache.Find(key, 77u, 5u) != nullptr);
        P15_CHECK(ctx, cache.Find(key, 99u, 5u) == nullptr); // mismatched lease
        P15_CHECK(ctx, cache.Find(key, 77u, 6u) == nullptr); // stale device gen

        cache.InvalidateInstanceGeneration(10u);
        P15_CHECK(ctx, cache.LiveCount() == 0u);
        P15_CHECK(ctx, cache.Find(key, 77u, 5u) == nullptr);
    }

    // Zero memory leaks across entire test allocator!
    P15_CHECK(ctx, alloc.ActiveBlocks() == 0u);
    P15_CHECK(ctx, alloc.ActiveBytes() == 0u);
}

} // namespace

int main() {
    TestContext ctx;
    RunCase(ctx, "P15-01 DynamicMesh & Partial Updates", TestDynamicMeshAndPartialUpdates);
    RunCase(ctx, "P15-02 Trail Equidistant Hand Sample (3.1)", TestTrailEquidistantHandSample);
    RunCase(ctx, "P15-03 Trail MultiViewport Detach & SlotReuse (V07)", TestTrailMultiViewportDetachAndSlotReuse);
    RunCase(ctx, "P15-04 Particle Ribbon Grouping & Isolation (3.2)", TestParticleRibbonGrouping);
    RunCase(ctx, "P15-05 Strip Joins UVs Beam DualEdge & Simplify (4.1)", TestStripJoinsUvsBeamAndDualEdge);
    RunCase(ctx, "P15-06 Cross-Index Limit & Atomic Capacity (V07 6.1)", TestCrossIndexLimitAndAtomicCapacity);
    RunCase(ctx, "P15-07 Concave Ear-Clipping & Bow-Tie Reject (V14 5.3)", TestConcaveEarClippingAndBowTieReject);
    RunCase(ctx, "P15-08 Primitives Subdivision & Gradients (V14 5.1-5.2)",
            TestPainterPrimitivesSubdivisionAndGradients);
    RunCase(ctx, "P15-09 AA Fringe StateMachine & Cache (V14 5.3 6.2)", TestAAFringeStateMachineAndCache);

    printf("P15 summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0u ? 0 : 1;
}
