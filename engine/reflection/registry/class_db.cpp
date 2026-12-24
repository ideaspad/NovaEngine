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

[[nodiscard]] uint32_t SaturatePosition(size_t offset) noexcept {
    return offset > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(offset);
}

[[nodiscard]] bool EqualName(const StringName& left, const StringName& right) noexcept {
    if (!left.IsValid() || !right.IsValid()) {
        return left.IsValid() == right.IsValid();
    }
    const StringView leftView = left.View();
    const StringView rightView = right.View();
    if (leftView.Data() == nullptr || rightView.Data() == nullptr) {
        return false;
    }
    return leftView == rightView;
}

[[nodiscard]] bool ValidateIdentifierView(StringView view, const char* what, uint32_t position, Error& error) noexcept {
    if (view.Data() == nullptr || view.IsEmpty()) {
        error = MakeError(ErrorCode::InvalidArgument, what, position);
        return false;
    }
    if (view.Size() > kMaxReflectionNameLength) {
        error = MakeError(ErrorCode::OutOfCapacity, "reflection identifier exceeds maximum length", position);
        return false;
    }
    for (size_t i = 0; i < view.Size(); ++i) {
        const unsigned char byte = static_cast<unsigned char>(view[i]);
        if (byte < 0x20u || byte == 0x7Fu) {
            error = MakeError(ErrorCode::InvalidEncoding, "reflection identifier contains NUL or control byte",
                              position);
            return false;
        }
    }
    if (!view.CheckUtf8().IsValid()) {
        error = MakeError(ErrorCode::InvalidEncoding, "reflection identifier is not valid UTF-8", position);
        return false;
    }
    return true;
}

[[nodiscard]] bool ValidateRequiredName(const StringName& name, const char* what, uint32_t position,
                                        Error& error) noexcept {
    if (!name.IsValid()) {
        error = MakeError(ErrorCode::InvalidArgument, what, position);
        return false;
    }
    const StringView view = name.View();
    if (view.Data() == nullptr) {
        error = MakeError(ErrorCode::InvalidHandle, "stale name handle", position);
        return false;
    }
    return ValidateIdentifierView(view, what, position, error);
}

[[nodiscard]] bool ValidateOptionalText(const StringName& text, uint32_t position, Error& error) noexcept {
    if (!text.IsValid()) {
        return true;
    }
    const StringView view = text.View();
    if (view.Data() == nullptr) {
        error = MakeError(ErrorCode::InvalidHandle, "stale optional text handle", position);
        return false;
    }
    if (view.Size() > kMaxReflectionTextLength) {
        error = MakeError(ErrorCode::OutOfCapacity, "optional reflection text exceeds maximum length", position);
        return false;
    }
    if (view.ContainsEmbeddedNul()) {
        error = MakeError(ErrorCode::InvalidEncoding, "optional reflection text contains embedded NUL", position);
        return false;
    }
    if (!view.CheckUtf8().IsValid()) {
        error = MakeError(ErrorCode::InvalidEncoding, "optional reflection text is not valid UTF-8", position);
        return false;
    }
    return true;
}

[[nodiscard]] bool ValidateVariantTypeKind(VariantType type, bool allowNil, const char* nilMessage,
                                           const char* unsupportedMessage, uint32_t position, Error& error) noexcept {
    if (!IsKnownVariantType(type)) {
        error = MakeError(ErrorCode::InvalidArgument, "unrecognized variant type", position);
        return false;
    }
    if (!allowNil && type == VariantType::Nil) {
        error = MakeError(ErrorCode::InvalidArgument, nilMessage, position);
        return false;
    }
    if (!IsSupportedVariantType(type)) {
        error = MakeError(ErrorCode::UnsupportedPlatform, unsupportedMessage, position);
        return false;
    }
    return true;
}

[[nodiscard]] bool EnumContainsValue(const EnumInfo& enumInfo, int64_t value) noexcept {
    for (size_t i = 0; i < enumInfo.values.Size(); ++i) {
        if (enumInfo.values.TryGet(i)->value == value) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] uint64_t NextGeneration(uint64_t current) noexcept {
    return current == UINT64_MAX ? 1u : (current + 1u);
}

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

[[nodiscard]] bool ValidateDefaultVariant(const Variant& value, VariantType expectedType, const char* mismatchMessage,
                                          const char* nonFiniteMessage, uint32_t position, Error& error) noexcept {
    const Result<void> valid = value.Validate();
    if (valid.IsErr()) {
        error = MakeError(valid.Code(), mismatchMessage, position);
        return false;
    }
    if (value.Type() != expectedType) {
        error = MakeError(ErrorCode::InvalidArgument, mismatchMessage, position);
        return false;
    }
    if (!HasFiniteDefaultValue(value)) {
        error = MakeError(ErrorCode::InvalidArgument, nonFiniteMessage, position);
        return false;
    }
    if (value.Type() == VariantType::StringName) {
        StringName sn;
        if (!value.TryGetStringName(sn)) {
            error = MakeError(ErrorCode::InvalidHandle, "invalid StringName default", position);
            return false;
        }
        const StringView view = sn.View();
        if (view.Data() == nullptr) {
            error = MakeError(ErrorCode::InvalidHandle, "stale StringName default", position);
            return false;
        }
        if (view.Size() > kMaxReflectionTextLength) {
            error = MakeError(ErrorCode::OutOfCapacity, "default StringName exceeds maximum length", position);
            return false;
        }
        if (view.ContainsEmbeddedNul() || !view.CheckUtf8().IsValid()) {
            error = MakeError(ErrorCode::InvalidEncoding, "default StringName contains NUL or invalid UTF-8", position);
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool InternRequired(StringInternTable& names, const StringName& source, StringName& destination,
                                  const char* what, uint32_t position, Error& error) noexcept {
    if (!ValidateRequiredName(source, what, position, error)) {
        return false;
    }
    if (!names.TryIntern(source.View(), destination)) {
        error = MakeError(ErrorCode::OutOfMemory, "name intern allocation failed", position);
        return false;
    }
    return true;
}

[[nodiscard]] bool InternOptional(StringInternTable& names, const StringName& source, StringName& destination,
                                  uint32_t position, Error& error) noexcept {
    if (!source.IsValid()) {
        destination = StringName();
        return true;
    }
    if (!ValidateOptionalText(source, position, error)) {
        return false;
    }
    if (!names.TryIntern(source.View(), destination)) {
        error = MakeError(ErrorCode::OutOfMemory, "hint name intern allocation failed", position);
        return false;
    }
    return true;
}

[[nodiscard]] bool DeepCopyNonStringNameDefault(const Variant& source, AllocatorContext allocator, Variant& destination,
                                                const char* what, Error& error) noexcept {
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
        return true;
    }
    const Result<void> copied = destination.TryCopyFrom(source);
    if (copied.IsErr()) {
        error = MakeError(ErrorCode::InvalidArgument, what, 0);
        return false;
    }
    return true;
}

[[nodiscard]] bool InternDefaultStringNameIfNeeded(const Variant& source, StringInternTable& names,
                                                   Variant& destination, const char* what, Error& error) noexcept {
    if (source.Type() != VariantType::StringName) {
        return true;
    }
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

[[nodiscard]] bool StageParametersStorage(const Array<ParameterInfo>& source, Array<ParameterInfo>& destination,
                                          AllocatorContext allocator, Error& error) noexcept {
    if (!destination.Reserve(source.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "parameter array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.Size(); ++i) {
        const ParameterInfo& from = *source.TryGet(i);
        ParameterInfo to;
        to.variantType = from.variantType;
        to.exactTypeGuid = from.exactTypeGuid;
        to.enumTypeGuid = from.enumTypeGuid;
        to.isMutableRef = from.isMutableRef;
        to.hasDefaultValue = from.hasDefaultValue;
        if (from.hasDefaultValue) {
            if (!DeepCopyNonStringNameDefault(from.defaultValue, allocator, to.defaultValue,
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

[[nodiscard]] bool InternParametersNames(const Array<ParameterInfo>& source, Array<ParameterInfo>& destination,
                                         StringInternTable& names, Error& error) noexcept {
    for (size_t i = 0; i < source.Size(); ++i) {
        const ParameterInfo& from = *source.TryGet(i);
        ParameterInfo& to = *destination.TryGet(i);
        if (!InternRequired(names, from.name, to.name, "parameter name", static_cast<uint32_t>(i), error)) {
            return false;
        }
        if (from.hasDefaultValue) {
            if (!InternDefaultStringNameIfNeeded(from.defaultValue, names, to.defaultValue,
                                                 "invalid parameter default value", error)) {
                return false;
            }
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

    // Phase 1: stage all candidate-owned arrays and String default allocations before touching `names`.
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
        if (from.evolution.aliasCount > kMaxPropertyAliases) {
            error = MakeError(ErrorCode::OutOfCapacity, "property alias count exceeds maximum",
                              static_cast<uint32_t>(i));
            return false;
        }
        if (!DeepCopyNonStringNameDefault(from.defaultValue, allocator, to.defaultValue,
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
        to.parameters = Array<ParameterInfo>(allocator);
        if (!StageParametersStorage(from.parameters, to.parameters, allocator, error)) {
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
        to.payloadFields = Array<ParameterInfo>(allocator);
        if (!StageParametersStorage(from.payloadFields, to.payloadFields, allocator, error)) {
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

    // Phase 2: intern all validated names and StringName defaults into ClassDB's intern table.
    if (!InternRequired(names, source.name, destination.name, "type name", 0, error)) {
        return false;
    }
    for (size_t i = 0; i < source.properties.Size(); ++i) {
        const PropertyInfo& from = *source.properties.TryGet(i);
        PropertyInfo& to = *destination.properties.TryGet(i);
        const uint32_t pos = static_cast<uint32_t>(i);
        if (!InternRequired(names, from.name, to.name, "property name", pos, error) ||
            !InternOptional(names, from.hint.group, to.hint.group, pos, error) ||
            !InternOptional(names, from.hint.tooltip, to.hint.tooltip, pos, error) ||
            !InternOptional(names, from.evolution.deprecationMessage, to.evolution.deprecationMessage, pos, error)) {
            return false;
        }
        for (uint32_t a = 0; a < from.evolution.aliasCount; ++a) {
            if (!InternRequired(names, from.evolution.aliases[a], to.evolution.aliases[a], "property alias", pos,
                                error)) {
                return false;
            }
        }
        if (!InternDefaultStringNameIfNeeded(from.defaultValue, names, to.defaultValue,
                                             "invalid property default value", error)) {
            return false;
        }
    }
    for (size_t i = 0; i < source.methods.Size(); ++i) {
        const MethodInfo& from = *source.methods.TryGet(i);
        MethodInfo& to = *destination.methods.TryGet(i);
        if (!InternRequired(names, from.name, to.name, "method name", static_cast<uint32_t>(i), error) ||
            !InternParametersNames(from.parameters, to.parameters, names, error)) {
            return false;
        }
    }
    for (size_t i = 0; i < source.signals.Size(); ++i) {
        const SignalInfo& from = *source.signals.TryGet(i);
        SignalInfo& to = *destination.signals.TryGet(i);
        if (!InternRequired(names, from.name, to.name, "signal name", static_cast<uint32_t>(i), error) ||
            !InternParametersNames(from.payloadFields, to.payloadFields, names, error)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool BuildEnumCandidate(const EnumInfo& source, AllocatorContext allocator, StringInternTable& names,
                                      EnumInfo& destination, Error& error) noexcept {
    destination = EnumInfo{};
    destination.enumGuid = source.enumGuid;
    destination.values = Array<EnumValueInfo>(allocator);
    if (!destination.values.Reserve(source.values.Size())) {
        error = MakeError(ErrorCode::OutOfMemory, "enum value array allocation failed", 0);
        return false;
    }
    for (size_t i = 0; i < source.values.Size(); ++i) {
        EnumValueInfo to;
        to.value = source.values.TryGet(i)->value;
        if (!destination.values.TryPushBack(to)) {
            error = MakeError(ErrorCode::OutOfMemory, "enum value append failed", 0);
            return false;
        }
    }
    if (!InternRequired(names, source.name, destination.name, "enum name", 0, error)) {
        return false;
    }
    for (size_t i = 0; i < source.values.Size(); ++i) {
        const EnumValueInfo& from = *source.values.TryGet(i);
        EnumValueInfo& to = *destination.values.TryGet(i);
        if (!InternRequired(names, from.name, to.name, "enum value name", static_cast<uint32_t>(i), error)) {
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
        const uint32_t pos = static_cast<uint32_t>(i);
        if (!ValidateRequiredName(parameter.name, "parameter name is empty", pos, error)) {
            return false;
        }
        if (!ValidateVariantTypeKind(parameter.variantType, false, "parameter type cannot be Nil",
                                     "unsupported parameter variant type", pos, error)) {
            return false;
        }
        if (parameter.enumTypeGuid != kInvalidTypeGuid) {
            if (parameter.variantType != VariantType::Int64) {
                error = MakeError(ErrorCode::InvalidArgument, "enum parameter must use Int64", pos);
                return false;
            }
            if (db.FindEnumByGuid(parameter.enumTypeGuid) == nullptr) {
                error = MakeError(ErrorCode::InvalidArgument, "unknown enum type", pos);
                return false;
            }
        }
        const EnumInfo* exactEnumInfo = parameter.exactTypeGuid != kInvalidTypeGuid
                                                ? db.FindEnumByGuid(parameter.exactTypeGuid)
                                                : nullptr;
        if (exactEnumInfo != nullptr && parameter.variantType != VariantType::Int64) {
            error = MakeError(ErrorCode::InvalidArgument, "enum exactTypeGuid parameter must use Int64", pos);
            return false;
        }
        if (seenDefault && !parameter.hasDefaultValue) {
            error = MakeError(ErrorCode::InvalidArgument, "non-trailing default parameter", pos);
            return false;
        }
        if (parameter.hasDefaultValue) {
            seenDefault = true;
            if (!ValidateDefaultVariant(parameter.defaultValue, parameter.variantType,
                                        "parameter default type mismatch", "parameter default value must be finite",
                                        pos, error)) {
                return false;
            }
            if (parameter.enumTypeGuid != kInvalidTypeGuid) {
                int64_t value = 0;
                const EnumInfo* enumInfo = db.FindEnumByGuid(parameter.enumTypeGuid);
                if (!parameter.defaultValue.TryGetInt64(value) || enumInfo == nullptr ||
                    !EnumContainsValue(*enumInfo, value)) {
                    error = MakeError(ErrorCode::InvalidArgument, "invalid enum default value", pos);
                    return false;
                }
            }
            if (exactEnumInfo != nullptr) {
                int64_t value = 0;
                if (!parameter.defaultValue.TryGetInt64(value) || !EnumContainsValue(*exactEnumInfo, value)) {
                    error = MakeError(ErrorCode::InvalidArgument, "invalid enum exactTypeGuid default value", pos);
                    return false;
                }
            }
        }
        for (size_t j = 0; j < i; ++j) {
            if (EqualName(parameters.TryGet(j)->name, parameter.name)) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate parameter name", pos);
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ValidateProperties(const ClassDB& db, const Array<PropertyInfo>& properties, size_t typeSize,
                                      Error& error) noexcept {
    for (size_t i = 0; i < properties.Size(); ++i) {
        const PropertyInfo& property = *properties.TryGet(i);
        const uint32_t pos = static_cast<uint32_t>(i);
        if (!ValidateRequiredName(property.name, "property name is empty", pos, error)) {
            return false;
        }
        if (property.stableFieldId == 0) {
            error = MakeError(ErrorCode::InvalidArgument, "stableFieldId must be non-zero", pos);
            return false;
        }
        if (!IsKnownPropertyFlags(property.flags)) {
            error = MakeError(ErrorCode::InvalidArgument, "unknown property flag bits", pos);
            return false;
        }
        if (HasForbiddenTransientSave(property.flags)) {
            error = MakeError(ErrorCode::InvalidArgument, "Transient+Save flags are forbidden", pos);
            return false;
        }
        if (HasFlag(property.flags, PropertyFlags::Animatable) && !HasFlag(property.flags, PropertyFlags::Writable)) {
            error = MakeError(ErrorCode::InvalidArgument, "Animatable property must be Writable", pos);
            return false;
        }
        if (!ValidateVariantTypeKind(property.variantType, false, "property type cannot be Nil",
                                     "unsupported property variant type", pos, error)) {
            return false;
        }
        if (!ValidateDefaultVariant(property.defaultValue, property.variantType, "property default type mismatch",
                                    "property default value must be finite", pos, error)) {
            return false;
        }
        if (property.exactTypeGuid != kInvalidTypeGuid) {
            if (const EnumInfo* enumInfo = db.FindEnumByGuid(property.exactTypeGuid); enumInfo != nullptr) {
                if (property.variantType != VariantType::Int64) {
                    error = MakeError(ErrorCode::InvalidArgument, "enum property must use Int64", pos);
                    return false;
                }
                int64_t enumDefault = 0;
                if (!property.defaultValue.TryGetInt64(enumDefault) || !EnumContainsValue(*enumInfo, enumDefault)) {
                    error = MakeError(ErrorCode::InvalidArgument, "invalid enum property default value", pos);
                    return false;
                }
            }
        }
        if (!isfinite(property.hint.minValue) || !isfinite(property.hint.maxValue) || !isfinite(property.hint.step)) {
            error = MakeError(ErrorCode::InvalidArgument, "property hint bounds must be finite", pos);
            return false;
        }
        if (property.hint.minValue > property.hint.maxValue) {
            error = MakeError(ErrorCode::InvalidArgument, "property hint minValue exceeds maxValue", pos);
            return false;
        }
        if (property.hint.step < 0.0f) {
            error = MakeError(ErrorCode::InvalidArgument, "property hint step must be non-negative", pos);
            return false;
        }
        if (!ValidateOptionalText(property.hint.group, pos, error) ||
            !ValidateOptionalText(property.hint.tooltip, pos, error) ||
            !ValidateOptionalText(property.evolution.deprecationMessage, pos, error)) {
            return false;
        }
        // A schema-only property has no POD storage. Only concrete offsets index the object.
        if (property.byteOffset != UINT32_MAX && property.byteOffset >= typeSize) {
            error = MakeError(ErrorCode::InvalidArgument, "property byteOffset out of range", pos);
            return false;
        }
        if (property.evolution.introducedInVersion == 0) {
            error = MakeError(ErrorCode::InvalidArgument, "property introducedInVersion must be non-zero", pos);
            return false;
        }
        if (property.evolution.deprecatedInVersion != 0) {
            if (!property.evolution.isDeprecated) {
                error = MakeError(ErrorCode::InvalidArgument, "deprecatedInVersion requires isDeprecated=true", pos);
                return false;
            }
            if (property.evolution.deprecatedInVersion < property.evolution.introducedInVersion) {
                error = MakeError(ErrorCode::InvalidArgument, "deprecatedInVersion precedes introducedInVersion", pos);
                return false;
            }
        }
        if (property.evolution.aliasCount > kMaxPropertyAliases) {
            error = MakeError(ErrorCode::OutOfCapacity, "property aliasCount exceeds maximum", pos);
            return false;
        }
        for (uint32_t a = 0; a < property.evolution.aliasCount; ++a) {
            const StringName& alias = property.evolution.aliases[a];
            if (!ValidateRequiredName(alias, "property alias is empty", pos, error)) {
                return false;
            }
            if (EqualName(alias, property.name)) {
                error = MakeError(ErrorCode::InvalidArgument, "property alias matches canonical property name", pos);
                return false;
            }
            for (uint32_t prevA = 0; prevA < a; ++prevA) {
                if (EqualName(property.evolution.aliases[prevA], alias)) {
                    error = MakeError(ErrorCode::AlreadyExists, "duplicate alias within property", pos);
                    return false;
                }
            }
        }
        for (size_t j = 0; j < i; ++j) {
            const PropertyInfo& previous = *properties.TryGet(j);
            if (previous.stableFieldId == property.stableFieldId) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate stableFieldId within type", pos);
                return false;
            }
            if (EqualName(previous.name, property.name)) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate property name within type", pos);
                return false;
            }
            for (uint32_t a = 0; a < property.evolution.aliasCount; ++a) {
                if (EqualName(previous.name, property.evolution.aliases[a])) {
                    error = MakeError(ErrorCode::AlreadyExists, "property alias collides with another property name",
                                      pos);
                    return false;
                }
                for (uint32_t pa = 0; pa < previous.evolution.aliasCount; ++pa) {
                    if (EqualName(previous.evolution.aliases[pa], property.evolution.aliases[a])) {
                        error = MakeError(ErrorCode::AlreadyExists, "property alias collides with another alias", pos);
                        return false;
                    }
                }
            }
            for (uint32_t pa = 0; pa < previous.evolution.aliasCount; ++pa) {
                if (EqualName(previous.evolution.aliases[pa], property.name)) {
                    error = MakeError(ErrorCode::AlreadyExists, "property name collides with another property alias",
                                      pos);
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
        const uint32_t pos = static_cast<uint32_t>(i);
        if (!ValidateRequiredName(method.name, "method name is empty", pos, error)) {
            return false;
        }
        if (!ValidateVariantTypeKind(method.returnType, true, "method return type invalid",
                                     "unsupported method return type", pos, error)) {
            return false;
        }
        if (method.returnType == VariantType::Nil && method.returnTypeGuid != kInvalidTypeGuid) {
            error = MakeError(ErrorCode::InvalidArgument, "void method cannot specify returnTypeGuid", pos);
            return false;
        }
        if (method.returnTypeGuid != kInvalidTypeGuid && db.FindEnumByGuid(method.returnTypeGuid) != nullptr &&
            method.returnType != VariantType::Int64) {
            error = MakeError(ErrorCode::InvalidArgument, "enum return type must use Int64", pos);
            return false;
        }
        if (!ValidateParameters(db, method.parameters, error)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (SignaturesConflict(method, *methods.TryGet(j))) {
                error = MakeError(ErrorCode::AlreadyExists, "ambiguous method signature/overload", pos);
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] bool ValidateSignals(const ClassDB& db, const Array<SignalInfo>& signals, Error& error) noexcept {
    for (size_t i = 0; i < signals.Size(); ++i) {
        const SignalInfo& signal = *signals.TryGet(i);
        const uint32_t pos = static_cast<uint32_t>(i);
        if (!ValidateRequiredName(signal.name, "signal name is empty", pos, error)) {
            return false;
        }
        if (!ValidateParameters(db, signal.payloadFields, error)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (EqualName(signal.name, signals.TryGet(j)->name)) {
                error = MakeError(ErrorCode::AlreadyExists, "duplicate signal name within type", pos);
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
    if (!ValidateRequiredName(type.name, "type name is empty", 0, error)) {
        return false;
    }
    if (type.alignment != 0 && !IsPowerOfTwo(type.alignment)) {
        error = MakeError(ErrorCode::InvalidAlignment, "type alignment must be a power of two", 0);
        return false;
    }
    if (!ValidateProperties(db, type.properties, type.size, error)) {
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
    if (text.Data() == nullptr || text.IsEmpty()) {
        return Result<StringName>::Failure(MakeError(ErrorCode::InvalidArgument, "name is empty"));
    }
    if (text.Size() > kMaxReflectionTextLength) {
        return Result<StringName>::Failure(MakeError(ErrorCode::OutOfCapacity, "name exceeds maximum length"));
    }
    if (text.ContainsEmbeddedNul()) {
        return Result<StringName>::Failure(MakeError(ErrorCode::InvalidEncoding, "name contains embedded NUL"));
    }
    const Utf8Validation utf8 = text.CheckUtf8();
    if (!utf8.IsValid()) {
        return Result<StringName>::Failure(
                MakeError(ErrorCode::InvalidEncoding, "name is not valid UTF-8", SaturatePosition(utf8.errorOffset)));
    }
    if (m_frozen) {
        const StringName existing = m_names.Find(text);
        if (existing.IsValid()) {
            return Result<StringName>::Success(existing);
        }
        return Result<StringName>::Failure(MakeError(ErrorCode::InvalidState, "ClassDB is frozen"));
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
        const StringView nameView = info.name.View();
        if (nameView.Data() != nullptr && !nameView.IsEmpty()) {
            const StringName existingName = m_names.Find(nameView);
            if (existingName.IsValid() &&
                (m_typeByName.Find(existingName) != nullptr || m_enumByName.Find(existingName) != nullptr)) {
                return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate type name"));
            }
        }
    }
    Error error;
    if (!ValidateType(*this, info, error)) {
        return Result<TypeID>::Failure(error);
    }
    if (m_types.Size() >= static_cast<size_t>(UINT32_MAX) ||
        info.properties.Size() >= static_cast<size_t>(UINT32_MAX) ||
        (info.methods.Size() != 0 &&
         (m_nextMethodId > static_cast<uint64_t>(UINT32_MAX) ||
          info.methods.Size() > static_cast<uint64_t>(UINT32_MAX) - m_nextMethodId + 1u)) ||
        (info.signals.Size() != 0 &&
         (m_nextSignalId > static_cast<uint64_t>(UINT32_MAX) ||
          info.signals.Size() > static_cast<uint64_t>(UINT32_MAX) - m_nextSignalId + 1u))) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfCapacity, "runtime reflection ID space exhausted"));
    }
    const size_t newCount = m_types.Size() + 1;
    if (!m_types.Reserve(newCount) || !m_typeByGuid.Reserve(newCount) || !m_typeByName.Reserve(newCount)) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::OutOfMemory, "ClassDB table allocation failed"));
    }
    TypeInfo candidate;
    if (!BuildTypeCandidate(info, m_allocator, m_names, candidate, error)) {
        return Result<TypeID>::Failure(error);
    }
    if (m_typeByGuid.Find(candidate.typeGuid) != nullptr || m_enumByGuid.Find(candidate.typeGuid) != nullptr) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate TypeGUID"));
    }
    if (m_typeByName.Find(candidate.name) != nullptr || m_enumByName.Find(candidate.name) != nullptr) {
        return Result<TypeID>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate type name"));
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
    m_generation = NextGeneration(m_generation);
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
    Error error;
    if (!ValidateRequiredName(info.name, "enum name is empty", 0, error)) {
        return Result<void>::Failure(error);
    }
    if (info.values.Size() == 0) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "enum requires at least one value"));
    }
    for (size_t i = 0; i < info.values.Size(); ++i) {
        const EnumValueInfo& value = *info.values.TryGet(i);
        const uint32_t pos = static_cast<uint32_t>(i);
        if (!ValidateRequiredName(value.name, "enum value name is empty", pos, error)) {
            return Result<void>::Failure(error);
        }
        for (size_t j = 0; j < i; ++j) {
            const EnumValueInfo& previous = *info.values.TryGet(j);
            if (EqualName(previous.name, value.name)) {
                return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate enum value name", pos));
            }
            if (previous.value == value.value) {
                return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate enum numeric value", pos));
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
    const size_t newCount = m_enums.Size() + 1;
    if (!m_enums.Reserve(newCount) || !m_enumByGuid.Reserve(newCount) || !m_enumByName.Reserve(newCount)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfMemory, "enum table allocation failed"));
    }
    EnumInfo candidate;
    if (!BuildEnumCandidate(info, m_allocator, m_names, candidate, error)) {
        return Result<void>::Failure(error);
    }
    if (m_enumByName.Find(candidate.name) != nullptr || m_typeByName.Find(candidate.name) != nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "duplicate enum name"));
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
    m_generation = NextGeneration(m_generation);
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
    m_generation = NextGeneration(m_generation);
}

const TypeInfo* ClassDB::FindById(TypeID id) const noexcept {
    if (id == kInvalidTypeId || static_cast<size_t>(id) > m_types.Size()) {
        return nullptr;
    }
    return m_types.TryGet(static_cast<size_t>(id - 1));
}

const TypeInfo* ClassDB::FindByGuid(TypeGUID guid) const noexcept {
    if (guid == kInvalidTypeGuid) {
        return nullptr;
    }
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
    if (name.Data() == nullptr || name.IsEmpty() || name.Size() > kMaxReflectionNameLength ||
        name.ContainsEmbeddedNul()) {
        return nullptr;
    }
    const StringName interned = m_names.Find(name);
    if (!interned.IsValid()) {
        return nullptr;
    }
    const TypeID* id = m_typeByName.Find(interned);
    return id != nullptr ? FindById(*id) : nullptr;
}

const EnumInfo* ClassDB::FindEnumByGuid(TypeGUID guid) const noexcept {
    if (guid == kInvalidTypeGuid) {
        return nullptr;
    }
    const uint32_t* indexPlusOne = m_enumByGuid.Find(guid);
    if (indexPlusOne == nullptr || *indexPlusOne == 0) {
        return nullptr;
    }
    return m_enums.TryGet(static_cast<size_t>(*indexPlusOne - 1));
}

const EnumInfo* ClassDB::FindEnumByName(StringView name) const noexcept {
    if (name.Data() == nullptr || name.IsEmpty() || name.Size() > kMaxReflectionNameLength ||
        name.ContainsEmbeddedNul()) {
        return nullptr;
    }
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
    if (type == nullptr || name.Data() == nullptr || name.IsEmpty() || name.Size() > kMaxReflectionNameLength ||
        name.ContainsEmbeddedNul()) {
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
    if (type == nullptr || name.Data() == nullptr || name.IsEmpty() || name.Size() > kMaxReflectionNameLength ||
        name.ContainsEmbeddedNul()) {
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
    const StringView nameView = name.View();
    if (nameView.Data() == nullptr) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::InvalidHandle, "method name handle is stale"));
    }
    if (nameView.IsEmpty()) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::InvalidArgument, "method name is empty"));
    }
    if (argTypes.Size() > kMaxMethodParameters) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::OutOfCapacity, "too many method argument types"));
    }
    if (argTypes.Size() > 0 && argTypes.Data() == nullptr) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::InvalidArgument, "argument types buffer is null"));
    }
    for (size_t a = 0; a < argTypes.Size(); ++a) {
        if (!IsKnownVariantType(argTypes[a])) {
            return Result<MethodID>::Failure(
                    MakeError(ErrorCode::InvalidArgument, "unrecognized argument variant type",
                              static_cast<uint32_t>(a)));
        }
        if (!IsSupportedVariantType(argTypes[a])) {
            return Result<MethodID>::Failure(
                    MakeError(ErrorCode::UnsupportedPlatform, "unsupported argument variant type",
                              static_cast<uint32_t>(a)));
        }
    }
    const TypeInfo* type = FindById(typeId);
    if (type == nullptr) {
        return Result<MethodID>::Failure(MakeError(ErrorCode::NotFound, "unknown type id"));
    }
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
    if (cached.owner != this || cached.generation == 0 || cached.generation != m_generation ||
        cached.id == kInvalidTypeId || cached.info == nullptr) {
        return nullptr;
    }
    const TypeInfo* current = FindById(cached.id);
    return current == cached.info ? current : nullptr;
}

} // namespace nova
