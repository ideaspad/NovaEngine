#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#include "draw_types.hpp"
#include "foundation.hpp"

namespace nova::presentation::sprites {

inline constexpr uint32_t kMaxAtlasPages = 64u;
inline constexpr uint32_t kMaxAtlasTiles = 4096u;
inline constexpr uint32_t kMinAtlasDimension = 3u;
inline constexpr uint32_t kMaxAtlasDimension = 4096u;
inline constexpr uint32_t kNsm1HeaderBytes = 64u;
inline constexpr uint32_t kNsm1RowBytes = 80u;
inline constexpr uint32_t kNsm1FormatVersion = 1u;
inline constexpr uint32_t kNsm1FlagRotated90CW = 1u << 0u;
inline constexpr uint32_t kNsm1FlagFullyTransparent = 1u << 1u;
inline constexpr uint32_t kNsm1KnownFlagsMask = kNsm1FlagRotated90CW | kNsm1FlagFullyTransparent;
inline constexpr uint32_t kNat2FlagPremultiplied = 1u << 0u;
inline constexpr uint32_t kNat2FlagExtruded = 1u << 1u;
inline constexpr uint32_t kNat2KnownFlagsMask = kNat2FlagPremultiplied | kNat2FlagExtruded;
inline constexpr uint32_t kMaxSortingGroupDepth = 64u;
inline constexpr uint32_t kDefaultMaxTiledCells = 16384u;

static_assert(kMaxAtlasPages > 0u && kMaxAtlasPages <= 256u);
static_assert(kMaxAtlasTiles > 0u);
static_assert(kMinAtlasDimension >= 3u && kMinAtlasDimension <= kMaxAtlasDimension && kMaxAtlasDimension <= 65535u);
static_assert(kNsm1HeaderBytes == 64u && kNsm1RowBytes == 80u && kNsm1FormatVersion == 1u);
static_assert((kNsm1FlagRotated90CW & kNsm1FlagFullyTransparent) == 0u);
static_assert(kNsm1KnownFlagsMask == (kNsm1FlagRotated90CW | kNsm1FlagFullyTransparent));
static_assert((kNat2FlagPremultiplied & kNat2FlagExtruded) == 0u);
static_assert(kNat2KnownFlagsMask == (kNat2FlagPremultiplied | kNat2FlagExtruded));
static_assert(kMaxSortingGroupDepth > 0u && kDefaultMaxTiledCells > 0u);

[[nodiscard]] constexpr bool IsValidNsm1Flags(uint32_t flags) noexcept {
    return (flags & ~kNsm1KnownFlagsMask) == 0u;
}

[[nodiscard]] constexpr bool IsValidNat2Flags(uint32_t flags) noexcept {
    return (flags & ~kNat2KnownFlagsMask) == 0u;
}

// Tagged image reference (sprite.md §1.1). Exactly one tag is active.
enum class SpriteImageTag : uint8_t {
    None = 0u,
    Texture = 1u,       // Whole standalone texture: UV [0,0]..[1,1]
    TextureRegion = 2u, // Standalone texture normalized UV region: 0 <= u0 < u1 <= 1, 0 <= v0 < v1 <= 1
    Sprite = 3u,        // Logical sub-sprite resolved via NSM1 + NAT2
};
static_assert(sizeof(SpriteImageTag) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteImageTag(SpriteImageTag tag) noexcept {
    return tag == SpriteImageTag::None || tag == SpriteImageTag::Texture ||
           tag == SpriteImageTag::TextureRegion || tag == SpriteImageTag::Sprite;
}

[[nodiscard]] constexpr bool IsBoundSpriteImageTag(SpriteImageTag tag) noexcept {
    return tag == SpriteImageTag::Texture || tag == SpriteImageTag::TextureRegion || tag == SpriteImageTag::Sprite;
}

struct SpriteImageRef {
    SpriteImageTag tag = SpriteImageTag::None;
    uint64_t guid = 0u;
    uint32_t variant = 0u;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
    bool hasExplicitUvRegion = false;

    [[nodiscard]] static constexpr SpriteImageRef MakeTexture(uint64_t textureGuid, uint32_t variantId = 0u) noexcept {
        SpriteImageRef ref{};
        ref.tag = SpriteImageTag::Texture;
        ref.guid = textureGuid;
        ref.variant = variantId;
        return ref;
    }

    [[nodiscard]] static constexpr SpriteImageRef MakeTextureRegion(uint64_t textureGuid, float minU, float minV,
                                                                    float maxU, float maxV,
                                                                    uint32_t variantId = 0u) noexcept {
        SpriteImageRef ref{};
        ref.tag = SpriteImageTag::TextureRegion;
        ref.guid = textureGuid;
        ref.variant = variantId;
        ref.u0 = minU;
        ref.v0 = minV;
        ref.u1 = maxU;
        ref.v1 = maxV;
        ref.hasExplicitUvRegion = true;
        return ref;
    }

    [[nodiscard]] static constexpr SpriteImageRef MakeSprite(uint64_t spriteGuid, uint32_t variantId = 0u) noexcept {
        SpriteImageRef ref{};
        ref.tag = SpriteImageTag::Sprite;
        ref.guid = spriteGuid;
        ref.variant = variantId;
        return ref;
    }
};
static_assert(std::is_trivially_copyable_v<SpriteImageRef>);
static_assert(std::is_standard_layout_v<SpriteImageRef>);

[[nodiscard]] constexpr bool IsValidSpriteImageRef(const SpriteImageRef& ref) noexcept {
    if (!IsBoundSpriteImageTag(ref.tag) || ref.guid == 0u) {
        return false;
    }
    if (ref.tag == SpriteImageTag::TextureRegion) {
        if (!ref.hasExplicitUvRegion) {
            return false;
        }
        if (!IsFiniteFloat(ref.u0) || !IsFiniteFloat(ref.v0) || !IsFiniteFloat(ref.u1) || !IsFiniteFloat(ref.v1)) {
            return false;
        }
        return ref.u0 >= 0.0f && ref.u1 <= 1.0f && ref.u0 < ref.u1 && ref.v0 >= 0.0f && ref.v1 <= 1.0f &&
               ref.v0 < ref.v1;
    }
    return !ref.hasExplicitUvRegion;
}

[[nodiscard]] inline Result<void> ValidateSpriteImageRef(const SpriteImageRef& ref) noexcept {
    if (ref.tag == SpriteImageTag::None) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                                           StringView("sprite image ref tag is None"), 0u});
    }
    if (!IsBoundSpriteImageTag(ref.tag)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                                           StringView("sprite image ref tag is invalid"), 6u});
    }
    if (ref.guid == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                                           StringView("sprite image ref GUID must be non-zero"), 1u});
    }
    if (ref.tag == SpriteImageTag::TextureRegion) {
        if (!ref.hasExplicitUvRegion) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                                               StringView("TextureRegion requires explicit UV endpoints"), 2u});
        }
        if (!IsFiniteFloat(ref.u0) || !IsFiniteFloat(ref.v0) || !IsFiniteFloat(ref.u1) || !IsFiniteFloat(ref.v1)) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                                               StringView("TextureRegion UV endpoints must be finite"), 3u});
        }
        if (ref.u0 < 0.0f || ref.u1 > 1.0f || !(ref.u0 < ref.u1) || ref.v0 < 0.0f || ref.v1 > 1.0f ||
            !(ref.v0 < ref.v1)) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                                               StringView("TextureRegion UV must satisfy 0 <= min < max <= 1"), 4u});
        }
    } else if (ref.hasExplicitUvRegion) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("P14.SpriteRef"),
                  StringView("explicit UV region is forbidden for Texture or Sprite tags"), 5u});
    }
    return Result<void>::Success();
}

enum class SpriteDrawMode : uint8_t {
    Simple = 0u,
    Sliced9 = 1u,
    Tiled = 2u,
    TightMesh = 3u,
};
static_assert(sizeof(SpriteDrawMode) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteDrawMode(SpriteDrawMode mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(SpriteDrawMode::TightMesh);
}

enum class SpriteTileMode : uint8_t {
    Continuous = 0u,
    Adaptive = 1u,
};
static_assert(sizeof(SpriteTileMode) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteTileMode(SpriteTileMode mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(SpriteTileMode::Adaptive);
}

enum class SpriteSortMode : uint8_t {
    NormalPainterOrder = 0u,
    LocalAxis = 1u,
    TransparentDepth = 2u,
    OpaqueDepth = 3u,
};
static_assert(sizeof(SpriteSortMode) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteSortMode(SpriteSortMode mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(SpriteSortMode::OpaqueDepth);
}

enum class SpriteMaskInteraction : uint8_t {
    None = 0u,
    VisibleInsideMask = 1u,
    VisibleOutsideMask = 2u,
};
static_assert(sizeof(SpriteMaskInteraction) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteMaskInteraction(SpriteMaskInteraction mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(SpriteMaskInteraction::VisibleOutsideMask);
}

enum class SpriteAnchorMode : uint8_t {
    Pivot = 0u,
    Center = 1u,
    BottomCenter = 2u,
};
static_assert(sizeof(SpriteAnchorMode) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteAnchorMode(SpriteAnchorMode mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(SpriteAnchorMode::BottomCenter);
}

enum class SpriteGeometryPath : uint8_t {
    None = 0u,
    InstancedQuad48B = 1u,
    IndexedMesh20B = 2u,
};
static_assert(sizeof(SpriteGeometryPath) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteGeometryPath(SpriteGeometryPath path) noexcept {
    return static_cast<uint8_t>(path) <= static_cast<uint8_t>(SpriteGeometryPath::IndexedMesh20B);
}

enum class SpriteRequestState : uint8_t {
    Unbound = 0u,
    Pending = 1u,
    Ready = 2u,
    Failed = 3u,
};
static_assert(sizeof(SpriteRequestState) == 1u);

[[nodiscard]] constexpr bool IsValidSpriteRequestState(SpriteRequestState state) noexcept {
    return static_cast<uint8_t>(state) <= static_cast<uint8_t>(SpriteRequestState::Failed);
}

enum class SpriteBatchBreakReason : uint8_t {
    None = 0u,
    FirstSegment = 1u,
    TargetOrViewport = 2u,
    Canvas = 3u,
    OrderBarrier = 4u,
    ClipState = 5u,
    StencilState = 6u,
    Pipeline = 7u,
    VertexLayout = 8u,
    Material = 9u,
    ParamPage = 10u,
    Sampler = 11u,
    TextureSlotsFull = 12u,
    ElementLimit = 13u,
    VertexOrIndexLimit = 14u,
    Count = 15u,
};
static_assert(sizeof(SpriteBatchBreakReason) == 1u);
static_assert(static_cast<size_t>(SpriteBatchBreakReason::Count) == 15u);

[[nodiscard]] constexpr bool IsValidSpriteBatchBreakReason(SpriteBatchBreakReason reason) noexcept {
    return static_cast<uint8_t>(reason) < static_cast<uint8_t>(SpriteBatchBreakReason::Count);
}

// Persistent deterministic tie-break tuple (order-mask.md §2).
// Never packed/truncated into a single integer; never depends on container index.
struct SourceOrderKey {
    uint64_t creationOrder = 0u;
    uint32_t componentOrder = 0u;
    uint32_t partOrder = 0u;

    [[nodiscard]] constexpr bool operator==(const SourceOrderKey& other) const noexcept {
        return creationOrder == other.creationOrder && componentOrder == other.componentOrder &&
               partOrder == other.partOrder;
    }

    [[nodiscard]] constexpr bool operator!=(const SourceOrderKey& other) const noexcept { return !(*this == other); }

    [[nodiscard]] constexpr bool operator<(const SourceOrderKey& other) const noexcept {
        if (creationOrder != other.creationOrder) {
            return creationOrder < other.creationOrder;
        }
        if (componentOrder != other.componentOrder) {
            return componentOrder < other.componentOrder;
        }
        return partOrder < other.partOrder;
    }
};
static_assert(std::is_trivially_copyable_v<SourceOrderKey>);
static_assert(std::is_standard_layout_v<SourceOrderKey>);
static_assert(sizeof(SourceOrderKey) == 16u);

struct SpriteStyle {
    bool useExplicitSize = false;
    Vec2 explicitSize{0.0f, 0.0f};
    bool usePivotOverride = false;
    Vec2 pivotOverride{0.5f, 0.5f};
    bool flipX = false;
    bool flipY = false;
    bool visible = true;
    uint32_t colorRgba = 0xFFFFFFFFu;
    float parentOpacity = 1.0f;

    uint8_t blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    render::FilterMode2D filterMode = render::FilterMode2D::Linear;
    SpriteDrawMode drawMode = SpriteDrawMode::Simple;
    SpriteTileMode tileMode = SpriteTileMode::Continuous;
    float adaptiveTileThreshold = 0.5f;
    SpriteMaskInteraction maskInteraction = SpriteMaskInteraction::None;

    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;
    uint32_t sortingGroupId = 0u; // 0 = canvas virtual root
    uint32_t materialBindingId = 0u;
    uint32_t paramPageId = 0u;
    uint32_t paramRowIndex = 0u;
    uint32_t paramPageCapacity = 0u; // 0 = no paged param check required
    rhi::RenderPipelineHandle pipeline{};
    rhi::SamplerHandle sampler{};
    uint32_t clipStateId = 0u;
    uint32_t stencilStateId = 0u;
    uint32_t orderBarrier = 0u;
    float zDepth = 0.0f;
    bool isOpaque = false;

    SpriteAnchorMode anchorMode = SpriteAnchorMode::Pivot;
    float maxOutlineExpansion = 0.0f;
    bool unknownDisplacement = false;
    bool pixelSnap = false;
    float pixelGridScale = 1.0f;
};
static_assert(std::is_trivially_copyable_v<SpriteStyle>);
static_assert(std::is_standard_layout_v<SpriteStyle>);

[[nodiscard]] constexpr bool IsValidSpriteStyle(const SpriteStyle& style) noexcept {
    if (!render::IsValidBlendMode2D(style.blendMode)) {
        return false;
    }
    if (style.filterMode != render::FilterMode2D::Nearest && style.filterMode != render::FilterMode2D::Linear) {
        return false;
    }
    if (!IsValidSpriteDrawMode(style.drawMode) || !IsValidSpriteTileMode(style.tileMode) ||
        !IsValidSpriteMaskInteraction(style.maskInteraction) || !IsValidSpriteAnchorMode(style.anchorMode)) {
        return false;
    }
    if (!IsFiniteFloat(style.parentOpacity) || style.parentOpacity < 0.0f || style.parentOpacity > 1.0f) {
        return false;
    }
    if (!IsFiniteFloat(style.maxOutlineExpansion) || style.maxOutlineExpansion < 0.0f) {
        return false;
    }
    if (!IsFiniteFloat(style.zDepth)) {
        return false;
    }
    if (!IsFiniteFloat(style.adaptiveTileThreshold) || style.adaptiveTileThreshold < 0.0f ||
        style.adaptiveTileThreshold > 1.0f) {
        return false;
    }
    if (style.useExplicitSize &&
        (!style.explicitSize.IsFinite() || style.explicitSize.x < 0.0f || style.explicitSize.y < 0.0f)) {
        return false;
    }
    if (style.usePivotOverride && !style.pivotOverride.IsFinite()) {
        return false;
    }
    if (style.pixelSnap && (!IsFiniteFloat(style.pixelGridScale) || !(style.pixelGridScale > 0.0f))) {
        return false;
    }
    if (style.paramPageCapacity > 0u && style.paramRowIndex >= style.paramPageCapacity) {
        return false;
    }
    return true;
}

struct SpriteTicket {
    uint64_t requestId = 0u;
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint32_t componentGeneration = 0u;
    uint64_t spriteGuid = 0u;
    uint32_t variant = 0u;
    uint64_t targetMapEpoch = 0u;
    uint64_t deviceEpoch = 0u;
};
static_assert(std::is_trivially_copyable_v<SpriteTicket>);
static_assert(std::is_standard_layout_v<SpriteTicket>);

struct SpriteQueryResult {
    uint64_t assetVersion = 0u;
    uint64_t mapEpoch = 0u;
    Vec2 sourceSize{0.0f, 0.0f};
    Vec2 actualSize{0.0f, 0.0f};
    Vec2 pivot{0.5f, 0.5f};
    bool visible = false;
    Rect2 worldBounds{};
    bool hasValidWorldBounds = false;
    SpriteRequestState pendingState = SpriteRequestState::Unbound;
    rhi::TextureHandle committedTexture{};
    uint16_t committedPageIndex = 0u;
    uint64_t committedPageVisualEpoch = 0u;
};
static_assert(std::is_trivially_copyable_v<SpriteQueryResult>);
static_assert(std::is_standard_layout_v<SpriteQueryResult>);

struct SpriteInstanceInput {
    Transform2D worldTransform = Transform2D::Identity();
    bool flipX = false;
    bool flipY = false;
    uint32_t colorRgba = 0xFFFFFFFFu;
    uint32_t paramIndex = 0u;
};
static_assert(std::is_trivially_copyable_v<SpriteInstanceInput>);
static_assert(std::is_standard_layout_v<SpriteInstanceInput>);

struct SpriteBatchSubmitResult {
    uint32_t acceptedCount = 0u;
    uint32_t firstErrorIndex = 0u;
    uint64_t requiredCapacity = 0u;
    Error error{};

    [[nodiscard]] constexpr bool IsOk() const noexcept { return error.IsOk(); }
};

[[nodiscard]] inline constexpr float NormalizeZeroFloat(float v) noexcept {
    return v == 0.0f ? 0.0f : v;
}

[[nodiscard]] inline constexpr uint32_t MultiplyRgbaOpacity(uint32_t rgba, float opacity) noexcept {
    if (!(opacity >= 0.0f)) {
        opacity = 0.0f;
    } else if (opacity > 1.0f) {
        opacity = 1.0f;
    }
    const uint32_t a = (rgba >> 24u) & 0xFFu;
    const uint32_t scaledA = static_cast<uint32_t>(static_cast<float>(a) * opacity + 0.5f);
    const uint32_t clampedA = scaledA > 255u ? 255u : scaledA;
    return (rgba & 0x00FFFFFFu) | (clampedA << 24u);
}

// Compile-time invariants for sprite type validators & helpers.
static_assert(IsValidNsm1Flags(0u) && IsValidNsm1Flags(kNsm1KnownFlagsMask) && !IsValidNsm1Flags(1u << 2u));
static_assert(IsValidNat2Flags(0u) && IsValidNat2Flags(kNat2KnownFlagsMask) && !IsValidNat2Flags(1u << 2u));
static_assert(IsValidSpriteImageTag(SpriteImageTag::None) && !IsBoundSpriteImageTag(SpriteImageTag::None));
static_assert(IsBoundSpriteImageTag(SpriteImageTag::Sprite) &&
              !IsValidSpriteImageTag(static_cast<SpriteImageTag>(99u)));
static_assert(IsValidSpriteDrawMode(SpriteDrawMode::TightMesh) &&
              !IsValidSpriteDrawMode(static_cast<SpriteDrawMode>(4u)));
static_assert(IsValidSpriteTileMode(SpriteTileMode::Adaptive) &&
              !IsValidSpriteTileMode(static_cast<SpriteTileMode>(2u)));
static_assert(IsValidSpriteSortMode(SpriteSortMode::OpaqueDepth) &&
              !IsValidSpriteSortMode(static_cast<SpriteSortMode>(4u)));
static_assert(IsValidSpriteMaskInteraction(SpriteMaskInteraction::VisibleOutsideMask) &&
              !IsValidSpriteMaskInteraction(static_cast<SpriteMaskInteraction>(3u)));
static_assert(IsValidSpriteAnchorMode(SpriteAnchorMode::BottomCenter) &&
              !IsValidSpriteAnchorMode(static_cast<SpriteAnchorMode>(3u)));
static_assert(IsValidSpriteGeometryPath(SpriteGeometryPath::IndexedMesh20B) &&
              !IsValidSpriteGeometryPath(static_cast<SpriteGeometryPath>(3u)));
static_assert(IsValidSpriteRequestState(SpriteRequestState::Failed) &&
              !IsValidSpriteRequestState(static_cast<SpriteRequestState>(4u)));
static_assert(IsValidSpriteBatchBreakReason(SpriteBatchBreakReason::VertexOrIndexLimit) &&
              !IsValidSpriteBatchBreakReason(SpriteBatchBreakReason::Count));
static_assert(!IsValidSpriteImageRef(SpriteImageRef{}));
static_assert(!IsValidSpriteImageRef(SpriteImageRef::MakeTexture(0u)));
static_assert(IsValidSpriteImageRef(SpriteImageRef::MakeTexture(1u)));
static_assert(IsValidSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, 0.25f, 0.5f, 0.75f, 1.0f)));
static_assert(!IsValidSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, 0.75f, 0.0f, 0.25f, 1.0f)));
static_assert(!IsValidSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, -0.1f, 0.0f, 1.0f, 1.0f)));
static_assert(!IsValidSpriteImageRef(
    SpriteImageRef::MakeTextureRegion(1u, std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f, 1.0f)));
static_assert(!IsValidSpriteImageRef(SpriteImageRef{static_cast<SpriteImageTag>(99u), 1u}));
static_assert(IsValidSpriteStyle(SpriteStyle{}));
static_assert(!(SourceOrderKey{1u, 2u, 3u} < SourceOrderKey{1u, 2u, 3u}));
static_assert(SourceOrderKey{1u, 2u, 3u} < SourceOrderKey{1u, 2u, 4u});
static_assert(SourceOrderKey{1u, 2u, 9u} < SourceOrderKey{1u, 3u, 0u});
static_assert(NormalizeZeroFloat(-0.0f) == 0.0f);
static_assert(MultiplyRgbaOpacity(0xFF112233u, 0.0f) == 0x00112233u);
static_assert(MultiplyRgbaOpacity(0xFF112233u, 1.0f) == 0xFF112233u);
static_assert(MultiplyRgbaOpacity(0xFF112233u, -2.0f) == 0x00112233u);
static_assert(MultiplyRgbaOpacity(0xFF112233u, 5.0f) == 0xFF112233u);
static_assert(MultiplyRgbaOpacity(0xFF112233u, std::numeric_limits<float>::quiet_NaN()) == 0x00112233u);
static_assert(MultiplyRgbaOpacity(0xFF112233u, std::numeric_limits<float>::infinity()) == 0xFF112233u);

} // namespace nova::presentation::sprites
