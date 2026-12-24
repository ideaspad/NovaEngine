#include "test_harness.hpp"

namespace nova::harden_math {
namespace {

void AffineParity(TestContext& ctx) {
    HeapAllocator heap;
    {
        Array<Transform2D> transforms(heap.Context());
        NOVA_CHECK(ctx, transforms.Reserve(256));
        Pcg32 rng(UINT64_C(0x20261215), UINT64_C(0x0000BEEF));
        auto nextSigned = [&rng]() noexcept -> float {
            // Exact dyadic floats in [-8.0, 8.0) with 24-bit mantissa -> zero rounding ambiguity
            return (rng.NextFloat01() - 0.5f) * 16.0f;
        };

        for (int i = 0; i < 256; ++i) {
            // Sequence every PRNG draw explicitly: C++ function argument evaluation order is
            // unspecified across compilers and targets.
            const float a2x = nextSigned();
            const float a2y = nextSigned();
            const float b2x = nextSigned();
            const float b2y = nextSigned();
            const Vec2 v2a(a2x, a2y);
            const Vec2 v2b(b2x, b2y);
            Vec2 v2Unit(0.0f, 0.0f);
            const bool v2Ok = v2a.TryNormalize(v2Unit);
            ctx.bitwiseDigest.MixBool(v2Ok);
            ctx.bitwiseDigest.MixVec2Bits(v2Unit);
            ctx.bitwiseDigest.MixFloatBits(v2a.Dot(v2b));
            ctx.bitwiseDigest.MixFloatBits(v2a.Cross(v2b));

            const Rect2 r2a(v2a, Vec2(AbsFloat(v2b.x) + 0.5f, AbsFloat(v2b.y) + 0.5f));
            const Rect2 r2b(v2b, Vec2(AbsFloat(v2a.x) + 0.5f, AbsFloat(v2a.y) + 0.5f));
            Rect2 r2Inter;
            const bool interOk = r2a.TryIntersect(r2b, r2Inter);
            ctx.bitwiseDigest.MixBool(interOk);
            if (interOk) {
                ctx.bitwiseDigest.MixRect2Bits(r2Inter);
            }
            ctx.bitwiseDigest.MixRect2Bits(r2a.Merge(r2b));

            // Preserve the original 18 draws per trial so all 256 vector and
            // rectangle inputs stay identical to the earlier H12 corpus.
            const float tx = nextSigned();
            const float ty = nextSigned();
            const float skew = nextSigned() * 0.125f;
            const float sign = nextSigned() >= 0.0f ? 1.0f : -1.0f;
            const float sx = sign * (AbsFloat(nextSigned()) * 0.25f + 0.5f);
            const float sy = AbsFloat(nextSigned()) * 0.25f + 0.5f;
            const Transform2D parent(sx, skew, tx, 0.0f, sy, ty);
            const Transform2D child = Transform2D::Translation(v2a);
            const Transform2D world = parent.Compose(child);
            NOVA_CHECK(ctx, transforms.TryPushBack(world));
            Transform2D inverse;
            NOVA_CHECK(ctx, world.TryInverse(inverse));
            const Mat3 matrix = Mat3::FromTransform2D(world);
            Mat3 inverseMatrix;
            NOVA_CHECK(ctx, matrix.TryInverse(inverseMatrix));
            NOVA_CHECK(ctx, matrix.Multiply(inverseMatrix).ApproxEquals(Mat3::Identity(), 1e-4f));
            NOVA_CHECK(ctx, inverseMatrix.ApproxEquals(Mat3::FromTransform2D(inverse), 1e-4f));
            ctx.bitwiseDigest.MixTransform2DBits(world);
            ctx.bitwiseDigest.MixMat3Bits(inverseMatrix);
            for (int j = 0; j < 4; ++j) {
                const float x = nextSigned();
                const float y = nextSigned();
                const Vec2 point(x, y);
                const Vec2 projected = world.Apply(point);
                NOVA_CHECK(ctx, projected.ApproxEquals(parent.Apply(child.Apply(point)), 1e-4f));
                NOVA_CHECK(ctx, inverse.Apply(projected).ApproxEquals(point, 1e-4f));
                ctx.bitwiseDigest.MixVec2Bits(projected);
            }
        }
        NOVA_CHECK(ctx, transforms.Size() == 256u);

        // R7 cross-profile bitwise parity addendum: subnormal-scale TryNormalize/Length,
        // AbsFloat(-0.0f), degenerate Rect2::Area, +Inf ApproxEquals rejection, and Mat4::Ortho2D.
        const float subScale = BitsToFloat(0x1A800000u); // exact 2^-74 (squares to ~2^-148 < FLT_MIN)
        for (int s = 0; s < 16; ++s) {
            const float sx = nextSigned() * subScale;
            const float sy = nextSigned() * subScale;
            const Vec2 sv(sx, sy);
            const float sLen = sv.Length();
            NOVA_CHECK(ctx, IsFiniteFloat(sLen) && sLen >= 0.0f);
            ctx.bitwiseDigest.MixFloatBits(sLen);
            Vec2 sUnit(0.0f, 0.0f);
            const bool sOk = sv.TryNormalize(sUnit, 0.0f);
            ctx.bitwiseDigest.MixBool(sOk);
            ctx.bitwiseDigest.MixVec2Bits(sUnit);
            if (sOk) {
                NOVA_CHECK(ctx, IsFiniteFloat(sUnit.x) && IsFiniteFloat(sUnit.y));
                NOVA_CHECK(ctx, AbsFloat(sUnit.Length() - 1.0f) <= 1e-5f);
            }

            const float w = AbsFloat(nextSigned()) + 1.0f;
            const float h = AbsFloat(nextSigned()) + 1.0f;
            const Rect2 negR(Vec2(sx, sy), Vec2(-w, -h));
            NOVA_CHECK(ctx, FloatToBits(negR.Area()) == 0x00000000u);
            ctx.bitwiseDigest.MixFloatBits(negR.Area());

            Mat4 orthoM;
            NOVA_CHECK(ctx, Mat4::TryOrtho2D(0.0f, w * 16.0f, h * 16.0f, 0.0f, orthoM) && orthoM.IsFinite());
            float colBuf[16] = {};
            orthoM.ToColumnMajor(colBuf);
            for (int k = 0; k < 16; ++k) {
                ctx.bitwiseDigest.MixFloatBits(colBuf[k]);
            }
        }
        NOVA_CHECK(ctx, FloatToBits(AbsFloat(MakeNegZero())) == 0x00000000u);
        NOVA_CHECK(ctx, !Vec2(1.0f, 2.0f).ApproxEquals(Vec2(1.0f, 2.0f), MakePosInf()));
        NOVA_CHECK(ctx, !Transform2D::Identity().ApproxEquals(Transform2D::Identity(), MakePosInf()));
        NOVA_CHECK(ctx, !Mat3::Identity().ApproxEquals(Mat3::Identity(), MakePosInf()));
        NOVA_CHECK(ctx, !Mat4::Identity().ApproxEquals(Mat4::Identity(), MakePosInf()));
        Mat4::Identity().ToColumnMajor(nullptr);
    }
    AssertHeapClean(ctx, heap);
}

} // namespace

void RunAffineParityTests(TestContext& context) {
    RunCase(context, "MATH-H12 256-trial vector, rectangle and affine parity", AffineParity);
}

} // namespace nova::harden_math
