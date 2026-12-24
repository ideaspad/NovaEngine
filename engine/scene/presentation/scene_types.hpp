#pragma once

#include "../world/entity.hpp"
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>
#include <utility>

namespace nova::scene {

using AssetGUID = uint64_t;
using TypeGUID = uint64_t;
using ComponentKey = uint64_t;
using FieldId = uint64_t;
using TempBatchKey = uint32_t;

inline constexpr AssetGUID kInvalidAssetGuid = 0u;
inline constexpr TypeGUID kInvalidTypeGuid = 0u;
inline constexpr ComponentKey kInvalidComponentKey = 0u;
inline constexpr FieldId kInvalidFieldId = 0u;
inline constexpr uint32_t kInvalidSlotIndex = UINT32_MAX;
inline constexpr uint32_t kDefaultMaxSlotGeneration = 0x00FFFFFFu;
inline constexpr uint16_t kMaxPresentationHierarchyDepth = 64u;
inline constexpr TypeGUID kBuiltinTransformTypeGuid = UINT64_C(0x0000000000000001);

static_assert(kDefaultMaxSlotGeneration > 0u && kDefaultMaxSlotGeneration < UINT32_MAX);
static_assert(kMaxPresentationHierarchyDepth > 0u);

[[nodiscard]] constexpr bool IsValidAssetGuid(AssetGUID guid) noexcept {
    return guid != kInvalidAssetGuid;
}

[[nodiscard]] constexpr bool IsValidTypeGuid(TypeGUID guid) noexcept {
    return guid != kInvalidTypeGuid;
}

[[nodiscard]] constexpr bool IsValidComponentKey(ComponentKey key) noexcept {
    return key != kInvalidComponentKey;
}

[[nodiscard]] constexpr bool IsValidFieldId(FieldId id) noexcept {
    return id != kInvalidFieldId;
}

static_assert(!IsValidAssetGuid(kInvalidAssetGuid));
static_assert(!IsValidTypeGuid(kInvalidTypeGuid));
static_assert(IsValidTypeGuid(kBuiltinTransformTypeGuid));
static_assert(!IsValidComponentKey(kInvalidComponentKey));
static_assert(!IsValidFieldId(kInvalidFieldId));

struct AssetVariantRef {
    AssetGUID guid = kInvalidAssetGuid;
    uint32_t variant = 0u;

    constexpr bool IsValid() const noexcept {
        return guid != kInvalidAssetGuid;
    }
    constexpr bool operator==(const AssetVariantRef&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<AssetVariantRef>);
static_assert(std::is_standard_layout_v<AssetVariantRef>);

struct ColorLinearRGBA {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;

    [[nodiscard]] static constexpr ColorLinearRGBA White() noexcept {
        return {1.0f, 1.0f, 1.0f, 1.0f};
    }

    [[nodiscard]] bool IsFinite() const noexcept {
        return isfinite(r) && isfinite(g) && isfinite(b) && isfinite(a);
    }

    [[nodiscard]] constexpr ColorLinearRGBA Multiply(const ColorLinearRGBA& other) const noexcept {
        return {r * other.r, g * other.g, b * other.b, a * other.a};
    }

    [[nodiscard]] constexpr ColorLinearRGBA PremultiplyOnce() const noexcept {
        return {r * a, g * a, b * a, a};
    }

    [[nodiscard]] bool ApproxEquals(const ColorLinearRGBA& other, float eps = 1e-5f) const noexcept {
        if (!isfinite(eps) || eps < 0.0f || !IsFinite() || !other.IsFinite()) {
            return false;
        }
        return fabsf(r - other.r) <= eps && fabsf(g - other.g) <= eps && fabsf(b - other.b) <= eps &&
               fabsf(a - other.a) <= eps;
    }

    constexpr bool operator==(const ColorLinearRGBA&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<ColorLinearRGBA>);
static_assert(std::is_standard_layout_v<ColorLinearRGBA>);
static_assert(sizeof(ColorLinearRGBA) == 16);
static_assert(offsetof(ColorLinearRGBA, r) == 0u);
static_assert(offsetof(ColorLinearRGBA, g) == 4u);
static_assert(offsetof(ColorLinearRGBA, b) == 8u);
static_assert(offsetof(ColorLinearRGBA, a) == 12u);

enum class ComponentCardinality : uint8_t {
    Singleton = 0,
    MultiInstance = 1,
};

[[nodiscard]] constexpr bool IsValidComponentCardinality(ComponentCardinality cardinality) noexcept {
    return cardinality == ComponentCardinality::Singleton || cardinality == ComponentCardinality::MultiInstance;
}

enum class ComponentDomain : uint8_t {
    Gameplay = 0,
    Presentation = 1,
    Shared = 2,
};

[[nodiscard]] constexpr bool IsValidComponentDomain(ComponentDomain domain) noexcept {
    return domain == ComponentDomain::Gameplay || domain == ComponentDomain::Presentation ||
           domain == ComponentDomain::Shared;
}

// Aligned with docs/architecture/presentation/components.md (NPTR v1 field value kinds 1..7).
enum class FieldValueKind : uint16_t {
    None = 0,
    Bool = 1,
    Int64 = 2,
    Float64 = 3,
    Utf8String = 4,
    Float4 = 5,
    RefIndex = 6,
    AssetRef = 7,
};
static_assert(static_cast<uint16_t>(FieldValueKind::None) == 0u);
static_assert(static_cast<uint16_t>(FieldValueKind::Bool) == 1u);
static_assert(static_cast<uint16_t>(FieldValueKind::Int64) == 2u);
static_assert(static_cast<uint16_t>(FieldValueKind::Float64) == 3u);
static_assert(static_cast<uint16_t>(FieldValueKind::Utf8String) == 4u);
static_assert(static_cast<uint16_t>(FieldValueKind::Float4) == 5u);
static_assert(static_cast<uint16_t>(FieldValueKind::RefIndex) == 6u);
static_assert(static_cast<uint16_t>(FieldValueKind::AssetRef) == 7u);

[[nodiscard]] constexpr bool IsValidFieldValueKind(FieldValueKind kind) noexcept {
    const uint16_t raw = static_cast<uint16_t>(kind);
    return raw >= static_cast<uint16_t>(FieldValueKind::Bool) && raw <= static_cast<uint16_t>(FieldValueKind::AssetRef);
}

enum class FieldAccessDomain : uint8_t {
    Authoritative = 0,
    Presentation = 1,
};

[[nodiscard]] constexpr bool IsValidFieldAccessDomain(FieldAccessDomain domain) noexcept {
    return domain == FieldAccessDomain::Authoritative || domain == FieldAccessDomain::Presentation;
}

struct FieldSchema {
    FieldId id = kInvalidFieldId;
    FieldValueKind kind = FieldValueKind::None;
    FieldAccessDomain writeDomain = FieldAccessDomain::Authoritative;
    bool required = false;
    bool overridable = true;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return IsValidFieldId(id) && IsValidFieldValueKind(kind) && IsValidFieldAccessDomain(writeDomain);
    }
};
static_assert(std::is_trivially_copyable_v<FieldSchema>);
static_assert(std::is_standard_layout_v<FieldSchema>);

struct ComponentRef {
    EntityRef entity{};
    TypeGUID type = kInvalidTypeGuid;
    uint32_t slot = kInvalidSlotIndex;
    uint32_t slotGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return entity.world != 0u && entity.local.IsValid() && entity.local.Generation() != 0u &&
               entity.local.TypeTag() != 0u && type != kInvalidTypeGuid && slot != kInvalidSlotIndex &&
               slotGeneration != 0u;
    }
    constexpr bool operator==(const ComponentRef&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<ComponentRef>);
static_assert(std::is_standard_layout_v<ComponentRef>);
static_assert(sizeof(ComponentRef) == 32u);
static_assert(offsetof(ComponentRef, entity) == 0u);
static_assert(offsetof(ComponentRef, type) == 16u);
static_assert(offsetof(ComponentRef, slot) == 24u);
static_assert(offsetof(ComponentRef, slotGeneration) == 28u);

enum class RefTargetDomain : uint32_t {
    Internal = 0,
    ExternalScene = 1,
};

[[nodiscard]] constexpr bool IsValidRefTargetDomain(RefTargetDomain domain) noexcept {
    return domain == RefTargetDomain::Internal || domain == RefTargetDomain::ExternalScene;
}

struct ResolvedRefValue {
    EntityRef entity{};
    ComponentRef component{};
    EntityUUID uuid{};
    bool isComponent = false;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        if (isComponent) {
            return component.IsValid() &&
                   (entity.world == 0u ||
                    (entity.world == component.entity.world && entity.local == component.entity.local));
        }
        return entity.world != 0u && entity.local.IsValid() && entity.local.Generation() != 0u &&
               entity.local.TypeTag() != 0u;
    }
    constexpr bool operator==(const ResolvedRefValue&) const noexcept = default;
};
static_assert(std::is_trivially_copyable_v<ResolvedRefValue>);
static_assert(std::is_standard_layout_v<ResolvedRefValue>);

// Zero-allocation read-only view returned by ReadBatch.
struct FieldValueView {
    FieldValueKind kind = FieldValueKind::None;
    bool boolValue = false;
    int64_t intValue = 0;
    double floatValue = 0.0;
    StringView stringValue{};
    ColorLinearRGBA float4Value{};
    uint32_t refIndex = UINT32_MAX;
    ResolvedRefValue resolvedRef{};
    AssetVariantRef assetRef{};
};

// Owning STL-free value for component fields & PrefabTree values.
struct FieldValue {
    FieldValueKind kind = FieldValueKind::None;
    bool boolValue = false;
    int64_t intValue = 0;
    double floatValue = 0.0;
    String stringValue;
    ColorLinearRGBA float4Value{};
    uint32_t refIndex = UINT32_MAX;
    ResolvedRefValue resolvedRef{};
    AssetVariantRef assetRef{};

    FieldValue() noexcept = default;
    explicit FieldValue(AllocatorContext allocator) noexcept : stringValue(allocator) {}
    FieldValue(FieldValue&&) noexcept = default;
    FieldValue& operator=(FieldValue&&) noexcept = default;
    FieldValue(const FieldValue&) = delete;
    FieldValue& operator=(const FieldValue&) = delete;

    [[nodiscard]] static FieldValue FromBool(bool v) noexcept {
        FieldValue out;
        out.kind = FieldValueKind::Bool;
        out.boolValue = v;
        return out;
    }
    [[nodiscard]] static FieldValue FromInt64(int64_t v) noexcept {
        FieldValue out;
        out.kind = FieldValueKind::Int64;
        out.intValue = v;
        return out;
    }
    [[nodiscard]] static Result<FieldValue> FromFloat64(double v) noexcept {
        if (!isfinite(v)) {
            return Fail(ErrorCode::InvalidArgument, "non-finite float64");
        }
        FieldValue out;
        out.kind = FieldValueKind::Float64;
        out.floatValue = v;
        return out;
    }
    [[nodiscard]] static Result<FieldValue> FromString(AllocatorContext allocator, StringView v) noexcept {
        if (v.ContainsEmbeddedNul() || !v.CheckUtf8().IsValid()) {
            return Fail(ErrorCode::InvalidEncoding, "invalid utf8");
        }
        FieldValue out(allocator);
        out.kind = FieldValueKind::Utf8String;
        if (!out.stringValue.TryAssign(v)) {
            return Fail(ErrorCode::OutOfMemory, "field string");
        }
        return out;
    }
    [[nodiscard]] static Result<FieldValue> FromFloat4(ColorLinearRGBA v) noexcept {
        if (!v.IsFinite()) {
            return Fail(ErrorCode::InvalidArgument, "non-finite float4");
        }
        FieldValue out;
        out.kind = FieldValueKind::Float4;
        out.float4Value = v;
        return out;
    }
    [[nodiscard]] static FieldValue FromRefIndex(uint32_t index) noexcept {
        FieldValue out;
        out.kind = FieldValueKind::RefIndex;
        out.refIndex = index;
        return out;
    }
    [[nodiscard]] static FieldValue FromResolvedRef(ResolvedRefValue ref) noexcept {
        FieldValue out;
        out.kind = FieldValueKind::RefIndex;
        out.resolvedRef = ref;
        return out;
    }
    [[nodiscard]] static Result<FieldValue> FromAssetRef(AssetVariantRef ref) noexcept {
        if (!ref.IsValid()) {
            return Fail(ErrorCode::InvalidArgument, "zero asset guid");
        }
        FieldValue out;
        out.kind = FieldValueKind::AssetRef;
        out.assetRef = ref;
        return out;
    }

    [[nodiscard]] bool IsValidValue() const noexcept {
        switch (kind) {
        case FieldValueKind::Bool:
        case FieldValueKind::Int64:
            return true;
        case FieldValueKind::RefIndex:
            return refIndex != UINT32_MAX || resolvedRef.IsValid();
        case FieldValueKind::Float64:
            return isfinite(floatValue) != 0;
        case FieldValueKind::Utf8String:
            return !stringValue.View().ContainsEmbeddedNul() && stringValue.View().CheckUtf8().IsValid();
        case FieldValueKind::Float4:
            return float4Value.IsFinite();
        case FieldValueKind::AssetRef:
            return assetRef.IsValid();
        case FieldValueKind::None:
        default:
            return false;
        }
    }

    [[nodiscard]] FieldValueView View() const noexcept {
        FieldValueView v{};
        v.kind = kind;
        v.boolValue = boolValue;
        v.intValue = intValue;
        v.floatValue = floatValue;
        v.stringValue = stringValue.View();
        v.float4Value = float4Value;
        v.refIndex = refIndex;
        v.resolvedRef = resolvedRef;
        v.assetRef = assetRef;
        return v;
    }

    [[nodiscard]] Result<FieldValue> Clone(AllocatorContext allocator) const noexcept {
        FieldValue out(allocator);
        out.kind = kind;
        out.boolValue = boolValue;
        out.intValue = intValue;
        out.floatValue = floatValue;
        out.float4Value = float4Value;
        out.refIndex = refIndex;
        out.resolvedRef = resolvedRef;
        out.assetRef = assetRef;
        if (kind == FieldValueKind::Utf8String) {
            if (!out.stringValue.TryAssign(stringValue.View())) {
                return Fail(ErrorCode::OutOfMemory, "clone field string");
            }
        }
        return out;
    }

    [[nodiscard]] bool Equals(const FieldValue& other) const noexcept {
        if (kind != other.kind) {
            return false;
        }
        switch (kind) {
        case FieldValueKind::None:
            return true;
        case FieldValueKind::Bool:
            return boolValue == other.boolValue;
        case FieldValueKind::Int64:
            return intValue == other.intValue;
        case FieldValueKind::Float64:
            return floatValue == other.floatValue;
        case FieldValueKind::Utf8String:
            return stringValue.View() == other.stringValue.View();
        case FieldValueKind::Float4:
            return float4Value == other.float4Value;
        case FieldValueKind::RefIndex:
            return refIndex == other.refIndex && resolvedRef == other.resolvedRef;
        case FieldValueKind::AssetRef:
            return assetRef == other.assetRef;
        default:
            return false;
        }
    }
};
static_assert(std::is_nothrow_move_constructible_v<FieldValue>);
static_assert(std::is_nothrow_move_assignable_v<FieldValue>);

struct ComponentFieldEntry {
    FieldId id = kInvalidFieldId;
    FieldValue value;

    ComponentFieldEntry() noexcept = default;
    ComponentFieldEntry(FieldId fieldId, FieldValue fieldVal) noexcept : id(fieldId), value(std::move(fieldVal)) {}
    ComponentFieldEntry(ComponentFieldEntry&&) noexcept = default;
    ComponentFieldEntry& operator=(ComponentFieldEntry&&) noexcept = default;
    ComponentFieldEntry(const ComponentFieldEntry&) = delete;
    ComponentFieldEntry& operator=(const ComponentFieldEntry&) = delete;
};
static_assert(std::is_nothrow_move_constructible_v<ComponentFieldEntry>);
static_assert(std::is_nothrow_move_assignable_v<ComponentFieldEntry>);

enum class SceneNotificationKind : uint8_t {
    ComponentActivated = 1,
    ComponentDeactivated = 2,
    ComponentAdded = 3,
    ComponentRemoved = 4,
    EntityDestroyed = 5,
};

[[nodiscard]] constexpr bool IsValidSceneNotificationKind(SceneNotificationKind kind) noexcept {
    const uint8_t raw = static_cast<uint8_t>(kind);
    return raw >= static_cast<uint8_t>(SceneNotificationKind::ComponentActivated) &&
           raw <= static_cast<uint8_t>(SceneNotificationKind::EntityDestroyed);
}

struct SceneNotification {
    uint64_t commitVersion = 0u;
    uint32_t ordinal = 0u;
    SceneNotificationKind kind = SceneNotificationKind::ComponentActivated;
    EntityRef entity{};
    ComponentRef component{};
    TypeGUID type = kInvalidTypeGuid;
    ComponentKey localKey = kInvalidComponentKey;
    EntityUUID uuid{};
};
static_assert(std::is_trivially_copyable_v<SceneNotification>);
static_assert(std::is_standard_layout_v<SceneNotification>);

struct BatchError {
    ErrorCode code = ErrorCode::Ok;
    uint32_t firstErrorIndex = UINT32_MAX;
    StringView detail{};

    [[nodiscard]] constexpr bool IsOk() const noexcept {
        return code == ErrorCode::Ok;
    }
};

} // namespace nova::scene
