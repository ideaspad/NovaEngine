#pragma once

#include <stddef.h>
#include <stdint.h>

#include "reflection.hpp"

namespace nova::data03 {

inline constexpr TypeGUID kHudBindStateTypeGuid = UINT64_C(0x4E56443033001001);

inline constexpr uint64_t kFieldIdScore = UINT64_C(2001);
inline constexpr uint64_t kFieldIdGold = UINT64_C(2002);
inline constexpr uint64_t kFieldIdClicks = UINT64_C(2003);
inline constexpr uint64_t kFieldIdStatusLabel = UINT64_C(2004);
inline constexpr uint64_t kFieldIdBonusActive = UINT64_C(2005);

namespace detail {

[[nodiscard]] inline Result<void> AppendProp(ClassDB& db, Array<PropertyInfo>& props, uint64_t fieldId,
                                             const char* name, VariantType type, PropertyFlags flags,
                                             Variant defaultValue) noexcept {
    Result<StringName> interned = db.InternName(StringView(name));
    if (interned.IsErr()) {
        return Result<void>::Failure(interned.GetError());
    }
    PropertyInfo prop{};
    prop.stableFieldId = fieldId;
    prop.name = interned.Value();
    prop.variantType = type;
    // This HUD exports signed 32-bit fields through ClassDB's Int64 transport (C19-01).
    prop.exactTypeGuid = type == VariantType::Int64 ? UINT64_C(0xE1000001) : 0u;
    prop.flags = flags;
    prop.defaultValue = static_cast<Variant&&>(defaultValue);
    if (!props.Reserve(props.Size() + 1u) || !props.TryPushBack(static_cast<PropertyInfo&&>(prop))) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("DATA03.Schema"), StringView("property push failed"), 0u});
    }
    return Result<void>::Success();
}

} // namespace detail

// Single source of truth for SPEC-009 DATA-03 UI auto-binding schema.
// Exported via ClassDB::ExportApiSchemaJson() and consumed by tools/binding_generator/generate.py.
[[nodiscard]] inline Result<TypeID> RegisterData03Schema(ClassDB& db, AllocatorContext allocator) noexcept {
    TypeInfo hudType{};
    hudType.typeGuid = kHudBindStateTypeGuid;
    hudType.schemaVersion = 1u;
    Result<StringName> typeName = db.InternName(StringView("HudBindState"));
    if (typeName.IsErr()) {
        return Result<TypeID>::Failure(typeName.GetError());
    }
    hudType.name = typeName.Value();
    hudType.size = 64u;
    hudType.alignment = 8u;
    hudType.isTriviallyRelocatable = true;
    hudType.properties = Array<PropertyInfo>(allocator);
    hudType.methods = Array<MethodInfo>(allocator);
    hudType.signals = Array<SignalInfo>(allocator);

    const PropertyFlags kSavedObserve = PropertyFlags::Readable | PropertyFlags::Writable |
                                        PropertyFlags::Export | PropertyFlags::Observe | PropertyFlags::Save;
    const PropertyFlags kObserve = PropertyFlags::Readable | PropertyFlags::Writable |
                                   PropertyFlags::Export | PropertyFlags::Observe;

    if (const Result<void> r = detail::AppendProp(db, hudType.properties, kFieldIdScore, "score", VariantType::Int64,
                                                  kSavedObserve, Variant::FromInt64(1789));
        r.IsErr()) {
        return Result<TypeID>::Failure(r.GetError());
    }
    if (const Result<void> r = detail::AppendProp(db, hudType.properties, kFieldIdGold, "gold", VariantType::Int64,
                                                  kSavedObserve, Variant::FromInt64(50));
        r.IsErr()) {
        return Result<TypeID>::Failure(r.GetError());
    }
    if (const Result<void> r = detail::AppendProp(db, hudType.properties, kFieldIdClicks, "clicks", VariantType::Int64,
                                                  kObserve, Variant::FromInt64(0));
        r.IsErr()) {
        return Result<TypeID>::Failure(r.GetError());
    }
    {
        Result<Variant> defStr = Variant::TryFromString(allocator, StringView("READY"));
        if (defStr.IsErr()) {
            return Result<TypeID>::Failure(defStr.GetError());
        }
        if (const Result<void> r =
                detail::AppendProp(db, hudType.properties, kFieldIdStatusLabel, "status_label", VariantType::String,
                                   kObserve, static_cast<Variant&&>(defStr.Value()));
            r.IsErr()) {
            return Result<TypeID>::Failure(r.GetError());
        }
    }
    if (const Result<void> r = detail::AppendProp(db, hudType.properties, kFieldIdBonusActive, "bonus_active",
                                                  VariantType::Bool, kObserve, Variant::FromBool(false));
        r.IsErr()) {
        return Result<TypeID>::Failure(r.GetError());
    }

    // Bound UI action method: ClaimGold(amount: Int64 = 25) -> Int64
    {
        MethodInfo claimMethod{};
        Result<StringName> mn = db.InternName(StringView("ClaimGold"));
        Result<StringName> p0 = db.InternName(StringView("amount"));
        if (mn.IsErr() || p0.IsErr()) {
            return Result<TypeID>::Failure(Error{ErrorCode::OutOfMemory, StringView("DATA03.Schema"),
                                                 StringView("ClaimGold intern failed"), 1u});
        }
        claimMethod.name = mn.Value();
        claimMethod.returnType = VariantType::Int64;
        claimMethod.hasSideEffects = true;
        claimMethod.parameters = Array<ParameterInfo>(allocator);

        ParameterInfo paramAmount{};
        paramAmount.name = p0.Value();
        paramAmount.variantType = VariantType::Int64;
        paramAmount.hasDefaultValue = true;
        paramAmount.defaultValue = Variant::FromInt64(25);

        if (!claimMethod.parameters.Reserve(1u) || !claimMethod.parameters.TryPushBack(paramAmount) ||
            !hudType.methods.Reserve(1u) ||
            !hudType.methods.TryPushBack(static_cast<MethodInfo&&>(claimMethod))) {
            return Result<TypeID>::Failure(Error{ErrorCode::OutOfMemory, StringView("DATA03.Schema"),
                                                 StringView("ClaimGold push failed"), 2u});
        }
    }

    Result<TypeID> regType = db.RegisterType(hudType);
    if (regType.IsErr()) {
        return regType;
    }
    const Result<void> frozen = db.Freeze();
    if (frozen.IsErr()) {
        return Result<TypeID>::Failure(frozen.GetError());
    }
    return regType;
}

} // namespace nova::data03
