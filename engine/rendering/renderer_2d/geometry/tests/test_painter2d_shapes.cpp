#include "geometry.hpp"
#include "tests/test_harness.hpp"

#include <cmath>
#include <cstdio>
#include <limits>

namespace {

using namespace nova;
using namespace nova::render;
using namespace nova::render::geometry;
using namespace nova::test;

#define GEOM_CHECK(ctx, expr) (ctx).Check((expr), #expr, __FILE__, __LINE__)

[[nodiscard]] bool ApproxF(float a, float b, float eps = 1e-3f) noexcept {
    return std::fabs(a - b) <= eps;
}

[[nodiscard]] double TriSignedArea2(const Vertex2D& a, const Vertex2D& b, const Vertex2D& c) noexcept {
    return (static_cast<double>(b.x) - a.x) * (static_cast<double>(c.y) - a.y) -
           (static_cast<double>(b.y) - a.y) * (static_cast<double>(c.x) - a.x);
}

// Validates every committed segment in sink: valid index bounds, finite positions & UVs,
// non-negative (or strictly positive when requirePositiveArea=true) consistent winding.
void ValidateSinkMeshIntegrity(TestContext& ctx, const MemoryGeometrySink& sink, bool requirePositiveArea = true) {
    const Span<const RecordedGeometrySegment> segs = sink.Segments();
    const Span<const Vertex2D> allVerts = sink.Vertices();
    const Span<const uint16_t> idx16 = sink.Indices16();
    const Span<const uint32_t> idx32 = sink.Indices32();

    for (size_t v = 0u; v < allVerts.Size(); ++v) {
        GEOM_CHECK(ctx, IsFiniteVertex2D(allVerts[v]));
    }

    for (size_t s = 0u; s < segs.Size(); ++s) {
        const RecordedGeometrySegment& seg = segs[s];
        GEOM_CHECK(ctx, seg.indexCount > 0u && (seg.indexCount % 3u) == 0u);
        GEOM_CHECK(ctx, static_cast<size_t>(seg.firstVertex) + seg.vertexCount <= allVerts.Size());
        const size_t triCount = seg.indexCount / 3u;
        for (size_t t = 0u; t < triCount; ++t) {
            uint32_t i0 = 0u;
            uint32_t i1 = 0u;
            uint32_t i2 = 0u;
            if (seg.indexFormat == rhi::IndexFormat::Uint16) {
                i0 = idx16[seg.firstIndex + t * 3u + 0u];
                i1 = idx16[seg.firstIndex + t * 3u + 1u];
                i2 = idx16[seg.firstIndex + t * 3u + 2u];
            } else {
                i0 = idx32[seg.firstIndex + t * 3u + 0u];
                i1 = idx32[seg.firstIndex + t * 3u + 1u];
                i2 = idx32[seg.firstIndex + t * 3u + 2u];
            }
            GEOM_CHECK(ctx, i0 < seg.vertexCount && i1 < seg.vertexCount && i2 < seg.vertexCount);
            const Vertex2D& v0 = allVerts[seg.firstVertex + i0];
            const Vertex2D& v1 = allVerts[seg.firstVertex + i1];
            const Vertex2D& v2 = allVerts[seg.firstVertex + i2];
            const double area2 = TriSignedArea2(v0, v1, v2);
            if (requirePositiveArea) {
                GEOM_CHECK(ctx, area2 > 1e-6);
            } else {
                GEOM_CHECK(ctx, area2 >= -1e-6);
            }
        }
    }
}

// ---- Test 1: Anti-Aliased Fringe Rounded Rectangles (FillRoundedRectAA & StrokeRoundedRectAA) ----
void TestRoundedRectAA(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    const float nanF = std::numeric_limits<float>::quiet_NaN();
    const float infF = std::numeric_limits<float>::infinity();

    // 1. Fail-closed validation for NaN, Inf, zero, and negative dimensions / radii / widths.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        FillStyle2D fill{};
        StrokeStyle2D stroke{};
        stroke.strip.widthStart = 4.0f;
        GeometryRejectInfo reject{};

        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(-10.0f, 20.0f)), 4.0f, fill, 1.0f,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, reject.kind == GeometryRejectKind::InvalidInput);
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 0.0f)), 4.0f, fill, 1.0f,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(nanF, 0.0f), Vec2(10.0f, 20.0f)), 4.0f, fill, 1.0f,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, reject.kind == GeometryRejectKind::NonFiniteValue);
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(infF, 20.0f)), 4.0f, fill, 1.0f,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 20.0f)), -1.0f, fill, 1.0f,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 20.0f)), nanF, fill, 1.0f,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 20.0f)), 2.0f, fill, 0.0f,
                                                  &reject)
                            .IsErr());

        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, -5.0f)), 2.0f, 2.0f, fill,
                                                    1.0f, &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 2.0f, 0.0f, fill,
                                                    1.0f, &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 2.0f, nanF, fill,
                                                    1.0f, &reject)
                            .IsErr());
        stroke.strip.widthStart = -2.0f;
        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 20.0f)), 2.0f, stroke, 1.0f,
                                                    &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.RecordedCommandCount() == 0u);
    }

    // 2. Sharp rounded rect (r=0) with 1px AA fringe: exact 8 vertices (4 core + 4 fringe) and 30 indices (6 + 24).
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        FillStyle2D fill{};
        fill.colorRGBA = PackRGBA8(200u, 100u, 50u, 255u);
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(10.0f, 20.0f), Vec2(100.0f, 60.0f)), 0.0f, fill).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st.IsOk());
        GEOM_CHECK(ctx, st.Value().actualAAMode == AAMode2D::Fringe1Px);
        GEOM_CHECK(ctx, st.Value().totalVertices == 8u);
        GEOM_CHECK(ctx, st.Value().totalIndices == 30u);
        ValidateSinkMeshIntegrity(ctx, sink, true);

        // Fringe outer vertices (4..7) must have alpha=0 and extend exactly 1px outside [10..110] x [20..80].
        uint32_t zeroAlphaCount = 0u;
        for (size_t i = 0u; i < sink.Vertices().Size(); ++i) {
            if (sink.Vertices()[i].colorRGBA == 0u) ++zeroAlphaCount;
        }
        GEOM_CHECK(ctx, zeroAlphaCount == 4u);
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.position.x, 9.0f));
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.position.y, 19.0f));
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.size.x, 102.0f));
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.size.y, 62.0f));
    }

    // 3. Clamped corner radii: r=999 on 40x20 rect clamps to min(r, min(40,20)/2) = 10 -> pill shape + 1px AA skirt.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        FillStyle2D fill{};
        fill.colorRGBA = 0xFFFFFFFFu;
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(40.0f, 20.0f)), 999.0f, fill).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st.IsOk());
        GEOM_CHECK(ctx, st.Value().actualAAMode == AAMode2D::Fringe1Px);
        GEOM_CHECK(ctx, st.Value().totalVertices > 8u && (st.Value().totalVertices % 2u) == 0u);
        ValidateSinkMeshIntegrity(ctx, sink, true);
        // Bounds must be [-1, 41] x [-1, 21] (exact 1px fringe around 40x20 pill, never bulging from unclamped r=999!).
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.position.x, -1.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.position.y, -1.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.End().x, 41.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st.Value().bounds.End().y, 21.0f, 0.05f));
    }

    // 4. Mirrored transform (det < 0) preserves positive target-space winding for FillRoundedRectAA & StrokeRoundedRectAA!
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        painter.SetTargetTransform(Transform2D::Scaling(Vec2(-1.0f, 1.0f)));
        FillStyle2D fill{};
        fill.colorRGBA = PackRGBA8(120u, 220u, 255u, 255u);
        GEOM_CHECK(ctx, painter.FillRoundedRectAA(Rect2(Vec2(10.0f, 10.0f), Vec2(60.0f, 40.0f)), 8.0f, fill).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st.IsOk());
        GEOM_CHECK(ctx, st.Value().actualAAMode == AAMode2D::Fringe1Px);
        ValidateSinkMeshIntegrity(ctx, sink, true);
    }

    // 5. StrokeRoundedRectAA: annular frame (with inner & outer 1px AA skirts) + sharp inner corner + solid collapse.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        StrokeStyle2D stroke{};
        stroke.strip.widthStart = 6.0f;
        stroke.strip.colorStartRGBA = PackRGBA8(255u, 200u, 40u, 255u);
        // Rounded inner + outer corners (r=12 > hw=3)
        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(100.0f, 60.0f)), 12.0f, stroke).IsOk());
        const Result<PainterStats> st1 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st1.IsOk());
        GEOM_CHECK(ctx, st1.Value().actualAAMode == AAMode2D::Fringe1Px);
        GEOM_CHECK(ctx, st1.Value().totalVertices > 16u);
        GEOM_CHECK(ctx, st1.Value().totalIndices > 48u);
        ValidateSinkMeshIntegrity(ctx, sink, true);
        // Outer edge is expanded by hw=3 + 1px fringe = 4px on every side -> [-4, 104] x [-4, 64].
        GEOM_CHECK(ctx, ApproxF(st1.Value().bounds.position.x, -4.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st1.Value().bounds.position.y, -4.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st1.Value().bounds.End().x, 104.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st1.Value().bounds.End().y, 64.0f, 0.05f));

        // Sharp inner corner case (r=2 < hw=5) under mirrored transform.
        sink.ResetFrame();
        painter.SetTargetTransform(Transform2D::Scaling(Vec2(-1.0f, 1.0f)));
        FillStyle2D strokeFill{};
        strokeFill.colorRGBA = PackRGBA8(255u, 255u, 255u, 255u);
        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(80.0f, 50.0f)), 2.0f, 10.0f,
                                                    strokeFill)
                            .IsOk());
        const Result<PainterStats> st2 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st2.IsOk());
        GEOM_CHECK(ctx, st2.Value().actualAAMode == AAMode2D::Fringe1Px);
        ValidateSinkMeshIntegrity(ctx, sink, true);

        // Over-wide stroke collapses inner hole cleanly into solid rounded rect + outer AA fringe.
        sink.ResetFrame();
        painter.SetTargetTransform(Transform2D::Identity());
        GEOM_CHECK(ctx, painter.StrokeRoundedRectAA(Rect2(Vec2(0.0f, 0.0f), Vec2(30.0f, 20.0f)), 4.0f, 25.0f,
                                                    strokeFill)
                            .IsOk());
        const Result<PainterStats> st3 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st3.IsOk());
        GEOM_CHECK(ctx, st3.Value().actualAAMode == AAMode2D::Fringe1Px);
        ValidateSinkMeshIntegrity(ctx, sink, true);
    }

    GEOM_CHECK(ctx, alloc.ActiveBlocks() == 0u);
    GEOM_CHECK(ctx, alloc.ActiveBytes() == 0u);
}

// ---- Test 2: Pie / Ring / Radial Cooldown Sector Arcs (FillAnnularSector & FillRadialCooldown) ----
void TestAnnularSectorAndRadialCooldown(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    const float nanF = std::numeric_limits<float>::quiet_NaN();

    // 1. Fail-closed parameter checks.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        FillStyle2D fill{};
        GeometryRejectInfo reject{};

        GEOM_CHECK(ctx, painter.FillAnnularSector(Vec2(0.0f, 0.0f), -1.0f, 10.0f, 0.0f, kHalfPiF, fill, 8u, &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillAnnularSector(Vec2(0.0f, 0.0f), 10.0f, 10.0f, 0.0f, kHalfPiF, fill, 8u, &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillAnnularSector(Vec2(0.0f, 0.0f), 0.0f, 10.0f, 0.0f, kTwoPiF + 0.5f, fill, 8u,
                                                  &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.FillAnnularSector(Vec2(0.0f, 0.0f), 0.0f, 10.0f, 0.0f, kTwoPiF, fill, 2u, &reject)
                            .IsErr()); // full circle < 3 segs
        GEOM_CHECK(ctx, painter.FillRadialCooldown(Vec2(0.0f, 0.0f), 10.0f, 30.0f, nanF, fill, -kHalfPiF, true, 16u,
                                                   &reject)
                            .IsErr());
        GEOM_CHECK(ctx, reject.kind == GeometryRejectKind::NonFiniteValue);
    }

    // 2. Deterministic segment count & clean polar UV mapping for annular sector (boss AoE cone / radial HP bar).
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        FillStyle2D fill{};
        fill.colorRGBA = PackRGBA8(255u, 80u, 80u, 200u);
        constexpr uint32_t kSegs = 12u;
        GEOM_CHECK(ctx, painter.FillAnnularSector(Vec2(50.0f, 50.0f), 20.0f, 40.0f, 0.0f, kHalfPiF, fill, kSegs)
                            .IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st.IsOk());
        // Exact counts: 2 * (12 + 1) = 26 verts, 6 * 12 = 72 indices.
        GEOM_CHECK(ctx, st.Value().totalVertices == 2u * (kSegs + 1u));
        GEOM_CHECK(ctx, st.Value().totalIndices == 6u * kSegs);
        ValidateSinkMeshIntegrity(ctx, sink, true);

        // Verify polar UVs: inner verts have v=0, outer verts have v=1, u steps linearly from 0 to 1.
        for (uint32_t k = 0u; k <= kSegs; ++k) {
            const float expectedU = static_cast<float>(k) / static_cast<float>(kSegs);
            const Vertex2D& vIn = sink.Vertices()[k * 2u + 0u];
            const Vertex2D& vOut = sink.Vertices()[k * 2u + 1u];
            GEOM_CHECK(ctx, ApproxF(vIn.u, expectedU) && ApproxF(vIn.v, 0.0f));
            GEOM_CHECK(ctx, ApproxF(vOut.u, expectedU) && ApproxF(vOut.v, 1.0f));
        }
    }

    // 3. Pie sector (innerRadius == 0) with deterministic segment count and disc UV mapping.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        constexpr uint32_t kSegs = 8u;
        GEOM_CHECK(ctx, painter.FillAnnularSector(Vec2(0.0f, 0.0f), 0.0f, 30.0f, 0.0f, kPiF, FillStyle2D{}, kSegs)
                            .IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st.IsOk());
        // Partial pie: 1 center + (8 + 1) rim = 10 verts, 3 * 8 = 24 indices.
        GEOM_CHECK(ctx, st.Value().totalVertices == 10u);
        GEOM_CHECK(ctx, st.Value().totalIndices == 24u);
        ValidateSinkMeshIntegrity(ctx, sink, true);
        GEOM_CHECK(ctx, ApproxF(sink.Vertices()[0].u, 0.5f) && ApproxF(sink.Vertices()[0].v, 0.5f));
    }

    // 4. Radial cooldown sweep: progress=0 -> empty, progress=0.25 CW from 12 o'clock -> 12 to 3 o'clock,
    //    progress=0.75 CCW -> negative sweep maintains positive winding!
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        GEOM_CHECK(ctx, painter.FillRadialCooldown(Vec2(0.0f, 0.0f), 10.0f, 25.0f, 0.0f, FillStyle2D{}, -kHalfPiF,
                                                   true, 16u)
                            .IsOk());
        const Result<PainterStats> st0 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st0.IsOk() && st0.Value().totalIndices == 0u);

        // 25% clockwise from -pi/2 (12 o'clock) -> ends at 0 (3 o'clock: (25, 0)).
        GEOM_CHECK(ctx, painter.FillRadialCooldown(Vec2(0.0f, 0.0f), 0.0f, 25.0f, 0.25f, FillStyle2D{}, -kHalfPiF,
                                                   true, 10u)
                            .IsOk());
        const Result<PainterStats> st25 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st25.IsOk());
        GEOM_CHECK(ctx, st25.Value().totalVertices == 12u); // 1 center + 11 rim
        GEOM_CHECK(ctx, st25.Value().totalIndices == 30u);  // 10 * 3
        ValidateSinkMeshIntegrity(ctx, sink, true);
        // First rim vertex at (0, -25), last rim vertex at (25, 0).
        GEOM_CHECK(ctx, ApproxF(sink.Vertices()[1].x, 0.0f, 0.01f) && ApproxF(sink.Vertices()[1].y, -25.0f, 0.01f));
        GEOM_CHECK(ctx, ApproxF(sink.Vertices()[11].x, 25.0f, 0.01f) && ApproxF(sink.Vertices()[11].y, 0.0f, 0.01f));

        // 75% counter-clockwise annular cooldown with AA fringe -> positive winding!
        sink.ResetFrame();
        FillStyle2D aaFill{};
        aaFill.aaMode = AAMode2D::Fringe1Px;
        GEOM_CHECK(ctx, painter.FillRadialCooldown(Vec2(100.0f, 100.0f), 16.0f, 32.0f, 0.75f, aaFill, -kHalfPiF, false,
                                                   24u)
                            .IsOk());
        const Result<PainterStats> st75 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st75.IsOk());
        GEOM_CHECK(ctx, st75.Value().actualAAMode == AAMode2D::Fringe1Px);
        ValidateSinkMeshIntegrity(ctx, sink, true);
    }

    GEOM_CHECK(ctx, alloc.ActiveBlocks() == 0u);
    GEOM_CHECK(ctx, alloc.ActiveBytes() == 0u);
}

// ---- Test 3: Quadratic & Cubic Bezier Curves + Dashed Polylines ----
void TestBeziersAndDashedPolylines(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    const float nanF = std::numeric_limits<float>::quiet_NaN();

    // 1. Quadratic & Cubic Bezier: adaptive & deterministic bounded subdivision + miter/bevel joins.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        StrokeStyle2D style{};
        style.strip.widthStart = 4.0f;
        style.strip.widthEnd = 4.0f;
        style.strip.joinStyle = StripJoinStyle::Bevel;
        style.strip.capStyle = StripCapStyle::Butt;
        GeometryRejectInfo reject{};

        // Reject NaN control point and over-budget fixedSegments.
        GEOM_CHECK(ctx, painter.StrokeQuadraticBezier(Vec2(0.0f, 0.0f), Vec2(nanF, 50.0f), Vec2(100.0f, 0.0f), style,
                                                      0u, &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(30.0f, 60.0f), Vec2(70.0f, -60.0f),
                                                  Vec2(100.0f, 0.0f), style, 999999u, &reject)
                            .IsErr());
        GEOM_CHECK(ctx, reject.kind == GeometryRejectKind::QuotaExceeded);

        // Adaptive Quadratic Bezier.
        GEOM_CHECK(ctx, painter.StrokeQuadraticBezier(Vec2(0.0f, 0.0f), Vec2(50.0f, 80.0f), Vec2(100.0f, 0.0f), style)
                            .IsOk());
        const Result<PainterStats> stQ = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stQ.IsOk());
        GEOM_CHECK(ctx, stQ.Value().curveSplits > 0u);
        GEOM_CHECK(ctx, stQ.Value().totalIndices > 0u);
        ValidateSinkMeshIntegrity(ctx, sink, false);

        // Bounded fixed-segment Cubic Bezier with Miter join: deterministic repeat yields identical vertex/index counts.
        sink.ResetFrame();
        style.strip.joinStyle = StripJoinStyle::Miter;
        GEOM_CHECK(ctx, painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(30.0f, 80.0f), Vec2(70.0f, -80.0f),
                                                  Vec2(100.0f, 0.0f), style, 16u)
                            .IsOk());
        const Result<PainterStats> stC1 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stC1.IsOk());
        GEOM_CHECK(ctx, stC1.Value().totalVertices > 0u && stC1.Value().totalIndices > 0u);
        ValidateSinkMeshIntegrity(ctx, sink, false);

        MemoryGeometrySink sink2;
        GEOM_CHECK(ctx, sink2.Initialize(ac).IsOk());
        GEOM_CHECK(ctx, painter.StrokeCubicBezier(Vec2(0.0f, 0.0f), Vec2(30.0f, 80.0f), Vec2(70.0f, -80.0f),
                                                  Vec2(100.0f, 0.0f), style, 16u)
                            .IsOk());
        const Result<PainterStats> stC2 = painter.Submit(sink2, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stC2.IsOk());
        GEOM_CHECK(ctx, stC1.Value().totalVertices == stC2.Value().totalVertices);
        GEOM_CHECK(ctx, stC1.Value().totalIndices == stC2.Value().totalIndices);
    }

    // 2. Dashed polyline: exact dash count, phase offset shift, corner join preservation, and closed wrap-around!
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        StrokeStyle2D style{};
        style.strip.widthStart = 4.0f;
        style.strip.widthEnd = 4.0f;
        style.strip.joinStyle = StripJoinStyle::Miter;
        style.strip.capStyle = StripCapStyle::Butt;

        // Straight horizontal line of length 100, dash=10, gap=10, phase=0 -> exact 5 dashes -> 5 quads = 20 verts, 30 idx!
        const Vec2 line[2] = {Vec2(0.0f, 0.0f), Vec2(100.0f, 0.0f)};
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(line, 2u), false, 10.0f, 10.0f, 0.0f, style)
                            .IsOk());
        const Result<PainterStats> st0 = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st0.IsOk());
        GEOM_CHECK(ctx, st0.Value().totalVertices == 20u);
        GEOM_CHECK(ctx, st0.Value().totalIndices == 30u);
        ValidateSinkMeshIntegrity(ctx, sink, false);
        // First dash starts at x=0, last dash ends at x=90.
        GEOM_CHECK(ctx, ApproxF(st0.Value().bounds.position.x, 0.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(st0.Value().bounds.End().x, 90.0f, 0.05f));

        // Same line with phaseOffset = 10.0f -> starts in gap [0..10], dashes at [10..20]..[90..100] -> bounds [10..100]!
        sink.ResetFrame();
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(line, 2u), false, 10.0f, 10.0f, 10.0f, style)
                            .IsOk());
        const Result<PainterStats> stPhase = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stPhase.IsOk());
        GEOM_CHECK(ctx, stPhase.Value().totalVertices == 20u);
        GEOM_CHECK(ctx, stPhase.Value().totalIndices == 30u);
        GEOM_CHECK(ctx, ApproxF(stPhase.Value().bounds.position.x, 10.0f, 0.05f));
        GEOM_CHECK(ctx, ApproxF(stPhase.Value().bounds.End().x, 100.0f, 0.05f));
        ValidateSinkMeshIntegrity(ctx, sink, false);

        // Negative phaseOffset = -5.0f wraps modulo 20 -> equivalent to phase 15.0f (5px remaining in gap -> first dash at x=5).
        sink.ResetFrame();
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(line, 2u), false, 10.0f, 10.0f, -5.0f, style)
                            .IsOk());
        const Result<PainterStats> stNegPhase = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stNegPhase.IsOk());
        GEOM_CHECK(ctx, ApproxF(stNegPhase.Value().bounds.position.x, 5.0f, 0.05f));
        ValidateSinkMeshIntegrity(ctx, sink, false);

        // L-shaped polyline where a single dash bends around the 90° corner (miter vs bevel join!).
        sink.ResetFrame();
        const Vec2 corner[3] = {Vec2(0.0f, 0.0f), Vec2(20.0f, 0.0f), Vec2(20.0f, 20.0f)};
        style.strip.joinStyle = StripJoinStyle::Bevel;
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(corner, 3u), false, 30.0f, 10.0f, 0.0f, style)
                            .IsOk());
        const Result<PainterStats> stCorner = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stCorner.IsOk());
        GEOM_CHECK(ctx, stCorner.Value().totalIndices > 12u); // bevel join adds join triangle at (20, 0)
        ValidateSinkMeshIntegrity(ctx, sink, false);

        // Closed dashed square with custom 3-entry odd DashPattern2D (doubles to 6 entries per SVG semantics).
        sink.ResetFrame();
        const Vec2 square[4] = {Vec2(0.0f, 0.0f), Vec2(40.0f, 0.0f), Vec2(40.0f, 40.0f), Vec2(0.0f, 40.0f)};
        DashPattern2D oddPat{};
        oddPat.lengths[0] = 12.0f;
        oddPat.lengths[1] = 6.0f;
        oddPat.lengths[2] = 4.0f;
        oddPat.count = 3u;
        oddPat.phaseOffset = 2.0f;
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(square, 4u), true, oddPat, style).IsOk());
        const Result<PainterStats> stSq = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, stSq.IsOk());
        GEOM_CHECK(ctx, stSq.Value().totalIndices > 0u);
        ValidateSinkMeshIntegrity(ctx, sink, false);

        // Invalid dash pattern (all zeros / negative / NaN) rejected fail-closed.
        GeometryRejectInfo reject{};
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(line, 2u), false, 0.0f, 0.0f, 0.0f, style,
                                                     &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(line, 2u), false, -5.0f, 5.0f, 0.0f, style,
                                                     &reject)
                            .IsErr());
        GEOM_CHECK(ctx, painter.StrokeDashedPolyline(Span<const Vec2>(line, 2u), false, 5.0f, 5.0f, nanF, style,
                                                     &reject)
                            .IsErr());
    }

    GEOM_CHECK(ctx, alloc.ActiveBlocks() == 0u);
    GEOM_CHECK(ctx, alloc.ActiveBytes() == 0u);
}

// ---- Test 4: 9-Slice Panel Mesh Builder (BuildNineSliceMesh & Painter2D::DrawNineSlice) ----
void TestNineSliceMeshBuilder(TestContext& ctx) {
    TestAllocator alloc;
    AllocatorContext ac = MakeAllocatorContext(alloc);

    const float nanF = std::numeric_limits<float>::quiet_NaN();

    // 1. Standard 9-slice panel: exact 16 vertices, 54 indices, 9 non-overlapping positive-winding quads, exact UVs.
    {
        NineSliceDesc desc{};
        desc.targetRect = Rect2(Vec2(10.0f, 20.0f), Vec2(200.0f, 100.0f));
        desc.uvRect = Rect2(Vec2(0.1f, 0.2f), Vec2(0.8f, 0.6f));
        desc.margins = NineSliceMargins{16.0f, 12.0f, 24.0f, 18.0f};
        desc.sourceSize = Vec2(64.0f, 64.0f);
        desc.colorRGBA = PackRGBA8(255u, 240u, 220u, 255u);

        FixedArray<Vertex2D, 16> verts{};
        FixedArray<uint16_t, 54> indices{};
        GEOM_CHECK(ctx, BuildNineSliceMesh(desc, verts, indices).IsOk());

        // Check expected X/Y grid lines:
        // X: 10, 26, 186, 210
        // Y: 20, 32, 102, 120
        const float expX[4] = {10.0f, 26.0f, 186.0f, 210.0f};
        const float expY[4] = {20.0f, 32.0f, 102.0f, 120.0f};
        // U: 0.1, 0.1 + 0.8*(16/64)=0.3, 0.9 - 0.8*(24/64)=0.6, 0.9
        // V: 0.2, 0.2 + 0.6*(12/64)=0.3125, 0.8 - 0.6*(18/64)=0.63125, 0.8
        const float expU[4] = {0.1f, 0.3f, 0.6f, 0.9f};
        const float expV[4] = {0.2f, 0.3125f, 0.63125f, 0.8f};

        for (uint32_t row = 0u; row < 4u; ++row) {
            for (uint32_t col = 0u; col < 4u; ++col) {
                const Vertex2D& v = verts[row * 4u + col];
                GEOM_CHECK(ctx, IsFiniteVertex2D(v));
                GEOM_CHECK(ctx, ApproxF(v.x, expX[col]));
                GEOM_CHECK(ctx, ApproxF(v.y, expY[row]));
                GEOM_CHECK(ctx, ApproxF(v.u, expU[col]));
                GEOM_CHECK(ctx, ApproxF(v.v, expV[row]));
            }
        }

        // Verify all 18 triangles have valid indices in [0..15], strictly positive winding, and sum of areas == 200*100!
        double sumArea = 0.0;
        for (size_t i = 0u; i < 54u; i += 3u) {
            GEOM_CHECK(ctx, indices[i] < 16u && indices[i + 1u] < 16u && indices[i + 2u] < 16u);
            const double a2 = TriSignedArea2(verts[indices[i]], verts[indices[i + 1u]], verts[indices[i + 2u]]);
            GEOM_CHECK(ctx, a2 > 0.0);
            sumArea += 0.5 * a2;
        }
        GEOM_CHECK(ctx, std::fabs(sumArea - 20000.0) <= 1e-2);
    }

    // 2. Margin clamping when target size is smaller than margin sums (no inverted or overlapping quads!).
    {
        NineSliceDesc desc{};
        desc.targetRect = Rect2(Vec2(0.0f, 0.0f), Vec2(20.0f, 10.0f));
        desc.uvRect = Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
        desc.margins = NineSliceMargins{30.0f, 20.0f, 10.0f, 20.0f}; // L+R=40 > 20 (scale 0.5 -> 15, 5); T+B=40 > 10 (5, 5)
        desc.uvMargins = NineSliceMargins{0.25f, 0.25f, 0.25f, 0.25f};

        DynamicMesh2D mesh;
        GEOM_CHECK(ctx, mesh.Initialize(ac).IsOk());
        GEOM_CHECK(ctx, mesh.BuildNineSliceMesh(desc).IsOk());
        GEOM_CHECK(ctx, mesh.Vertices().Size() == 16u);
        GEOM_CHECK(ctx, mesh.Indices16().Size() == 54u);
        GEOM_CHECK(ctx, mesh.SubMeshes().Size() == 1u);

        // X grid must be monotonically non-decreasing: [0, 15, 15, 20]; Y grid: [0, 5, 5, 10].
        const Span<const Vertex2D> v = mesh.Vertices();
        GEOM_CHECK(ctx, ApproxF(v[0].x, 0.0f) && ApproxF(v[1].x, 15.0f) && ApproxF(v[2].x, 15.0f) &&
                            ApproxF(v[3].x, 20.0f));
        GEOM_CHECK(ctx, ApproxF(v[0].y, 0.0f) && ApproxF(v[4].y, 5.0f) && ApproxF(v[8].y, 5.0f) &&
                            ApproxF(v[12].y, 10.0f));

        // Extract through DynamicMesh2D with mirrored transform -> non-negative winding and exact total area = 200!
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());
        const Result<uint32_t> ext =
            mesh.ExtractToSink(sink, Transform2D::Scaling(Vec2(-1.0f, 1.0f)), 1.0f, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, ext.IsOk() && ext.Value() == 1u);
        ValidateSinkMeshIntegrity(ctx, sink, false);
        double totalArea = 0.0;
        for (size_t i = 0u; i < sink.Indices16().Size(); i += 3u) {
            const double a2 = TriSignedArea2(sink.Vertices()[sink.Indices16()[i]],
                                             sink.Vertices()[sink.Indices16()[i + 1u]],
                                             sink.Vertices()[sink.Indices16()[i + 2u]]);
            GEOM_CHECK(ctx, a2 >= -1e-6);
            totalArea += 0.5 * a2;
        }
        GEOM_CHECK(ctx, std::fabs(totalArea - 200.0) <= 1e-2);
    }

    // 3. Painter2D::DrawNineSlice + fail-closed invalid inputs.
    {
        Painter2D painter;
        GEOM_CHECK(ctx, painter.Initialize(ac).IsOk());
        MemoryGeometrySink sink;
        GEOM_CHECK(ctx, sink.Initialize(ac).IsOk());

        NineSliceDesc bad{};
        bad.targetRect = Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f));
        bad.margins.left = -2.0f;
        GeometryRejectInfo reject{};
        GEOM_CHECK(ctx, painter.DrawNineSlice(bad, &reject).IsErr());
        bad.margins.left = nanF;
        GEOM_CHECK(ctx, painter.DrawNineSlice(bad, &reject).IsErr());
        GEOM_CHECK(ctx, reject.kind == GeometryRejectKind::NonFiniteValue);

        NineSliceDesc good{};
        good.targetRect = Rect2(Vec2(5.0f, 5.0f), Vec2(90.0f, 45.0f));
        good.margins = NineSliceMargins{10.0f, 8.0f, 10.0f, 8.0f};
        GEOM_CHECK(ctx, painter.DrawNineSlice(good).IsOk());
        const Result<PainterStats> st = painter.Submit(sink, GeometrySubmitMeta{});
        GEOM_CHECK(ctx, st.IsOk());
        GEOM_CHECK(ctx, st.Value().totalVertices == 16u);
        GEOM_CHECK(ctx, st.Value().totalIndices == 54u);
        ValidateSinkMeshIntegrity(ctx, sink, true);
    }

    GEOM_CHECK(ctx, alloc.ActiveBlocks() == 0u);
    GEOM_CHECK(ctx, alloc.ActiveBytes() == 0u);
}

} // namespace

int main() {
    TestContext ctx;
    RunCase(ctx, "W9-01 RoundedRectAA Fill & Stroke Fringe", TestRoundedRectAA);
    RunCase(ctx, "W9-02 AnnularSector & RadialCooldown", TestAnnularSectorAndRadialCooldown);
    RunCase(ctx, "W9-03 Quadratic/Cubic Beziers & DashedPolyline", TestBeziersAndDashedPolylines);
    RunCase(ctx, "W9-04 NineSlice Mesh Builder & Margin Clamping", TestNineSliceMeshBuilder);

    printf("W9_PAINTER2D_SHAPES summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(ctx.cases), static_cast<unsigned long long>(ctx.checks),
           static_cast<unsigned long long>(ctx.failures), static_cast<unsigned long long>(ctx.failedCases));
    return ctx.failures == 0u ? 0 : 1;
}
