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
inline constexpr uint32_t kMaxPropertyAliases = 8;

struct SchemaSemVer {
    uint32_t major = 1;
    uint32_t minor = 0;
    uint32_t patch = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return major > 0 || minor > 0 || patch > 0; }
    [[nodiscard]] constexpr bool operator==(const SchemaSemVer& other) const noexcept {
        return major == other.major && minor == other.minor && patch == other.patch;
    }
    [[nodiscard]] constexpr bool operator!=(const SchemaSemVer& other) const noexcept { return !(*this == other); }
    [[nodiscard]] constexpr bool operator<(const SchemaSemVer& other) const noexcept {
        if (major != other.major) {
            return major < other.major;
        }
        if (minor != other.minor) {
            return minor < other.minor;
        }
        return patch < other.patch;
    }
    [[nodiscard]] constexpr bool operator<=(const SchemaSemVer& other) const noexcept { return !(other < *this); }
    [[nodiscard]] constexpr bool operator>(const SchemaSemVer& other) const noexcept { return other < *this; }
    [[nodiscard]] constexpr bool operator>=(const SchemaSemVer& other) const noexcept { return !(*this < other); }
};

enum class CompatibilityPolicy : uint8_t {
    // Rejects all breaking changes (type changes, permission downgrades,
    // property removals, tombstone reuse/drop, version downgrades). Allows
    // safe additive additions, deprecations, and stableFieldId-preserving renames.
    StrictBackward = 0,
    // Same as StrictBackward, plus rejects property renames that do not record
    // the previous name in PropertyEvolutionInfo::aliases.
    StrictAliasRequired = 1,
    // Permits breaking changes (tombstoned field retirement, type changes with
    // migration transforms, permission downgrades) only when semanticVersion.major
    // strictly increases. Still forbids field removal without tombstone, tombstone
    // reuse/drop, and version downgrades.
    AllowMajorBreaking = 2,
};

[[nodiscard]] constexpr bool IsKnownCompatibilityPolicy(CompatibilityPolicy policy) noexcept {
    return policy == CompatibilityPolicy::StrictBackward || policy == CompatibilityPolicy::StrictAliasRequired ||
           policy == CompatibilityPolicy::AllowMajorBreaking;
}

[[nodiscard]] constexpr const char* CompatibilityPolicyName(CompatibilityPolicy policy) noexcept {
    switch (policy) {
        case CompatibilityPolicy::StrictBackward: return "StrictBackward";
        case CompatibilityPolicy::StrictAliasRequired: return "StrictAliasRequired";
        case CompatibilityPolicy::AllowMajorBreaking: return "AllowMajorBreaking";
    }
    return "Invalid";
}

[[nodiscard]] inline bool TryParseCompatibilityPolicy(StringView text, CompatibilityPolicy& out) noexcept {
    if (text == StringView("StrictBackward")) {
        out = CompatibilityPolicy::StrictBackward;
        return true;
    }
    if (text == StringView("StrictAliasRequired")) {
        out = CompatibilityPolicy::StrictAliasRequired;
        return true;
    }
    if (text == StringView("AllowMajorBreaking")) {
        out = CompatibilityPolicy::AllowMajorBreaking;
        return true;
    }
    return false;
}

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

struct PropertyEvolutionInfo {
    bool isDeprecated = false;
    uint32_t introducedInVersion = 1;
    uint32_t deprecatedInVersion = 0;
    StringName deprecationMessage;
    uint32_t aliasCount = 0;
    StringName aliases[kMaxPropertyAliases]{};

    [[nodiscard]] bool TryAddAlias(StringName alias) noexcept {
        if (!alias.IsValid() || alias.View().IsEmpty() || aliasCount >= kMaxPropertyAliases) {
            return false;
        }
        for (uint32_t i = 0; i < aliasCount; ++i) {
            if (aliases[i].View() == alias.View()) {
                return false;
            }
        }
        aliases[aliasCount++] = alias;
        return true;
    }

    [[nodiscard]] Span<const StringName> Aliases() const noexcept { return Span<const StringName>(aliases, aliasCount); }

    [[nodiscard]] bool HasAlias(StringView name) const noexcept {
        for (uint32_t i = 0; i < aliasCount; ++i) {
            if (aliases[i].IsValid() && aliases[i].View() == name) {
                return true;
            }
        }
        return false;
    }
};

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
    PropertyEvolutionInfo evolution;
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
    SchemaSemVer semanticVersion{};
    CompatibilityPolicy compatibilityPolicy = CompatibilityPolicy::StrictBackward;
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
