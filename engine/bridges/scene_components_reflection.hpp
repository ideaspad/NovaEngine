#pragma once

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include <components/components_2d.hpp>
#include <reflection.hpp>

namespace nova::scene_reflection {

// Persistent reflection identities for SceneWorld 2D component types (RFC-0012 WP-04).
// Pure Foundation + Scene + Reflection bridge: zero STL, zero nova_kernel dependency.
inline constexpr TypeGUID kSpriteShape2DEnumGuid = UINT64_C(0x4E5653434E320001);
inline constexpr TypeGUID kSpriteBlendMode2DEnumGuid = UINT64_C(0x4E5653434E320002);
inline constexpr TypeGUID kSpriteSamplerMode2DEnumGuid = UINT64_C(0x4E5653434E320003);

inline constexpr TypeGUID kMetaComponentTypeGuid = UINT64_C(0x4E5653434E321001);
inline constexpr TypeGUID kPrevTransform2DComponentTypeGuid = UINT64_C(0x4E5653434E321002);
inline constexpr TypeGUID kSprite2DComponentTypeGuid = UINT64_C(0x4E5653434E321003);
inline constexpr TypeGUID kEntityPropsComponentTypeGuid = UINT64_C(0x4E5653434E321004);

namespace fields {

// MetaComponent stableFieldIds (never offsets)
inline constexpr uint64_t kMetaKind = UINT64_C(101);
inline constexpr uint64_t kMetaFlags = UINT64_C(102);
inline constexpr uint64_t kMetaLayerMask = UINT64_C(103);
inline constexpr uint64_t kMetaActive = UINT64_C(104);
inline constexpr uint64_t kMetaName = UINT64_C(105);
inline constexpr uint64_t kMetaTag = UINT64_C(106);

// PrevTransform2DComponent stableFieldIds
inline constexpr uint64_t kPrevPosition = UINT64_C(201);
inline constexpr uint64_t kPrevRotation = UINT64_C(202);
inline constexpr uint64_t kPrevScale = UINT64_C(203);
inline constexpr uint64_t kPrevValid = UINT64_C(204);

// Sprite2DComponent stableFieldIds
inline constexpr uint64_t kSpriteTextureAssetId = UINT64_C(301);
inline constexpr uint64_t kSpriteMaterialSlotId = UINT64_C(302);
inline constexpr uint64_t kSpriteAtlasTileIndex = UINT64_C(303);
inline constexpr uint64_t kSpriteU0 = UINT64_C(304);
inline constexpr uint64_t kSpriteV0 = UINT64_C(305);
inline constexpr uint64_t kSpriteU1 = UINT64_C(306);
inline constexpr uint64_t kSpriteV1 = UINT64_C(307);
inline constexpr uint64_t kSpriteSize = UINT64_C(308);
inline constexpr uint64_t kSpritePivot = UINT64_C(309);
inline constexpr uint64_t kSpriteColorRgba = UINT64_C(310);
inline constexpr uint64_t kSpriteCornerRadius = UINT64_C(311);
inline constexpr uint64_t kSpriteZOrder = UINT64_C(312);
inline constexpr uint64_t kSpriteCanvasId = UINT64_C(313);
inline constexpr uint64_t kSpriteSortingLayer = UINT64_C(314);
inline constexpr uint64_t kSpriteZIndex = UINT64_C(315);
inline constexpr uint64_t kSpriteShape = UINT64_C(316);
inline constexpr uint64_t kSpriteBlend = UINT64_C(317);
inline constexpr uint64_t kSpriteSampler = UINT64_C(318);
inline constexpr uint64_t kSpriteUseExplicitUv = UINT64_C(319);
inline constexpr uint64_t kSpriteVisible = UINT64_C(320);

// EntityPropsComponent stableFieldIds
inline constexpr uint64_t kPropsVelocity = UINT64_C(401);
inline constexpr uint64_t kPropsAngularVelocity = UINT64_C(402);
inline constexpr uint64_t kPropsWidth = UINT64_C(403);
inline constexpr uint64_t kPropsHeight = UINT64_C(404);
inline constexpr uint64_t kPropsRotation = UINT64_C(405);
inline constexpr uint64_t kPropsHp = UINT64_C(406);
inline constexpr uint64_t kPropsCustom0 = UINT64_C(407);
inline constexpr uint64_t kPropsCustom1 = UINT64_C(408);
inline constexpr uint64_t kPropsCustom2 = UINT64_C(409);
inline constexpr uint64_t kPropsCustom3 = UINT64_C(410);

} // namespace fields

struct Scene2DTypeIds {
    TypeID meta = kInvalidTypeId;
    TypeID prevTransform2D = kInvalidTypeId;
    TypeID sprite2D = kInvalidTypeId;
    TypeID entityProps = kInvalidTypeId;
};

namespace detail {

template <typename StructT, typename FieldT>
[[nodiscard]] constexpr bool VerifyFieldLayout(size_t byteOffset) noexcept {
    return std::is_standard_layout_v<StructT> && std::is_trivially_copyable_v<StructT> &&
           sizeof(StructT) > 0u && sizeof(StructT) <= static_cast<size_t>(UINT32_MAX) &&
           alignof(StructT) > 0u && (alignof(StructT) & (alignof(StructT) - 1u)) == 0u &&
           alignof(StructT) <= static_cast<size_t>(UINT32_MAX) &&
           byteOffset <= static_cast<size_t>(UINT32_MAX) &&
           sizeof(FieldT) <= sizeof(StructT) &&
           byteOffset <= sizeof(StructT) - sizeof(FieldT) &&
           (byteOffset % alignof(FieldT)) == 0u;
}

// Compile-time layout verification for all reflected Scene 2D component descriptors.
static_assert(VerifyFieldLayout<MetaComponent, decltype(MetaComponent::name)>(offsetof(MetaComponent, name)));
static_assert(VerifyFieldLayout<MetaComponent, decltype(MetaComponent::tag)>(offsetof(MetaComponent, tag)));
static_assert(VerifyFieldLayout<MetaComponent, decltype(MetaComponent::kind)>(offsetof(MetaComponent, kind)));
static_assert(VerifyFieldLayout<MetaComponent, decltype(MetaComponent::flags)>(offsetof(MetaComponent, flags)));
static_assert(VerifyFieldLayout<MetaComponent, decltype(MetaComponent::layerMask)>(offsetof(MetaComponent, layerMask)));
static_assert(VerifyFieldLayout<MetaComponent, decltype(MetaComponent::active)>(offsetof(MetaComponent, active)));

static_assert(VerifyFieldLayout<PrevTransform2DComponent, decltype(PrevTransform2DComponent::position)>(
    offsetof(PrevTransform2DComponent, position)));
static_assert(VerifyFieldLayout<PrevTransform2DComponent, decltype(PrevTransform2DComponent::rotation)>(
    offsetof(PrevTransform2DComponent, rotation)));
static_assert(VerifyFieldLayout<PrevTransform2DComponent, decltype(PrevTransform2DComponent::scale)>(
    offsetof(PrevTransform2DComponent, scale)));
static_assert(VerifyFieldLayout<PrevTransform2DComponent, decltype(PrevTransform2DComponent::valid)>(
    offsetof(PrevTransform2DComponent, valid)));

static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::textureAssetId)>(
    offsetof(Sprite2DComponent, textureAssetId)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::materialSlotId)>(
    offsetof(Sprite2DComponent, materialSlotId)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::atlasTileIndex)>(
    offsetof(Sprite2DComponent, atlasTileIndex)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::u0)>(offsetof(Sprite2DComponent, u0)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::v0)>(offsetof(Sprite2DComponent, v0)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::u1)>(offsetof(Sprite2DComponent, u1)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::v1)>(offsetof(Sprite2DComponent, v1)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::size)>(offsetof(Sprite2DComponent, size)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::pivot)>(offsetof(Sprite2DComponent, pivot)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::colorRgba)>(
    offsetof(Sprite2DComponent, colorRgba)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::cornerRadius)>(
    offsetof(Sprite2DComponent, cornerRadius)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::zOrder)>(
    offsetof(Sprite2DComponent, zOrder)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::canvasId)>(
    offsetof(Sprite2DComponent, canvasId)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::sortingLayer)>(
    offsetof(Sprite2DComponent, sortingLayer)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::zIndex)>(
    offsetof(Sprite2DComponent, zIndex)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::shape)>(
    offsetof(Sprite2DComponent, shape)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::blend)>(
    offsetof(Sprite2DComponent, blend)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::sampler)>(
    offsetof(Sprite2DComponent, sampler)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::useExplicitUv)>(
    offsetof(Sprite2DComponent, useExplicitUv)));
static_assert(VerifyFieldLayout<Sprite2DComponent, decltype(Sprite2DComponent::visible)>(
    offsetof(Sprite2DComponent, visible)));

static_assert(VerifyFieldLayout<EntityPropsComponent, decltype(EntityPropsComponent::velocity)>(
    offsetof(EntityPropsComponent, velocity)));
static_assert(VerifyFieldLayout<EntityPropsComponent, decltype(EntityPropsComponent::angularVelocity)>(
    offsetof(EntityPropsComponent, angularVelocity)));
static_assert(VerifyFieldLayout<EntityPropsComponent, decltype(EntityPropsComponent::width)>(
    offsetof(EntityPropsComponent, width)));
static_assert(VerifyFieldLayout<EntityPropsComponent, decltype(EntityPropsComponent::height)>(
    offsetof(EntityPropsComponent, height)));
static_assert(VerifyFieldLayout<EntityPropsComponent, decltype(EntityPropsComponent::rotation)>(
    offsetof(EntityPropsComponent, rotation)));
static_assert(VerifyFieldLayout<EntityPropsComponent, decltype(EntityPropsComponent::hp)>(
    offsetof(EntityPropsComponent, hp)));
static_assert(std::is_same_v<decltype(EntityPropsComponent::custom), int64_t[4]>);
static_assert(sizeof(EntityPropsComponent::custom) == 4u * sizeof(int64_t));
static_assert(VerifyFieldLayout<EntityPropsComponent, int64_t>(offsetof(EntityPropsComponent, custom)));
static_assert(VerifyFieldLayout<EntityPropsComponent, int64_t>(offsetof(EntityPropsComponent, custom) +
                                                               sizeof(int64_t)));
static_assert(VerifyFieldLayout<EntityPropsComponent, int64_t>(offsetof(EntityPropsComponent, custom) +
                                                               2u * sizeof(int64_t)));
static_assert(VerifyFieldLayout<EntityPropsComponent, int64_t>(offsetof(EntityPropsComponent, custom) +
                                                               3u * sizeof(int64_t)));

static_assert(std::is_same_v<std::underlying_type_t<SpriteShape2D>, uint8_t>);
static_assert(static_cast<int64_t>(SpriteShape2D::Sprite) == 0 && static_cast<int64_t>(SpriteShape2D::SdfRect) == 1);
static_assert(std::is_same_v<std::underlying_type_t<SpriteBlendMode2D>, uint8_t>);
static_assert(static_cast<int64_t>(SpriteBlendMode2D::Alpha) == 0 &&
              static_cast<int64_t>(SpriteBlendMode2D::Opaque) == 1 &&
              static_cast<int64_t>(SpriteBlendMode2D::Additive) == 2 &&
              static_cast<int64_t>(SpriteBlendMode2D::PremultipliedAlpha) == 3 &&
              static_cast<int64_t>(SpriteBlendMode2D::Multiply) == 4);
static_assert(std::is_same_v<std::underlying_type_t<SpriteSamplerMode2D>, uint8_t>);
static_assert(static_cast<int64_t>(SpriteSamplerMode2D::Linear) == 0 &&
              static_cast<int64_t>(SpriteSamplerMode2D::Nearest) == 1);

[[nodiscard]] constexpr bool IsValidSpriteShape2D(int64_t raw) noexcept {
    switch (raw) {
        case static_cast<int64_t>(SpriteShape2D::Sprite):
        case static_cast<int64_t>(SpriteShape2D::SdfRect):
            return true;
        default:
            return false;
    }
}

[[nodiscard]] constexpr bool IsValidSpriteBlendMode2D(int64_t raw) noexcept {
    switch (raw) {
        case static_cast<int64_t>(SpriteBlendMode2D::Alpha):
        case static_cast<int64_t>(SpriteBlendMode2D::Opaque):
        case static_cast<int64_t>(SpriteBlendMode2D::Additive):
        case static_cast<int64_t>(SpriteBlendMode2D::PremultipliedAlpha):
        case static_cast<int64_t>(SpriteBlendMode2D::Multiply):
            return true;
        default:
            return false;
    }
}

[[nodiscard]] constexpr bool IsValidSpriteSamplerMode2D(int64_t raw) noexcept {
    switch (raw) {
        case static_cast<int64_t>(SpriteSamplerMode2D::Linear):
        case static_cast<int64_t>(SpriteSamplerMode2D::Nearest):
            return true;
        default:
            return false;
    }
}

[[nodiscard]] inline Error BridgeErr(ErrorCode code, const char* msg) noexcept {
    return Error{code, StringView("Bridge.SceneReflection"), StringView(msg), 0};
}

[[nodiscard]] inline bool ReadBoundedU32(const Variant& v, uint32_t& out) noexcept {
    int64_t raw = 0;
    if (!v.TryGetInt64(raw) || raw < 0 || raw > static_cast<int64_t>(UINT32_MAX)) {
        return false;
    }
    out = static_cast<uint32_t>(raw);
    return true;
}

[[nodiscard]] inline bool ReadBoundedU16(const Variant& v, uint16_t& out) noexcept {
    int64_t raw = 0;
    if (!v.TryGetInt64(raw) || raw < 0 || raw > static_cast<int64_t>(UINT16_MAX)) {
        return false;
    }
    out = static_cast<uint16_t>(raw);
    return true;
}

[[nodiscard]] inline bool ReadBoundedI16(const Variant& v, int16_t& out) noexcept {
    int64_t raw = 0;
    if (!v.TryGetInt64(raw) || raw < static_cast<int64_t>(INT16_MIN) || raw > static_cast<int64_t>(INT16_MAX)) {
        return false;
    }
    out = static_cast<int16_t>(raw);
    return true;
}

[[nodiscard]] inline bool ReadBoundedI32(const Variant& v, int32_t& out) noexcept {
    int64_t raw = 0;
    if (!v.TryGetInt64(raw) || raw < static_cast<int64_t>(INT32_MIN) || raw > static_cast<int64_t>(INT32_MAX)) {
        return false;
    }
    out = static_cast<int32_t>(raw);
    return true;
}

[[nodiscard]] inline bool ReadFiniteFloat(const Variant& v, float& out) noexcept {
    double raw = 0.0;
    if (!v.TryGetFloat64(raw) || !isfinite(raw)) {
        return false;
    }
    const float f = static_cast<float>(raw);
    if (!isfinite(f)) {
        return false;
    }
    out = f;
    return true;
}

[[nodiscard]] inline bool ReadFiniteVec2(const Variant& v, Vec2& out) noexcept {
    Vec2 raw{};
    if (!v.TryGetVec2(raw) || !isfinite(raw.x) || !isfinite(raw.y)) {
        return false;
    }
    out = raw;
    return true;
}

// ---- MetaComponent property accessors ----
inline Result<Variant> GetMetaKind(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null MetaComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const MetaComponent*>(p)->kind)));
}
inline Result<void> SetMetaKind(void* p, const Variant& v) noexcept {
    uint32_t val = 0u;
    if (p == nullptr || !ReadBoundedU32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid kind"));
    static_cast<MetaComponent*>(p)->kind = val;
    return Result<void>::Success();
}
inline Result<Variant> GetMetaFlags(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null MetaComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const MetaComponent*>(p)->flags)));
}
inline Result<void> SetMetaFlags(void* p, const Variant& v) noexcept {
    uint32_t val = 0u;
    if (p == nullptr || !ReadBoundedU32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid flags"));
    static_cast<MetaComponent*>(p)->flags = val;
    return Result<void>::Success();
}
inline Result<Variant> GetMetaLayerMask(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null MetaComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const MetaComponent*>(p)->layerMask)));
}
inline Result<void> SetMetaLayerMask(void* p, const Variant& v) noexcept {
    uint32_t val = 0u;
    if (p == nullptr || !ReadBoundedU32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid layerMask"));
    static_cast<MetaComponent*>(p)->layerMask = val;
    return Result<void>::Success();
}
inline Result<Variant> GetMetaActive(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null MetaComponent"));
    return Result<Variant>::Success(Variant::FromBool(static_cast<const MetaComponent*>(p)->active));
}
inline Result<void> SetMetaActive(void* p, const Variant& v) noexcept {
    bool val = false;
    if (p == nullptr || !v.TryGetBool(val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid active"));
    static_cast<MetaComponent*>(p)->active = val;
    return Result<void>::Success();
}
inline Result<Variant> GetMetaName(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null MetaComponent"));
    const StringName sn = static_cast<const MetaComponent*>(p)->name;
    if (!sn.IsValid()) return Result<Variant>::Failure(BridgeErr(ErrorCode::NotFound, "MetaComponent.name unset"));
    return Result<Variant>::Success(Variant::FromStringName(sn));
}
inline Result<void> SetMetaName(void* p, const Variant& v) noexcept {
    StringName sn;
    if (p == nullptr || !v.TryGetStringName(sn)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid name"));
    static_cast<MetaComponent*>(p)->name = sn;
    return Result<void>::Success();
}
inline Result<Variant> GetMetaTag(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null MetaComponent"));
    const StringName sn = static_cast<const MetaComponent*>(p)->tag;
    if (!sn.IsValid()) return Result<Variant>::Failure(BridgeErr(ErrorCode::NotFound, "MetaComponent.tag unset"));
    return Result<Variant>::Success(Variant::FromStringName(sn));
}
inline Result<void> SetMetaTag(void* p, const Variant& v) noexcept {
    StringName sn;
    if (p == nullptr || !v.TryGetStringName(sn)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid tag"));
    static_cast<MetaComponent*>(p)->tag = sn;
    return Result<void>::Success();
}

// ---- PrevTransform2DComponent property accessors ----
inline Result<Variant> GetPrevPosition(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null PrevTransform2DComponent"));
    return Result<Variant>::Success(Variant::FromVec2(static_cast<const PrevTransform2DComponent*>(p)->position));
}
inline Result<void> SetPrevPosition(void* p, const Variant& v) noexcept {
    Vec2 val{};
    if (p == nullptr || !ReadFiniteVec2(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid position"));
    static_cast<PrevTransform2DComponent*>(p)->position = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPrevRotation(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null PrevTransform2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const PrevTransform2DComponent*>(p)->rotation)));
}
inline Result<void> SetPrevRotation(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid rotation"));
    static_cast<PrevTransform2DComponent*>(p)->rotation = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPrevScale(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null PrevTransform2DComponent"));
    return Result<Variant>::Success(Variant::FromVec2(static_cast<const PrevTransform2DComponent*>(p)->scale));
}
inline Result<void> SetPrevScale(void* p, const Variant& v) noexcept {
    Vec2 val{};
    if (p == nullptr || !ReadFiniteVec2(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid scale"));
    static_cast<PrevTransform2DComponent*>(p)->scale = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPrevValid(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null PrevTransform2DComponent"));
    return Result<Variant>::Success(Variant::FromBool(static_cast<const PrevTransform2DComponent*>(p)->valid));
}
inline Result<void> SetPrevValid(void* p, const Variant& v) noexcept {
    bool val = false;
    if (p == nullptr || !v.TryGetBool(val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid valid"));
    static_cast<PrevTransform2DComponent*>(p)->valid = val;
    return Result<void>::Success();
}

// ---- Sprite2DComponent property accessors ----
inline Result<Variant> GetSpriteTextureAssetId(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromAssetHandle(AssetHandle{static_cast<const Sprite2DComponent*>(p)->textureAssetId}));
}
inline Result<void> SetSpriteTextureAssetId(void* p, const Variant& v) noexcept {
    AssetHandle h{};
    if (p == nullptr || !v.TryGetAssetHandle(h)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid textureAssetId"));
    static_cast<Sprite2DComponent*>(p)->textureAssetId = h.guid;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteMaterialSlotId(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->materialSlotId)));
}
inline Result<void> SetSpriteMaterialSlotId(void* p, const Variant& v) noexcept {
    uint32_t val = 0u;
    if (p == nullptr || !ReadBoundedU32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid materialSlotId"));
    static_cast<Sprite2DComponent*>(p)->materialSlotId = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteAtlasTileIndex(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->atlasTileIndex)));
}
inline Result<void> SetSpriteAtlasTileIndex(void* p, const Variant& v) noexcept {
    uint32_t val = 0u;
    if (p == nullptr || !ReadBoundedU32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid atlasTileIndex"));
    static_cast<Sprite2DComponent*>(p)->atlasTileIndex = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteU0(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const Sprite2DComponent*>(p)->u0)));
}
inline Result<void> SetSpriteU0(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid u0"));
    static_cast<Sprite2DComponent*>(p)->u0 = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteV0(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const Sprite2DComponent*>(p)->v0)));
}
inline Result<void> SetSpriteV0(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid v0"));
    static_cast<Sprite2DComponent*>(p)->v0 = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteU1(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const Sprite2DComponent*>(p)->u1)));
}
inline Result<void> SetSpriteU1(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid u1"));
    static_cast<Sprite2DComponent*>(p)->u1 = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteV1(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const Sprite2DComponent*>(p)->v1)));
}
inline Result<void> SetSpriteV1(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid v1"));
    static_cast<Sprite2DComponent*>(p)->v1 = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteSize(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromVec2(static_cast<const Sprite2DComponent*>(p)->size));
}
inline Result<void> SetSpriteSize(void* p, const Variant& v) noexcept {
    Vec2 val{};
    if (p == nullptr || !ReadFiniteVec2(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid size"));
    static_cast<Sprite2DComponent*>(p)->size = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpritePivot(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromVec2(static_cast<const Sprite2DComponent*>(p)->pivot));
}
inline Result<void> SetSpritePivot(void* p, const Variant& v) noexcept {
    Vec2 val{};
    if (p == nullptr || !ReadFiniteVec2(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid pivot"));
    static_cast<Sprite2DComponent*>(p)->pivot = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteColorRgba(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->colorRgba)));
}
inline Result<void> SetSpriteColorRgba(void* p, const Variant& v) noexcept {
    uint32_t val = 0u;
    if (p == nullptr || !ReadBoundedU32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid colorRgba"));
    static_cast<Sprite2DComponent*>(p)->colorRgba = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteCornerRadius(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const Sprite2DComponent*>(p)->cornerRadius)));
}
inline Result<void> SetSpriteCornerRadius(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val) || val < 0.0f) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid cornerRadius"));
    static_cast<Sprite2DComponent*>(p)->cornerRadius = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteZOrder(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const Sprite2DComponent*>(p)->zOrder)));
}
inline Result<void> SetSpriteZOrder(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid zOrder"));
    static_cast<Sprite2DComponent*>(p)->zOrder = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteCanvasId(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->canvasId)));
}
inline Result<void> SetSpriteCanvasId(void* p, const Variant& v) noexcept {
    uint16_t val = 0u;
    if (p == nullptr || !ReadBoundedU16(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid canvasId"));
    static_cast<Sprite2DComponent*>(p)->canvasId = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteSortingLayer(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->sortingLayer)));
}
inline Result<void> SetSpriteSortingLayer(void* p, const Variant& v) noexcept {
    int16_t val = 0;
    if (p == nullptr || !ReadBoundedI16(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid sortingLayer"));
    static_cast<Sprite2DComponent*>(p)->sortingLayer = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteZIndex(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->zIndex)));
}
inline Result<void> SetSpriteZIndex(void* p, const Variant& v) noexcept {
    int16_t val = 0;
    if (p == nullptr || !ReadBoundedI16(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid zIndex"));
    static_cast<Sprite2DComponent*>(p)->zIndex = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteShape(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    const int64_t raw = static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->shape);
    if (!IsValidSpriteShape2D(raw)) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "out-of-range SpriteShape2D"));
    return Result<Variant>::Success(Variant::FromInt64(raw));
}
inline Result<void> SetSpriteShape(void* p, const Variant& v) noexcept {
    int64_t raw = 0;
    if (p == nullptr || !v.TryGetInt64(raw) || !IsValidSpriteShape2D(raw)) {
        return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid SpriteShape2D"));
    }
    static_cast<Sprite2DComponent*>(p)->shape = static_cast<SpriteShape2D>(raw);
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteBlend(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    const int64_t raw = static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->blend);
    if (!IsValidSpriteBlendMode2D(raw)) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "out-of-range SpriteBlendMode2D"));
    return Result<Variant>::Success(Variant::FromInt64(raw));
}
inline Result<void> SetSpriteBlend(void* p, const Variant& v) noexcept {
    int64_t raw = 0;
    if (p == nullptr || !v.TryGetInt64(raw) || !IsValidSpriteBlendMode2D(raw)) {
        return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid SpriteBlendMode2D"));
    }
    static_cast<Sprite2DComponent*>(p)->blend = static_cast<SpriteBlendMode2D>(raw);
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteSampler(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    const int64_t raw = static_cast<int64_t>(static_cast<const Sprite2DComponent*>(p)->sampler);
    if (!IsValidSpriteSamplerMode2D(raw)) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "out-of-range SpriteSamplerMode2D"));
    return Result<Variant>::Success(Variant::FromInt64(raw));
}
inline Result<void> SetSpriteSampler(void* p, const Variant& v) noexcept {
    int64_t raw = 0;
    if (p == nullptr || !v.TryGetInt64(raw) || !IsValidSpriteSamplerMode2D(raw)) {
        return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid SpriteSamplerMode2D"));
    }
    static_cast<Sprite2DComponent*>(p)->sampler = static_cast<SpriteSamplerMode2D>(raw);
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteUseExplicitUv(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromBool(static_cast<const Sprite2DComponent*>(p)->useExplicitUv));
}
inline Result<void> SetSpriteUseExplicitUv(void* p, const Variant& v) noexcept {
    bool val = false;
    if (p == nullptr || !v.TryGetBool(val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid useExplicitUv"));
    static_cast<Sprite2DComponent*>(p)->useExplicitUv = val;
    return Result<void>::Success();
}
inline Result<Variant> GetSpriteVisible(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null Sprite2DComponent"));
    return Result<Variant>::Success(Variant::FromBool(static_cast<const Sprite2DComponent*>(p)->visible));
}
inline Result<void> SetSpriteVisible(void* p, const Variant& v) noexcept {
    bool val = false;
    if (p == nullptr || !v.TryGetBool(val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid visible"));
    static_cast<Sprite2DComponent*>(p)->visible = val;
    return Result<void>::Success();
}

// ---- EntityPropsComponent property accessors ----
inline Result<Variant> GetPropsVelocity(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromVec2(static_cast<const EntityPropsComponent*>(p)->velocity));
}
inline Result<void> SetPropsVelocity(void* p, const Variant& v) noexcept {
    Vec2 val{};
    if (p == nullptr || !ReadFiniteVec2(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid velocity"));
    static_cast<EntityPropsComponent*>(p)->velocity = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPropsAngularVelocity(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const EntityPropsComponent*>(p)->angularVelocity)));
}
inline Result<void> SetPropsAngularVelocity(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid angularVelocity"));
    static_cast<EntityPropsComponent*>(p)->angularVelocity = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPropsWidth(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const EntityPropsComponent*>(p)->width)));
}
inline Result<void> SetPropsWidth(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid width"));
    static_cast<EntityPropsComponent*>(p)->width = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPropsHeight(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const EntityPropsComponent*>(p)->height)));
}
inline Result<void> SetPropsHeight(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid height"));
    static_cast<EntityPropsComponent*>(p)->height = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPropsRotation(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromFloat64(static_cast<double>(static_cast<const EntityPropsComponent*>(p)->rotation)));
}
inline Result<void> SetPropsRotation(void* p, const Variant& v) noexcept {
    float val = 0.0f;
    if (p == nullptr || !ReadFiniteFloat(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid rotation"));
    static_cast<EntityPropsComponent*>(p)->rotation = val;
    return Result<void>::Success();
}
inline Result<Variant> GetPropsHp(const void* p) noexcept {
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<int64_t>(static_cast<const EntityPropsComponent*>(p)->hp)));
}
inline Result<void> SetPropsHp(void* p, const Variant& v) noexcept {
    int32_t val = 0;
    if (p == nullptr || !ReadBoundedI32(v, val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid hp"));
    static_cast<EntityPropsComponent*>(p)->hp = val;
    return Result<void>::Success();
}
template <size_t kSlot>
inline Result<Variant> GetPropsCustom(const void* p) noexcept {
    static_assert(kSlot < 4u);
    if (p == nullptr) return Result<Variant>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null EntityPropsComponent"));
    return Result<Variant>::Success(Variant::FromInt64(static_cast<const EntityPropsComponent*>(p)->custom[kSlot]));
}
template <size_t kSlot>
inline Result<void> SetPropsCustom(void* p, const Variant& v) noexcept {
    static_assert(kSlot < 4u);
    int64_t val = 0;
    if (p == nullptr || !v.TryGetInt64(val)) return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid custom slot"));
    static_cast<EntityPropsComponent*>(p)->custom[kSlot] = val;
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> PushProp(ClassDB& db, Array<PropertyInfo>& props, uint64_t stableId, const char* name,
                                           VariantType type, PropertyFlags flags, Variant defaultVal,
                                           uint32_t byteOffset, PropertyGetterFn getter, PropertySetterFn setter,
                                           TypeGUID exactGuid = kInvalidTypeGuid) noexcept {
    if (stableId == 0u || name == nullptr || getter == nullptr || setter == nullptr) {
        return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid property descriptor"));
    }
    Result<StringName> interned = db.InternName(StringView(name));
    if (interned.IsErr()) {
        return Result<void>::Failure(interned.GetError());
    }
    PropertyInfo info{};
    info.stableFieldId = stableId;
    info.name = interned.Value();
    info.variantType = type;
    info.exactTypeGuid = exactGuid;
    info.byteOffset = byteOffset;
    info.flags = flags;
    info.defaultValue = defaultVal;
    info.getter = getter;
    info.setter = setter;
    if (!props.Reserve(props.Size() + 1u) || !props.TryPushBack(info)) {
        return Result<void>::Failure(BridgeErr(ErrorCode::OutOfMemory, "property append failed"));
    }
    return Result<void>::Success();
}

struct EnumEntrySpec {
    const char* name;
    int64_t value;
};

[[nodiscard]] inline Result<void> RegisterEnumIfMissing(ClassDB& db, AllocatorContext alloc, TypeGUID guid,
                                                        const char* name, Span<const EnumEntrySpec> entries) noexcept {
    if (guid == kInvalidTypeGuid || name == nullptr || (entries.Size() > 0u && entries.Data() == nullptr)) {
        return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "invalid enum descriptor"));
    }
    if (db.FindEnumByGuid(guid) != nullptr) {
        return Result<void>::Success();
    }
    Result<StringName> enumName = db.InternName(StringView(name));
    if (enumName.IsErr()) {
        return Result<void>::Failure(enumName.GetError());
    }
    EnumInfo info{};
    info.enumGuid = guid;
    info.name = enumName.Value();
    info.values = Array<EnumValueInfo>(alloc);
    if (!info.values.Reserve(entries.Size())) {
        return Result<void>::Failure(BridgeErr(ErrorCode::OutOfMemory, "enum reserve failed"));
    }
    for (size_t i = 0u; i < entries.Size(); ++i) {
        if (entries[i].name == nullptr) {
            return Result<void>::Failure(BridgeErr(ErrorCode::InvalidArgument, "null enum value name"));
        }
        Result<StringName> vn = db.InternName(StringView(entries[i].name));
        if (vn.IsErr()) {
            return Result<void>::Failure(vn.GetError());
        }
        if (!info.values.TryPushBack(EnumValueInfo{vn.Value(), entries[i].value})) {
            return Result<void>::Failure(BridgeErr(ErrorCode::OutOfMemory, "enum value push failed"));
        }
    }
    return db.RegisterEnum(info);
}

} // namespace detail

// Registers the 3 Scene 2D enums and 4 lightweight 2D component types into ClassDB.
// Does not freeze ClassDB so callers may register additional game-specific types afterward.
[[nodiscard]] inline Result<Scene2DTypeIds> RegisterScene2DComponents(ClassDB& db, AllocatorContext alloc) noexcept {
    if (!alloc.IsValid()) {
        return Result<Scene2DTypeIds>::Failure(detail::BridgeErr(ErrorCode::InvalidArgument, "invalid allocator"));
    }
    const detail::EnumEntrySpec kShapes[] = {
        {"Sprite", static_cast<int64_t>(SpriteShape2D::Sprite)},
        {"SdfRect", static_cast<int64_t>(SpriteShape2D::SdfRect)},
    };
    const detail::EnumEntrySpec kBlends[] = {
        {"Alpha", static_cast<int64_t>(SpriteBlendMode2D::Alpha)},
        {"Opaque", static_cast<int64_t>(SpriteBlendMode2D::Opaque)},
        {"Additive", static_cast<int64_t>(SpriteBlendMode2D::Additive)},
        {"PremultipliedAlpha", static_cast<int64_t>(SpriteBlendMode2D::PremultipliedAlpha)},
        {"Multiply", static_cast<int64_t>(SpriteBlendMode2D::Multiply)},
    };
    const detail::EnumEntrySpec kSamplers[] = {
        {"Linear", static_cast<int64_t>(SpriteSamplerMode2D::Linear)},
        {"Nearest", static_cast<int64_t>(SpriteSamplerMode2D::Nearest)},
    };

    if (const Result<void> r = detail::RegisterEnumIfMissing(
            db, alloc, kSpriteShape2DEnumGuid, "SpriteShape2D", Span<const detail::EnumEntrySpec>(kShapes, 2u));
        r.IsErr()) {
        return Result<Scene2DTypeIds>::Failure(r.GetError());
    }
    if (const Result<void> r = detail::RegisterEnumIfMissing(
            db, alloc, kSpriteBlendMode2DEnumGuid, "SpriteBlendMode2D", Span<const detail::EnumEntrySpec>(kBlends, 5u));
        r.IsErr()) {
        return Result<Scene2DTypeIds>::Failure(r.GetError());
    }
    if (const Result<void> r = detail::RegisterEnumIfMissing(
            db, alloc, kSpriteSamplerMode2DEnumGuid, "SpriteSamplerMode2D",
            Span<const detail::EnumEntrySpec>(kSamplers, 2u));
        r.IsErr()) {
        return Result<Scene2DTypeIds>::Failure(r.GetError());
    }

    const PropertyFlags kRwFlags =
        PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export | PropertyFlags::Observe;
    const PropertyFlags kTransientRw =
        PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Observe | PropertyFlags::Transient;

    Scene2DTypeIds ids{};

    // 1. MetaComponent
    {
        Result<StringName> tName = db.InternName(StringView("MetaComponent"));
        Result<StringName> emptyName = db.InternName(StringView(""));
        if (tName.IsErr()) return Result<Scene2DTypeIds>::Failure(tName.GetError());
        if (emptyName.IsErr()) return Result<Scene2DTypeIds>::Failure(emptyName.GetError());

        TypeInfo t{};
        t.typeGuid = kMetaComponentTypeGuid;
        t.schemaVersion = 1u;
        t.name = tName.Value();
        t.size = static_cast<uint32_t>(sizeof(MetaComponent));
        t.alignment = static_cast<uint32_t>(alignof(MetaComponent));
        t.isTriviallyRelocatable = std::is_trivially_copyable_v<MetaComponent>;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        const MetaComponent def{};
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kMetaKind, "kind", VariantType::Int64,
                                                    kRwFlags, Variant::FromInt64(static_cast<int64_t>(def.kind)),
                                                    static_cast<uint32_t>(offsetof(MetaComponent, kind)),
                                                    &detail::GetMetaKind, &detail::SetMetaKind);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kMetaFlags, "flags", VariantType::Int64,
                                                    kRwFlags, Variant::FromInt64(static_cast<int64_t>(def.flags)),
                                                    static_cast<uint32_t>(offsetof(MetaComponent, flags)),
                                                    &detail::GetMetaFlags, &detail::SetMetaFlags);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kMetaLayerMask, "layerMask",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.layerMask)),
                                                    static_cast<uint32_t>(offsetof(MetaComponent, layerMask)),
                                                    &detail::GetMetaLayerMask, &detail::SetMetaLayerMask);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kMetaActive, "active", VariantType::Bool,
                                                    kRwFlags, Variant::FromBool(def.active),
                                                    static_cast<uint32_t>(offsetof(MetaComponent, active)),
                                                    &detail::GetMetaActive, &detail::SetMetaActive);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kMetaName, "name", VariantType::StringName,
                                                    kRwFlags, Variant::FromStringName(emptyName.Value()),
                                                    static_cast<uint32_t>(offsetof(MetaComponent, name)),
                                                    &detail::GetMetaName, &detail::SetMetaName);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kMetaTag, "tag", VariantType::StringName,
                                                    kRwFlags, Variant::FromStringName(emptyName.Value()),
                                                    static_cast<uint32_t>(offsetof(MetaComponent, tag)),
                                                    &detail::GetMetaTag, &detail::SetMetaTag);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());

        const Result<TypeID> reg = db.RegisterType(t);
        if (reg.IsErr()) return Result<Scene2DTypeIds>::Failure(reg.GetError());
        ids.meta = reg.Value();
    }

    // 2. PrevTransform2DComponent (transient interpolation snapshot)
    {
        Result<StringName> tName = db.InternName(StringView("PrevTransform2DComponent"));
        if (tName.IsErr()) return Result<Scene2DTypeIds>::Failure(tName.GetError());

        TypeInfo t{};
        t.typeGuid = kPrevTransform2DComponentTypeGuid;
        t.schemaVersion = 1u;
        t.name = tName.Value();
        t.size = static_cast<uint32_t>(sizeof(PrevTransform2DComponent));
        t.alignment = static_cast<uint32_t>(alignof(PrevTransform2DComponent));
        t.isTriviallyRelocatable = std::is_trivially_copyable_v<PrevTransform2DComponent>;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        const PrevTransform2DComponent def{};
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPrevPosition, "position",
                                                    VariantType::Vec2, kTransientRw, Variant::FromVec2(def.position),
                                                    static_cast<uint32_t>(offsetof(PrevTransform2DComponent, position)),
                                                    &detail::GetPrevPosition, &detail::SetPrevPosition);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPrevRotation, "rotation",
                                                    VariantType::Float64, kTransientRw,
                                                    Variant::FromFloat64(static_cast<double>(def.rotation)),
                                                    static_cast<uint32_t>(offsetof(PrevTransform2DComponent, rotation)),
                                                    &detail::GetPrevRotation, &detail::SetPrevRotation);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPrevScale, "scale", VariantType::Vec2,
                                                    kTransientRw, Variant::FromVec2(def.scale),
                                                    static_cast<uint32_t>(offsetof(PrevTransform2DComponent, scale)),
                                                    &detail::GetPrevScale, &detail::SetPrevScale);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPrevValid, "valid", VariantType::Bool,
                                                    kTransientRw, Variant::FromBool(def.valid),
                                                    static_cast<uint32_t>(offsetof(PrevTransform2DComponent, valid)),
                                                    &detail::GetPrevValid, &detail::SetPrevValid);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());

        const Result<TypeID> reg = db.RegisterType(t);
        if (reg.IsErr()) return Result<Scene2DTypeIds>::Failure(reg.GetError());
        ids.prevTransform2D = reg.Value();
    }

    // 3. Sprite2DComponent
    {
        Result<StringName> tName = db.InternName(StringView("Sprite2DComponent"));
        if (tName.IsErr()) return Result<Scene2DTypeIds>::Failure(tName.GetError());

        TypeInfo t{};
        t.typeGuid = kSprite2DComponentTypeGuid;
        t.schemaVersion = 1u;
        t.name = tName.Value();
        t.size = static_cast<uint32_t>(sizeof(Sprite2DComponent));
        t.alignment = static_cast<uint32_t>(alignof(Sprite2DComponent));
        t.isTriviallyRelocatable = std::is_trivially_copyable_v<Sprite2DComponent>;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        const Sprite2DComponent def{};
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteTextureAssetId, "textureAssetId",
                                                    VariantType::AssetHandle, kRwFlags,
                                                    Variant::FromAssetHandle(AssetHandle{def.textureAssetId}),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, textureAssetId)),
                                                    &detail::GetSpriteTextureAssetId, &detail::SetSpriteTextureAssetId);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteMaterialSlotId, "materialSlotId",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.materialSlotId)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, materialSlotId)),
                                                    &detail::GetSpriteMaterialSlotId, &detail::SetSpriteMaterialSlotId);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteAtlasTileIndex, "atlasTileIndex",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.atlasTileIndex)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, atlasTileIndex)),
                                                    &detail::GetSpriteAtlasTileIndex, &detail::SetSpriteAtlasTileIndex);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteU0, "u0", VariantType::Float64,
                                                    kRwFlags, Variant::FromFloat64(static_cast<double>(def.u0)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, u0)),
                                                    &detail::GetSpriteU0, &detail::SetSpriteU0);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteV0, "v0", VariantType::Float64,
                                                    kRwFlags, Variant::FromFloat64(static_cast<double>(def.v0)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, v0)),
                                                    &detail::GetSpriteV0, &detail::SetSpriteV0);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteU1, "u1", VariantType::Float64,
                                                    kRwFlags, Variant::FromFloat64(static_cast<double>(def.u1)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, u1)),
                                                    &detail::GetSpriteU1, &detail::SetSpriteU1);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteV1, "v1", VariantType::Float64,
                                                    kRwFlags, Variant::FromFloat64(static_cast<double>(def.v1)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, v1)),
                                                    &detail::GetSpriteV1, &detail::SetSpriteV1);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteSize, "size", VariantType::Vec2,
                                                    kRwFlags, Variant::FromVec2(def.size),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, size)),
                                                    &detail::GetSpriteSize, &detail::SetSpriteSize);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpritePivot, "pivot", VariantType::Vec2,
                                                    kRwFlags, Variant::FromVec2(def.pivot),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, pivot)),
                                                    &detail::GetSpritePivot, &detail::SetSpritePivot);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteColorRgba, "colorRgba",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.colorRgba)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, colorRgba)),
                                                    &detail::GetSpriteColorRgba, &detail::SetSpriteColorRgba);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteCornerRadius, "cornerRadius",
                                                    VariantType::Float64, kRwFlags,
                                                    Variant::FromFloat64(static_cast<double>(def.cornerRadius)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, cornerRadius)),
                                                    &detail::GetSpriteCornerRadius, &detail::SetSpriteCornerRadius);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteZOrder, "zOrder",
                                                    VariantType::Float64, kRwFlags,
                                                    Variant::FromFloat64(static_cast<double>(def.zOrder)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, zOrder)),
                                                    &detail::GetSpriteZOrder, &detail::SetSpriteZOrder);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteCanvasId, "canvasId",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.canvasId)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, canvasId)),
                                                    &detail::GetSpriteCanvasId, &detail::SetSpriteCanvasId);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteSortingLayer, "sortingLayer",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.sortingLayer)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, sortingLayer)),
                                                    &detail::GetSpriteSortingLayer, &detail::SetSpriteSortingLayer);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteZIndex, "zIndex",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.zIndex)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, zIndex)),
                                                    &detail::GetSpriteZIndex, &detail::SetSpriteZIndex);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteShape, "shape", VariantType::Int64,
                                                    kRwFlags, Variant::FromInt64(static_cast<int64_t>(def.shape)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, shape)),
                                                    &detail::GetSpriteShape, &detail::SetSpriteShape,
                                                    kSpriteShape2DEnumGuid);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteBlend, "blend", VariantType::Int64,
                                                    kRwFlags, Variant::FromInt64(static_cast<int64_t>(def.blend)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, blend)),
                                                    &detail::GetSpriteBlend, &detail::SetSpriteBlend,
                                                    kSpriteBlendMode2DEnumGuid);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteSampler, "sampler",
                                                    VariantType::Int64, kRwFlags,
                                                    Variant::FromInt64(static_cast<int64_t>(def.sampler)),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, sampler)),
                                                    &detail::GetSpriteSampler, &detail::SetSpriteSampler,
                                                    kSpriteSamplerMode2DEnumGuid);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteUseExplicitUv, "useExplicitUv",
                                                    VariantType::Bool, kRwFlags, Variant::FromBool(def.useExplicitUv),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, useExplicitUv)),
                                                    &detail::GetSpriteUseExplicitUv, &detail::SetSpriteUseExplicitUv);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kSpriteVisible, "visible",
                                                    VariantType::Bool, kRwFlags, Variant::FromBool(def.visible),
                                                    static_cast<uint32_t>(offsetof(Sprite2DComponent, visible)),
                                                    &detail::GetSpriteVisible, &detail::SetSpriteVisible);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());

        const Result<TypeID> reg = db.RegisterType(t);
        if (reg.IsErr()) return Result<Scene2DTypeIds>::Failure(reg.GetError());
        ids.sprite2D = reg.Value();
    }

    // 4. EntityPropsComponent
    {
        Result<StringName> tName = db.InternName(StringView("EntityPropsComponent"));
        if (tName.IsErr()) return Result<Scene2DTypeIds>::Failure(tName.GetError());

        TypeInfo t{};
        t.typeGuid = kEntityPropsComponentTypeGuid;
        t.schemaVersion = 1u;
        t.name = tName.Value();
        t.size = static_cast<uint32_t>(sizeof(EntityPropsComponent));
        t.alignment = static_cast<uint32_t>(alignof(EntityPropsComponent));
        t.isTriviallyRelocatable = std::is_trivially_copyable_v<EntityPropsComponent>;
        t.properties = Array<PropertyInfo>(alloc);
        t.methods = Array<MethodInfo>(alloc);
        t.signals = Array<SignalInfo>(alloc);
        t.tombstoneFieldIds = Array<uint64_t>(alloc);

        const EntityPropsComponent def{};
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPropsVelocity, "velocity",
                                                    VariantType::Vec2, kRwFlags, Variant::FromVec2(def.velocity),
                                                    static_cast<uint32_t>(offsetof(EntityPropsComponent, velocity)),
                                                    &detail::GetPropsVelocity, &detail::SetPropsVelocity);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(
                db, t.properties, fields::kPropsAngularVelocity, "angularVelocity", VariantType::Float64, kRwFlags,
                Variant::FromFloat64(static_cast<double>(def.angularVelocity)),
                static_cast<uint32_t>(offsetof(EntityPropsComponent, angularVelocity)),
                &detail::GetPropsAngularVelocity, &detail::SetPropsAngularVelocity);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPropsWidth, "width", VariantType::Float64,
                                                    kRwFlags, Variant::FromFloat64(static_cast<double>(def.width)),
                                                    static_cast<uint32_t>(offsetof(EntityPropsComponent, width)),
                                                    &detail::GetPropsWidth, &detail::SetPropsWidth);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPropsHeight, "height",
                                                    VariantType::Float64, kRwFlags,
                                                    Variant::FromFloat64(static_cast<double>(def.height)),
                                                    static_cast<uint32_t>(offsetof(EntityPropsComponent, height)),
                                                    &detail::GetPropsHeight, &detail::SetPropsHeight);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPropsRotation, "rotation",
                                                    VariantType::Float64, kRwFlags,
                                                    Variant::FromFloat64(static_cast<double>(def.rotation)),
                                                    static_cast<uint32_t>(offsetof(EntityPropsComponent, rotation)),
                                                    &detail::GetPropsRotation, &detail::SetPropsRotation);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPropsHp, "hp", VariantType::Int64,
                                                    kRwFlags | PropertyFlags::Save,
                                                    Variant::FromInt64(static_cast<int64_t>(def.hp)),
                                                    static_cast<uint32_t>(offsetof(EntityPropsComponent, hp)),
                                                    &detail::GetPropsHp, &detail::SetPropsHp);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(db, t.properties, fields::kPropsCustom0, "custom0",
                                                    VariantType::Int64, kRwFlags, Variant::FromInt64(def.custom[0]),
                                                    static_cast<uint32_t>(offsetof(EntityPropsComponent, custom)),
                                                    &detail::GetPropsCustom<0u>, &detail::SetPropsCustom<0u>);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(
                db, t.properties, fields::kPropsCustom1, "custom1", VariantType::Int64, kRwFlags,
                Variant::FromInt64(def.custom[1]),
                static_cast<uint32_t>(offsetof(EntityPropsComponent, custom) + sizeof(int64_t)),
                &detail::GetPropsCustom<1u>, &detail::SetPropsCustom<1u>);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(
                db, t.properties, fields::kPropsCustom2, "custom2", VariantType::Int64, kRwFlags,
                Variant::FromInt64(def.custom[2]),
                static_cast<uint32_t>(offsetof(EntityPropsComponent, custom) + 2u * sizeof(int64_t)),
                &detail::GetPropsCustom<2u>, &detail::SetPropsCustom<2u>);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());
        if (const Result<void> r = detail::PushProp(
                db, t.properties, fields::kPropsCustom3, "custom3", VariantType::Int64, kRwFlags,
                Variant::FromInt64(def.custom[3]),
                static_cast<uint32_t>(offsetof(EntityPropsComponent, custom) + 3u * sizeof(int64_t)),
                &detail::GetPropsCustom<3u>, &detail::SetPropsCustom<3u>);
            r.IsErr()) return Result<Scene2DTypeIds>::Failure(r.GetError());

        const Result<TypeID> reg = db.RegisterType(t);
        if (reg.IsErr()) return Result<Scene2DTypeIds>::Failure(reg.GetError());
        ids.entityProps = reg.Value();
    }

    return Result<Scene2DTypeIds>::Success(ids);
}

} // namespace nova::scene_reflection
