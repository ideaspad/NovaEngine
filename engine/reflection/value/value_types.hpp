#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova {

// Shared persistent/runtime identifiers (scripting.md §2.2, §2.3).
using TypeID = uint32_t;
using TypeGUID = uint64_t;
using PropertyID = uint32_t;
using MethodID = uint32_t;
using SignalID = uint32_t;

static_assert(sizeof(TypeID) == 4 && alignof(TypeID) == 4);
static_assert(sizeof(TypeGUID) == 8 && alignof(TypeGUID) == 8);
static_assert(sizeof(PropertyID) == 4 && alignof(PropertyID) == 4);
static_assert(sizeof(MethodID) == 4 && alignof(MethodID) == 4);
static_assert(sizeof(SignalID) == 4 && alignof(SignalID) == 4);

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
static_assert(alignof(ReflectionEntityHandle) == 4);
static_assert(std::is_standard_layout_v<ReflectionEntityHandle>);
static_assert(std::is_trivially_copyable_v<ReflectionEntityHandle>);
static_assert(std::is_trivially_destructible_v<ReflectionEntityHandle>);
static_assert(offsetof(ReflectionEntityHandle, index) == 0);
static_assert(offsetof(ReflectionEntityHandle, generation) == 4);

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
static_assert(alignof(ReflectionEntityRef) == 8);
static_assert(std::is_standard_layout_v<ReflectionEntityRef>);
static_assert(std::is_trivially_copyable_v<ReflectionEntityRef>);
static_assert(std::is_trivially_destructible_v<ReflectionEntityRef>);
static_assert(offsetof(ReflectionEntityRef, worldKey) == 0);
static_assert(offsetof(ReflectionEntityRef, handle) == 8);

struct AssetHandle {
    uint64_t guid;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return guid != 0; }
    [[nodiscard]] constexpr bool operator==(const AssetHandle& other) const noexcept { return guid == other.guid; }
    [[nodiscard]] constexpr bool operator!=(const AssetHandle& other) const noexcept { return !(*this == other); }
};
static_assert(sizeof(AssetHandle) == 8);
static_assert(alignof(AssetHandle) == 8);
static_assert(std::is_standard_layout_v<AssetHandle>);
static_assert(std::is_trivially_copyable_v<AssetHandle>);
static_assert(std::is_trivially_destructible_v<AssetHandle>);
static_assert(offsetof(AssetHandle, guid) == 0);

struct Vec3 {
    float x;
    float y;
    float z;
};
static_assert(sizeof(Vec3) == 12);
static_assert(alignof(Vec3) == 4);
static_assert(std::is_standard_layout_v<Vec3>);
static_assert(std::is_trivially_copyable_v<Vec3>);
static_assert(std::is_trivially_destructible_v<Vec3>);
static_assert(offsetof(Vec3, x) == 0);
static_assert(offsetof(Vec3, y) == 4);
static_assert(offsetof(Vec3, z) == 8);

struct Vec4 {
    float x;
    float y;
    float z;
    float w;
};
static_assert(sizeof(Vec4) == 16);
static_assert(alignof(Vec4) == 4);
static_assert(std::is_standard_layout_v<Vec4>);
static_assert(std::is_trivially_copyable_v<Vec4>);
static_assert(std::is_trivially_destructible_v<Vec4>);
static_assert(offsetof(Vec4, x) == 0);
static_assert(offsetof(Vec4, y) == 4);
static_assert(offsetof(Vec4, z) == 8);
static_assert(offsetof(Vec4, w) == 12);

struct Quat {
    float x;
    float y;
    float z;
    float w;
};
static_assert(sizeof(Quat) == 16);
static_assert(alignof(Quat) == 4);
static_assert(std::is_standard_layout_v<Quat>);
static_assert(std::is_trivially_copyable_v<Quat>);
static_assert(std::is_trivially_destructible_v<Quat>);
static_assert(offsetof(Quat, x) == 0);
static_assert(offsetof(Quat, y) == 4);
static_assert(offsetof(Quat, z) == 8);
static_assert(offsetof(Quat, w) == 12);

struct Color {
    float r;
    float g;
    float b;
    float a;
};
static_assert(sizeof(Color) == 16);
static_assert(alignof(Color) == 4);
static_assert(std::is_standard_layout_v<Color>);
static_assert(std::is_trivially_copyable_v<Color>);
static_assert(std::is_trivially_destructible_v<Color>);
static_assert(offsetof(Color, r) == 0);
static_assert(offsetof(Color, g) == 4);
static_assert(offsetof(Color, b) == 8);
static_assert(offsetof(Color, a) == 12);

struct CallableRef {
    ReflectionEntityRef target;
    uint32_t methodId;
    uint32_t scriptSlot;
};
static_assert(sizeof(CallableRef) == 24);
static_assert(alignof(CallableRef) == 8);
static_assert(std::is_standard_layout_v<CallableRef>);
static_assert(std::is_trivially_copyable_v<CallableRef>);
static_assert(std::is_trivially_destructible_v<CallableRef>);
static_assert(offsetof(CallableRef, target) == 0);
static_assert(offsetof(CallableRef, methodId) == 16);
static_assert(offsetof(CallableRef, scriptSlot) == 20);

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

static_assert(sizeof(VariantType) == 1 && alignof(VariantType) == 1);
static_assert(std::is_same_v<std::underlying_type_t<VariantType>, uint8_t>);
static_assert(static_cast<uint8_t>(VariantType::Nil) == 0);
static_assert(static_cast<uint8_t>(VariantType::Bool) == 1);
static_assert(static_cast<uint8_t>(VariantType::Int64) == 2);
static_assert(static_cast<uint8_t>(VariantType::Float64) == 3);
static_assert(static_cast<uint8_t>(VariantType::Vec2) == 4);
static_assert(static_cast<uint8_t>(VariantType::Vec3) == 5);
static_assert(static_cast<uint8_t>(VariantType::Vec4) == 6);
static_assert(static_cast<uint8_t>(VariantType::Quat) == 7);
static_assert(static_cast<uint8_t>(VariantType::Color) == 8);
static_assert(static_cast<uint8_t>(VariantType::Rect2) == 9);
static_assert(static_cast<uint8_t>(VariantType::EntityHandle) == 10);
static_assert(static_cast<uint8_t>(VariantType::AssetHandle) == 11);
static_assert(static_cast<uint8_t>(VariantType::StringName) == 12);
static_assert(static_cast<uint8_t>(VariantType::String) == 13);
static_assert(static_cast<uint8_t>(VariantType::Array) == 14);
static_assert(static_cast<uint8_t>(VariantType::Dictionary) == 15);
static_assert(static_cast<uint8_t>(VariantType::Callable) == 16);
static_assert(static_cast<uint8_t>(VariantType::Callable) + 1 == kVariantTypeCount);

[[nodiscard]] constexpr bool IsKnownVariantType(VariantType type) noexcept {
    return static_cast<uint8_t>(type) < kVariantTypeCount;
}

[[nodiscard]] constexpr bool IsSupportedVariantType(VariantType type) noexcept {
    return IsKnownVariantType(type) && type != VariantType::Array && type != VariantType::Dictionary;
}

static_assert(IsKnownVariantType(VariantType::Nil));
static_assert(IsKnownVariantType(VariantType::Callable));
static_assert(!IsKnownVariantType(static_cast<VariantType>(kVariantTypeCount)));
static_assert(!IsKnownVariantType(static_cast<VariantType>(255)));
static_assert(IsSupportedVariantType(VariantType::Nil));
static_assert(IsSupportedVariantType(VariantType::Callable));
static_assert(!IsSupportedVariantType(VariantType::Array));
static_assert(!IsSupportedVariantType(VariantType::Dictionary));
static_assert(!IsSupportedVariantType(static_cast<VariantType>(kVariantTypeCount)));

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
