#pragma once

#include <stddef.h>
#include <stdint.h>

#include "reflection.hpp"

namespace nova::wire07 {

inline constexpr TypeGUID kPlayerHudStateTypeGuid = UINT64_C(0x4E56573037001001);
inline constexpr TypeGUID kActionModeEnumGuid = UINT64_C(0x4E56573037002001);
inline constexpr TypeGUID kExactTypeI32 = UINT64_C(0x4E5657303700E032);
inline constexpr TypeGUID kExactTypeU32 = UINT64_C(0x4E5657303700E132);

inline constexpr uint64_t kFieldIdScore = UINT64_C(1001);
inline constexpr uint64_t kFieldIdHp = UINT64_C(1002);
inline constexpr uint64_t kFieldIdCombo = UINT64_C(1003);
inline constexpr uint64_t kFieldIdAlive = UINT64_C(1004);
inline constexpr uint64_t kFieldIdShield = UINT64_C(1005);
inline constexpr uint64_t kFieldIdBonus = UINT64_C(4294967303); // > 2^32 to verify 64-bit stableFieldId preservation
inline constexpr uint64_t kFieldIdLegacyTombstone = UINT64_C(1099); // retired field ID; never reuse

enum class Wire07ActionMode : int64_t {
    Penalty = -1,
    Normal = 1,
    Boost = 2,
};

struct Wire07PropertyHooks {
    PropertyGetterFn getScore = nullptr;
    PropertySetterFn setScore = nullptr;
    PropertyGetterFn getHp = nullptr;
    PropertySetterFn setHp = nullptr;
    PropertyGetterFn getCombo = nullptr;
    PropertySetterFn setCombo = nullptr;
    PropertyGetterFn getAlive = nullptr;
    PropertySetterFn setAlive = nullptr;
    PropertyGetterFn getShield = nullptr;
    PropertySetterFn setShield = nullptr;
    PropertyGetterFn getBonus = nullptr;
    PropertySetterFn setBonus = nullptr;
    VariantCallFn applyActionVariant = nullptr;
    PtrCallFn applyActionPtr = nullptr;
    VariantCallFn computeRatingVariant = nullptr;
    PtrCallFn computeRatingPtr = nullptr;
};

struct Wire07SchemaOptions {
    bool dropRequiredHp = false;
    bool dropRequiredScore = false;
    bool dropSaveFlagOnHp = false;
    bool retypeHpToBool = false;
    bool retypeScoreI32ToU32 = false;
    bool reverseRegistrationOrder = false;
    bool dropTombstone = false;
    bool reuseTombstoneId = false;
    bool breakApplyActionSignature = false;
    bool duplicatePropertyName = false;
    bool zeroFieldId = false;
    bool transientSaveConflict = false;
    bool corruptTypeLayout = false;
};

namespace detail {

[[nodiscard]] inline Result<void> AppendProp(ClassDB& db, Array<PropertyInfo>& props, uint64_t fieldId,
                                             const char* name, VariantType type, PropertyFlags flags,
                                             Variant defaultValue, PropertyGetterFn getter,
                                             PropertySetterFn setter,
                                             TypeGUID exactTypeGuid = kInvalidTypeGuid) noexcept {
    Result<StringName> interned = db.InternName(StringView(name));
    if (interned.IsErr()) {
        return Result<void>::Failure(interned.GetError());
    }
    PropertyInfo prop{};
    prop.stableFieldId = fieldId;
    prop.name = interned.Value();
    prop.variantType = type;
    prop.exactTypeGuid = exactTypeGuid;
    prop.flags = flags;
    prop.defaultValue = defaultValue;
    prop.getter = getter;
    prop.setter = setter;
    if (!props.Reserve(props.Size() + 1u) || !props.TryPushBack(prop)) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"), StringView("property push failed"), 0});
    }
    return Result<void>::Success();
}

} // namespace detail

// Single source of truth for PlayerHudState and ActionMode reflection registration.
// Shared verbatim by the offline schema emitter / compatibility gate and the live script+UI host.
[[nodiscard]] inline Result<TypeID> RegisterWire07Schema(ClassDB& db, AllocatorContext allocator,
                                                         const Wire07PropertyHooks& hooks = {},
                                                         const Wire07SchemaOptions& options = {}) noexcept {
    // 1. Enum ActionMode
    {
        EnumInfo modeEnum{};
        modeEnum.enumGuid = kActionModeEnumGuid;
        Result<StringName> enumName = db.InternName(StringView("ActionMode"));
        if (enumName.IsErr()) {
            return Result<TypeID>::Failure(enumName.GetError());
        }
        modeEnum.name = enumName.Value();
        modeEnum.values = Array<EnumValueInfo>(allocator);

        const struct {
            const char* name;
            int64_t value;
        } kValues[] = {
            {"Penalty", static_cast<int64_t>(Wire07ActionMode::Penalty)},
            {"Normal", static_cast<int64_t>(Wire07ActionMode::Normal)},
            {"Boost", static_cast<int64_t>(Wire07ActionMode::Boost)},
        };
        const size_t kValueCount = sizeof(kValues) / sizeof(kValues[0]);
        for (size_t idx = 0; idx < kValueCount; ++idx) {
            const size_t i = options.reverseRegistrationOrder ? (kValueCount - 1u - idx) : idx;
            Result<StringName> vn = db.InternName(StringView(kValues[i].name));
            if (vn.IsErr() || !modeEnum.values.Reserve(modeEnum.values.Size() + 1u) ||
                !modeEnum.values.TryPushBack(EnumValueInfo{vn.Value(), kValues[i].value})) {
                return Result<TypeID>::Failure(Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"),
                                                     StringView("enum value push failed"), 0});
            }
        }
        const Result<void> regEnum = db.RegisterEnum(modeEnum);
        if (regEnum.IsErr()) {
            return Result<TypeID>::Failure(regEnum.GetError());
        }
    }

    // 2. Type PlayerHudState
    TypeInfo hudType{};
    hudType.typeGuid = kPlayerHudStateTypeGuid;
    hudType.schemaVersion = 1u;
    Result<StringName> typeName = db.InternName(StringView("PlayerHudState"));
    if (typeName.IsErr()) {
        return Result<TypeID>::Failure(typeName.GetError());
    }
    hudType.name = typeName.Value();
    hudType.size = options.corruptTypeLayout ? 72u : 64u;
    hudType.alignment = options.corruptTypeLayout ? 16u : 8u;
    hudType.isTriviallyRelocatable = true;
    hudType.properties = Array<PropertyInfo>(allocator);
    hudType.methods = Array<MethodInfo>(allocator);
    hudType.signals = Array<SignalInfo>(allocator);
    hudType.tombstoneFieldIds = Array<uint64_t>(allocator);

    const PropertyFlags kRequiredSavedFlags = PropertyFlags::Readable | PropertyFlags::Writable |
                                              PropertyFlags::Export | PropertyFlags::Observe | PropertyFlags::Save;
    const PropertyFlags kObserveFlags =
        PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export | PropertyFlags::Observe;

    auto appendScore = [&]() noexcept -> Result<void> {
        if (options.dropRequiredScore) {
            return Result<void>::Success();
        }
        const uint64_t fid = options.zeroFieldId ? UINT64_C(0) : kFieldIdScore;
        const PropertyFlags scoreFlags =
            options.transientSaveConflict ? (kRequiredSavedFlags | PropertyFlags::Transient) : kRequiredSavedFlags;
        const TypeGUID exactGuid = options.retypeScoreI32ToU32 ? kExactTypeU32 : kExactTypeI32;
        return detail::AppendProp(db, hudType.properties, fid, "score", VariantType::Int64, scoreFlags,
                                  Variant::FromInt64(0), hooks.getScore, hooks.setScore, exactGuid);
    };
    auto appendHp = [&]() noexcept -> Result<void> {
        if (options.dropRequiredHp) {
            return Result<void>::Success();
        }
        const PropertyFlags hpFlags = options.dropSaveFlagOnHp ? kObserveFlags : kRequiredSavedFlags;
        const VariantType hpType = options.retypeHpToBool ? VariantType::Bool : VariantType::Int64;
        const Variant hpDefault = options.retypeHpToBool ? Variant::FromBool(true) : Variant::FromInt64(100);
        return detail::AppendProp(db, hudType.properties, kFieldIdHp, "hp", hpType, hpFlags, hpDefault,
                                  options.retypeHpToBool ? nullptr : hooks.getHp,
                                  options.retypeHpToBool ? nullptr : hooks.setHp);
    };
    auto appendCombo = [&]() noexcept -> Result<void> {
        return detail::AppendProp(db, hudType.properties, kFieldIdCombo, "combo", VariantType::Int64,
                                  kRequiredSavedFlags, Variant::FromInt64(1), hooks.getCombo, hooks.setCombo);
    };
    auto appendAlive = [&]() noexcept -> Result<void> {
        return detail::AppendProp(db, hudType.properties, kFieldIdAlive, "alive", VariantType::Bool,
                                  kRequiredSavedFlags, Variant::FromBool(true), hooks.getAlive, hooks.setAlive);
    };
    auto appendShield = [&]() noexcept -> Result<void> {
        return detail::AppendProp(db, hudType.properties, kFieldIdShield, "shield", VariantType::Bool,
                                  kObserveFlags, Variant::FromBool(false), hooks.getShield, hooks.setShield);
    };
    auto appendBonus = [&]() noexcept -> Result<void> {
        return detail::AppendProp(db, hudType.properties, kFieldIdBonus, "bonus", VariantType::Int64,
                                  kRequiredSavedFlags, Variant::FromInt64(5), hooks.getBonus, hooks.setBonus);
    };

    if (options.reverseRegistrationOrder) {
        if (const Result<void> r = appendBonus(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendShield(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendAlive(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendCombo(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendHp(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendScore(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
    } else {
        if (const Result<void> r = appendScore(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendHp(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendCombo(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendAlive(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendShield(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendBonus(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
    }

    if (options.duplicatePropertyName) {
        if (const Result<void> r = detail::AppendProp(db, hudType.properties, UINT64_C(1088), "score",
                                                      VariantType::Int64, kObserveFlags, Variant::FromInt64(0),
                                                      nullptr, nullptr);
            r.IsErr()) {
            return Result<TypeID>::Failure(r.GetError());
        }
    }
    if (options.reuseTombstoneId) {
        if (const Result<void> r = detail::AppendProp(db, hudType.properties, kFieldIdLegacyTombstone, "legacy_revived",
                                                      VariantType::Int64, kObserveFlags, Variant::FromInt64(0),
                                                      nullptr, nullptr);
            r.IsErr()) {
            return Result<TypeID>::Failure(r.GetError());
        }
    }
    if (!options.dropTombstone) {
        if (!hudType.tombstoneFieldIds.Reserve(1u) ||
            !hudType.tombstoneFieldIds.TryPushBack(kFieldIdLegacyTombstone)) {
            return Result<TypeID>::Failure(Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"),
                                                 StringView("tombstone push failed"), 0});
        }
    }

    auto appendApplyAction = [&]() noexcept -> Result<void> {
        MethodInfo applyMethod{};
        Result<StringName> mn = db.InternName(StringView("ApplyAction"));
        Result<StringName> p0 = db.InternName(StringView("mode"));
        Result<StringName> p1 = db.InternName(StringView("delta"));
        if (mn.IsErr() || p0.IsErr() || p1.IsErr()) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"),
                                               StringView("ApplyAction intern failed"), 0});
        }
        applyMethod.name = mn.Value();
        applyMethod.returnType = VariantType::Int64;
        applyMethod.hasSideEffects = true;
        applyMethod.variantCall = hooks.applyActionVariant;
        applyMethod.ptrCall = hooks.applyActionPtr;
        applyMethod.parameters = Array<ParameterInfo>(allocator);

        ParameterInfo paramMode{};
        paramMode.name = p0.Value();
        paramMode.variantType = VariantType::Int64;
        paramMode.enumTypeGuid = kActionModeEnumGuid;

        ParameterInfo paramDelta{};
        paramDelta.name = p1.Value();
        paramDelta.variantType = options.breakApplyActionSignature ? VariantType::Float64 : VariantType::Int64;
        paramDelta.hasDefaultValue = true;
        paramDelta.defaultValue =
            options.breakApplyActionSignature ? Variant::FromFloat64(1.0) : Variant::FromInt64(1);

        if (!applyMethod.parameters.Reserve(2u) || !applyMethod.parameters.TryPushBack(paramMode) ||
            !applyMethod.parameters.TryPushBack(paramDelta) || !hudType.methods.Reserve(hudType.methods.Size() + 1u) ||
            !hudType.methods.TryPushBack(static_cast<MethodInfo&&>(applyMethod))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"),
                                               StringView("ApplyAction push failed"), 0});
        }
        return Result<void>::Success();
    };

    auto appendComputeRating = [&]() noexcept -> Result<void> {
        MethodInfo rateMethod{};
        Result<StringName> mn = db.InternName(StringView("ComputeRating"));
        Result<StringName> p0 = db.InternName(StringView("weight"));
        if (mn.IsErr() || p0.IsErr()) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"),
                                               StringView("ComputeRating intern failed"), 0});
        }
        rateMethod.name = mn.Value();
        rateMethod.returnType = VariantType::Int64;
        rateMethod.hasSideEffects = false;
        rateMethod.variantCall = hooks.computeRatingVariant;
        rateMethod.ptrCall = hooks.computeRatingPtr;
        rateMethod.parameters = Array<ParameterInfo>(allocator);

        ParameterInfo paramWeight{};
        paramWeight.name = p0.Value();
        paramWeight.variantType = VariantType::Int64;
        paramWeight.hasDefaultValue = true;
        paramWeight.defaultValue = Variant::FromInt64(2);

        if (!rateMethod.parameters.Reserve(1u) || !rateMethod.parameters.TryPushBack(paramWeight) ||
            !hudType.methods.Reserve(hudType.methods.Size() + 1u) ||
            !hudType.methods.TryPushBack(static_cast<MethodInfo&&>(rateMethod))) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"),
                                               StringView("ComputeRating push failed"), 0});
        }
        return Result<void>::Success();
    };

    if (options.reverseRegistrationOrder) {
        if (const Result<void> r = appendComputeRating(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendApplyAction(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
    } else {
        if (const Result<void> r = appendApplyAction(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
        if (const Result<void> r = appendComputeRating(); r.IsErr()) return Result<TypeID>::Failure(r.GetError());
    }

    // Signal: OnHudChanged(score: Int64, hp: Int64)
    {
        SignalInfo sig{};
        Result<StringName> sn = db.InternName(StringView("OnHudChanged"));
        Result<StringName> sp0 = db.InternName(StringView("score"));
        Result<StringName> sp1 = db.InternName(StringView("hp"));
        if (sn.IsErr() || sp0.IsErr() || sp1.IsErr()) {
            return Result<TypeID>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"), StringView("signal intern failed"), 0});
        }
        sig.name = sn.Value();
        sig.payloadFields = Array<ParameterInfo>(allocator);
        ParameterInfo sf0{};
        sf0.name = sp0.Value();
        sf0.variantType = VariantType::Int64;
        ParameterInfo sf1{};
        sf1.name = sp1.Value();
        sf1.variantType = VariantType::Int64;
        if (!sig.payloadFields.Reserve(2u) || !sig.payloadFields.TryPushBack(sf0) ||
            !sig.payloadFields.TryPushBack(sf1) || !hudType.signals.Reserve(1u) ||
            !hudType.signals.TryPushBack(static_cast<SignalInfo&&>(sig))) {
            return Result<TypeID>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("WIRE07.Schema"), StringView("signal push failed"), 0});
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

} // namespace nova::wire07
