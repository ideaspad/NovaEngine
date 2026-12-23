#include "registry/class_db.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <utility>

#include "memory/capacity.hpp"

namespace nova {

namespace {

constexpr const char* kSource = "Reflection.ClassDB";

[[nodiscard]] Error MakeError(ErrorCode code, const char* message, uint32_t position = 0) noexcept {
    return Error{code, StringView(kSource), StringView(message), position};
}

[[nodiscard]] bool EqualName(const StringName& left, const StringName& right) noexcept {
    if (!left.IsValid() || !right.IsValid()) {
        return left.IsValid() == right.IsValid();
    }
    return left.View() == right.View();
}

[[nodiscard]] bool IsValidRequiredName(const StringName& name) noexcept {
    return name.IsValid() && !name.View().IsEmpty();
}

constexpr uint32_t kKnownPropertyFlagsMask =
        static_cast<uint32_t>(PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export |
                              PropertyFlags::Observe | PropertyFlags::Transient | PropertyFlags::Save |
                              PropertyFlags::Replicated | PropertyFlags::Animatable);

[[nodiscard]] bool HasFiniteDefaultValue(const Variant& value) noexcept {
    switch (value.Type()) {
        case VariantType::Float64: {
            double v = 0.0;
            return value.TryGetFloat64(v) && isfinite(v);
        }
        case VariantType::Vec2: {
            Vec2 v;
            return value.TryGetVec2(v) && isfinite(v.x) && isfinite(v.y);
        }
        case VariantType::Vec3: {
            Vec3 v{};
            return value.TryGetVec3(v) && isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
        }
        case VariantType::Vec4: {
            Vec4 v{};
            return value.TryGetVec4(v) && isfinite(v.x) && isfinite(v.y) && isfinite(v.z) && isfinite(v.w);
        }
        case VariantType::Quat: {
            Quat v{};
            return value.TryGetQuat(v) && isfinite(v.x) && isfinite(v.y) && isfinite(v.z) && isfinite(v.w);
        }
        case VariantType::Color: {
            Color v{};
            return value.TryGetColor(v) && isfinite(v.r) && isfinite(v.g) && isfinite(v.b) && isfinite(v.a);
        }
        case VariantType::Rect2: {
            Rect2 v;
            return value.TryGetRect2(v) && isfinite(v.position.x) && isfinite(v.position.y) && isfinite(v.size.x) &&
                   isfinite(v.size.y);
        }
        default:
            return true;
    }
}

[[nodiscard]] bool InternRequired(StringInternTable& names, const StringName& source, StringName& destination,
                                  const char* what, Error& error) noexcept {
    if (!IsValidRequiredName(source)) {
        error = MakeError(ErrorCode::InvalidArgument, what, 0);
        return false;
    }
    if (!names.TryIntern(source.View(), destination)) {
        error = MakeError(ErrorCode::OutOfMemory, "name intern allocation failed", 0);
        return false;
    }
    return true;
}

[[nodiscard]] bool InternOptional(StringInternTable& names, const StringName& source, StringName& destination,
                                  Error& error) noexcept {
    if (!source.IsValid()) {
        destination = StringName();
        return true;
    }
    if (!names.TryIntern(source.View(), destination)) {
        error = MakeError(ErrorCode::OutOfMemory, "hint name intern allocation failed", 0);
        return false;
    }
    return true;
}

[[nodiscard]] bool DeepCopyDefaultVariant(const Variant& source, AllocatorContext allocator, StringInternTable& names,
                                          Variant& destination, const char* what, Error& error) noexcept {
    if (source.Validate().IsErr()) {
        error = MakeError(ErrorCode::InvalidArgument, what, 0);
        return false;
    }
    if (source.Type() == VariantType::String) {
        if (!destination.TrySetString(allocator, source.AsStringView())) {
            error = MakeError(ErrorCode::OutOfMemory, "default string allocation failed", 0);
            return false;
        }
        return true;
    }
    if (source.Type() == VariantType::StringName) {
        StringName sourceName;
        if (!source.TryGetStringName(sourceName)) {
            error = MakeError(ErrorCode::InvalidArgument, what, 0);
            return false;
        }
        StringName interned;
        if (!names.TryIntern(sourceName.View(), interned)) {
            error = MakeError(ErrorCode::OutOfMemory, "default StringName intern allocation failed", 0);
            return false;
        }
        destination.SetStringName(interned);
        return true;
    }
    const Result<void> copied = destination.TryCopyFrom(source);
    if (copied.IsErr()) {
        error = MakeError(ErrorCode::InvalidArgument, what, 0);
        return false;
    }
    return true;
}

[[nodiscard]] bool CopyParameters(const Array<ParameterInfo>& source, Array<ParameterInfo>& destination,
                                  AllocatorContext allocator, StringInternTable& names, Error& error) noexcept {
    if (!destination.Reserve(source.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "parameter array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.Size(); ++i) {
        const ParameterInfo& from = *source.TryGet(i);
        ParameterInfo to;
        if (!InternRequired(names, from.name, to.name, "parameter name", error)) {
            return false;
        }
        to.variantType = from.variantType;
        to.exactTypeGuid = from.exactTypeGuid;
        to.enumTypeGuid = from.enumTypeGuid;
        to.isMutableRef = from.isMutableRef;
        to.hasDefaultValue = from.hasDefaultValue;
        if (from.hasDefaultValue) {
            if (!DeepCopyDefaultVariant(from.defaultValue, allocator, names, to.defaultValue,
                                        "invalid parameter default value", error)) {
                return false;
            }
        }
        if (!destination.TryPushBack(to)) {
            error = MakeError(ErrorCode::OutOfMemory, "parameter append failed", 0);
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool BuildTypeCandidate(const TypeInfo& source, AllocatorContext allocator, StringInternTable& names,
                                      TypeInfo& destination, Error& error) noexcept {
    destination = TypeInfo{};
    destination.typeGuid = source.typeGuid;
    destination.schemaVersion = source.schemaVersion;
    destination.semanticVersion = source.semanticVersion;
    destination.compatibilityPolicy = source.compatibilityPolicy;
    destination.size = source.size;
    destination.alignment = source.alignment;
    destination.isTriviallyRelocatable = source.isTriviallyRelocatable;
    if (!InternRequired(names, source.name, destination.name, "type name", error)) {
        return false;
    }

    destination.properties = Array<PropertyInfo>(allocator);
    if (!destination.properties.Reserve(source.properties.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "property array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.properties.Size(); ++i) {
        const PropertyInfo& from = *source.properties.TryGet(i);
        PropertyInfo to;
        to.stableFieldId = from.stableFieldId;
        to.variantType = from.variantType;
        to.exactTypeGuid = from.exactTypeGuid;
        to.byteOffset = from.byteOffset;
        to.flags = from.flags;
        to.hint.minValue = from.hint.minValue;
        to.hint.maxValue = from.hint.maxValue;
        to.hint.step = from.hint.step;
        to.evolution.isDeprecated = from.evolution.isDeprecated;
        to.evolution.introducedInVersion = from.evolution.introducedInVersion;
        to.evolution.deprecatedInVersion = from.evolution.deprecatedInVersion;
        to.evolution.aliasCount = from.evolution.aliasCount;
        to.getter = from.getter;
        to.setter = from.setter;
        if (!InternRequired(names, from.name, to.name, "property name", error) ||
            !InternOptional(names, from.hint.group, to.hint.group, error) ||
            !InternOptional(names, from.hint.tooltip, to.hint.tooltip, error) ||
            !InternOptional(names, from.evolution.deprecationMessage, to.evolution.deprecationMessage, error)) {
            return false;
        }
        if (from.evolution.aliasCount > kMaxPropertyAliases) {
            error = MakeError(ErrorCode::OutOfCapacity, "property alias count exceeds maximum",
                              static_cast<uint32_t>(i));
            return false;
        }
        for (uint32_t a = 0; a < from.evolution.aliasCount; ++a) {
            if (!InternRequired(names, from.evolution.aliases[a], to.evolution.aliases[a], "property alias", error)) {
                return false;
            }
        }
        if (!DeepCopyDefaultVariant(from.defaultValue, allocator, names, to.defaultValue,
                                    "invalid property default value", error)) {
            return false;
        }
        if (!destination.properties.TryPushBack(to)) {
            error = MakeError(ErrorCode::OutOfMemory, "property append failed", 0);
            return false;
        }
    }

    destination.methods = Array<MethodInfo>(allocator);
    if (!destination.methods.Reserve(source.methods.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "method array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.methods.Size(); ++i) {
        const MethodInfo& from = *source.methods.TryGet(i);
        MethodInfo to;
        to.returnType = from.returnType;
        to.returnTypeGuid = from.returnTypeGuid;
        to.hasSideEffects = from.hasSideEffects;
        to.variantCall = from.variantCall;
        to.ptrCall = from.ptrCall;
        if (!InternRequired(names, from.name, to.name, "method name", error)) {
            return false;
        }
        to.parameters = Array<ParameterInfo>(allocator);
        if (!CopyParameters(from.parameters, to.parameters, allocator, names, error)) {
            return false;
        }
        if (!destination.methods.TryPushBack(std::move(to))) {
            error = MakeError(ErrorCode::OutOfMemory, "method append failed", 0);
            return false;
        }
    }

    destination.signals = Array<SignalInfo>(allocator);
    if (!destination.signals.Reserve(source.signals.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "signal array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.signals.Size(); ++i) {
        const SignalInfo& from = *source.signals.TryGet(i);
        SignalInfo to;
        if (!InternRequired(names, from.name, to.name, "signal name", error)) {
            return false;
        }
        to.payloadFields = Array<ParameterInfo>(allocator);
        if (!CopyParameters(from.payloadFields, to.payloadFields, allocator, names, error)) {
            return false;
        }
        if (!destination.signals.TryPushBack(std::move(to))) {
            error = MakeError(ErrorCode::OutOfMemory, "signal append failed", 0);
            return false;
        }
    }

    destination.tombstoneFieldIds = Array<uint64_t>(allocator);
    if (source.tombstoneFieldIds.Size() != 0) {
        if (!destination.tombstoneFieldIds.Reserve(source.tombstoneFieldIds.Size())) {
            error = MakeError(ErrorCode::OutOfMemory, "tombstone array allocation failed", 0);
            return false;
        }
        for (size_t i = 0; i < source.tombstoneFieldIds.Size(); ++i) {
            if (!destination.tombstoneFieldIds.TryPushBack(*source.tombstoneFieldIds.TryGet(i))) {
                error = MakeError(ErrorCode::OutOfMemory, "tombstone append failed", 0);
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool BuildEnumCandidate(const EnumInfo& source, AllocatorContext allocator, StringInternTable& names,
                                      EnumInfo& destination, Error& error) noexcept {
    destination = EnumInfo{};
    destination.enumGuid = source.enumGuid;
    if (!InternRequired(names, source.name, destination.name, "enum name", error)) {
        return false;
    }
    destination.values = Array<EnumValueInfo>(allocator);
    if (!destination.values.Reserve(source.values.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "enum value array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.values.Size(); ++i) {
        const EnumValueInfo& from = *source.values.TryGet(i);
        EnumValueInfo to;
        to.value = from.value;
        if (!InternRequired(names, from.name, to.name, "enum value name", error)) {
            return false;
        }
        if (!destination.values.TryPushBack(to)) {
            error = MakeError(ErrorCode::OutOfMemory, "enum value append failed", 0);
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ValidateParameters(const ClassDB& db, const Array<ParameterInfo>& parameters,
                                      Error& error) noexcept {
    if (parameters.Size() > kMaxMethodParameters) {
        error = MakeError(ErrorCode::OutOfCapacity, "too many parameters (max 16)", 0);
        return false;
    }
    bool seenDefault = false;
    for (size_t i = 0; i < parameters.Size(); ++i) {
        const ParameterInfo& parameter = *parameters.TryGet(i);
        if (!IsValidRequiredName(parameter.name)) {
            error = MakeError(ErrorCode::InvalidArgument, "parameter name is empty", static_cast<uint32_t>(i));
            return false;
        }
        if (parameter.variantType == VariantType::Nil) {
            error = MakeError(ErrorCode::InvalidArgument, "parameter type cannot be Nil", static_cast<uint32_t>(i));
            return false;
        }
        if (!IsSupportedVariantType(parameter.variantType)) {
            error = MakeError(ErrorCode::UnsupportedPlatform, "unsupported parameter variant type",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (parameter.enumTypeGuid != kInvalidTypeGuid) {
            if (parameter.variantType != VariantType::Int64) {
                error = MakeError(ErrorCode::InvalidArgument, "enum parameter must use Int64", static_cast<uint32_t>(i));
                return false;
            }
            if (db.FindEnumByGuid(parameter.enumTypeGuid) == nullptr) {
                error = MakeError(ErrorCode::InvalidArgument, "unknown enum type", static_cast<uint32_t>(i));
                return false;
            }
        }
        if (seenDefault && !parameter.hasDefaultValue) {
            error = MakeError(ErrorCode::InvalidArgument, "non-trailing default parameter", static_cast<uint32_t>(i));
            return false;
        }
        if (parameter.hasDefaultValue) {
            seenDefault = true;
            if (parameter.defaultValue.Validate().IsErr() ||
                parameter.defaultValue.Type() != parameter.variantType) {
                error = MakeError(ErrorCode::InvalidArgument, "parameter default type mismatch",
                                  static_cast<uint32_t>(i));
                return false;
            }
            if (!HasFiniteDefaultValue(parameter.defaultValue)) {
                error = MakeError(ErrorCode::InvalidArgument, "parameter default value must be finite",
                                  static_cast<uint32_t>(i));
                return false;
            }
            if (parameter.enumTypeGuid != kInvalidTypeGuid) {
                int64_t value = 0;
                if (!parameter.defaultValue.TryGetInt64(value)) {
                    error = MakeError(ErrorCode::InvalidArgument, "enum default must be Int64",
                                      static_cast<uint32_t>(i));
                    return false;
                }
                const EnumInfo* enumInfo = db.FindEnumByGuid(parameter.enumTypeGuid);
                bool found = false;
                for (size_t j = 0; enumInfo != nullptr && j < enumInfo->values.Size(); ++j) {
                    if (enumInfo->values.TryGet(j)->value == value) {
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    error = MakeError(ErrorCode::InvalidArgument, "invalid enum default value",
                                      static_cast<uint32_t>(i));
                    return false;
                }
            }
        }
        for (size_t j = 0; j < i; ++j) {
            if (EqualName(parameters.TryGet(j)->name, parameter.name)) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate parameter name", static_cast<uint32_t>(i));
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ValidateProperties(const Array<PropertyInfo>& properties, size_t typeSize, Error& error) noexcept {
    for (size_t i = 0; i < properties.Size(); ++i) {
        const PropertyInfo& property = *properties.TryGet(i);
        if (!IsValidRequiredName(property.name)) {
            error = MakeError(ErrorCode::InvalidArgument, "property name is empty", static_cast<uint32_t>(i));
            return false;
        }
        if (property.stableFieldId == 0) {
            error = MakeError(ErrorCode::InvalidArgument, "stableFieldId must be non-zero", static_cast<uint32_t>(i));
            return false;
        }
        if ((static_cast<uint32_t>(property.flags) & ~kKnownPropertyFlagsMask) != 0u) {
            error = MakeError(ErrorCode::InvalidArgument, "unknown property flag bits", static_cast<uint32_t>(i));
            return false;
        }
        if (HasForbiddenTransientSave(property.flags)) {
            error = MakeError(ErrorCode::InvalidArgument, "Transient+Save flags are forbidden",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (HasFlag(property.flags, PropertyFlags::Animatable) && !HasFlag(property.flags, PropertyFlags::Writable)) {
            error = MakeError(ErrorCode::InvalidArgument, "Animatable property must be Writable",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (property.variantType == VariantType::Nil) {
            error = MakeError(ErrorCode::InvalidArgument, "property type cannot be Nil", static_cast<uint32_t>(i));
            return false;
        }
        if (!IsSupportedVariantType(property.variantType)) {
            error = MakeError(ErrorCode::UnsupportedPlatform, "unsupported property variant type",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (property.defaultValue.Validate().IsErr() || property.defaultValue.Type() != property.variantType) {
            error = MakeError(ErrorCode::InvalidArgument, "property default type mismatch", static_cast<uint32_t>(i));
            return false;
        }
        if (!HasFiniteDefaultValue(property.defaultValue)) {
            error = MakeError(ErrorCode::InvalidArgument, "property default value must be finite",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (!isfinite(property.hint.minValue) || !isfinite(property.hint.maxValue) || !isfinite(property.hint.step)) {
            error = MakeError(ErrorCode::InvalidArgument, "property hint bounds must be finite",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (property.hint.minValue > property.hint.maxValue) {
            error = MakeError(ErrorCode::InvalidArgument, "property hint minValue exceeds maxValue",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (property.hint.step < 0.0) {
            error = MakeError(ErrorCode::InvalidArgument, "property hint step must be non-negative",
                              static_cast<uint32_t>(i));
            return false;
        }
        // A schema-only property has no POD storage. Only concrete offsets index the object.
        if (property.byteOffset != UINT32_MAX && property.byteOffset >= typeSize) {
            error = MakeError(ErrorCode::InvalidArgument, "property byteOffset out of range",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (property.evolution.introducedInVersion == 0) {
            error = MakeError(ErrorCode::InvalidArgument, "property introducedInVersion must be non-zero",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (property.evolution.deprecatedInVersion != 0) {
            if (!property.evolution.isDeprecated) {
                error = MakeError(ErrorCode::InvalidArgument, "deprecatedInVersion requires isDeprecated=true",
                                  static_cast<uint32_t>(i));
                return false;
            }
            if (property.evolution.deprecatedInVersion < property.evolution.introducedInVersion) {
                error = MakeError(ErrorCode::InvalidArgument, "deprecatedInVersion precedes introducedInVersion",
                                  static_cast<uint32_t>(i));
                return false;
            }
        }
        if (property.evolution.aliasCount > kMaxPropertyAliases) {
            error = MakeError(ErrorCode::OutOfCapacity, "property aliasCount exceeds maximum",
                              static_cast<uint32_t>(i));
            return false;
        }
        for (uint32_t a = 0; a < property.evolution.aliasCount; ++a) {
            const StringName& alias = property.evolution.aliases[a];
            if (!IsValidRequiredName(alias)) {
                error = MakeError(ErrorCode::InvalidArgument, "property alias is empty", static_cast<uint32_t>(i));
                return false;
            }
            if (EqualName(alias, property.name)) {
                error = MakeError(ErrorCode::InvalidArgument, "property alias matches canonical property name",
                                  static_cast<uint32_t>(i));
                return false;
            }
            for (uint32_t prevA = 0; prevA < a; ++prevA) {
                if (EqualName(property.evolution.aliases[prevA], alias)) {
                    error = MakeError(ErrorCode::AlreadyExists, "duplicate alias within property",
                                      static_cast<uint32_t>(i));
                    return false;
                }
            }
        }
        for (size_t j = 0; j < i; ++j) {
            const PropertyInfo& previous = *properties.TryGet(j);
            if (previous.stableFieldId == property.stableFieldId) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate stableFieldId within type",
                                  static_cast<uint32_t>(i));
                return false;
            }
            if (EqualName(previous.name, property.name)) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate property name within type",
                                  static_cast<uint32_t>(i));
                return false;
            }
            for (uint32_t a = 0; a < property.evolution.aliasCount; ++a) {
                if (EqualName(previous.name, property.evolution.aliases[a])) {
                    error = MakeError(ErrorCode::AlreadyExists, "property alias collides with another property name",
                                      static_cast<uint32_t>(i));
                    return false;
                }
                for (uint32_t pa = 0; pa < previous.evolution.aliasCount; ++pa) {
                    if (EqualName(previous.evolution.aliases[pa], property.evolution.aliases[a])) {
                        error = MakeError(ErrorCode::AlreadyExists, "property alias collides with another alias",
                                          static_cast<uint32_t>(i));
                        return false;
                    }
                }
            }
            for (uint32_t pa = 0; pa < previous.evolution.aliasCount; ++pa) {
                if (EqualName(previous.evolution.aliases[pa], property.name)) {
                    error = MakeError(ErrorCode::AlreadyExists, "property name collides with another property alias",
                                      static_cast<uint32_t>(i));
                    return false;
                }
            }
        }
    }
    return true;
}

[[nodiscard]] size_t RequiredParameterCount(const MethodInfo& method) noexcept {
    const size_t total = method.parameters.Size();
    for (size_t i = 0; i < total; ++i) {
        if (method.parameters.TryGet(i)->hasDefaultValue) {
            return i;
        }
    }
    return total;
}

[[nodiscard]] bool SignaturesConflict(const MethodInfo& left, const MethodInfo& right) noexcept {
    if (!EqualName(left.name, right.name)) {
        return false;
    }
    const size_t leftCount = left.parameters.Size();
    const size_t rightCount = right.parameters.Size();
    const size_t leftRequired = RequiredParameterCount(left);
    const size_t rightRequired = RequiredParameterCount(right);
    const size_t minOverlap = leftRequired > rightRequired ? leftRequired : rightRequired;
    const size_t maxOverlap = leftCount < rightCount ? leftCount : rightCount;
    if (minOverlap > maxOverlap) {
        return false;
    }
    for (size_t i = 0; i < minOverlap; ++i) {
        if (left.parameters.TryGet(i)->variantType != right.parameters.TryGet(i)->variantType) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ValidateMethods(const ClassDB& db, const Array<MethodInfo>& methods, Error& error) noexcept {
    for (size_t i = 0; i < methods.Size(); ++i) {
        const MethodInfo& method = *methods.TryGet(i);
        if (!IsValidRequiredName(method.name)) {
            error = MakeError(ErrorCode::InvalidArgument, "method name is empty", static_cast<uint32_t>(i));
            return false;
        }
        if (method.returnType != VariantType::Nil && !IsSupportedVariantType(method.returnType)) {
            error = MakeError(ErrorCode::UnsupportedPlatform, "unsupported method return type",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (!ValidateParameters(db, method.parameters, error)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (SignaturesConflict(method, *methods.TryGet(j))) {
                error = MakeError(ErrorCode::AlreadyExists, "ambiguous method signature/overload",
                                  static_cast<uint32_t>(i));
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ValidateSignals(const ClassDB& db, const Array<SignalInfo>& signals, Error& error) noexcept {
    for (size_t i = 0; i < signals.Size(); ++i) {
        const SignalInfo& signal = *signals.TryGet(i);
        if (!IsValidRequiredName(signal.name)) {
            error = MakeError(ErrorCode::InvalidArgument, "signal name is empty", static_cast<uint32_t>(i));
            return false;
        }
        if (!ValidateParameters(db, signal.payloadFields, error)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (EqualName(signal.name, signals.TryGet(j)->name)) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate signal name within type",
                                  static_cast<uint32_t>(i));
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ValidateTombstones(const Array<PropertyInfo>& properties,
                                      const Array<uint64_t>& tombstoneFieldIds, Error& error) noexcept {
    for (size_t i = 0; i < tombstoneFieldIds.Size(); ++i) {
        const uint64_t id = *tombstoneFieldIds.TryGet(i);
        if (id == 0) {
            error = MakeError(ErrorCode::InvalidArgument, "tombstoneFieldId must be non-zero",
                              static_cast<uint32_t>(i));
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (*tombstoneFieldIds.TryGet(j) == id) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate tombstoneFieldId within type",
                                  static_cast<uint32_t>(i));
                return false;
            }
        }
        for (size_t p = 0; p < properties.Size(); ++p) {
            if (properties.TryGet(p)->stableFieldId == id) {
                error = MakeError(ErrorCode::AlreadyExists, "stableFieldId reuses tombstoned field ID",
                                  static_cast<uint32_t>(p));
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ValidateType(const ClassDB& db, const TypeInfo& type, Error& error) noexcept {
    if (type.typeGuid == kInvalidTypeGuid) {
        error = MakeError(ErrorCode::InvalidArgument, "typeGuid must be non-zero", 0);
        return false;
    }
    if (type.schemaVersion == 0) {
        error = MakeError(ErrorCode::InvalidArgument, "schemaVersion must be non-zero", 0);
        return false;
    }
    if (!type.semanticVersion.IsValid()) {
        error = MakeError(ErrorCode::InvalidArgument, "semanticVersion must be non-zero", 0);
        return false;
    }
    if (!IsKnownCompatibilityPolicy(type.compatibilityPolicy)) {
        error = MakeError(ErrorCode::InvalidArgument, "unknown compatibilityPolicy", 0);
        return false;
    }
    for (size_t i = 0; i < type.properties.Size(); ++i) {
        const PropertyInfo& prop = *type.properties.TryGet(i);
        if (prop.evolution.introducedInVersion > type.schemaVersion) {
            error = MakeError(ErrorCode::InvalidArgument, "property introducedInVersion exceeds type schemaVersion",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (prop.evolution.deprecatedInVersion > type.schemaVersion) {
            error = MakeError(ErrorCode::InvalidArgument, "property deprecatedInVersion exceeds type schemaVersion",
                              static_cast<uint32_t>(i));
            return false;
        }
    }
    if (!IsValidRequiredName(type.name)) {
        error = MakeError(ErrorCode::InvalidArgument, "type name is empty", 0);
        return false;
    }
    if (type.alignment != 0 && !IsPowerOfTwo(type.alignment)) {
        error = MakeError(ErrorCode::InvalidAlignment, "type alignment must be a power of two", 0);
        return false;
    }
    if (!ValidateProperties(type.properties, type.size, error)) {
        return false;
    }
    if (!ValidateTombstones(type.properties, type.tombstoneFieldIds, error)) {
        return false;
    }
    if (!ValidateMethods(db, type.methods, error)) {
        return false;
    }
    return ValidateSignals(db, type.signals, error);
}

} // namespace

ClassDB::ClassDB(AllocatorContext allocator) noexcept
    : m_allocator(allocator), m_names(allocator), m_types(allocator), m_typeByGuid(allocator),
      m_typeByName(allocator), m_enums(allocator), m_enumByGuid(allocator), m_enumByName(allocator) {}

Result<StringName> ClassDB::InternName(StringView text) noexcept {
    if (!m_allocator.IsValid()) {
        return Result<StringName>::Failure(MakeError(ErrorCode::OutOfMemory, "ClassDB has no allocator"));
    }
    StringName name;
    if (!m_names.TryIntern(text, name)) {
        return Result<StringName>::Failure(MakeError(ErrorCode::OutOfMemory, "name intern allocation failed"));
    }
    return Result<StringName>::Success(name);
}

Result<TypeID> ClassDB::RegisterType(const TypeInfo& info) noexcept {
    if (m_frozen) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::InvalidState, "ClassDB is frozen"));
    }
    if (!m_allocator.IsValid()) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfMemory, "ClassDB has no allocator"));
    }
    if (info.typeGuid == kInvalidTypeGuid) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::InvalidArgument, "typeGuid must be non-zero"));
    }
    if (m_typeByGuid.Find(info.typeGuid) != nullptr || m_enumByGuid.Find(info.typeGuid) != nullptr) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate TypeGUID"));
    }
    if (info.name.IsValid()) {
        const StringName existingName = m_names.Find(info.name.View());
        if (existingName.IsValid() &&
            (m_typeByName.Find(existingName) != nullptr || m_enumByName.Find(existingName) != nullptr)) {
            return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate type name"));
        }
    }
    Error error;
    if (!ValidateType(*this, info, error)) {
        return Result<TypeID>::Failure(error);
    }
    if (m_types.Size() >= static_cast<size_t>(UINT32_MAX) ||
        info.properties.Size() >= static_cast<size_t>(UINT32_MAX) ||
        m_nextMethodId > static_cast<uint64_t>(UINT32_MAX) ||
        info.methods.Size() > static_cast<uint64_t>(UINT32_MAX) - m_nextMethodId + 1u ||
        m_nextSignalId > static_cast<uint64_t>(UINT32_MAX) ||
        info.signals.Size() > static_cast<uint64_t>(UINT32_MAX) - m_nextSignalId + 1u) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfCapacity, "runtime reflection ID space exhausted"));
    }
    TypeInfo candidate;
    if (!BuildTypeCandidate(info, m_allocator, m_names, candidate, error)) {
        return Result<TypeID>::Failure(error);
    }
    if (!ValidateType(*this, candidate, error)) {
        return Result<TypeID>::Failure(error);
    }
    if (m_typeByGuid.Find(candidate.typeGuid) != nullptr || m_enumByGuid.Find(candidate.typeGuid) != nullptr) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate TypeGUID"));
    }
    if (m_typeByName.Find(candidate.name) != nullptr || m_enumByName.Find(candidate.name) != nullptr) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate type name"));
    }
    const size_t newCount = m_types.Size() + 1;
    if (!m_types.Reserve(newCount) || !m_typeByGuid.Reserve(newCount) || !m_typeByName.Reserve(newCount)) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfMemory, "ClassDB table allocation failed"));
    }
    const TypeID typeId = static_cast<TypeID>(m_types.Size() + 1);
    candidate.typeId = typeId;
    for (size_t i = 0; i < candidate.properties.Size(); ++i) {
        candidate.properties.TryGet(i)->id = static_cast<PropertyID>(i + 1);
    }
    for (size_t i = 0; i < candidate.methods.Size(); ++i) {
        candidate.methods.TryGet(i)->id = static_cast<MethodID>(m_nextMethodId + i);
    }
    for (size_t i = 0; i < candidate.signals.Size(); ++i) {
        candidate.signals.TryGet(i)->id = static_cast<SignalID>(m_nextSignalId + i);
    }
    const uint64_t methodCount = candidate.methods.Size();
    const uint64_t signalCount = candidate.signals.Size();
    const StringName internedName = candidate.name;
    if (!m_types.TryPushBack(std::move(candidate))) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfMemory, "type table append failed"));
    }
    const auto guidStatus = m_typeByGuid.TryInsert(info.typeGuid, typeId);
    const auto nameStatus = m_typeByName.TryInsert(internedName, typeId);
    if (guidStatus != FlatHashMap<TypeGUID, TypeID>::MapStatus::Ok ||
        nameStatus != FlatHashMap<StringName, TypeID>::MapStatus::Ok) {
        (void)m_typeByGuid.TryRemove(info.typeGuid);
        (void)m_typeByName.TryRemove(internedName);
        m_types.PopBack();
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfMemory, "type index insertion failed"));
    }
    m_nextMethodId += methodCount;
    m_nextSignalId += signalCount;
    ++m_generation;
    return Result<TypeID>::Success(typeId);
}

Result<void> ClassDB::RegisterEnum(const EnumInfo& info) noexcept {
    if (m_frozen) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "ClassDB is frozen"));
    }
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "ClassDB has no allocator"));
    }
    if (info.enumGuid == kInvalidTypeGuid) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "enumGuid must be non-zero"));
    }
    if (!IsValidRequiredName(info.name)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "enum name is empty"));
    }
    if (info.values.Size() == 0) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "enum requires at least one value"));
    }
    for (size_t i = 0; i < info.values.Size(); ++i) {
        const EnumValueInfo& value = *info.values.TryGet(i);
        if (!IsValidRequiredName(value.name)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument, "enum value name is empty", static_cast<uint32_t>(i)));
        }
        for (size_t j = 0; j < i; ++j) {
            const EnumValueInfo& previous = *info.values.TryGet(j);
            if (EqualName(previous.name, value.name)) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::AlreadyExists, "duplicate enum value name", static_cast<uint32_t>(i)));
            }
            if (previous.value == value.value) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::AlreadyExists, "duplicate enum numeric value", static_cast<uint32_t>(i)));
            }
        }
    }
    if (m_enumByGuid.Find(info.enumGuid) != nullptr || m_typeByGuid.Find(info.enumGuid) != nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate enum GUID"));
    }
    const StringName existingEnumName = m_names.Find(info.name.View());
    if (existingEnumName.IsValid() &&
        (m_enumByName.Find(existingEnumName) != nullptr || m_typeByName.Find(existingEnumName) != nullptr)) {
        return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate enum name"));
    }
    if (m_enums.Size() >= static_cast<size_t>(UINT32_MAX)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "enum table capacity exhausted"));
    }
    EnumInfo candidate;
    Error error;
    if (!BuildEnumCandidate(info, m_allocator, m_names, candidate, error)) {
        return Result<void>::Failure(error);
    }
    if (m_enumByName.Find(candidate.name) != nullptr || m_typeByName.Find(candidate.name) != nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate enum name"));
    }
    const size_t newCount = m_enums.Size() + 1;
    if (!m_enums.Reserve(newCount) || !m_enumByGuid.Reserve(newCount) || !m_enumByName.Reserve(newCount)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "enum table allocation failed"));
    }
    const uint32_t mapValue = static_cast<uint32_t>(m_enums.Size() + 1);
    const StringName internedName = candidate.name;
    if (!m_enums.TryPushBack(std::move(candidate))) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "enum table append failed"));
    }
    const auto guidStatus = m_enumByGuid.TryInsert(info.enumGuid, mapValue);
    const auto nameStatus = m_enumByName.TryInsert(internedName, mapValue);
    if (guidStatus != FlatHashMap<TypeGUID, uint32_t>::MapStatus::Ok ||
        nameStatus != FlatHashMap<StringName, uint32_t>::MapStatus::Ok) {
        (void)m_enumByGuid.TryRemove(info.enumGuid);
        (void)m_enumByName.TryRemove(internedName);
        m_enums.PopBack();
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "enum index insertion failed"));
    }
    ++m_generation;
    return Result<void>::Success();
}

Result<void> ClassDB::Freeze() noexcept {
    m_frozen = true;
    return Result<void>::Success();
}

void ClassDB::Reset() noexcept {
    m_types.Clear();
    m_enums.Clear();
    m_typeByGuid.Clear();
    m_typeByName.Clear();
    m_enumByGuid.Clear();
    m_enumByName.Clear();
    m_names.Clear();
    m_nextMethodId = 1;
    m_nextSignalId = 1;
    m_frozen = false;
    ++m_generation;
}

const TypeInfo* ClassDB::FindById(TypeID id) const noexcept {
    if (id == kInvalidTypeId || static_cast<size_t>(id) > m_types.Size()) {
        return nullptr;
    }
    return m_types.TryGet(static_cast<size_t>(id - 1));
}

const TypeInfo* ClassDB::FindByGuid(TypeGUID guid) const noexcept {
    const TypeID* id = m_typeByGuid.Find(guid);
    return id != nullptr ? FindById(*id) : nullptr;
}

const TypeInfo* ClassDB::FindByName(StringName name) const noexcept {
    if (!name.IsValid()) {
        return nullptr;
    }
    return FindByName(name.View());
}

const TypeInfo* ClassDB::FindByName(StringView name) const noexcept {
    const StringName interned = m_names.Find(name);
    if (!interned.IsValid()) {
        return nullptr;
    }
    const TypeID* id = m_typeByName.Find(interned);
    return id != nullptr ? FindById(*id) : nullptr;
}

const EnumInfo* ClassDB::FindEnumByGuid(TypeGUID guid) const noexcept {
    const uint32_t* indexPlusOne = m_enumByGuid.Find(guid);
    if (indexPlusOne == nullptr || *indexPlusOne == 0) {
        return nullptr;
    }
    return m_enums.TryGet(static_cast<size_t>(*indexPlusOne - 1));
}

const EnumInfo* ClassDB::FindEnumByName(StringView name) const noexcept {
    const StringName interned = m_names.Find(name);
    if (!interned.IsValid()) {
        return nullptr;
    }
    const uint32_t* indexPlusOne = m_enumByName.Find(interned);
    if (indexPlusOne == nullptr || *indexPlusOne == 0) {
        return nullptr;
    }
    return m_enums.TryGet(static_cast<size_t>(*indexPlusOne - 1));
}

const TypeInfo* ClassDB::TypeAt(size_t index) const noexcept { return m_types.TryGet(index); }

const EnumInfo* ClassDB::EnumAt(size_t index) const noexcept { return m_enums.TryGet(index); }

const PropertyInfo* ClassDB::FindProperty(TypeID typeId, uint64_t stableFieldId) const noexcept {
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr || stableFieldId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < type->properties.Size(); ++i) {
        const PropertyInfo* property = type->properties.TryGet(i);
        if (property->stableFieldId == stableFieldId) {
            return property;
        }
    }
    return nullptr;
}

const PropertyInfo* ClassDB::FindPropertyByName(TypeID typeId, StringView name) const noexcept {
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr || name.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0; i < type->properties.Size(); ++i) {
        const PropertyInfo* property = type->properties.TryGet(i);
        if (property->name.IsValid() && property->name.View() == name) {
            return property;
        }
    }
    return nullptr;
}

const PropertyInfo* ClassDB::FindPropertyByNameOrAlias(TypeID typeId, StringView name,
                                                       bool* outMatchedViaAlias) const noexcept {
    if (outMatchedViaAlias != nullptr) {
        *outMatchedViaAlias = false;
    }
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr || name.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0; i < type->properties.Size(); ++i) {
        const PropertyInfo* property = type->properties.TryGet(i);
        if (property->name.IsValid() && property->name.View() == name) {
            return property;
        }
    }
    for (size_t i = 0; i < type->properties.Size(); ++i) {
        const PropertyInfo* property = type->properties.TryGet(i);
        if (property->evolution.HasAlias(name)) {
            if (outMatchedViaAlias != nullptr) {
                *outMatchedViaAlias = true;
            }
            return property;
        }
    }
    return nullptr;
}

bool ClassDB::IsTombstoneFieldId(TypeID typeId, uint64_t stableFieldId) const noexcept {
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr || stableFieldId == 0) {
        return false;
    }
    for (size_t i = 0; i < type->tombstoneFieldIds.Size(); ++i) {
        if (*type->tombstoneFieldIds.TryGet(i) == stableFieldId) {
            return true;
        }
    }
    return false;
}

const MethodInfo* ClassDB::FindMethod(TypeID typeId, MethodID methodId) const noexcept {
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr || methodId == kInvalidMethodId) {
        return nullptr;
    }
    for (size_t i = 0; i < type->methods.Size(); ++i) {
        const MethodInfo* method = type->methods.TryGet(i);
        if (method->id == methodId) {
            return method;
        }
    }
    return nullptr;
}

Result<MethodID> ClassDB::ResolveMethod(TypeID typeId, StringName name,
                                        Span<const VariantType> argTypes) const noexcept {
    if (!name.IsValid()) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::InvalidArgument, "method name is invalid"));
    }
    if (argTypes.Size() > 0 && argTypes.Data() == nullptr) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::InvalidArgument, "argument types buffer is null"));
    }
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::NotFound, "unknown type id"));
    }
    bool matched = false;
    MethodID matchedId = kInvalidMethodId;
    size_t matches = 0;
    for (size_t i = 0; i < type->methods.Size(); ++i) {
        const MethodInfo& method = *type->methods.TryGet(i);
        if (!EqualName(method.name, name)) {
            continue;
        }
        const size_t total = method.parameters.Size();
        size_t required = total;
        for (size_t p = 0; p < total; ++p) {
            if (method.parameters.TryGet(p)->hasDefaultValue) {
                required = p;
                break;
            }
        }
        if (argTypes.Size() < required || argTypes.Size() > total) {
            continue;
        }
        bool compatible = true;
        for (size_t a = 0; a < argTypes.Size(); ++a) {
            if (method.parameters.TryGet(a)->variantType != argTypes[a]) {
                compatible = false;
                break;
            }
        }
        if (compatible) {
            matched = true;
            matchedId = method.id;
            ++matches;
        }
    }
    if (matches == 0) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::NotFound, "method not found"));
    }
    if (matches > 1) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::AlreadyExists, "ambiguous method overload"));
    }
    (void)matched;
    return Result<MethodID>::Success(matchedId);
}

Result<ClassDB::CachedType> ClassDB::CacheType(TypeID id) const noexcept {
    const TypeInfo* info = FindById(id);
    if (info == nullptr) {
        return Result<CachedType>::Failure(MakeError(ErrorCode::NotFound, "unknown type id"));
    }
    return Result<CachedType>::Success(CachedType{id, m_generation, info, this});
}

const TypeInfo* ClassDB::Resolve(const CachedType& cached) const noexcept {
    if (cached.owner != this || cached.generation != m_generation || cached.info == nullptr) {
        return nullptr;
    }
    const TypeInfo* current = FindById(cached.id);
    return current == cached.info ? current : nullptr;
}

} // namespace nova
