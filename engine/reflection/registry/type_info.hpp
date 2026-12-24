#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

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
inline constexpr size_t kMaxReflectionNameLength = 256;
inline constexpr size_t kMaxReflectionTextLength = 1024;

static_assert(kApiSchemaVersion == 1);
static_assert(kReflectionAbiMajor == 1 && kReflectionAbiMinor == 0);
static_assert(kMaxMethodParameters == 16);
static_assert(kMaxPropertyAliases == 8);
static_assert(kMaxReflectionNameLength == 256);
static_assert(kMaxReflectionTextLength == 1024);
static_assert(sizeof(StringName) == 24 && alignof(StringName) == 8);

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
static_assert(sizeof(SchemaSemVer) == 12);
static_assert(alignof(SchemaSemVer) == 4);
static_assert(std::is_standard_layout_v<SchemaSemVer>);
static_assert(std::is_trivially_copyable_v<SchemaSemVer>);
static_assert(std::is_trivially_destructible_v<SchemaSemVer>);
static_assert(offsetof(SchemaSemVer, major) == 0);
static_assert(offsetof(SchemaSemVer, minor) == 4);
static_assert(offsetof(SchemaSemVer, patch) == 8);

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

static_assert(sizeof(CompatibilityPolicy) == 1 && alignof(CompatibilityPolicy) == 1);
static_assert(std::is_same_v<std::underlying_type_t<CompatibilityPolicy>, uint8_t>);
static_assert(static_cast<uint8_t>(CompatibilityPolicy::StrictBackward) == 0);
static_assert(static_cast<uint8_t>(CompatibilityPolicy::StrictAliasRequired) == 1);
static_assert(static_cast<uint8_t>(CompatibilityPolicy::AllowMajorBreaking) == 2);
static_assert(IsKnownCompatibilityPolicy(CompatibilityPolicy::StrictBackward));
static_assert(IsKnownCompatibilityPolicy(CompatibilityPolicy::StrictAliasRequired));
static_assert(IsKnownCompatibilityPolicy(CompatibilityPolicy::AllowMajorBreaking));
static_assert(!IsKnownCompatibilityPolicy(static_cast<CompatibilityPolicy>(3)));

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

inline constexpr uint32_t kAllPropertyFlagsMask =
        static_cast<uint32_t>(PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export |
                              PropertyFlags::Observe | PropertyFlags::Transient | PropertyFlags::Save |
                              PropertyFlags::Replicated | PropertyFlags::Animatable);

[[nodiscard]] constexpr bool IsKnownPropertyFlags(PropertyFlags flags) noexcept {
    return (static_cast<uint32_t>(flags) & ~kAllPropertyFlagsMask) == 0u;
}

[[nodiscard]] constexpr bool HasForbiddenTransientSave(PropertyFlags flags) noexcept {
    return HasFlag(flags, PropertyFlags::Transient) && HasFlag(flags, PropertyFlags::Save);
}

static_assert(sizeof(PropertyFlags) == 4 && alignof(PropertyFlags) == 4);
static_assert(std::is_same_v<std::underlying_type_t<PropertyFlags>, uint32_t>);
static_assert(static_cast<uint32_t>(PropertyFlags::Readable) == (1u << 0));
static_assert(static_cast<uint32_t>(PropertyFlags::Writable) == (1u << 1));
static_assert(static_cast<uint32_t>(PropertyFlags::Export) == (1u << 2));
static_assert(static_cast<uint32_t>(PropertyFlags::Observe) == (1u << 3));
static_assert(static_cast<uint32_t>(PropertyFlags::Transient) == (1u << 4));
static_assert(static_cast<uint32_t>(PropertyFlags::Save) == (1u << 5));
static_assert(static_cast<uint32_t>(PropertyFlags::Replicated) == (1u << 6));
static_assert(static_cast<uint32_t>(PropertyFlags::Animatable) == (1u << 7));
static_assert(kAllPropertyFlagsMask == 0xFFu);
static_assert(IsKnownPropertyFlags(PropertyFlags::None));
static_assert(IsKnownPropertyFlags(static_cast<PropertyFlags>(kAllPropertyFlagsMask)));
static_assert(!IsKnownPropertyFlags(static_cast<PropertyFlags>(1u << 8)));
static_assert(HasForbiddenTransientSave(PropertyFlags::Transient | PropertyFlags::Save));
static_assert(!HasForbiddenTransientSave(PropertyFlags::Save));

struct PropertyHint {
    float minValue = 0.0f;
    float maxValue = 0.0f;
    float step = 0.0f;
    StringName group;
    StringName tooltip;
};
static_assert(sizeof(PropertyHint) == 64);
static_assert(alignof(PropertyHint) == 8);
static_assert(std::is_standard_layout_v<PropertyHint>);
static_assert(std::is_trivially_copyable_v<PropertyHint>);
static_assert(std::is_trivially_destructible_v<PropertyHint>);
static_assert(offsetof(PropertyHint, minValue) == 0);
static_assert(offsetof(PropertyHint, maxValue) == 4);
static_assert(offsetof(PropertyHint, step) == 8);
static_assert(offsetof(PropertyHint, group) == 16);
static_assert(offsetof(PropertyHint, tooltip) == 40);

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
        if (!alias.IsValid() || aliasCount >= kMaxPropertyAliases) {
            return false;
        }
        const StringView view = alias.View();
        if (view.Data() == nullptr || view.IsEmpty() || view.Size() > kMaxReflectionNameLength ||
            !view.CheckUtf8().IsValid()) {
            return false;
        }
        for (size_t i = 0; i < view.Size(); ++i) {
            const unsigned char byte = static_cast<unsigned char>(view[i]);
            if (byte < 0x20u || byte == 0x7Fu) {
                return false;
            }
        }
        for (uint32_t i = 0; i < aliasCount; ++i) {
            if (aliases[i].View() == view) {
                return false;
            }
        }
        aliases[aliasCount++] = alias;
        return true;
    }

    [[nodiscard]] Span<const StringName> Aliases() const noexcept {
        const uint32_t clamped = aliasCount <= kMaxPropertyAliases ? aliasCount : kMaxPropertyAliases;
        return Span<const StringName>(aliases, clamped);
    }

    [[nodiscard]] bool HasAlias(StringView name) const noexcept {
        if (name.Data() == nullptr || name.IsEmpty()) {
            return false;
        }
        const uint32_t clamped = aliasCount <= kMaxPropertyAliases ? aliasCount : kMaxPropertyAliases;
        for (uint32_t i = 0; i < clamped; ++i) {
            if (aliases[i].IsValid() && aliases[i].View().Data() != nullptr && aliases[i].View() == name) {
                return true;
            }
        }
        return false;
    }
};
static_assert(sizeof(PropertyEvolutionInfo) == 240);
static_assert(alignof(PropertyEvolutionInfo) == 8);
static_assert(std::is_standard_layout_v<PropertyEvolutionInfo>);
static_assert(std::is_trivially_copyable_v<PropertyEvolutionInfo>);
static_assert(std::is_trivially_destructible_v<PropertyEvolutionInfo>);
static_assert(offsetof(PropertyEvolutionInfo, isDeprecated) == 0);
static_assert(offsetof(PropertyEvolutionInfo, introducedInVersion) == 4);
static_assert(offsetof(PropertyEvolutionInfo, deprecatedInVersion) == 8);
static_assert(offsetof(PropertyEvolutionInfo, deprecationMessage) == 16);
static_assert(offsetof(PropertyEvolutionInfo, aliasCount) == 40);
static_assert(offsetof(PropertyEvolutionInfo, aliases) == 48);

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
static_assert(sizeof(EnumValueInfo) == 32);
static_assert(alignof(EnumValueInfo) == 8);
static_assert(std::is_standard_layout_v<EnumValueInfo>);
static_assert(std::is_trivially_copyable_v<EnumValueInfo>);
static_assert(std::is_trivially_destructible_v<EnumValueInfo>);
static_assert(offsetof(EnumValueInfo, name) == 0);
static_assert(offsetof(EnumValueInfo, value) == 24);

struct EnumInfo {
    TypeGUID enumGuid = kInvalidTypeGuid;
    StringName name;
    Array<EnumValueInfo> values;
};

static_assert(alignof(PropertyInfo) == 8);
static_assert(alignof(ParameterInfo) == 8);
static_assert(alignof(MethodInfo) == 8);
static_assert(alignof(SignalInfo) == 8);
static_assert(alignof(TypeInfo) == 8);
static_assert(alignof(EnumInfo) == 8);

} // namespace nova
