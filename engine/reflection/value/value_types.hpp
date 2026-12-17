#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova {

// Shared persistent/runtime identifiers (scripting.md §2.2, §2.3).
using TypeID = uint32_t;
using TypeGUID = uint64_t;
using PropertyID = uint32_t;
using MethodID = uint32_t;
using SignalID = uint32_t;

inline constexpr TypeID kInvalidTypeId = 0;
inline constexpr TypeGUID kInvalidTypeGuid = 0;
inline constexpr PropertyID kInvalidPropertyId = 0;
inline constexpr MethodID kInvalidMethodId = 0;
inline constexpr SignalID kInvalidSignalId = 0;

// Shared value types used by reflection and the C ABI. All of these are
// trivially copyable aggregates so they can live inside Variant's 24-byte
// payload union without non-trivial union construction rules.
struct ReflectionEntityHandle {
    uint32_t index;
    uint32_t generation;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return index != 0 && generation != 0; }
    [[nodiscard]] constexpr bool operator==(const ReflectionEntityHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const ReflectionEntityHandle& other) const noexcept { return !(*this == other); }
};
static_assert(sizeof(ReflectionEntityHandle) == 8);

struct ReflectionEntityRef {
    uint64_t worldKey;
    ReflectionEntityHandle handle;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return worldKey != 0 && handle.IsValid(); }
    [[nodiscard]] constexpr bool operator==(const ReflectionEntityRef& other) const noexcept {
        return worldKey == other.worldKey && handle == other.handle;
    }
    [[nodiscard]] constexpr bool operator!=(const ReflectionEntityRef& other) const noexcept { return !(*this == other); }
};
static_assert(sizeof(ReflectionEntityRef) == 16);

struct AssetHandle {
    uint64_t guid;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return guid != 0; }
    [[nodiscard]] constexpr bool operator==(const AssetHandle& other) const noexcept { return guid == other.guid; }
    [[nodiscard]] constexpr bool operator!=(const AssetHandle& other) const noexcept { return !(*this == other); }
};
static_assert(sizeof(AssetHandle) == 8);

struct Vec3 {
    float x;
    float y;
    float z;
};
static_assert(sizeof(Vec3) == 12);

struct Vec4 {
    float x;
    float y;
    float z;
    float w;
};
static_assert(sizeof(Vec4) == 16);

struct Quat {
    float x;
    float y;
    float z;
    float w;
};
static_assert(sizeof(Quat) == 16);

struct Color {
    float r;
    float g;
    float b;
    float a;
};
static_assert(sizeof(Color) == 16);

struct CallableRef {
    ReflectionEntityRef target;
    uint32_t methodId;
    uint32_t scriptSlot;
};
static_assert(sizeof(CallableRef) == 24);

// Variant tag values follow docs/scripting.md §2.1. Array and Dictionary are
// reserved tags for later COW container payloads; this wave rejects setting or
// validating them explicitly instead of inventing a private payload layout.
enum class VariantType : uint8_t {
    Nil = 0,
    Bool,
    Int64,
    Float64,
    Vec2,
    Vec3,
    Vec4,
    Quat,
    Color,
    Rect2,
    EntityHandle,
    AssetHandle,
    StringName,
    String,
    Array,
    Dictionary,
    Callable,
};

inline constexpr uint8_t kVariantTypeCount = 17;

[[nodiscard]] constexpr bool IsKnownVariantType(VariantType type) noexcept {
    return static_cast<uint8_t>(type) < kVariantTypeCount;
}

[[nodiscard]] constexpr bool IsSupportedVariantType(VariantType type) noexcept {
    return IsKnownVariantType(type) && type != VariantType::Array && type != VariantType::Dictionary;
}

[[nodiscard]] constexpr const char* VariantTypeName(VariantType type) noexcept {
    switch (type) {
        case VariantType::Nil: return "Nil";
        case VariantType::Bool: return "Bool";
        case VariantType::Int64: return "Int64";
        case VariantType::Float64: return "Float64";
        case VariantType::Vec2: return "Vec2";
        case VariantType::Vec3: return "Vec3";
        case VariantType::Vec4: return "Vec4";
        case VariantType::Quat: return "Quat";
        case VariantType::Color: return "Color";
        case VariantType::Rect2: return "Rect2";
        case VariantType::EntityHandle: return "EntityHandle";
        case VariantType::AssetHandle: return "AssetHandle";
        case VariantType::StringName: return "StringName";
        case VariantType::String: return "String";
        case VariantType::Array: return "Array";
        case VariantType::Dictionary: return "Dictionary";
        case VariantType::Callable: return "Callable";
    }
    return "Invalid";
}

} // namespace nova
