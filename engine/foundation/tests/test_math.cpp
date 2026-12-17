#include <limits>
#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include "test_harness.hpp"
#include "../math/integer_math.hpp"
#include "../math/pcg32.hpp"
#include "../math/rect2.hpp"
#include "../math/transform2d.hpp"
#include "../math/vec2.hpp"

namespace nova::test {

namespace {

void Vec2Rect2Conventions(TestContext& context) {
    const Vec2 a(3.0f, 4.0f);
    const Vec2 b(1.0f, 2.0f);
    NOVA_CHECK(context, (a + b).ApproxEquals(Vec2(4.0f, 6.0f)));
    NOVA_CHECK(context, (a - b).ApproxEquals(Vec2(2.0f, 2.0f)));
    NOVA_CHECK(context, (-a).ApproxEquals(Vec2(-3.0f, -4.0f)));
    NOVA_CHECK(context, (a * 2.0f).ApproxEquals(Vec2(6.0f, 8.0f)));
    NOVA_CHECK(context, (2.0f * a).ApproxEquals(Vec2(6.0f, 8.0f)));
    NOVA_CHECK(context, (a / 2.0f).ApproxEquals(Vec2(1.5f, 2.0f)));
    NOVA_CHECK(context, a.Dot(b) == 11.0f);
    NOVA_CHECK(context, Vec2(1.0f, 0.0f).Cross(Vec2(0.0f, 1.0f)) == 1.0f);
    NOVA_CHECK(context, Vec2(1.0f, 2.0f).LengthSquared() == 5.0f);
    NOVA_CHECK(context, AbsFloat(a.Length() - 5.0f) <= 1e-5f);
    NOVA_CHECK(context, Vec2(1.0f, 0.0f).Perpendicular().ApproxEquals(Vec2(0.0f, 1.0f)));
    Vec2 mutableVector(1.0f, 2.0f);
    mutableVector += Vec2(1.0f, 1.0f);
    NOVA_CHECK(context, mutableVector.ApproxEquals(Vec2(2.0f, 3.0f)));
    mutableVector -= Vec2(1.0f, 1.0f);
    mutableVector *= 2.0f;
    NOVA_CHECK(context, mutableVector.ApproxEquals(Vec2(2.0f, 4.0f)));

    Vec2 normalizedSentinel(99.0f, 99.0f);
    const Vec2 zero(0.0f, 0.0f);
    NOVA_CHECK(context, !zero.TryNormalize(normalizedSentinel));
    NOVA_CHECK(context, normalizedSentinel.x == 99.0f && normalizedSentinel.y == 99.0f);
    Vec2 tinySentinel(7.0f, 8.0f);
    NOVA_CHECK(context, !Vec2(1e-8f, 0.0f).TryNormalize(tinySentinel));
    NOVA_CHECK(context, tinySentinel.x == 7.0f && tinySentinel.y == 8.0f);
    Vec2 normalized;
    NOVA_CHECK(context, a.TryNormalize(normalized));
    NOVA_CHECK(context, normalized.ApproxEquals(Vec2(0.6f, 0.8f), 1e-5f));
    NOVA_CHECK(context, AbsFloat(normalized.Length() - 1.0f) <= 1e-5f);
    NOVA_CHECK(context, Vec2(-3.0f, -4.0f).TryNormalize(normalized));
    NOVA_CHECK(context, normalized.ApproxEquals(Vec2(-0.6f, -0.8f), 1e-5f));

    const Rect2 rect(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f));
    NOVA_CHECK(context, rect.HasPoint(Vec2(0.0f, 0.0f)));
    NOVA_CHECK(context, rect.HasPoint(Vec2(9.999f, 9.999f)));
    NOVA_CHECK(context, !rect.HasPoint(Vec2(10.0f, 10.0f)));
    NOVA_CHECK(context, !rect.HasPoint(Vec2(10.0f, 5.0f)));
    NOVA_CHECK(context, !rect.HasPoint(Vec2(-0.001f, 5.0f)));
    NOVA_CHECK(context, rect.HasPoint(Vec2(0.0f, 9.999f)));
    NOVA_CHECK(context, rect.HasPoint(Vec2(9.999f, 0.0f)));
    NOVA_CHECK(context, rect.Center().ApproxEquals(Vec2(5.0f, 5.0f)));
    NOVA_CHECK(context, rect.End().ApproxEquals(Vec2(10.0f, 10.0f)));
    NOVA_CHECK(context, rect.Area() == 100.0f);
    const Rect2 emptyRect;
    NOVA_CHECK(context, emptyRect.IsEmpty() && !emptyRect.HasPoint(Vec2(0.0f, 0.0f)));
    const Rect2 other(Vec2(5.0f, 5.0f), Vec2(10.0f, 10.0f));
    Rect2 intersection;
    NOVA_CHECK(context, rect.Intersects(other));
    NOVA_CHECK(context, rect.TryIntersect(other, intersection));
    NOVA_CHECK(context, intersection.ApproxEquals(Rect2(Vec2(5.0f, 5.0f), Vec2(5.0f, 5.0f))));
    const Rect2 touching(Vec2(10.0f, 0.0f), Vec2(5.0f, 5.0f));
    Rect2 untouched(Vec2(123.0f, 456.0f), Vec2(1.0f, 1.0f));
    NOVA_CHECK(context, !rect.Intersects(touching));
    NOVA_CHECK(context, !rect.TryIntersect(touching, untouched));
    NOVA_CHECK(context, untouched.position.x == 123.0f && untouched.position.y == 456.0f);
    NOVA_CHECK(context, !rect.Intersects(Rect2(Vec2(20.0f, 20.0f), Vec2(5.0f, 5.0f))));
    const Rect2 merged = rect.Merge(other);
    NOVA_CHECK(context, merged.ApproxEquals(Rect2(Vec2(0.0f, 0.0f), Vec2(15.0f, 15.0f))));
    NOVA_CHECK(context, rect.Merge(Rect2()).ApproxEquals(rect));
    const Rect2 inner(Vec2(2.0f, 2.0f), Vec2(3.0f, 3.0f));
    NOVA_CHECK(context, rect.Contains(inner));
    NOVA_CHECK(context, rect.Contains(rect));
    NOVA_CHECK(context, !other.Contains(rect));
    NOVA_CHECK(context, !rect.Contains(Rect2(Vec2(9.0f, 9.0f), Vec2(2.0f, 2.0f))));
    const Rect2 fromMinMax = Rect2::FromMinMax(Vec2(2.0f, 3.0f), Vec2(8.0f, 9.0f));
    NOVA_CHECK(context, fromMinMax.ApproxEquals(Rect2(Vec2(2.0f, 3.0f), Vec2(6.0f, 6.0f))));
    const AABB2D aabb = rect;
    NOVA_CHECK(context, aabb.Contains(inner) && rect.Contains(inner));
    NOVA_CHECK(context, !rect.Intersects(Rect2(Vec2(0.0f, 0.0f), Vec2(0.0f, 10.0f))));
}

void Transform2DAndMat3ComposeInverse(TestContext& context) {
    const Transform2D identity;
    NOVA_CHECK(context, identity.Apply(Vec2(3.0f, 4.0f)).ApproxEquals(Vec2(3.0f, 4.0f)));
    NOVA_CHECK(context, identity.Determinant() == 1.0f);
    const Transform2D parent = Transform2D::Translation(Vec2(10.0f, 20.0f));
    const Transform2D child = Transform2D::Scaling(Vec2(2.0f, 3.0f));
    const Transform2D combined = parent.Compose(child);
    NOVA_CHECK(context, combined.Apply(Vec2(1.0f, 2.0f)).ApproxEquals(Vec2(12.0f, 26.0f)));
    NOVA_CHECK(context, combined.ApplyVector(Vec2(1.0f, 2.0f)).ApproxEquals(Vec2(2.0f, 6.0f)));
    NOVA_CHECK(context, AbsFloat(combined.Determinant() - 6.0f) <= 1e-5f);
    const Vec2 point(1.5f, -2.25f);
    NOVA_CHECK(context, combined.Apply(point).ApproxEquals(parent.Apply(child.Apply(point)), 1e-5f));
    Transform2D inverse;
    NOVA_CHECK(context, combined.TryInverse(inverse));
    const Vec2 forward = combined.Apply(point);
    NOVA_CHECK(context, inverse.Apply(forward).ApproxEquals(point, 1e-4f));
    NOVA_CHECK(context, combined.Apply(inverse.Apply(point)).ApproxEquals(point, 1e-4f));
    NOVA_CHECK(context, combined.Compose(inverse).ApproxEquals(identity, 1e-4f));
    const Transform2D rotation = Transform2D::Rotation(3.14159265358979323846f * 0.5f);
    NOVA_CHECK(context, rotation.Apply(Vec2(1.0f, 0.0f)).ApproxEquals(Vec2(0.0f, 1.0f), 1e-5f));
    NOVA_CHECK(context, AbsFloat(rotation.Apply(Vec2(1.0f, 0.0f)).Length() - 1.0f) <= 1e-5f);
    const Transform2D hierarchy = parent.Compose(rotation).Compose(child);
    const Vec2 hierarchyPoint(1.0f, 0.0f);
    NOVA_CHECK(context, hierarchy.Apply(hierarchyPoint)
                                  .ApproxEquals(parent.Apply(rotation.Apply(child.Apply(hierarchyPoint))), 1e-5f));

    const Transform2D singular = Transform2D::Scaling(Vec2(0.0f, 2.0f));
    Transform2D unchanged = Transform2D::Translation(Vec2(7.0f, 8.0f));
    NOVA_CHECK(context, singular.Determinant() == 0.0f);
    NOVA_CHECK(context, !singular.TryInverse(unchanged));
    NOVA_CHECK(context, unchanged.ApproxEquals(Transform2D::Translation(Vec2(7.0f, 8.0f))));
    const Transform2D zeroMatrix(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    NOVA_CHECK(context, !zeroMatrix.TryInverse(unchanged));
    NOVA_CHECK(context, unchanged.ApproxEquals(Transform2D::Translation(Vec2(7.0f, 8.0f))));

    const Mat3 identity3;
    NOVA_CHECK(context, identity3.ApplyPoint(Vec2(3.0f, 4.0f)).ApproxEquals(Vec2(3.0f, 4.0f)));
    const Mat3 matrix = Mat3::FromTransform2D(combined);
    NOVA_CHECK(context, matrix.ApplyPoint(point).ApproxEquals(combined.Apply(point), 1e-5f));
    const Mat3 multiplied = Mat3::FromTransform2D(parent).Multiply(Mat3::FromTransform2D(child));
    NOVA_CHECK(context, multiplied.ApplyPoint(point).ApproxEquals(combined.Apply(point), 1e-5f));
    NOVA_CHECK(context, multiplied.ApproxEquals(matrix, 1e-5f));
    Mat3 inverse3;
    NOVA_CHECK(context, matrix.TryInverse(inverse3));
    NOVA_CHECK(context, inverse3.ApplyPoint(matrix.ApplyPoint(point)).ApproxEquals(point, 1e-4f));
    NOVA_CHECK(context, matrix.Multiply(inverse3).ApproxEquals(identity3, 1e-4f));
    const Mat3 singular3 = Mat3::FromTransform2D(singular);
    Mat3 sentinel3;
    sentinel3.m[0][0] = 42.0f;
    NOVA_CHECK(context, singular3.Determinant() == 0.0f);
    NOVA_CHECK(context, !singular3.TryInverse(sentinel3));
    NOVA_CHECK(context, sentinel3.m[0][0] == 42.0f);
    Mat3 identityInverse;
    NOVA_CHECK(context, identity3.TryInverse(identityInverse));
    NOVA_CHECK(context, identityInverse.ApproxEquals(identity3));
}

void StrictIntegerMath(TestContext& context) {
    struct DivisionCase {
        int64_t a;
        int64_t b;
        int64_t quotient;
        int64_t remainder;
    };
    const DivisionCase cases[] = {
        {7, 3, 2, 1},     {-7, 3, -3, 2},   {7, -3, -3, -2},  {-7, -3, 2, -1},
        {6, 3, 2, 0},     {-6, 3, -2, 0},   {0, -3, 0, 0},    {1, -10, -1, -9},
        {-1, 10, -1, 9},  {1, 10, 0, 1},    {-1, -10, 0, -1}, {9, 3, 3, 0},
        {-9, -3, 3, 0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int64_t quotient = 0;
        int64_t remainder = 0;
        NOVA_CHECK(context, DivFloor(cases[i].a, cases[i].b, quotient));
        NOVA_CHECK(context, quotient == cases[i].quotient);
        NOVA_CHECK(context, ModFloor(cases[i].a, cases[i].b, remainder));
        NOVA_CHECK(context, remainder == cases[i].remainder);
        NOVA_CHECK(context, cases[i].a == cases[i].b * quotient + remainder);
    }
    bool consistent = true;
    for (int64_t a = -50; a <= 50; ++a) {
        for (int64_t b = -10; b <= 10; ++b) {
            if (b == 0) {
                continue;
            }
            int64_t floorQuotient = 0;
            int64_t floorRemainder = 0;
            if (!DivFloor(a, b, floorQuotient) || !ModFloor(a, b, floorRemainder)) {
                consistent = false;
                continue;
            }
            if (a != b * floorQuotient + floorRemainder) {
                consistent = false;
            }
            if (floorRemainder != 0 && ((floorRemainder < 0) != (b < 0))) {
                consistent = false;
            }
            const int64_t magnitudeRemainder = floorRemainder < 0 ? -floorRemainder : floorRemainder;
            const int64_t magnitudeDivisor = b < 0 ? -b : b;
            if (magnitudeRemainder >= magnitudeDivisor) {
                consistent = false;
            }
            if (b > 0) {
                if (!(floorQuotient * b <= a && a < (floorQuotient + 1) * b)) {
                    consistent = false;
                }
            } else {
                if (!(floorQuotient * b >= a && a > (floorQuotient + 1) * b)) {
                    consistent = false;
                }
            }
        }
    }
    NOVA_CHECK(context, consistent);
    const int64_t maximum = std::numeric_limits<int64_t>::max();
    const int64_t minimum = std::numeric_limits<int64_t>::min();
    int64_t quotient = 123;
    int64_t remainder = 123;
    NOVA_CHECK(context, !DivFloor(1, 0, quotient) && quotient == 123);
    NOVA_CHECK(context, !ModFloor(1, 0, remainder) && remainder == 123);
    NOVA_CHECK(context, !DivFloor(minimum, -1, quotient) && quotient == 123);
    NOVA_CHECK(context, !ModFloor(minimum, -1, remainder) && remainder == 123);
    int32_t quotient32 = 123;
    int32_t remainder32 = 123;
    NOVA_CHECK(context, !DivFloor(std::numeric_limits<int32_t>::min(), -1, quotient32) && quotient32 == 123);
    NOVA_CHECK(context, !ModFloor(std::numeric_limits<int32_t>::min(), -1, remainder32) && remainder32 == 123);
    NOVA_CHECK(context, DivFloor(static_cast<int32_t>(-7), static_cast<int32_t>(3), quotient32) &&
                           quotient32 == -3);
    NOVA_CHECK(context, ModFloor(static_cast<int32_t>(-7), static_cast<int32_t>(3), remainder32) &&
                           remainder32 == 2);

    int64_t out = 555;
    NOVA_CHECK(context, CheckedAdd(2, 3, out) && out == 5);
    out = 555;
    NOVA_CHECK(context, !CheckedAdd(maximum, 1, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, !CheckedAdd(minimum, -1, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, CheckedAdd(maximum, 0, out) && out == maximum);
    out = 555;
    NOVA_CHECK(context, CheckedSub(3, 5, out) && out == -2);
    out = 555;
    NOVA_CHECK(context, !CheckedSub(minimum, 1, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, !CheckedSub(maximum, -1, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, CheckedSub(maximum, maximum, out) && out == 0);
    out = 555;
    NOVA_CHECK(context, CheckedMul(6, -7, out) && out == -42);
    out = 555;
    NOVA_CHECK(context, CheckedMul(0, minimum, out) && out == 0);
    out = 555;
    NOVA_CHECK(context, CheckedMul(minimum, 1, out) && out == minimum);
    out = 555;
    NOVA_CHECK(context, !CheckedMul(minimum, -1, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, !CheckedMul(-1, minimum, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, !CheckedMul(maximum, 2, out) && out == 555);
    out = 555;
    NOVA_CHECK(context, CheckedMul(3037000499LL, 3037000499LL, out));
    NOVA_CHECK(context, out / 3037000499LL == 3037000499LL && out > 0);
    out = 555;
    NOVA_CHECK(context, !CheckedMul(3037000500LL, 3037000500LL, out) && out == 555);
    int32_t out32 = 555;
    NOVA_CHECK(context, !CheckedAdd(std::numeric_limits<int32_t>::max(), 1, out32) && out32 == 555);
    NOVA_CHECK(context, !CheckedMul(65536, 65536, out32) && out32 == 555);
    NOVA_CHECK(context, !CheckedMul(static_cast<int32_t>(-46341), static_cast<int32_t>(-46341), out32) &&
                           out32 == 555);
    NOVA_CHECK(context, CheckedMul(static_cast<int32_t>(46340), static_cast<int32_t>(46340), out32) &&
                           out32 == 2147395600);
}

void Pcg32DeterministicStreamAndSnapshots(TestContext& context) {
    Pcg32 first(42, 7);
    Pcg32 second(42, 7);
    const uint32_t expectedSeq[8] = {1956239935u, 1010964048u, 2769188248u, 3076816759u,
                                     888960798u,  435942894u,  3750715939u, 926258306u};
    uint32_t sequenceA[8] = {};
    uint32_t sequenceB[8] = {};
    for (int i = 0; i < 8; ++i) {
        sequenceA[i] = first.NextU32();
        sequenceB[i] = second.NextU32();
        NOVA_CHECK(context, sequenceA[i] == sequenceB[i]);
        NOVA_CHECK(context, sequenceA[i] == expectedSeq[i]);
    }
    Pcg32 u64Stream(42, 7);
    NOVA_CHECK(context, u64Stream.NextU64() == UINT64_C(8401986544965129808));
    Pcg32 otherStream(42, 8);
    bool streamDiffers = false;
    for (int i = 0; i < 8; ++i) {
        if (otherStream.NextU32() != sequenceA[i]) {
            streamDiffers = true;
        }
    }
    NOVA_CHECK(context, streamDiffers);
    Pcg32 otherSeed(43, 7);
    NOVA_CHECK(context, otherSeed.NextU32() != sequenceA[0]);
    Pcg32 defaultStream;
    Pcg32 seeded(0, 1);
    const uint32_t expectedDefault[4] = {257813417u, 407017181u, 896943092u, 4175973425u};
    for (int i = 0; i < 4; ++i) {
        const uint32_t value = defaultStream.NextU32();
        NOVA_CHECK(context, value == expectedDefault[i]);
        NOVA_CHECK(context, value == seeded.NextU32());
    }

    Pcg32 original(123, 456);
    for (int i = 0; i < 8; ++i) {
        (void)original.NextU32();
    }
    const Pcg32State snapshot = original.Snapshot();
    uint32_t continuation[16] = {};
    for (int i = 0; i < 16; ++i) {
        continuation[i] = original.NextU32();
    }
    Pcg32 restored(9, 9);
    restored.Restore(snapshot);
    NOVA_CHECK(context, restored.State() == snapshot.state && restored.Increment() == snapshot.inc);
    for (int i = 0; i < 16; ++i) {
        NOVA_CHECK(context, restored.NextU32() == continuation[i]);
    }
    Pcg32 copyA(1, 2);
    Pcg32 copyB(1, 2);
    NOVA_CHECK(context, copyA == copyB);
    (void)copyA.NextU32();
    NOVA_CHECK(context, copyA != copyB);
    copyA.Restore(copyB.Snapshot());
    NOVA_CHECK(context, copyA == copyB);

    Pcg32 interleavedA(7, 1);
    Pcg32 interleavedB(7, 2);
    Pcg32 soloA(7, 1);
    Pcg32 soloB(7, 2);
    bool interleaveOk = true;
    for (int i = 0; i < 16; ++i) {
        const uint32_t valueA = interleavedA.NextU32();
        const uint32_t valueB = interleavedB.NextU32();
        if (valueA != soloA.NextU32() || valueB != soloB.NextU32()) {
            interleaveOk = false;
        }
    }
    NOVA_CHECK(context, interleaveOk);

    uint32_t boundValue = 777;
    NOVA_CHECK(context, !first.NextBound(0, boundValue) && boundValue == 777);
    NOVA_CHECK(context, first.NextBound(1, boundValue) && boundValue == 0);
    bool seen[6] = {};
    bool boundsOk = true;
    Pcg32 bounded(5, 9);
    for (int i = 0; i < 600; ++i) {
        uint32_t value = 0;
        if (!bounded.NextBound(6, value) || value >= 6) {
            boundsOk = false;
        } else {
            seen[value] = true;
        }
    }
    bool allSeen = true;
    for (int i = 0; i < 6; ++i) {
        if (!seen[i]) {
            allSeen = false;
        }
    }
    NOVA_CHECK(context, boundsOk && allSeen);
    Pcg32 floats(11, 22);
    bool floatOk = true;
    for (int i = 0; i < 100; ++i) {
        const float value = floats.NextFloat01();
        if (!(value >= 0.0f && value < 1.0f)) {
            floatOk = false;
        }
    }
    NOVA_CHECK(context, floatOk);
    NOVA_CHECK(context, Pcg32().Version() == 1 && Pcg32::kAlgorithmVersion == 1);
}

} // namespace

void RunMathTests(TestContext& context) {
    RunCase(context, "MATH-01 Vec2/Rect2 conventions and zero normalization", Vec2Rect2Conventions);
    RunCase(context, "MATH-02 Transform2D/Mat3 compose and inverse", Transform2DAndMat3ComposeInverse);
    RunCase(context, "MATH-03 strict floor division and checked integer math", StrictIntegerMath);
    RunCase(context, "MATH-04 deterministic PCG32 stream and snapshots", Pcg32DeterministicStreamAndSnapshots);
}

} // namespace nova::test
