#pragma once

#include <stddef.h>
#include <stdint.h>

#include "reflection.hpp"

namespace nova::data03 {

inline constexpr TypeGUID kHudBindStateTypeGuid = UINT64_C(0x4E56443033001001);
inline constexpr uint32_t kHudBindStateSchemaVersion = 1u;
inline constexpr uint32_t kHudBindStateSizeBytes = 64u;
inline constexpr uint32_t kHudBindStateAlignmentBytes = 8u;
inline constexpr uint64_t kExactTypeGuidSigned32 = UINT64_C(0xE1000001);
inline constexpr uint32_t kHudBindStatePropertyCount = 5u;
inline constexpr uint32_t kHudBindStateMethodCount = 1u;
inline constexpr int64_t kClaimGoldDefaultAmount = 25;

inline constexpr uint64_t kFieldIdScore = UINT64_C(2001);
inline constexpr uint64_t kFieldIdGold = UINT64_C(2002);
inline constexpr uint64_t kFieldIdClicks = UINT64_C(2003);
inline constexpr uint64_t kFieldIdStatusLabel = UINT64_C(2004);
inline constexpr uint64_t kFieldIdBonusActive = UINT64_C(2005);

static_assert(kHudBindStateTypeGuid != kInvalidTypeGuid);
static_assert(kHudBindStateSchemaVersion >= 1u);
static_assert(kHudBindStateAlignmentBytes > 0u &&
              (kHudBindStateAlignmentBytes & (kHudBindStateAlignmentBytes - 1u)) == 0u);
static_assert(kHudBindStateSizeBytes > 0u && (kHudBindStateSizeBytes % kHudBindStateAlignmentBytes) == 0u);
static_assert(kFieldIdScore != 0u && kFieldIdGold != 0u && kFieldIdClicks != 0u &&
              kFieldIdStatusLabel != 0u && kFieldIdBonusActive != 0u);
static_assert(kFieldIdScore != kFieldIdGold && kFieldIdScore != kFieldIdClicks &&
              kFieldIdScore != kFieldIdStatusLabel && kFieldIdScore != kFieldIdBonusActive &&
              kFieldIdGold != kFieldIdClicks && kFieldIdGold != kFieldIdStatusLabel &&
              kFieldIdGold != kFieldIdBonusActive && kFieldIdClicks != kFieldIdStatusLabel &&
              kFieldIdClicks != kFieldIdBonusActive && kFieldIdStatusLabel != kFieldIdBonusActive);

namespace detail {

[[nodiscard]] inline Result<void> AppendProp(ClassDB& db, Array<PropertyInfo>& props, uint64_t fieldId,
                                             const char* name, VariantType type, PropertyFlags flags,
                                             Variant defaultValue) noexcept {
    if (name == nullptr || name[0] == '\0') {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("DATA03.Schema"), StringView("property name empty"), 0u});
    }
    if (props.Size() == SIZE_MAX) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfCapacity, StringView("DATA03.Schema"), StringView("property array overflow"), 0u});
    }
    Result<StringName> interned = db.InternName(StringView(name));
    if (interned.IsErr()) {
        return Result<void>::Failure(interned.GetError());
    }
    PropertyInfo prop{};
    prop.stableFieldId = fieldId;
    prop.name = interned.Value();
    prop.variantType = type;
    // This HUD exports signed 32-bit fields through ClassDB's Int64 transport (C19-01).
    prop.exactTypeGuid = type == VariantType::Int64 ? kExactTypeGuidSigned32 : 0u;
    prop.flags = flags;
    prop.defaultValue = static_cast<Variant&&>(defaultValue);
    if (!props.Reserve(props.Size() + 1u) || !props.TryPushBack(static_cast<PropertyInfo&&>(prop))) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("DATA03.Schema"), StringView("property push failed"), 0u});
    }
    return Result<void>::Success();
}

} // namespace detail

// Verifies that the frozen ClassDB contains the exact canonical DATA-03 schema contract.
[[nodiscard]] inline Result<void> ValidateData03SchemaIntegrity(const ClassDB& db, TypeID typeId) noexcept {
    if (!db.IsFrozen()) {
        return Result<void>::Failure(
            Error{ErrorCode::InvalidState, StringView("DATA03.Schema"), StringView("ClassDB not frozen"), 10u});
    }
    const TypeInfo* info = db.FindByGuid(kHudBindStateTypeGuid);
    if (info == nullptr || db.FindById(typeId) != info ||
        info->schemaVersion != kHudBindStateSchemaVersion ||
        info->size != kHudBindStateSizeBytes ||
        info->alignment != kHudBindStateAlignmentBytes ||
        info->properties.Size() != kHudBindStatePropertyCount ||
        info->methods.Size() != kHudBindStateMethodCount) {
        return Result<void>::Failure(
            Error{ErrorCode::IncompatibleContent, StringView("DATA03.Schema"), StringView("HudBindState shape mismatch"),
                  11u});
    }

    const PropertyFlags kSavedObserve = PropertyFlags::Readable | PropertyFlags::Writable |
                                        PropertyFlags::Export | PropertyFlags::Observe | PropertyFlags::Save;
    const PropertyFlags kObserve = PropertyFlags::Readable | PropertyFlags::Writable |
                                   PropertyFlags::Export | PropertyFlags::Observe;

    struct ExpectedProp {
        uint64_t fieldId;
        VariantType type;
        uint64_t exactTypeGuid;
        PropertyFlags flags;
    };
    const ExpectedProp kExpected[kHudBindStatePropertyCount] = {
        {kFieldIdScore, VariantType::Int64, kExactTypeGuidSigned32, kSavedObserve},
        {kFieldIdGold, VariantType::Int64, kExactTypeGuidSigned32, kSavedObserve},
        {kFieldIdClicks, VariantType::Int64, kExactTypeGuidSigned32, kObserve},
        {kFieldIdStatusLabel, VariantType::String, 0u, kObserve},
        {kFieldIdBonusActive, VariantType::Bool, 0u, kObserve},
    };
    for (uint32_t i = 0u; i < kHudBindStatePropertyCount; ++i) {
        const PropertyInfo* p = db.FindProperty(typeId, kExpected[i].fieldId);
        if (p == nullptr || p->variantType != kExpected[i].type ||
            p->exactTypeGuid != kExpected[i].exactTypeGuid || p->flags != kExpected[i].flags) {
            return Result<void>::Failure(Error{ErrorCode::IncompatibleContent, StringView("DATA03.Schema"),
                                               StringView("property contract mismatch"), 12u + i});
        }
    }

    const MethodInfo& claim = info->methods[0];
    int64_t claimDefault = 0;
    if (claim.returnType != VariantType::Int64 || !claim.hasSideEffects || claim.parameters.Size() != 1u ||
        claim.parameters[0].variantType != VariantType::Int64 || !claim.parameters[0].hasDefaultValue ||
        claim.parameters[0].defaultValue.Type() != VariantType::Int64 ||
        !claim.parameters[0].defaultValue.TryGetInt64(claimDefault) ||
        claimDefault != kClaimGoldDefaultAmount) {
        return Result<void>::Failure(Error{ErrorCode::IncompatibleContent, StringView("DATA03.Schema"),
                                           StringView("ClaimGold method contract mismatch"), 20u});
    }
    return Result<void>::Success();
}

// Single source of truth for SPEC-009 DATA-03 UI auto-binding schema.
// Exported via ClassDB::ExportApiSchemaJson() and consumed by tools/binding_generator/generate.py.
[[nodiscard]] inline Result<TypeID> RegisterData03Schema(ClassDB& db, AllocatorContext allocator) noexcept {
    if (allocator.allocate == nullptr || allocator.deallocate == nullptr) {
        return Result<TypeID>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("DATA03.Schema"), StringView("invalid allocator"), 0u});
    }
    if (db.IsFrozen()) {
        return Result<TypeID>::Failure(
            Error{ErrorCode::InvalidState, StringView("DATA03.Schema"), StringView("ClassDB already frozen"), 0u});
    }
    TypeInfo hudType{};
    hudType.typeGuid = kHudBindStateTypeGuid;
    hudType.schemaVersion = kHudBindStateSchemaVersion;
    Result<StringName> typeName = db.InternName(StringView("HudBindState"));
    if (typeName.IsErr()) {
        return Result<TypeID>::Failure(typeName.GetError());
    }
    hudType.name = typeName.Value();
    hudType.size = kHudBindStateSizeBytes;
    hudType.alignment = kHudBindStateAlignmentBytes;
    hudType.isTriviallyRelocatable = true;
    hudType.properties = Array<PropertyInfo>(allocator);
    hudType.methods = Array<MethodInfo>(allocator);
    hudType.signals = Array<SignalInfo>(allocator);
    if (!hudType.properties.Reserve(kHudBindStatePropertyCount)) {
        return Result<TypeID>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("DATA03.Schema"), StringView("property reserve failed"), 0u});
    }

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
        paramAmount.defaultValue = Variant::FromInt64(kClaimGoldDefaultAmount);

        if (!claimMethod.parameters.Reserve(1u) || !claimMethod.parameters.TryPushBack(paramAmount) ||
            !hudType.methods.Reserve(kHudBindStateMethodCount) ||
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
    const Result<void> verified = ValidateData03SchemaIntegrity(db, regType.Value());
    if (verified.IsErr()) {
        return Result<TypeID>::Failure(verified.GetError());
    }
    return regType;
}

} // namespace nova::data03
