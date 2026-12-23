#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "spn1_format.hpp"
#include "text/string_view.hpp"

// Pure Nova value types crossing the P03 -> P16 private-bridge boundary.
// Strict ADR-0012 compliance: zero STL containers, zero vendor Spine headers.

namespace nova::spine {

inline constexpr uint32_t kMaxSpineEventTextBytes = 64u;
inline constexpr uint32_t kMaxSpineTracks = 16u;
inline constexpr uint32_t kMaxSpineClip16BitIndices = 65535u;

// Generational handle for immutable shared Spine skeleton asset loaded via P03.
struct SpineAssetHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const SpineAssetHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const SpineAssetHandle& other) const noexcept { return !(*this == other); }
};

// Generational handle for a single character instance owned by the private bridge.
struct SpineInstanceHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const SpineInstanceHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const SpineInstanceHandle& other) const noexcept {
        return !(*this == other);
    }
};

// Opaque handle identifying an isolated mutable Sequence/LinkedMesh working domain
// during concurrent evaluation (spine.md §7.1).
struct SpineWorkingDomainHandle {
    uint32_t domainIndex = 0u;
    uint32_t leaseGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return leaseGeneration != 0u; }
};

// Matches nova::render::Vertex2D (20 bytes, renderer_2d/draw_types.hpp:232).
struct SpineVertex20B {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t lightColorRGBA = 0xFFFFFFFFu;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(SpineVertex20B) == 20u);
static_assert(offsetof(SpineVertex20B, x) == 0u);
static_assert(offsetof(SpineVertex20B, y) == 4u);
static_assert(offsetof(SpineVertex20B, lightColorRGBA) == 8u);
static_assert(offsetof(SpineVertex20B, u) == 12u);
static_assert(offsetof(SpineVertex20B, v) == 16u);

// Extended Unorm8x4 stream for two-color tint (spine.md §6.1: RGB = dark color, byte 3 = 0).
struct SpineDarkColor4B {
    uint32_t darkColorRGB0 = 0x00000000u;
};
static_assert(sizeof(SpineDarkColor4B) == 4u);

enum class SpineBlendMode : uint8_t {
    Normal = 0u,
    Additive = 1u,
    Multiply = 2u,
    Screen = 3u,
};

enum class SpineSegmentKind : uint8_t {
    Mesh = 0u,
    InterleaveBefore = 1u,
    InterleaveAfter = 2u,
};

enum class SpineTrackEventKind : uint8_t {
    Start = 0u,
    Interrupt = 1u,
    End = 2u,
    Dispose = 3u,
    Complete = 4u,
    UserEvent = 5u,
};

enum class SpineSequenceIsolationPolicy : uint8_t {
    SerialOnly = 0u,
    IsolatedWorkingCopies = 1u,
};

// Read-only metadata returned by the private bridge upon loading a validated SPN1 payload.
struct SpineAssetDesc {
    uint64_t assetGuid = 0u;
    uint64_t contentVersion = 0u;
    Spn1Format format = Spn1Format::Json;
    uint16_t exportMajor = 0u;
    uint16_t exportMinor = 0u;
    uint16_t exportPatch = 0u;
    float importScale = 1.0f;
    uint32_t requiredCapabilities = 0u;
    uint32_t pageCount = 0u;
    uint32_t boneCount = 0u;
    uint32_t slotCount = 0u;
    uint32_t skinCount = 0u;
    uint32_t animationCount = 0u;
    bool hasSharedSequenceAttachments = false;
    bool allowsParallelWorkingDomains = false;
};

struct SpineTrackCommand {
    uint32_t trackIndex = 0u;
    uint32_t animationKey = 0u;
    bool loop = false;
    bool isQueue = false;
    bool isEmptyFade = false;
    float delaySeconds = 0.0f;
    float mixDurationSeconds = -1.0f; // < 0 uses default mix table
    float alpha = 1.0f;
    float eventThreshold = 0.0f;
};

struct SpineSkinLayerEntry {
    uint32_t skinKey = 0u;
};

struct SpineAttachmentOverride {
    uint32_t slotKey = 0u;
    uint32_t attachmentKey = 0u; // 0 with explicitClear=true clears the slot attachment
    bool explicitClear = false;
    bool clearOverride = false; // removes override so animation/skin resumes control
};

struct SpineSlotBoundaryRule {
    uint32_t slotKey = 0u;
    uint32_t bindingId = 0u;
    bool emitBefore = false;
    bool emitAfter = false;
    bool followSlotVisibility = false;
};

struct SpineMeshSegment {
    uint32_t segmentOrder = 0u;
    SpineSegmentKind kind = SpineSegmentKind::Mesh;
    uint32_t slotKey = 0u;
    uint32_t bindingId = 0u; // valid for InterleaveBefore / InterleaveAfter
    uint32_t pageIndex = 0u;
    uint64_t textureGuid = 0u;
    SpineBlendMode blendMode = SpineBlendMode::Normal;
    bool usesTwoColorTint = false;
    bool isClipped = false;
    uint32_t vertexOffset = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexOffset = 0u;
    uint32_t indexCount = 0u;
};

struct SpineBonePose {
    uint32_t boneKey = 0u;
    Transform2D skeletonAffine = Transform2D::Identity();
    bool active = true;
};

struct SpineTrackEvent {
    uint32_t instanceGeneration = 0u;
    uint64_t playId = 0u;
    uint32_t trackIndex = 0u;
    uint32_t loopIndex = 0u;
    SpineTrackEventKind kind = SpineTrackEventKind::Start;
    float localTime = 0.0f;
    uint32_t sourceOrder = 0u;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    uint32_t stringLen = 0u;
    char stringBytes[kMaxSpineEventTextBytes]{};
    // Append only. Never use the payload string as the event's identifier.
    uint32_t eventNameLen = 0u;
    char eventNameBytes[kMaxSpineEventTextBytes]{};
    bool eventNameTruncated = false;
    bool stringValueTruncated = false;

    // Both limits count UTF-8 bytes, with one byte reserved for the terminator.
    // An oversized name is suppressed, never dispatched as another name's prefix.
    // A genuine empty field has length zero and its truncation flag remains clear.
    void AssignText(StringView name, StringView value) noexcept {
        eventNameTruncated = name.Size() >= sizeof(eventNameBytes);
        eventNameLen = eventNameTruncated ? 0u : static_cast<uint32_t>(name.Size());
        if (eventNameLen != 0u) memcpy(eventNameBytes, name.Data(), eventNameLen);
        eventNameBytes[eventNameLen] = '\0';

        stringValueTruncated = value.Size() >= sizeof(stringBytes);
        size_t length = stringValueTruncated ? sizeof(stringBytes) - 1u : value.Size();
        if (stringValueTruncated) {
            while (length && (static_cast<uint8_t>(value.Data()[length]) & 0xc0u) == 0x80u) --length;
        }
        stringLen = static_cast<uint32_t>(length);
        if (stringLen != 0u) memcpy(stringBytes, value.Data(), stringLen);
        stringBytes[stringLen] = '\0';
    }
};

// Coordinate conversion C from Spine skeleton space to Nova local space (spine.md §4).
struct SpineCoordinateMapping {
    float unitsToPixels = 1.0f;
    bool flipYToDown = true;

    [[nodiscard]] constexpr Transform2D ToTransform2D() const noexcept {
        return Transform2D(unitsToPixels, 0.0f, 0.0f, 0.0f, flipYToDown ? -unitsToPixels : unitsToPixels, 0.0f);
    }
};

// Computes H * C * B * L * (0,0,1) per spine.md §4.
[[nodiscard]] constexpr Vec2 ComputeAttachmentWorldPosition(const Transform2D& hostTransformH,
                                                            const SpineCoordinateMapping& coordMapC,
                                                            const Transform2D& boneSkeletonAffineB,
                                                            const Transform2D& localOffsetL) noexcept {
    const Transform2D c = coordMapC.ToTransform2D();
    const Transform2D combined = hostTransformH.Compose(c).Compose(boneSkeletonAffineB).Compose(localOffsetL);
    return combined.Apply(Vec2(0.0f, 0.0f));
}

// Re-parents an attachment while preserving world position: newLocal = inverse(newParent) * worldTransform.
// Returns ErrorCode::SingularMatrix if newParent is non-invertible (spine.md §4).
[[nodiscard]] inline Result<Transform2D> ComputeDetachedLocalTransform(const Transform2D& newParentWorld,
                                                                       const Transform2D& currentWorld) noexcept {
    Transform2D invParent{};
    if (!newParentWorld.TryInverse(invParent)) {
        return Result<Transform2D>::Failure(
            Error{ErrorCode::SingularMatrix, StringView::FromBytes("Spine.Attachment", 16),
                  StringView::FromBytes("new parent transform is singular", 32), 0u});
    }
    return Result<Transform2D>::Success(invParent.Compose(currentWorld));
}

// Spine 4.2 two-color premultiplied fragment math reference (spine.md §6.3 & §6.4).
struct SpineColor4F {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

[[nodiscard]] constexpr SpineColor4F EvaluateTwoColorPremulFragment(SpineColor4F texSample, bool texIsPremultiplied,
                                                                    SpineColor4F lightTint, SpineColor4F darkTint,
                                                                    float opacityO, SpineBlendMode mode) noexcept {
    const float a = texSample.a;
    const float tr = texIsPremultiplied ? texSample.r : (texSample.r * a);
    const float tg = texIsPremultiplied ? texSample.g : (texSample.g * a);
    const float tb = texIsPremultiplied ? texSample.b : (texSample.b * a);
    const float pr = opacityO * (tr * lightTint.r + (a - tr) * darkTint.r);
    const float pg = opacityO * (tg * lightTint.g + (a - tg) * darkTint.g);
    const float pb = opacityO * (tb * lightTint.b + (a - tb) * darkTint.b);
    const float pa = (mode == SpineBlendMode::Additive) ? 0.0f : (opacityO * a);
    return SpineColor4F{pr, pg, pb, pa};
}

[[nodiscard]] constexpr SpineColor4F CompositeSpineBlend(SpineColor4F fragP, SpineColor4F dstB,
                                                         SpineBlendMode mode) noexcept {
    const float oneMinusA = 1.0f - fragP.a;
    switch (mode) {
        case SpineBlendMode::Normal:
            return SpineColor4F{fragP.r + dstB.r * oneMinusA, fragP.g + dstB.g * oneMinusA,
                                fragP.b + dstB.b * oneMinusA, fragP.a + dstB.a * oneMinusA};
        case SpineBlendMode::Additive:
            return SpineColor4F{fragP.r + dstB.r, fragP.g + dstB.g, fragP.b + dstB.b, dstB.a};
        case SpineBlendMode::Multiply:
            return SpineColor4F{fragP.r * dstB.r + dstB.r * oneMinusA, fragP.g * dstB.g + dstB.g * oneMinusA,
                                fragP.b * dstB.b + dstB.b * oneMinusA, fragP.a + dstB.a * oneMinusA};
        case SpineBlendMode::Screen:
            return SpineColor4F{fragP.r + dstB.r * (1.0f - fragP.r), fragP.g + dstB.g * (1.0f - fragP.g),
                                fragP.b + dstB.b * (1.0f - fragP.b), fragP.a + dstB.a * oneMinusA};
    }
    return dstB;
}

// Wide-integer preflight for 16-bit SkeletonClipping safety (spine.md §5.3).
// For a simple polygon with n contour vertices (at most n-2 convex pieces; or convexPieces if known),
// T source triangles produce at most:
//   V = T * convexPieces * (k + 3)
//   I = 3 * T * convexPieces * (k + 1)
// Rejects overflow or values exceeding 16-bit index capacity before invoking the vendor clipper.
struct SpineClipPreflightResult {
    uint64_t estimatedMaxVertices = 0u;
    uint64_t estimatedMaxIndices = 0u;
    uint32_t recommendedChunkTriangles = 0u;
    bool safeForSingle16BitCall = false;
};

[[nodiscard]] inline Result<SpineClipPreflightResult> PreflightSpineClipBounds(
    uint32_t sourceTrianglesT, uint32_t contourVerticesN, uint32_t knownConvexPieces = 0u,
    uint32_t maxOutputVerticesBudget = kMaxSpineClip16BitIndices,
    uint32_t maxOutputIndicesBudget = kMaxSpineClip16BitIndices * 3u) noexcept {
    if (contourVerticesN < 3u) {
        return Result<SpineClipPreflightResult>::Failure(
            Error{ErrorCode::InvalidArgument, StringView::FromBytes("Spine.Clip", 10),
                  StringView::FromBytes("clip contour requires at least 3 vertices", 39), contourVerticesN});
    }
    if (sourceTrianglesT == 0u) {
        SpineClipPreflightResult empty{};
        empty.safeForSingle16BitCall = true;
        return Result<SpineClipPreflightResult>::Success(empty);
    }

    const uint64_t pieces = (knownConvexPieces > 0u) ? static_cast<uint64_t>(knownConvexPieces)
                                                     : static_cast<uint64_t>(contourVerticesN - 2u);
    const uint64_t k = static_cast<uint64_t>(contourVerticesN);
    const uint64_t kPlus3 = k + 3u;
    const uint64_t kPlus1 = k + 1u;
    if (pieces > UINT64_MAX / kPlus3 || pieces > UINT64_MAX / kPlus1) {
        return Result<SpineClipPreflightResult>::Failure(
            Error{ErrorCode::Overflow, StringView::FromBytes("Spine.Clip", 10),
                  StringView::FromBytes("clip per-triangle vertex estimate u64 overflow", 46), 0u});
    }
    const uint64_t perTriVerts = pieces * kPlus3;
    const uint64_t piecesTimesKPlus1 = pieces * kPlus1;
    if (piecesTimesKPlus1 > UINT64_MAX / 3u) {
        return Result<SpineClipPreflightResult>::Failure(
            Error{ErrorCode::Overflow, StringView::FromBytes("Spine.Clip", 10),
                  StringView::FromBytes("clip per-triangle index estimate u64 overflow", 45), 0u});
    }
    const uint64_t perTriIndices = 3u * piecesTimesKPlus1;

    const uint64_t t = static_cast<uint64_t>(sourceTrianglesT);
    if (t > UINT64_MAX / perTriVerts || t > UINT64_MAX / perTriIndices) {
        return Result<SpineClipPreflightResult>::Failure(
            Error{ErrorCode::Overflow, StringView::FromBytes("Spine.Clip", 10),
                  StringView::FromBytes("clip total estimate u64 overflow", 32), 0u});
    }

    const uint64_t estVerts = t * perTriVerts;
    const uint64_t estIndices = t * perTriIndices;
    if (estVerts > maxOutputVerticesBudget || estIndices > maxOutputIndicesBudget) {
        return Result<SpineClipPreflightResult>::Failure(
            Error{ErrorCode::OutOfCapacity, StringView::FromBytes("Spine.Clip", 10),
                  StringView::FromBytes("clip output exceeds 16-bit or frame budget", 40),
                  static_cast<uint32_t>(estVerts > UINT32_MAX ? UINT32_MAX : estVerts)});
    }

    SpineClipPreflightResult res{};
    res.estimatedMaxVertices = estVerts;
    res.estimatedMaxIndices = estIndices;
    res.safeForSingle16BitCall = (estVerts <= kMaxSpineClip16BitIndices && estIndices <= kMaxSpineClip16BitIndices);
    res.recommendedChunkTriangles =
        perTriIndices > 0u ? static_cast<uint32_t>(kMaxSpineClip16BitIndices / perTriIndices) : 0u;
    if (res.recommendedChunkTriangles == 0u) {
        return Result<SpineClipPreflightResult>::Failure(
            Error{ErrorCode::OutOfCapacity, StringView::FromBytes("Spine.Clip", 10),
                  StringView::FromBytes("single triangle clip exceeds 16-bit index limit", 46), contourVerticesN});
    }
    return Result<SpineClipPreflightResult>::Success(res);
}

// Caller-supplied output buffers for one pose evaluation (zero hidden allocation in hot path).
struct SpineEvaluationBuffers {
    Span<SpineVertex20B> vertices{};
    Span<SpineDarkColor4B> darkColors{}; // optional if single-color; must match vertices size if two-color
    Span<uint16_t> indices{};
    Span<SpineMeshSegment> segments{};
    Span<SpineBonePose> bonePoses{};
    Span<SpineTrackEvent> events{};
};

struct SpineEvaluationOutput {
    uint32_t poseVersion = 0u;
    uint32_t vertexCount = 0u;
    uint32_t darkColorCount = 0u;
    uint32_t indexCount = 0u;
    uint32_t segmentCount = 0u;
    uint32_t bonePoseCount = 0u;
    uint32_t eventCount = 0u;
    uint32_t requiredVertices = 0u;
    uint32_t requiredIndices = 0u;
    uint32_t requiredSegments = 0u;
    uint32_t requiredBonePoses = 0u;
    uint32_t requiredEvents = 0u;
    uint32_t workingDomainIndex = 0u;
    uintptr_t workingAttachmentAddressTag = 0u; // opaque non-dereferenceable address tag for aliasing audits
    Rect2 localBounds{};
    bool clipActiveLeaked = false;
};

struct SpineWorkingDomainStats {
    uint32_t configuredMaxDomains = 0u;
    uint32_t activeDomainLeases = 0u;
    uint32_t totalAcquisitions = 0u;
    uint32_t domainExhaustionRejections = 0u;
    uint32_t detectedAliasingViolations = 0u;
};

struct SpineBridgeConfig {
    uint32_t maxAssets = 64u;
    uint32_t maxInstances = 256u;
    uint32_t maxWorkingDomains = 4u;
    SpineSequenceIsolationPolicy isolationPolicy = SpineSequenceIsolationPolicy::IsolatedWorkingCopies;
    Spn1BudgetLimits spn1Limits{};
};

} // namespace nova::spine
