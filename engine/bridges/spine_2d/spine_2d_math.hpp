#pragma once

#include <cmath>
#include <cstdint>

#include "spine_2d_types.hpp"

namespace nova::spine_2d {

// ---------------------------------------------------------------------------
// Section 4: Bone Attachment Matrix Math (spine.md §4)
// Column-vector convention: world = H * C * B * L
// ---------------------------------------------------------------------------

// Builds C: converts Spine skeleton space to Nova local space.
// Example (spine.md §4): unitScale = 2.0f, flipY = true -> m00 = 2, m11 = -2.
[[nodiscard]] constexpr Transform2D ComputeSpineToNovaMatrix(float unitScale, bool flipY = true) noexcept {
    return Transform2D(unitScale, 0.0f, 0.0f, 0.0f, flipY ? -unitScale : unitScale, 0.0f);
}

[[nodiscard]] inline bool IsTransformFinite(const Transform2D& t) noexcept {
    return IsFiniteFloat(t.m00) && IsFiniteFloat(t.m01) && IsFiniteFloat(t.m02) && IsFiniteFloat(t.m10) &&
           IsFiniteFloat(t.m11) && IsFiniteFloat(t.m12);
}

// Filters bone matrix B according to selective inheritance flags (spine.md §4).
// Full inheritance preserves signed scale and shear losslessly.
// Selective inheritance strips omitted components; rejects singular or sheared
// transforms that cannot be losslessly separated.
[[nodiscard]] inline Result<Transform2D> FilterBoneTransform(const Transform2D& bone,
                                                             uint8_t inheritMask,
                                                             float shearEpsilon = 1e-4f) noexcept {
    if (!IsTransformFinite(bone)) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite bone transform"), 1));
    }
    if ((inheritMask & kSpineInheritAll) == kSpineInheritAll) {
        return Result<Transform2D>::Success(bone);
    }

    const Vec2 ex(bone.m00, bone.m10);
    const Vec2 ey(bone.m01, bone.m11);
    const float lenX = ex.Length();
    const float lenY = ey.Length();
    const bool needLinear = (inheritMask & (kSpineInheritRotation | kSpineInheritScale | kSpineInheritShear)) != 0u;

    if (needLinear && (lenX <= 1e-6f || lenY <= 1e-6f)) {
        return Result<Transform2D>::Failure(MakeSpineError(
            ErrorCode::SingularMatrix, StringView("cannot selectively decompose singular bone matrix"), 2));
    }

    float cosAngle = 0.0f;
    if (lenX > 1e-6f && lenY > 1e-6f) {
        cosAngle = (ex.x * ey.x + ex.y * ey.y) / (lenX * lenY);
    }
    const bool hasShear = AbsFloat(cosAngle) > shearEpsilon;
    if (hasShear && (inheritMask & kSpineInheritShear) == 0u) {
        return Result<Transform2D>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("cannot losslessly strip shear from sheared bone transform"), 3));
    }

    // If Shear is kept while Rotation or Scale is stripped on a sheared matrix, decomposition is ambiguous.
    if (hasShear && ((inheritMask & kSpineInheritRotation) == 0u || (inheritMask & kSpineInheritScale) == 0u)) {
        return Result<Transform2D>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("cannot strip rotation or scale from sheared bone transform"), 4));
    }

    const float tx = (inheritMask & kSpineInheritTranslation) != 0u ? bone.m02 : 0.0f;
    const float ty = (inheritMask & kSpineInheritTranslation) != 0u ? bone.m12 : 0.0f;

    if ((inheritMask & (kSpineInheritRotation | kSpineInheritScale | kSpineInheritShear)) ==
        (kSpineInheritRotation | kSpineInheritScale | kSpineInheritShear)) {
        return Result<Transform2D>::Success(Transform2D(bone.m00, bone.m01, tx, bone.m10, bone.m11, ty));
    }

    const float rot = (inheritMask & kSpineInheritRotation) != 0u ? std::atan2(ex.y, ex.x) : 0.0f;
    const float cross = ex.x * ey.y - ex.y * ey.x;
    const float sx = (inheritMask & kSpineInheritScale) != 0u ? lenX : 1.0f;
    const float sy = (inheritMask & kSpineInheritScale) != 0u ? (cross < 0.0f ? -lenY : lenY) : 1.0f;

    const float c = std::cos(rot);
    const float s = std::sin(rot);
    return Result<Transform2D>::Success(Transform2D(c * sx, -s * sy, tx, s * sx, c * sy, ty));
}

// Computes H * C * Filter(B) * L (spine.md §4).
[[nodiscard]] inline Result<Transform2D> ComputeBoneAttachmentMatrix(const Transform2D& hostToTarget,
                                                                     const Transform2D& spineToNova,
                                                                     const Transform2D& boneSkeleton,
                                                                     const Transform2D& localOffset,
                                                                     uint8_t inheritMask = kSpineInheritAll) noexcept {
    if (!IsTransformFinite(hostToTarget) || !IsTransformFinite(spineToNova) || !IsTransformFinite(localOffset)) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite transform in bone attachment"), 1));
    }
    const Result<Transform2D> filtered = FilterBoneTransform(boneSkeleton, inheritMask);
    if (filtered.IsErr()) {
        return filtered;
    }
    const Transform2D cb = spineToNova.Compose(filtered.Value());
    const Transform2D hcb = hostToTarget.Compose(cb);
    const Transform2D world = hcb.Compose(localOffset);
    if (!IsTransformFinite(world)) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::Overflow, StringView("non-finite composed bone attachment matrix"), 2));
    }
    return Result<Transform2D>::Success(world);
}

// Computes local transform under newParent so newParent * result == currentWorld.
// Returns ErrorCode::SingularMatrix if newParent is not invertible (spine.md §4).
[[nodiscard]] inline Result<Transform2D> DetachPreservingWorldMatrix(const Transform2D& currentWorld,
                                                                     const Transform2D& newParentWorld) noexcept {
    if (!IsTransformFinite(currentWorld) || !IsTransformFinite(newParentWorld)) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite matrix in detach"), 1));
    }
    Transform2D invNewParent{};
    if (!newParentWorld.TryInverse(invNewParent)) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::SingularMatrix, StringView("new parent matrix is singular"), 2));
    }
    const Transform2D localUnderNewParent = invNewParent.Compose(currentWorld);
    if (!IsTransformFinite(localUnderNewParent)) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::Overflow, StringView("overflow computing detached local matrix"), 3));
    }
    return Result<Transform2D>::Success(localUnderNewParent);
}

// ---------------------------------------------------------------------------
// Section 6: Two-Color Tint, Quantization & Blend Evaluation (spine.md §6)
// ---------------------------------------------------------------------------

[[nodiscard]] inline uint8_t QuantizeChannelUnorm8(float v) noexcept {
    if (!IsFiniteFloat(v) || v <= 0.0f) {
        return 0u;
    }
    if (v >= 1.0f) {
        return 255u;
    }
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

// Explicit per-channel packing into Nova RGBA8 order (never reinterpret vendor packed ints).
[[nodiscard]] inline uint32_t PackLightColorRGBA8(float r, float g, float b, float a) noexcept {
    return render::PackRGBA8(QuantizeChannelUnorm8(r), QuantizeChannelUnorm8(g), QuantizeChannelUnorm8(b),
                             QuantizeChannelUnorm8(a));
}

// Dark tint Unorm8x4: RGB channels quantized, alpha byte reserved 0 (spine.md §6.1).
[[nodiscard]] inline SpineDarkColor2D PackDarkColorRGBA8(float dr, float dg, float db) noexcept {
    return SpineDarkColor2D{
        render::PackRGBA8(QuantizeChannelUnorm8(dr), QuantizeChannelUnorm8(dg), QuantizeChannelUnorm8(db), 0u)};
}

struct SpinePremulFragment {
    float pr = 0.0f;
    float pg = 0.0f;
    float pb = 0.0f;
    float alpha = 0.0f;
};

// spine.md §6.3:
//   t = straight ? rgb * a : rgb
//   P = O * (t * L + (a - t) * D)
//   A = O * a
[[nodiscard]] inline SpinePremulFragment EvaluateTwoColorTint(SpineColor4f texSample,
                                                              SpineAlphaEncoding encoding,
                                                              SpineColor4f lightColor,
                                                              SpineColor4f darkColor,
                                                              float combinedOpacity) noexcept {
    const float a = texSample.a;
    const float tr = (encoding == SpineAlphaEncoding::Straight) ? (texSample.r * a) : texSample.r;
    const float tg = (encoding == SpineAlphaEncoding::Straight) ? (texSample.g * a) : texSample.g;
    const float tb = (encoding == SpineAlphaEncoding::Straight) ? (texSample.b * a) : texSample.b;

    const float o = combinedOpacity;
    SpinePremulFragment frag{};
    frag.pr = o * (tr * lightColor.r + (a - tr) * darkColor.r);
    frag.pg = o * (tg * lightColor.g + (a - tg) * darkColor.g);
    frag.pb = o * (tb * lightColor.b + (a - tb) * darkColor.b);
    frag.alpha = o * a;
    return frag;
}

// spine.md §6.4:
//   Normal:   RGB = P + B*(1 - A),       Alpha = A + b*(1 - A)
//   Additive: RGB = P + B,               Alpha = b   (fragment output (P, 0) under premul blend)
//   Multiply: RGB = P*B + B*(1 - A),     Alpha = A + b*(1 - A)
//   Screen:   RGB = P + B*(1 - P),       Alpha = A + b*(1 - A)
[[nodiscard]] inline SpineColor4f CompositeSpineBlend(SpineBlendMode mode,
                                                      SpinePremulFragment src,
                                                      SpineColor4f dst) noexcept {
    SpineColor4f out{};
    switch (mode) {
        case SpineBlendMode::Normal:
            out.r = src.pr + dst.r * (1.0f - src.alpha);
            out.g = src.pg + dst.g * (1.0f - src.alpha);
            out.b = src.pb + dst.b * (1.0f - src.alpha);
            out.a = src.alpha + dst.a * (1.0f - src.alpha);
            break;
        case SpineBlendMode::Additive:
            out.r = src.pr + dst.r;
            out.g = src.pg + dst.g;
            out.b = src.pb + dst.b;
            out.a = dst.a;
            break;
        case SpineBlendMode::Multiply:
            out.r = src.pr * dst.r + dst.r * (1.0f - src.alpha);
            out.g = src.pg * dst.g + dst.g * (1.0f - src.alpha);
            out.b = src.pb * dst.b + dst.b * (1.0f - src.alpha);
            out.a = src.alpha + dst.a * (1.0f - src.alpha);
            break;
        case SpineBlendMode::Screen:
            out.r = src.pr + dst.r * (1.0f - src.pr);
            out.g = src.pg + dst.g * (1.0f - src.pg);
            out.b = src.pb + dst.b * (1.0f - src.pb);
            out.a = src.alpha + dst.a * (1.0f - src.alpha);
            break;
    }
    return out;
}

// ---------------------------------------------------------------------------
// Section 5.3: Clipping Polygon Validation & 16-bit Upper Bound Estimation
// ---------------------------------------------------------------------------

namespace detail {

[[nodiscard]] inline float Cross2D(Vec2 a, Vec2 b, Vec2 c) noexcept {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

[[nodiscard]] inline bool OnSegment(Vec2 a, Vec2 b, Vec2 p, float eps = 1e-6f) noexcept {
    const float minX = a.x < b.x ? a.x : b.x;
    const float maxX = a.x > b.x ? a.x : b.x;
    const float minY = a.y < b.y ? a.y : b.y;
    const float maxY = a.y > b.y ? a.y : b.y;
    return p.x >= minX - eps && p.x <= maxX + eps && p.y >= minY - eps && p.y <= maxY + eps;
}

[[nodiscard]] inline bool SegmentsIntersect(Vec2 p1, Vec2 p2, Vec2 p3, Vec2 p4, float eps = 1e-6f) noexcept {
    const float d1 = Cross2D(p3, p4, p1);
    const float d2 = Cross2D(p3, p4, p2);
    const float d3 = Cross2D(p1, p2, p3);
    const float d4 = Cross2D(p1, p2, p4);

    if (((d1 > eps && d2 < -eps) || (d1 < -eps && d2 > eps)) &&
        ((d3 > eps && d4 < -eps) || (d3 < -eps && d4 > eps))) {
        return true;
    }
    if (AbsFloat(d1) <= eps && OnSegment(p3, p4, p1, eps)) {
        return true;
    }
    if (AbsFloat(d2) <= eps && OnSegment(p3, p4, p2, eps)) {
        return true;
    }
    if (AbsFloat(d3) <= eps && OnSegment(p1, p2, p3, eps)) {
        return true;
    }
    if (AbsFloat(d4) <= eps && OnSegment(p1, p2, p4, eps)) {
        return true;
    }
    return false;
}

} // namespace detail

// Rejects non-finite, <3 vertices, zero-area, or self-intersecting polygons (spine.md §5.3).
[[nodiscard]] inline Result<void> ValidateSimpleClipPolygon(Span<const Vec2> polygon) noexcept {
    const size_t n = polygon.Size();
    if (n < 3u || n > kMaxClipPolygonVertices) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("clip polygon vertex count out of valid range"), static_cast<uint32_t>(n)));
    }
    double doubleArea = 0.0;
    for (size_t i = 0; i < n; ++i) {
        if (!polygon[i].IsFinite()) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("clip polygon contains non-finite vertex"), static_cast<uint32_t>(i)));
        }
        const Vec2& a = polygon[i];
        const Vec2& b = polygon[(i + 1u) % n];
        if ((b - a).LengthSquared() <= 1e-10f) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("clip polygon contains degenerate zero-length edge"),
                static_cast<uint32_t>(i)));
        }
        doubleArea += static_cast<double>(a.x) * static_cast<double>(b.y) -
                      static_cast<double>(b.x) * static_cast<double>(a.y);
    }
    if (doubleArea > -1e-6 && doubleArea < 1e-6) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("clip polygon has zero area"), 0));
    }

    // Reject self-intersecting non-adjacent edges.
    for (size_t i = 0; i < n; ++i) {
        const Vec2 a1 = polygon[i];
        const Vec2 a2 = polygon[(i + 1u) % n];
        for (size_t j = i + 2u; j < n; ++j) {
            if (i == 0u && j == n - 1u) {
                continue; // Adjacent wrapping edge
            }
            const Vec2 b1 = polygon[j];
            const Vec2 b2 = polygon[(j + 1u) % n];
            if (detail::SegmentsIntersect(a1, a2, b1, b2)) {
                return Result<void>::Failure(MakeSpineError(
                    ErrorCode::InvalidArgument, StringView("clip polygon is self-intersecting"),
                    static_cast<uint32_t>(j)));
            }
        }
    }
    return Result<void>::Success();
}

// Geometric conservative upper bound using checked 64-bit arithmetic (spine.md §5.3):
//   For simple n-gon (at most n-2 convex pieces), T triangles produce at most:
//     V = T * (n - 2) * (n + 3)
//     I = 3 * T * (n - 2) * (n + 1)
//   For a known single convex k-gon (isSingleConvex = true):
//     V = T * (k + 3)
//     I = 3 * T * (k + 1)
//   Additionally checks that V <= maxVertices16 (<= 65535) to prevent Spine 4.2 16-bit truncation.
[[nodiscard]] inline Result<void> EstimateClipUpperBounds(uint32_t triangleCount,
                                                          uint32_t polygonVertexCount,
                                                          bool isSingleConvex,
                                                          uint32_t& outMaxVertices,
                                                          uint32_t& outMaxIndices,
                                                          uint32_t vertexBudget = kMaxClipOutputVertices16,
                                                          uint32_t indexBudget = kMaxClipOutputIndices16) noexcept {
    outMaxVertices = 0;
    outMaxIndices = 0;
    if (polygonVertexCount < 3u || polygonVertexCount > kMaxClipPolygonVertices) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid clip polygon vertex count"), 1));
    }
    if (triangleCount == 0u) {
        return Result<void>::Success();
    }

    const uint64_t t = triangleCount;
    const uint64_t n = polygonVertexCount;
    const uint64_t pieces = isSingleConvex ? 1u : (n - 2u);
    const uint64_t vertsPerPiece = n + 3u;
    const uint64_t trisPerPiece = n + 1u;

    // Checked multiplication against 64-bit overflow and budget.
    if (pieces > UINT64_MAX / vertsPerPiece) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::Overflow, StringView("clip vertex estimate overflow"), 2));
    }
    const uint64_t perTriVerts = pieces * vertsPerPiece;
    if (t > UINT64_MAX / perTriVerts) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::Overflow, StringView("clip vertex total overflow"), 3));
    }
    const uint64_t estVerts = t * perTriVerts;

    if (pieces > UINT64_MAX / trisPerPiece) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::Overflow, StringView("clip index estimate overflow"), 4));
    }
    const uint64_t perTriTris = pieces * trisPerPiece;
    if (t > UINT64_MAX / perTriTris || (t * perTriTris) > UINT64_MAX / 3u) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::Overflow, StringView("clip index total overflow"), 5));
    }
    const uint64_t estIndices = t * perTriTris * 3u;

    const uint64_t effectiveVertBudget = vertexBudget < kMaxClipOutputVertices16 ? vertexBudget : kMaxClipOutputVertices16;
    if (estVerts > effectiveVertBudget || estIndices > indexBudget) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::OutOfCapacity, StringView("clipping upper bound exceeds 16-bit or configured budget"), 6));
    }

    outMaxVertices = static_cast<uint32_t>(estVerts);
    outMaxIndices = static_cast<uint32_t>(estIndices);
    return Result<void>::Success();
}

} // namespace nova::spine_2d
