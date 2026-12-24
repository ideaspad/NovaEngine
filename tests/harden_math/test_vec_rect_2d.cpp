#include "test_harness.hpp"

#include <limits>

#include <math/color.hpp>
#include <math/mat4.hpp>

namespace nova::harden_math {

namespace {

void Vec2NaNInfAndAlgebraicHardening(TestContext& ctx) {
    const float qnan = MakeQNaN();
    const float nqnan = MakeNegQNaN();
    const float pnan = MakePayloadNaN();
    const float pinf = MakePosInf();
    const float ninf = MakeNegInf();
    const float nzero = MakeNegZero();
    const float sub = MakeSubnormal();
    const float nsub = MakeNegSubnormal();

    // AbsFloat edge values (including R7 -0.0f sign-bit clearing -> exact +0.0f)
    NOVA_CHECK(ctx, IsNaNFloat(AbsFloat(qnan)));
    NOVA_CHECK(ctx, IsNaNFloat(AbsFloat(nqnan)));
    NOVA_CHECK(ctx, IsInfFloat(AbsFloat(pinf)) && AbsFloat(pinf) > 0.0f);
    NOVA_CHECK(ctx, IsInfFloat(AbsFloat(ninf)) && AbsFloat(ninf) > 0.0f);
    NOVA_CHECK(ctx, AbsFloat(nzero) == 0.0f);
    NOVA_CHECK(ctx, FloatToBits(AbsFloat(nzero)) == 0x00000000u);
    NOVA_CHECK(ctx, FloatToBits(AbsFloat(0.0f)) == 0x00000000u);
    NOVA_CHECK(ctx, FloatToBits(AbsFloat(-sub)) == FloatToBits(sub));
    NOVA_CHECK(ctx, FloatToBits(AbsFloat(-FLT_MAX)) == FloatToBits(FLT_MAX));
    NOVA_CHECK(ctx, AbsFloat(-sub) == sub);
    ctx.bitwiseDigest.MixFloatBits(AbsFloat(nzero));
    ctx.bitwiseDigest.MixFloatBits(AbsFloat(-3.5f));
    ctx.bitwiseDigest.MixFloatBits(AbsFloat(sub));

    // R7 subnormal-squared Length() and TryNormalize() precision & rescaling regressions:
    // lengthSquared < FLT_MIN (~1.175e-38f) must use maxAbs rescaling rather than sqrtf(subnormal).
    {
        const Vec2 subAxis(2.65e-23f, 0.0f);
        const float subAxisLen = subAxis.Length();
        NOVA_CHECK(ctx, IsFiniteFloat(subAxisLen) && AbsFloat(subAxisLen - 2.65e-23f) <= 1e-28f);
        const Vec2 subPyth(3.0e-23f, 4.0e-23f);
        const float subPythLen = subPyth.Length();
        NOVA_CHECK(ctx, IsFiniteFloat(subPythLen) && AbsFloat(subPythLen - 5.0e-23f) <= 1e-28f);
        NOVA_CHECK(ctx, FloatToBits(Vec2(sub, 0.0f).Length()) == FloatToBits(sub));
        NOVA_CHECK(ctx, FloatToBits(Vec2(0.0f, nsub).Length()) == FloatToBits(sub));
        const Vec2 hugePyth(3.0e30f, 4.0e30f);
        const float hugeLen = hugePyth.Length();
        NOVA_CHECK(ctx, IsFiniteFloat(hugeLen) && AbsFloat(hugeLen - 5.0e30f) <= 5.0e25f);
        ctx.bitwiseDigest.MixFloatBits(subAxisLen);
        ctx.bitwiseDigest.MixFloatBits(subPythLen);
        ctx.bitwiseDigest.MixFloatBits(hugeLen);

        Vec2 normOut = Vec2(13.25f, -7.75f);
        NOVA_CHECK(ctx, subAxis.TryNormalize(normOut, 0.0f));
        NOVA_CHECK(ctx, IsFiniteFloat(normOut.x) && IsFiniteFloat(normOut.y));
        NOVA_CHECK(ctx, normOut.ApproxEquals(Vec2(1.0f, 0.0f), 1e-6f));
        NOVA_CHECK(ctx, AbsFloat(normOut.Length() - 1.0f) <= 1e-5f);
        ctx.bitwiseDigest.MixVec2Bits(normOut);

        NOVA_CHECK(ctx, subPyth.TryNormalize(normOut, 0.0f));
        NOVA_CHECK(ctx, IsFiniteFloat(normOut.x) && IsFiniteFloat(normOut.y));
        NOVA_CHECK(ctx, normOut.ApproxEquals(Vec2(0.6f, 0.8f), 1e-5f));
        NOVA_CHECK(ctx, AbsFloat(normOut.Length() - 1.0f) <= 1e-5f);
        ctx.bitwiseDigest.MixVec2Bits(normOut);

        // Direct length > epsilon comparison avoids epsSquared subnormal quantization.
        NOVA_CHECK(ctx, Vec2(4.0e-23f, 0.0f).TryNormalize(normOut, 3.8e-23f));
        NOVA_CHECK(ctx, normOut.ApproxEquals(Vec2(1.0f, 0.0f), 1e-6f));
        ctx.bitwiseDigest.MixVec2Bits(normOut);

        const Vec2 subSentinel(91.5f, -42.25f);
        normOut = subSentinel;
        NOVA_CHECK(ctx, !Vec2(3.8e-23f, 0.0f).TryNormalize(normOut, 4.0e-23f) && BitwiseEqual(normOut, subSentinel));
        NOVA_CHECK(ctx, !Vec2(sub, 0.0f).TryNormalize(normOut, sub) && BitwiseEqual(normOut, subSentinel));
        NOVA_CHECK(ctx, Vec2(sub, 0.0f).TryNormalize(normOut, 0.0f) && normOut.ApproxEquals(Vec2(1.0f, 0.0f), 0.0f));
        NOVA_CHECK(ctx, Vec2(0.0f, nsub).TryNormalize(normOut, 0.0f) && normOut.ApproxEquals(Vec2(0.0f, -1.0f), 0.0f));
        NOVA_CHECK(ctx, Vec2(sub, sub).TryNormalize(normOut, 0.0f) &&
                            normOut.ApproxEquals(Vec2(0.70710678f, 0.70710678f), 1e-5f));
        ctx.bitwiseDigest.MixVec2Bits(normOut);

        // Self-aliasing TryNormalize (normal, subnormal-squared, overflow, and failure preservation).
        Vec2 selfAlias(3.0e-23f, 4.0e-23f);
        NOVA_CHECK(ctx, selfAlias.TryNormalize(selfAlias, 0.0f) && selfAlias.ApproxEquals(Vec2(0.6f, 0.8f), 1e-5f));
        Vec2 selfHuge(3.0e30f, 4.0e30f);
        NOVA_CHECK(ctx, selfHuge.TryNormalize(selfHuge) && selfHuge.ApproxEquals(Vec2(0.6f, 0.8f), 1e-5f));
        Vec2 selfFail(1e-7f, -2e-7f);
        const Vec2 selfFailOrig = selfFail;
        NOVA_CHECK(ctx, !selfFail.TryNormalize(selfFail) && BitwiseEqual(selfFail, selfFailOrig));
        ctx.bitwiseDigest.MixVec2Bits(selfAlias);
        ctx.bitwiseDigest.MixVec2Bits(selfHuge);
    }

    // TryNormalize rejects zero, -0, tiny, subnormal, NaN inputs and preserves sentinel bitwise.
    const Vec2 sentinel(13.25f, -7.75f);
    const Vec2 badInputs[] = {
        Vec2(0.0f, 0.0f),
        Vec2(nzero, nzero),
        Vec2(1e-7f, 0.0f),
        Vec2(0.0f, -1e-7f),
        Vec2(sub, sub),
        Vec2(nsub, 0.0f),
        Vec2(1e-6f, 0.0f), // exactly at default epsilon boundary: !(eps^2 > eps^2)
        Vec2(qnan, 0.0f),
        Vec2(0.0f, nqnan),
        Vec2(pnan, 1.0f),
        Vec2(qnan, pinf),
        Vec2(ninf, qnan),
    };
    for (size_t i = 0; i < sizeof(badInputs) / sizeof(badInputs[0]); ++i) {
        Vec2 out = sentinel;
        const bool ok = badInputs[i].TryNormalize(out);
        NOVA_CHECK(ctx, !ok);
        NOVA_CHECK(ctx, BitwiseEqual(out, sentinel));
        ctx.bitwiseDigest.MixBool(ok);
        ctx.bitwiseDigest.MixVec2Bits(out);
    }

    // Negative regressions for Vec2::TryNormalize on +/-Inf inputs and invalid epsilons,
    // plus square-overflow rescaling on large finite vectors (e.g. 1e20f, 1e20f).
    {
        const Vec2 infInputs[] = {
            Vec2(pinf, 0.0f),
            Vec2(ninf, 0.0f),
            Vec2(0.0f, pinf),
            Vec2(0.0f, ninf),
            Vec2(pinf, pinf),
            Vec2(pinf, ninf),
        };
        for (size_t i = 0; i < sizeof(infInputs) / sizeof(infInputs[0]); ++i) {
            Vec2 infOut = sentinel;
            const bool infOk = infInputs[i].TryNormalize(infOut);
            NOVA_CHECK(ctx, !infOk && BitwiseEqual(infOut, sentinel));
            ctx.bitwiseDigest.MixBool(infOk);
            ctx.bitwiseDigest.MixVec2Bits(infOut);
        }

        Vec2 badEpsOut = sentinel;
        NOVA_CHECK(ctx, !Vec2(3.0f, 4.0f).TryNormalize(badEpsOut, qnan) && BitwiseEqual(badEpsOut, sentinel));
        NOVA_CHECK(ctx, !Vec2(3.0f, 4.0f).TryNormalize(badEpsOut, pinf) && BitwiseEqual(badEpsOut, sentinel));
        NOVA_CHECK(ctx, !Vec2(3.0f, 4.0f).TryNormalize(badEpsOut, -1e-6f) && BitwiseEqual(badEpsOut, sentinel));

        Vec2 ovfOut = sentinel;
        const bool ovfOk = Vec2(1e20f, 1e20f).TryNormalize(ovfOut);
        NOVA_CHECK(ctx, ovfOk && IsFiniteFloat(ovfOut.x) && IsFiniteFloat(ovfOut.y));
        NOVA_CHECK(ctx, AbsFloat(ovfOut.Length() - 1.0f) <= 1e-5f);
        NOVA_CHECK(ctx, ovfOut.ApproxEquals(Vec2(0.70710678f, 0.70710678f), 1e-5f));
        ctx.bitwiseDigest.MixBool(ovfOk);
        ctx.bitwiseDigest.MixVec2Bits(ovfOut);
    }

    // Valid normalization just above epsilon and unit-length invariance.
    const Vec2 validVecs[] = {
        Vec2(3.0f, 4.0f),
        Vec2(-3.0f, 4.0f),
        Vec2(1.0f, 0.0f),
        Vec2(0.0f, -1.0f),
        Vec2(2e-6f, 0.0f),
        Vec2(1e18f, -1e18f),
        Vec2(1e-5f, -1e-5f),
    };
    for (size_t i = 0; i < sizeof(validVecs) / sizeof(validVecs[0]); ++i) {
        Vec2 unit;
        const bool ok = validVecs[i].TryNormalize(unit);
        NOVA_CHECK(ctx, ok);
        NOVA_CHECK(ctx, IsFiniteFloat(unit.x) && IsFiniteFloat(unit.y));
        NOVA_CHECK(ctx, AbsFloat(unit.Length() - 1.0f) <= 1e-5f);
        ctx.bitwiseDigest.MixBool(ok);
        ctx.bitwiseDigest.MixVec2Bits(unit);
    }

    // Negative, +Inf, -Inf, and NaN epsilons must reject any ApproxEquals comparison; NaN/Inf must never match.
    const Vec2 a(1.5f, -2.25f);
    NOVA_CHECK(ctx, !a.ApproxEquals(a, -1e-6f));
    NOVA_CHECK(ctx, !a.ApproxEquals(a, pinf));
    NOVA_CHECK(ctx, !a.ApproxEquals(a, ninf));
    NOVA_CHECK(ctx, !a.ApproxEquals(a, qnan));
    NOVA_CHECK(ctx, !Vec2(pinf, 0.0f).ApproxEquals(Vec2(0.0f, 0.0f), pinf));
    NOVA_CHECK(ctx, !Vec2(1.0f, 2.0f).ApproxEquals(Vec2(99.0f, -99.0f), pinf));
    NOVA_CHECK(ctx, a.ApproxEquals(a, 0.0f));
    NOVA_CHECK(ctx, !Vec2(qnan, 0.0f).ApproxEquals(Vec2(qnan, 0.0f), 1.0f));
    NOVA_CHECK(ctx, !Vec2(pinf, 0.0f).ApproxEquals(Vec2(pinf, 0.0f), 1.0f));
    NOVA_CHECK(ctx, !Vec2(ninf, 0.0f).ApproxEquals(Vec2(pinf, 0.0f), 1e30f));
    NOVA_CHECK(ctx, Vec2(nzero, 0.0f).ApproxEquals(Vec2(0.0f, nzero), 0.0f));

    // Algebraic invariants: anti-commutativity of 2D cross, perpendicular orthogonality, distributivity.
    const Vec2 b(-4.25f, 3.5f);
    const Vec2 c(0.75f, -1.125f);
    NOVA_CHECK(ctx, FloatToBits(a.Cross(b)) == FloatToBits(-b.Cross(a)));
    NOVA_CHECK(ctx, a.Dot(a.Perpendicular()) == 0.0f);
    NOVA_CHECK(ctx, a.Perpendicular().LengthSquared() == a.LengthSquared());
    NOVA_CHECK(ctx, AbsFloat((a + b).Dot(c) - (a.Dot(c) + b.Dot(c))) <= 1e-5f);
    ctx.bitwiseDigest.MixFloatBits(a.Cross(b));
    ctx.bitwiseDigest.MixFloatBits(a.Dot(b));
    ctx.bitwiseDigest.MixVec2Bits(a.Perpendicular());
}

void Rect2BoundaryAndDegeneracyHardening(TestContext& ctx) {
    const float qnan = MakeQNaN();
    const float pinf = MakePosInf();
    const float ninf = MakeNegInf();
    const float nzero = MakeNegZero();

    // Empty / negative / NaN-size rectangles
    const Rect2 emptyCases[] = {
        Rect2(Vec2(0.0f, 0.0f), Vec2(0.0f, 0.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(nzero, 5.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(5.0f, 0.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(-1.0f, 5.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(5.0f, -1.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(qnan, 5.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(5.0f, qnan)),
        Rect2::FromMinMax(Vec2(10.0f, 10.0f), Vec2(5.0f, 5.0f)),
    };
    const Rect2 box(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f));
    const Rect2 sentinel(Vec2(77.0f, 88.0f), Vec2(1.5f, 2.5f));
    for (size_t i = 0; i < sizeof(emptyCases) / sizeof(emptyCases[0]); ++i) {
        NOVA_CHECK(ctx, emptyCases[i].IsEmpty());
        NOVA_CHECK(ctx, !emptyCases[i].HasPoint(Vec2(0.0f, 0.0f)));
        NOVA_CHECK(ctx, !emptyCases[i].Intersects(box));
        NOVA_CHECK(ctx, !box.Intersects(emptyCases[i]));
        NOVA_CHECK(ctx, !box.Contains(emptyCases[i]));
        NOVA_CHECK(ctx, !emptyCases[i].Contains(box));
        Rect2 out = sentinel;
        NOVA_CHECK(ctx, !box.TryIntersect(emptyCases[i], out));
        NOVA_CHECK(ctx, BitwiseEqual(out, sentinel));
        // Merging with empty returns the non-empty operand exactly.
        const Rect2 merged = box.Merge(emptyCases[i]);
        NOVA_CHECK(ctx, BitwiseEqual(merged, box));
        ctx.bitwiseDigest.MixBool(emptyCases[i].IsEmpty());
    }

    // Half-open boundary precision: [min, max), -0.0f at origin, 1 ULP below max vs at max.
    const float justBelow10 = BitsToFloat(FloatToBits(10.0f) - 1u);
    const float justBelow0 = BitsToFloat(0x80000001u); // -subnormal
    NOVA_CHECK(ctx, box.HasPoint(Vec2(0.0f, 0.0f)));
    NOVA_CHECK(ctx, box.HasPoint(Vec2(nzero, nzero)));
    NOVA_CHECK(ctx, box.HasPoint(Vec2(justBelow10, justBelow10)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(10.0f, justBelow10)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(justBelow10, 10.0f)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(justBelow0, 0.0f)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(qnan, 5.0f)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(5.0f, qnan)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(pinf, 5.0f)));
    NOVA_CHECK(ctx, !box.HasPoint(Vec2(5.0f, ninf)));

    // Touching edges on all 4 sides do NOT intersect.
    const Rect2 touching[] = {
        Rect2(Vec2(-5.0f, 0.0f), Vec2(5.0f, 10.0f)),  // left edge
        Rect2(Vec2(10.0f, 0.0f), Vec2(5.0f, 10.0f)),  // right edge
        Rect2(Vec2(0.0f, -5.0f), Vec2(10.0f, 5.0f)),  // top edge
        Rect2(Vec2(0.0f, 10.0f), Vec2(10.0f, 5.0f)),  // bottom edge
        Rect2(Vec2(10.0f, 10.0f), Vec2(5.0f, 5.0f)),  // corner only
    };
    for (size_t i = 0; i < sizeof(touching) / sizeof(touching[0]); ++i) {
        Rect2 out = sentinel;
        NOVA_CHECK(ctx, !box.Intersects(touching[i]));
        NOVA_CHECK(ctx, !touching[i].Intersects(box));
        NOVA_CHECK(ctx, !box.TryIntersect(touching[i], out));
        NOVA_CHECK(ctx, BitwiseEqual(out, sentinel));
    }

    // Overlap commutativity and symmetry of Merge & TryIntersect.
    const Rect2 a(Vec2(-3.5f, 2.25f), Vec2(8.0f, 6.5f));
    const Rect2 b(Vec2(1.25f, -1.0f), Vec2(5.5f, 7.0f));
    Rect2 ab;
    Rect2 ba;
    NOVA_CHECK(ctx, a.TryIntersect(b, ab));
    NOVA_CHECK(ctx, b.TryIntersect(a, ba));
    NOVA_CHECK(ctx, BitwiseEqual(ab, ba));
    NOVA_CHECK(ctx, a.Contains(ab) && b.Contains(ab));
    const Rect2 mab = a.Merge(b);
    const Rect2 mba = b.Merge(a);
    NOVA_CHECK(ctx, BitwiseEqual(mab, mba));
    NOVA_CHECK(ctx, mab.Contains(a) && mab.Contains(b));
    ctx.bitwiseDigest.MixRect2Bits(ab);
    ctx.bitwiseDigest.MixRect2Bits(mab);

    // Negative regressions for Rect2::Intersects / TryIntersect / HasPoint / Contains on NaN/Inf.
    const Rect2 nonFiniteRects[] = {
        Rect2(Vec2(qnan, 0.0f), Vec2(10.0f, 10.0f)),
        Rect2(Vec2(0.0f, qnan), Vec2(10.0f, 10.0f)),
        Rect2(Vec2(pinf, 0.0f), Vec2(10.0f, 10.0f)),
        Rect2(Vec2(ninf, 0.0f), Vec2(10.0f, 10.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(pinf, 10.0f)),
        Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, pinf)),
        Rect2(Vec2(3e38f, 0.0f), Vec2(3e38f, 10.0f)),
    };
    for (size_t i = 0; i < sizeof(nonFiniteRects) / sizeof(nonFiniteRects[0]); ++i) {
        NOVA_CHECK(ctx, !nonFiniteRects[i].HasPoint(Vec2(5.0f, 5.0f)));
        NOVA_CHECK(ctx, !nonFiniteRects[i].Contains(Rect2(Vec2(2.0f, 2.0f), Vec2(1.0f, 1.0f))));
        NOVA_CHECK(ctx, !box.Contains(nonFiniteRects[i]));
        const bool lhsIntersects = nonFiniteRects[i].Intersects(box);
        const bool rhsIntersects = box.Intersects(nonFiniteRects[i]);
        NOVA_CHECK(ctx, !lhsIntersects && !rhsIntersects);
        Rect2 out = sentinel;
        NOVA_CHECK(ctx, !nonFiniteRects[i].TryIntersect(box, out) && BitwiseEqual(out, sentinel));
        NOVA_CHECK(ctx, !box.TryIntersect(nonFiniteRects[i], out) && BitwiseEqual(out, sentinel));
        NOVA_CHECK(ctx, BitwiseEqual(nonFiniteRects[i].Merge(box), box));
        NOVA_CHECK(ctx, BitwiseEqual(box.Merge(nonFiniteRects[i]), box));
        ctx.bitwiseDigest.MixBool(lhsIntersects);
        ctx.bitwiseDigest.MixBool(rhsIntersects);
    }

    // R7 degenerate Rect2::Area() / TryMerge() / TryIntersect() hardening:
    // negative, inverted, zero, NaN, and 0*+Inf extents must report exact +0.0f Area().
    {
        const Rect2 zeroAreaCases[] = {
            Rect2(Vec2(0.0f, 0.0f), Vec2(-5.0f, -4.0f)),
            Rect2::FromMinMax(Vec2(10.0f, 10.0f), Vec2(2.0f, 4.0f)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(-5.0f, 4.0f)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(5.0f, -4.0f)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(0.0f, pinf)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(pinf, 0.0f)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(qnan, 4.0f)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(4.0f, qnan)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(nzero, 5.0f)),
            Rect2(Vec2(0.0f, 0.0f), Vec2(5.0f, nzero)),
        };
        for (size_t i = 0; i < sizeof(zeroAreaCases) / sizeof(zeroAreaCases[0]); ++i) {
            const float area = zeroAreaCases[i].Area();
            NOVA_CHECK(ctx, zeroAreaCases[i].IsEmpty());
            NOVA_CHECK(ctx, IsFiniteFloat(area) && FloatToBits(area) == 0x00000000u);
            ctx.bitwiseDigest.MixFloatBits(area);
        }
        const Rect2 posRect(Vec2(-3.0f, 2.0f), Vec2(4.5f, 6.0f));
        NOVA_CHECK(ctx, !posRect.IsEmpty() && posRect.Area() == 27.0f);
        ctx.bitwiseDigest.MixFloatBits(posRect.Area());

        // TryMerge overflow rejection and empty/non-finite handling.
        const Rect2 farLeft(Vec2(-2e38f, 0.0f), Vec2(1e38f, 10.0f));
        const Rect2 farRight(Vec2(2e38f, 0.0f), Vec2(1e38f, 10.0f));
        Rect2 mergeOut = sentinel;
        NOVA_CHECK(ctx, !farLeft.TryMerge(farRight, mergeOut) && BitwiseEqual(mergeOut, sentinel));
        NOVA_CHECK(ctx, !emptyCases[0].TryMerge(emptyCases[3], mergeOut) && BitwiseEqual(mergeOut, sentinel));
        NOVA_CHECK(ctx, !nonFiniteRects[0].TryMerge(nonFiniteRects[4], mergeOut) && BitwiseEqual(mergeOut, sentinel));
        NOVA_CHECK(ctx, emptyCases[3].TryMerge(box, mergeOut) && BitwiseEqual(mergeOut, box));
        NOVA_CHECK(ctx, box.TryMerge(nonFiniteRects[0], mergeOut) && BitwiseEqual(mergeOut, box));

        // Self-aliasing TryIntersect and TryMerge.
        Rect2 selfRect = a;
        NOVA_CHECK(ctx, selfRect.TryIntersect(b, selfRect) && BitwiseEqual(selfRect, ab));
        selfRect = a;
        NOVA_CHECK(ctx, selfRect.TryMerge(b, selfRect) && BitwiseEqual(selfRect, mab));
        // FromMinMax with NaN/Inf min/max must be rejected cleanly.
        const Rect2 nanMinMax = Rect2::FromMinMax(Vec2(qnan, 0.0f), Vec2(5.0f, 5.0f));
        const Rect2 infMinMax = Rect2::FromMinMax(Vec2(ninf, 0.0f), Vec2(5.0f, 5.0f));
        NOVA_CHECK(ctx, !nanMinMax.IsFinite() && !nanMinMax.Intersects(box));
        NOVA_CHECK(ctx, !infMinMax.IsFinite() && !infMinMax.Intersects(box));
        ctx.bitwiseDigest.MixRect2Bits(selfRect);
    }

    // ColorRGBA8 bitwise pack/unpack, premultiply, and float-clamp hardening.
    const ColorRGBA8 cSample(0x12u, 0x34u, 0x56u, 0x80u);
    NOVA_CHECK(ctx, cSample.PackRGBA() == 0x80563412u);
    NOVA_CHECK(ctx, ColorRGBA8::UnpackRGBA(0x80563412u) == cSample);
    const ColorRGBA8 cClamp = ColorRGBA8::FromFloats(qnan, ninf, pinf, 0.5f);
    NOVA_CHECK(ctx, cClamp == ColorRGBA8(0u, 0u, 255u, 128u));
    ctx.bitwiseDigest.MixU32(cSample.PackRGBA());
    ctx.bitwiseDigest.MixU32(cSample.Premultiplied().PackRGBA());
    ctx.bitwiseDigest.MixU32(cClamp.PackRGBA());
}

void Transform2DAndMat3Hardening(TestContext& ctx) {
    const float qnan = MakeQNaN();
    const float pinf = MakePosInf();
    const float ninf = MakeNegInf();
    const Transform2D sentinelT(9.0f, 8.0f, 7.0f, 6.0f, 5.0f, 4.0f);
    Mat3 sentinelM;
    sentinelM.m[0][0] = 31.0f;
    sentinelM.m[2][1] = -17.0f;

    // Singular, near-singular (|det| <= 1e-12), and NaN linear entries fail TryInverse cleanly.
    const Transform2D badTransforms[] = {
        Transform2D(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f),
        Transform2D::Scaling(Vec2(0.0f, 5.0f)),
        Transform2D::Scaling(Vec2(5.0f, 0.0f)),
        Transform2D(1.0f, 2.0f, 3.0f, 2.0f, 4.0f, 6.0f),          // collinear rows, det = 0
        Transform2D(1e-6f, 0.0f, 0.0f, 0.0f, 1e-6f, 0.0f),        // det = 1e-12 (boundary rejected)
        Transform2D(1e-7f, 0.0f, 0.0f, 0.0f, 1e-7f, 0.0f),        // det = 1e-14
        Transform2D(qnan, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f),
        Transform2D(1.0f, qnan, 0.0f, 0.0f, 1.0f, 0.0f),
        Transform2D(1.0f, 0.0f, 0.0f, qnan, 1.0f, 0.0f),
        Transform2D(1.0f, 0.0f, 0.0f, 0.0f, qnan, 0.0f),
        Transform2D(pinf, pinf, 0.0f, pinf, pinf, 0.0f),          // det = Inf - Inf = NaN
        Transform2D(ninf, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f),          // det = -Inf * 0 = NaN
    };
    for (size_t i = 0; i < sizeof(badTransforms) / sizeof(badTransforms[0]); ++i) {
        Transform2D outT = sentinelT;
        const bool okT = badTransforms[i].TryInverse(outT);
        NOVA_CHECK(ctx, !okT);
        NOVA_CHECK(ctx, BitwiseEqual(outT, sentinelT));

        const Mat3 m3 = Mat3::FromTransform2D(badTransforms[i]);
        Mat3 outM = sentinelM;
        const bool okM = m3.TryInverse(outM);
        NOVA_CHECK(ctx, !okM);
        NOVA_CHECK(ctx, BitwiseEqual(outM, sentinelM));
        ctx.bitwiseDigest.MixBool(okT);
        ctx.bitwiseDigest.MixBool(okM);
    }

    // Reflection (det < 0), shear + translation, and non-affine projective Mat3 inverse.
    const Transform2D reflect = Transform2D::Translation(Vec2(-4.0f, 7.5f))
                                    .Compose(Transform2D::Scaling(Vec2(-2.0f, 3.0f)))
                                    .Compose(Transform2D(1.0f, 0.5f, 0.0f, -0.25f, 1.0f, 0.0f));
    NOVA_CHECK(ctx, reflect.Determinant() < 0.0f);
    Transform2D reflectInv;
    NOVA_CHECK(ctx, reflect.TryInverse(reflectInv));
    NOVA_CHECK(ctx, reflect.Compose(reflectInv).ApproxEquals(Transform2D::Identity(), 1e-4f));
    NOVA_CHECK(ctx, reflectInv.Compose(reflect).ApproxEquals(Transform2D::Identity(), 1e-4f));
    ctx.bitwiseDigest.MixTransform2DBits(reflect);
    ctx.bitwiseDigest.MixTransform2DBits(reflectInv);

    // (A * B)^-1 == B^-1 * A^-1 and Mat3::FromTransform2D bitwise parity
    const Transform2D tA = Transform2D::Translation(Vec2(12.5f, -8.25f)).Compose(Transform2D::Scaling(Vec2(0.5f, 4.0f)));
    const Transform2D tB(0.6f, -0.8f, 3.0f, 0.8f, 0.6f, -2.5f); // exact Pythagorean rotation (3,4,5)
    const Transform2D tAB = tA.Compose(tB);
    Transform2D invA;
    Transform2D invB;
    Transform2D invAB;
    NOVA_CHECK(ctx, tA.TryInverse(invA) && tB.TryInverse(invB) && tAB.TryInverse(invAB));
    NOVA_CHECK(ctx, invAB.ApproxEquals(invB.Compose(invA), 1e-4f));
    const Mat3 mA = Mat3::FromTransform2D(tA);
    const Mat3 mB = Mat3::FromTransform2D(tB);
    const Mat3 mAB = mA.Multiply(mB);
    NOVA_CHECK(ctx, BitwiseEqual(mAB, Mat3::FromTransform2D(tAB)));
    ctx.bitwiseDigest.MixMat3Bits(mAB);

    // General non-affine Mat3 inverse
    Mat3 proj;
    proj.m[0][0] = 2.0f;
    proj.m[0][1] = 1.0f;
    proj.m[0][2] = -1.0f;
    proj.m[1][0] = 0.5f;
    proj.m[1][1] = 3.0f;
    proj.m[1][2] = 2.0f;
    proj.m[2][0] = -1.0f;
    proj.m[2][1] = 0.25f;
    proj.m[2][2] = 4.0f;
    Mat3 projInv;
    NOVA_CHECK(ctx, proj.TryInverse(projInv));
    NOVA_CHECK(ctx, proj.Multiply(projInv).ApproxEquals(Mat3::Identity(), 1e-5f));
    NOVA_CHECK(ctx, projInv.Multiply(proj).ApproxEquals(Mat3::Identity(), 1e-5f));
    ctx.bitwiseDigest.MixMat3Bits(projInv);

    // Exact-angle Transform2D::Rotation parity (0, pi/2, pi) + transcendental digest
    const Transform2D rot0 = Transform2D::Rotation(0.0f);
    NOVA_CHECK(ctx, rot0.ApproxEquals(Transform2D::Identity(), 0.0f));
    ctx.bitwiseDigest.MixTransform2DBits(rot0);
    const Transform2D rotQuarter = Transform2D::Rotation(1.5707963267948966f);
    NOVA_CHECK(ctx, rotQuarter.Apply(Vec2(1.0f, 0.0f)).ApproxEquals(Vec2(0.0f, 1.0f), 1e-5f));
    ctx.transcendentalDigest.MixTransform2DBits(rotQuarter);

    // Mat4::Ortho2D / TryOrtho2D projection & degenerate/NaN/Inf rejection hardening.
    const Mat4 ortho = Mat4::Ortho2D(0.0f, 1280.0f, 720.0f, 0.0f);
    NOVA_CHECK(ctx, ortho.IsFinite());
    NOVA_CHECK(ctx, ortho.ApplyPoint2D(Vec2(0.0f, 0.0f)).ApproxEquals(Vec2(-1.0f, 1.0f), 1e-5f));
    NOVA_CHECK(ctx, ortho.ApplyPoint2D(Vec2(1280.0f, 720.0f)).ApproxEquals(Vec2(1.0f, -1.0f), 1e-5f));
    float colMajor[16] = {};
    ortho.ToColumnMajor(colMajor);
    for (int i = 0; i < 16; ++i) {
        ctx.bitwiseDigest.MixFloatBits(colMajor[i]);
    }
    Mat4 badOrtho = ortho;
    NOVA_CHECK(ctx, !Mat4::TryOrtho2D(5.0f, 5.0f, 720.0f, 0.0f, badOrtho) && BitwiseEqual(badOrtho, ortho));
    NOVA_CHECK(ctx, !Mat4::TryOrtho2D(qnan, 1280.0f, 720.0f, 0.0f, badOrtho) && BitwiseEqual(badOrtho, ortho));
    NOVA_CHECK(ctx, !Mat4::TryOrtho2D(0.0f, pinf, 720.0f, 0.0f, badOrtho) && BitwiseEqual(badOrtho, ortho));
    NOVA_CHECK(ctx, !Mat4::TryOrtho2D(0.0f, 1280.0f, 720.0f, 0.0f, badOrtho, 1.0f, 1.0f) && BitwiseEqual(badOrtho, ortho));
    NOVA_CHECK(ctx, Mat4::Ortho2D(qnan, 1280.0f, 720.0f, 0.0f).ApproxEquals(Mat4::Identity(), 0.0f));
    Mat4 largeOrtho;
    NOVA_CHECK(ctx, Mat4::TryOrtho2D(2e38f, 3e38f, 3e38f, 2e38f, largeOrtho) && largeOrtho.IsFinite());

    // Transform2D/Mat3/Mat4 non-finite / overflow TryInverse, +Inf epsilon ApproxEquals,
    // null ToColumnMajor guard, and self-aliasing TryInverse regressions (R7).
    Transform2D infTOut = sentinelT;
    NOVA_CHECK(ctx, !Transform2D(pinf, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f).TryInverse(infTOut) && BitwiseEqual(infTOut, sentinelT));
    NOVA_CHECK(ctx, !Transform2D(1e20f, 0.0f, 0.0f, 0.0f, 1e20f, 0.0f).TryInverse(infTOut) && BitwiseEqual(infTOut, sentinelT));
    NOVA_CHECK(ctx, !Transform2D(1.0f, 0.0f, qnan, 0.0f, 1.0f, 0.0f).TryInverse(infTOut) && BitwiseEqual(infTOut, sentinelT));
    Mat3 nanMat = Mat3::Identity();
    nanMat.m[0][0] = qnan;
    NOVA_CHECK(ctx, !nanMat.ApproxEquals(Mat3::Identity()) && !Mat3::Identity().ApproxEquals(Mat3::Identity(), qnan));

    // +Inf / -Inf / NaN / negative epsilon rejected on Transform2D, Mat3, Mat4.
    const Transform2D infTransform(pinf, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
    NOVA_CHECK(ctx, !infTransform.ApproxEquals(Transform2D::Identity(), pinf));
    NOVA_CHECK(ctx, !Transform2D::Identity().ApproxEquals(Transform2D::Identity(), pinf));
    NOVA_CHECK(ctx, !Transform2D::Identity().ApproxEquals(Transform2D::Identity(), ninf));
    NOVA_CHECK(ctx, !Transform2D::Identity().ApproxEquals(Transform2D::Identity(), qnan));
    NOVA_CHECK(ctx, !Transform2D::Identity().ApproxEquals(Transform2D::Identity(), -1e-5f));

    Mat3 infMat3 = Mat3::Identity();
    infMat3.m[0][0] = pinf;
    NOVA_CHECK(ctx, !infMat3.ApproxEquals(Mat3::Identity(), pinf));
    NOVA_CHECK(ctx, !Mat3::Identity().ApproxEquals(Mat3::Identity(), pinf));
    NOVA_CHECK(ctx, !Mat3::Identity().ApproxEquals(Mat3::Identity(), ninf));
    NOVA_CHECK(ctx, !Mat3::Identity().ApproxEquals(Mat3::Identity(), -1e-5f));

    Mat4 infMat4 = Mat4::Identity();
    infMat4.m[0][0] = pinf;
    NOVA_CHECK(ctx, !infMat4.ApproxEquals(Mat4::Identity(), pinf));
    NOVA_CHECK(ctx, !Mat4::Identity().ApproxEquals(Mat4::Identity(), pinf));
    NOVA_CHECK(ctx, !Mat4::Identity().ApproxEquals(Mat4::Identity(), ninf));
    NOVA_CHECK(ctx, !Mat4::Identity().ApproxEquals(Mat4::Identity(), qnan));
    NOVA_CHECK(ctx, !Mat4::Identity().ApproxEquals(Mat4::Identity(), -1e-5f));

    // Mat4::ToColumnMajor(nullptr) must be a safe no-op (no null dereference under ASan/UBSan).
    Mat4::Identity().ToColumnMajor(nullptr);
    ortho.ToColumnMajor(nullptr);

    // Self-aliasing TryInverse on Transform2D and Mat3.
    Transform2D selfInvT = reflect;
    NOVA_CHECK(ctx, selfInvT.TryInverse(selfInvT) && selfInvT.ApproxEquals(reflectInv, 1e-5f));
    Mat3 selfInvM = proj;
    NOVA_CHECK(ctx, selfInvM.TryInverse(selfInvM) && selfInvM.ApproxEquals(projInv, 1e-5f));
    ctx.bitwiseDigest.MixTransform2DBits(selfInvT);
    ctx.bitwiseDigest.MixMat3Bits(selfInvM);
}

void IntegerMathAndPcg32Hardening(TestContext& ctx) {
    const int64_t i64Min = std::numeric_limits<int64_t>::min();
    const int64_t i64Max = std::numeric_limits<int64_t>::max();
    const int32_t i32Min = std::numeric_limits<int32_t>::min();
    const int32_t i32Max = std::numeric_limits<int32_t>::max();

    // Extreme DivFloor / ModFloor 64-bit boundaries
    struct ExtremeDiv64 {
        int64_t a;
        int64_t b;
        bool ok;
        int64_t q;
        int64_t r;
    };
    const ExtremeDiv64 div64Cases[] = {
        {i64Min, -1, false, 0, 0},
        {i64Min, 0, false, 0, 0},
        {0, 0, false, 0, 0},
        {i64Max, 0, false, 0, 0},
        {i64Min, 1, true, i64Min, 0},
        {i64Max, 1, true, i64Max, 0},
        {i64Max, -1, true, -i64Max, 0},
        {i64Min, 2, true, i64Min / 2, 0},
        {i64Min, -2, true, -(i64Min / 2), 0},
        {i64Max, i64Min, true, -1, -1},
        {i64Min, i64Max, true, -2, i64Max - 1},
        {i64Min, i64Min, true, 1, 0},
        {i64Max, i64Max, true, 1, 0},
        {i64Min + 1, 2, true, (i64Min / 2), 1},
        {i64Min + 1, -2, true, -(i64Min / 2) - 1, -1},
    };
    for (size_t i = 0; i < sizeof(div64Cases) / sizeof(div64Cases[0]); ++i) {
        int64_t q = 987654321LL;
        int64_t r = -123456789LL;
        const bool okQ = DivFloor(div64Cases[i].a, div64Cases[i].b, q);
        const bool okR = ModFloor(div64Cases[i].a, div64Cases[i].b, r);
        NOVA_CHECK(ctx, okQ == div64Cases[i].ok && okR == div64Cases[i].ok);
        if (div64Cases[i].ok) {
            NOVA_CHECK(ctx, q == div64Cases[i].q);
            NOVA_CHECK(ctx, r == div64Cases[i].r);
            ctx.bitwiseDigest.MixI64(q);
            ctx.bitwiseDigest.MixI64(r);
        } else {
            NOVA_CHECK(ctx, q == 987654321LL && r == -123456789LL);
        }
    }

    // Extreme 32-bit DivFloor / ModFloor
    int32_t q32 = 42;
    int32_t r32 = -42;
    NOVA_CHECK(ctx, !DivFloor(i32Min, static_cast<int32_t>(-1), q32) && q32 == 42);
    NOVA_CHECK(ctx, !ModFloor(i32Min, static_cast<int32_t>(-1), r32) && r32 == -42);
    NOVA_CHECK(ctx, !DivFloor(i32Max, static_cast<int32_t>(0), q32) && q32 == 42);
    NOVA_CHECK(ctx, DivFloor(i32Max, i32Min, q32) && q32 == -1);
    NOVA_CHECK(ctx, ModFloor(i32Max, i32Min, r32) && r32 == -1);
    NOVA_CHECK(ctx, DivFloor(i32Min, i32Max, q32) && q32 == -2);
    NOVA_CHECK(ctx, ModFloor(i32Min, i32Max, r32) && r32 == i32Max - 1);
    ctx.bitwiseDigest.MixI32(q32);
    ctx.bitwiseDigest.MixI32(r32);

    // CheckedAdd / CheckedSub / CheckedMul exact boundary edges
    int64_t out64 = 777;
    NOVA_CHECK(ctx, CheckedAdd(i64Min, i64Max, out64) && out64 == -1);
    NOVA_CHECK(ctx, CheckedSub(i64Min, i64Min, out64) && out64 == 0);
    out64 = 777;
    NOVA_CHECK(ctx, !CheckedSub(0LL, i64Min, out64) && out64 == 777);
    NOVA_CHECK(ctx, CheckedMul(i64Min / 2, 2LL, out64) && out64 == i64Min);
    out64 = 777;
    NOVA_CHECK(ctx, !CheckedMul(i64Min / 2, -2LL, out64) && out64 == 777);
    NOVA_CHECK(ctx, !CheckedMul(i64Min / 2 - 1, 2LL, out64) && out64 == 777);
    NOVA_CHECK(ctx, CheckedMul(-3037000499LL, 3037000499LL, out64) && out64 < 0);
    ctx.bitwiseDigest.MixI64(out64);

    int32_t out32 = 888;
    NOVA_CHECK(ctx, CheckedAdd(i32Min, i32Max, out32) && out32 == -1);
    NOVA_CHECK(ctx, CheckedSub(i32Min, i32Min, out32) && out32 == 0);
    out32 = 888;
    NOVA_CHECK(ctx, !CheckedSub(static_cast<int32_t>(0), i32Min, out32) && out32 == 888);
    NOVA_CHECK(ctx, !CheckedMul(i32Min, static_cast<int32_t>(-1), out32) && out32 == 888);
    NOVA_CHECK(ctx, CheckedMul(i32Min / 2, static_cast<int32_t>(2), out32) && out32 == i32Min);
    out32 = 888;
    NOVA_CHECK(ctx, !CheckedMul(i32Min / 2, static_cast<int32_t>(-2), out32) && out32 == 888);
    ctx.bitwiseDigest.MixI32(out32);

    // PCG32 extreme seeds, stream top-bit aliasing invariant, max-rejection NextBound, NextFloat01 grid
    Pcg32 zeroSeed(0u, 0u);
    Pcg32 maxSeed(UINT64_MAX, UINT64_MAX);
    Pcg32 aliasLo(1337u, 5u);
    Pcg32 aliasHi(1337u, 5u | (UINT64_C(1) << 63u));
    NOVA_CHECK(ctx, aliasLo == aliasHi);
    for (int i = 0; i < 16; ++i) {
        const uint32_t z = zeroSeed.NextU32();
        const uint32_t m = maxSeed.NextU32();
        const uint32_t a1 = aliasLo.NextU32();
        const uint32_t a2 = aliasHi.NextU32();
        NOVA_CHECK(ctx, a1 == a2);
        ctx.bitwiseDigest.MixU32(z);
        ctx.bitwiseDigest.MixU32(m);
        ctx.bitwiseDigest.MixU32(a1);
    }

    uint32_t boundOut = 0xDEADBEEFu;
    NOVA_CHECK(ctx, !zeroSeed.NextBound(0u, boundOut) && boundOut == 0xDEADBEEFu);
    NOVA_CHECK(ctx, zeroSeed.NextBound(1u, boundOut) && boundOut == 0u);
    NOVA_CHECK(ctx, zeroSeed.NextBound(UINT32_MAX, boundOut) && boundOut < UINT32_MAX);
    ctx.bitwiseDigest.MixU32(boundOut);
    // High rejection threshold: bound = 2^31 + 1 => threshold = 2^31 - 1 (~50% rejection rate)
    for (int i = 0; i < 64; ++i) {
        uint32_t val = 0;
        NOVA_CHECK(ctx, maxSeed.NextBound(0x80000001u, val) && val < 0x80000001u);
        ctx.bitwiseDigest.MixU32(val);
    }

    // NextFloat01 exact [0, 1) and 2^-24 dyadic grid check + mid-stream snapshot restore
    Pcg32 fRng(0xCAFEBABEu, 0x12345678u);
    const Pcg32State snap = fRng.Snapshot();
    float firstBatch[32] = {};
    for (int i = 0; i < 32; ++i) {
        const float f = fRng.NextFloat01();
        firstBatch[i] = f;
        NOVA_CHECK(ctx, IsFiniteFloat(f) && f >= 0.0f && f < 1.0f);
        const float scaled = f * 16777216.0f;
        NOVA_CHECK(ctx, floorf(scaled) == scaled);
        ctx.bitwiseDigest.MixFloatBits(f);
    }
    Pcg32 fRestored;
    fRestored.Restore(snap);
    for (int i = 0; i < 32; ++i) {
        NOVA_CHECK(ctx, FloatToBits(fRestored.NextFloat01()) == FloatToBits(firstBatch[i]));
    }
}

} // namespace

void RunVecRect2DTests(TestContext& context) {
    RunCase(context, "MATH-H01 Vec2 NaN/Inf/subnormal/overflow and algebraic identities",
            Vec2NaNInfAndAlgebraicHardening);
    RunCase(context, "MATH-H02 Rect2/AABB2D half-open boundaries, empty/NaN and touching edges",
            Rect2BoundaryAndDegeneracyHardening);
    RunCase(context, "MATH-H03 Transform2D/Mat3 singular, near-singular, NaN/Inf and inverse laws",
            Transform2DAndMat3Hardening);
    RunCase(context, "MATH-H04 IntegerMath extreme MIN/MAX boundaries and PCG32 deterministic grid",
            IntegerMathAndPcg32Hardening);
}

} // namespace nova::harden_math
