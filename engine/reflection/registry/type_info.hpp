#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hash/hash.hpp"
#include "sequence/array.hpp"
#include "text/string_name.hpp"
#include "value/variant.hpp"

namespace nova {

// StringName key hashing for ClassDB's internal tables (same intern table per
// ClassDB instance, so equal names hash equally).
[[nodiscard]] inline uint64_t HashKey(const StringName& name) noexcept {
    return name.IsValid() ? name.Hash() : 0;
}

inline constexpr uint32_t kApiSchemaVersion = 1;
inline constexpr uint32_t kReflectionAbiMajor = 1;
inline constexpr uint32_t kReflectionAbiMinor = 0;
inline constexpr uint32_t kMaxMethodParameters = 16;

enum class PropertyFlags : uint32_t {
    None = 0,
    Readable = 1u << 0,
    Writable = 1u << 1,
    Export = 1u << 2,
    Observe = 1u << 3,
    Transient = 1u << 4,
    Save = 1u << 5,
    Replicated = 1u << 6,
    Animatable = 1u << 7,
};

[[nodiscard]] constexpr PropertyFlags operator|(PropertyFlags left, PropertyFlags right) noexcept {
    return static_cast<PropertyFlags>(static_cast<uint32_t>(left) | static_cast<uint32_t>(right));
}

[[nodiscard]] constexpr PropertyFlags operator&(PropertyFlags left, PropertyFlags right) noexcept {
    return static_cast<PropertyFlags>(static_cast<uint32_t>(left) & static_cast<uint32_t>(right));
}

[[nodiscard]] constexpr bool HasFlag(PropertyFlags flags, PropertyFlags flag) noexcept {
    return (static_cast<uint32_t>(flags) & static_cast<uint32_t>(flag)) != 0;
}

[[nodiscard]] constexpr bool HasForbiddenTransientSave(PropertyFlags flags) noexcept {
    return HasFlag(flags, PropertyFlags::Transient) && HasFlag(flags, PropertyFlags::Save);
}

struct PropertyHint {
    float minValue = 0.0f;
    float maxValue = 0.0f;
    float step = 0.0f;
    StringName group;
    StringName tooltip;
};

using PropertyGetterFn = Result<Variant> (*)(const void* instance);
using PropertySetterFn = Result<void> (*)(void* instance, const Variant& value);
using VariantCallFn = Result<Variant> (*)(void* instance, Span<const Variant> args);
using PtrCallFn = void (*)(void* instance, const void* const* rawArgs, void* rawRet);

struct PropertyInfo {
    PropertyID id = kInvalidPropertyId;
    uint64_t stableFieldId = 0; // persistent, never an offset; 0 is invalid
    StringName name;
    VariantType variantType = VariantType::Nil;
    TypeGUID exactTypeGuid = kInvalidTypeGuid;
    uint32_t byteOffset = UINT32_MAX; // C++ POD fast path only, never persisted
    PropertyFlags flags = PropertyFlags::None;
    Variant defaultValue;
    PropertyHint hint;
    PropertyGetterFn getter = nullptr;
    PropertySetterFn setter = nullptr;
};

struct ParameterInfo {
    StringName name;
    VariantType variantType = VariantType::Nil;
    TypeGUID exactTypeGuid = kInvalidTypeGuid;
    TypeGUID enumTypeGuid = kInvalidTypeGuid;
    bool isMutableRef = false;
    bool hasDefaultValue = false;
    Variant defaultValue;
};

struct MethodInfo {
    MethodID id = kInvalidMethodId;
    StringName name;
    VariantType returnType = VariantType::Nil; // Nil means no return value
    TypeGUID returnTypeGuid = kInvalidTypeGuid;
    Array<ParameterInfo> parameters;
    bool hasSideEffects = true;
    VariantCallFn variantCall = nullptr;
    PtrCallFn ptrCall = nullptr;
};

struct SignalInfo {
    SignalID id = kInvalidSignalId;
    StringName name;
    Array<ParameterInfo> payloadFields;
};

struct TypeInfo {
    TypeID typeId = kInvalidTypeId;
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t schemaVersion = 1;
    StringName name;
    uint32_t size = 0;
    uint32_t alignment = 0;
    bool isTriviallyRelocatable = false;
    Array<PropertyInfo> properties;
    Array<MethodInfo> methods;
    Array<SignalInfo> signals;
    Array<uint64_t> tombstoneFieldIds;
};

struct EnumValueInfo {
    StringName name;
    int64_t value = 0;
};

struct EnumInfo {
    TypeGUID enumGuid = kInvalidTypeGuid;
    StringName name;
    Array<EnumValueInfo> values;
};

} // namespace nova
