#include "registry/schema_evolution.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

namespace nova {

namespace {

constexpr const char* kSource = "Reflection.SchemaEvolution";

[[nodiscard]] Error MakeEvolError(ErrorCode code, const char* message, uint32_t position = 0) noexcept {
    return Error{code, StringView(kSource), StringView(message), position};
}

[[nodiscard]] int CompareView(StringView left, StringView right) noexcept {
    const size_t common = left.Size() < right.Size() ? left.Size() : right.Size();
    for (size_t i = 0; i < common; ++i) {
        const unsigned char a = static_cast<unsigned char>(left[i]);
        const unsigned char b = static_cast<unsigned char>(right[i]);
        if (a != b) {
            return a < b ? -1 : 1;
        }
    }
    if (left.Size() == right.Size()) {
        return 0;
    }
    return left.Size() < right.Size() ? -1 : 1;
}

[[nodiscard]] bool HasFiniteVariantValue(const Variant& value) noexcept {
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

[[nodiscard]] bool DeepCopyVariant(const Variant& source, AllocatorContext allocator, Variant& dest) noexcept {
    if (source.Validate().IsErr()) {
        return false;
    }
    if (source.Type() == VariantType::String) {
        return dest.TrySetString(allocator, source.AsStringView());
    }
    return dest.TryCopyFrom(source).IsOk();
}

[[nodiscard]] bool FloatComponentsEqual(float a, float b) noexcept {
    if (isnan(a) && isnan(b)) {
        return true;
    }
    return a == b;
}

[[nodiscard]] bool VariantsEqual(const Variant& left, const Variant& right) noexcept {
    if (left.Type() != right.Type()) {
        return false;
    }
    switch (left.Type()) {
        case VariantType::Nil:
            return true;
        case VariantType::Bool: {
            bool a = false;
            bool b = false;
            return left.TryGetBool(a) && right.TryGetBool(b) && a == b;
        }
        case VariantType::Int64: {
            int64_t a = 0;
            int64_t b = 0;
            return left.TryGetInt64(a) && right.TryGetInt64(b) && a == b;
        }
        case VariantType::Float64: {
            double a = 0.0;
            double b = 0.0;
            if (!left.TryGetFloat64(a) || !right.TryGetFloat64(b)) {
                return false;
            }
            if (isnan(a) && isnan(b)) {
                return true;
            }
            return a == b;
        }
        case VariantType::Vec2: {
            Vec2 a;
            Vec2 b;
            return left.TryGetVec2(a) && right.TryGetVec2(b) && FloatComponentsEqual(a.x, b.x) &&
                   FloatComponentsEqual(a.y, b.y);
        }
        case VariantType::Vec3: {
            Vec3 a{};
            Vec3 b{};
            return left.TryGetVec3(a) && right.TryGetVec3(b) && FloatComponentsEqual(a.x, b.x) &&
                   FloatComponentsEqual(a.y, b.y) && FloatComponentsEqual(a.z, b.z);
        }
        case VariantType::Vec4: {
            Vec4 a{};
            Vec4 b{};
            return left.TryGetVec4(a) && right.TryGetVec4(b) && FloatComponentsEqual(a.x, b.x) &&
                   FloatComponentsEqual(a.y, b.y) && FloatComponentsEqual(a.z, b.z) && FloatComponentsEqual(a.w, b.w);
        }
        case VariantType::Quat: {
            Quat a{};
            Quat b{};
            return left.TryGetQuat(a) && right.TryGetQuat(b) && FloatComponentsEqual(a.x, b.x) &&
                   FloatComponentsEqual(a.y, b.y) && FloatComponentsEqual(a.z, b.z) && FloatComponentsEqual(a.w, b.w);
        }
        case VariantType::Color: {
            Color a{};
            Color b{};
            return left.TryGetColor(a) && right.TryGetColor(b) && FloatComponentsEqual(a.r, b.r) &&
                   FloatComponentsEqual(a.g, b.g) && FloatComponentsEqual(a.b, b.b) && FloatComponentsEqual(a.a, b.a);
        }
        case VariantType::Rect2: {
            Rect2 a;
            Rect2 b;
            return left.TryGetRect2(a) && right.TryGetRect2(b) &&
                   FloatComponentsEqual(a.position.x, b.position.x) &&
                   FloatComponentsEqual(a.position.y, b.position.y) &&
                   FloatComponentsEqual(a.size.x, b.size.x) && FloatComponentsEqual(a.size.y, b.size.y);
        }
        case VariantType::EntityHandle: {
            ReflectionEntityHandle a{};
            ReflectionEntityHandle b{};
            return left.TryGetEntityHandle(a) && right.TryGetEntityHandle(b) && a == b;
        }
        case VariantType::AssetHandle: {
            AssetHandle a{};
            AssetHandle b{};
            return left.TryGetAssetHandle(a) && right.TryGetAssetHandle(b) && a == b;
        }
        case VariantType::StringName: {
            StringName a;
            StringName b;
            if (!left.TryGetStringName(a) || !right.TryGetStringName(b)) {
                return false;
            }
            if (!a.IsValid() || !b.IsValid()) {
                return a.IsValid() == b.IsValid();
            }
            return a.View() == b.View();
        }
        case VariantType::String:
            return left.AsStringView() == right.AsStringView();
        case VariantType::Callable: {
            CallableRef a{};
            CallableRef b{};
            return left.TryGetCallable(a) && right.TryGetCallable(b) && a.target == b.target &&
                   a.methodId == b.methodId && a.scriptSlot == b.scriptSlot;
        }
        case VariantType::Array:
        case VariantType::Dictionary:
            return false;
    }
    return false;
}

[[nodiscard]] bool LessEnumVal(const EnumValueInfo* left, const EnumValueInfo* right) noexcept {
    if (left->value != right->value) {
        return left->value < right->value;
    }
    return CompareView(left->name.View(), right->name.View()) < 0;
}

[[nodiscard]] bool LessMethodCanon(const MethodInfo* left, const MethodInfo* right) noexcept {
    const int nameOrder = CompareView(left->name.View(), right->name.View());
    if (nameOrder != 0) {
        return nameOrder < 0;
    }
    const size_t common = left->parameters.Size() < right->parameters.Size() ? left->parameters.Size()
                                                                             : right->parameters.Size();
    for (size_t i = 0; i < common; ++i) {
        const int typeOrder = CompareView(VariantTypeName(left->parameters.TryGet(i)->variantType),
                                          VariantTypeName(right->parameters.TryGet(i)->variantType));
        if (typeOrder != 0) {
            return typeOrder < 0;
        }
    }
    if (left->parameters.Size() != right->parameters.Size()) {
        return left->parameters.Size() < right->parameters.Size();
    }
    const int retOrder = CompareView(VariantTypeName(left->returnType), VariantTypeName(right->returnType));
    if (retOrder != 0) {
        return retOrder < 0;
    }
    return left->returnTypeGuid < right->returnTypeGuid;
}

[[nodiscard]] bool LessSignalCanon(const SignalInfo* left, const SignalInfo* right) noexcept {
    return CompareView(left->name.View(), right->name.View()) < 0;
}

[[nodiscard]] bool PushDiffEntry(SchemaDiffReport& report, AllocatorContext allocator, SchemaChangeKind kind,
                                 SchemaChangeSeverity severity, ErrorCode errorCode, TypeGUID ownerGuid,
                                 uint64_t stableFieldId, uint32_t baseVer, uint32_t candVer, VariantType baseType,
                                 VariantType candType, PropertyFlags lostFlags, PropertyFlags addedFlags,
                                 StringView ownerName, StringView memberName, StringView previousName,
                                 const char* reason) noexcept {
    SchemaDiffEntry entry;
    entry.kind = kind;
    entry.severity = severity;
    entry.errorCode = errorCode;
    entry.ownerGuid = ownerGuid;
    entry.stableFieldId = stableFieldId;
    entry.baselineVersion = baseVer;
    entry.candidateVersion = candVer;
    entry.baselineVariantType = baseType;
    entry.candidateVariantType = candType;
    entry.lostFlags = lostFlags;
    entry.addedFlags = addedFlags;
    entry.ownerName = String(allocator);
    entry.memberName = String(allocator);
    entry.previousName = String(allocator);
    entry.reason = String(allocator);

    if (!entry.ownerName.TryAssign(ownerName) || !entry.memberName.TryAssign(memberName) ||
        !entry.previousName.TryAssign(previousName) || !entry.reason.TryAssign(StringView(reason))) {
        return false;
    }
    if (!report.entries.Reserve(report.entries.Size() + 1) || !report.entries.TryPushBack(std::move(entry))) {
        return false;
    }
    switch (severity) {
        case SchemaChangeSeverity::Info:
            ++report.infoCount;
            break;
        case SchemaChangeSeverity::SafeAdditive:
            ++report.additiveCount;
            break;
        case SchemaChangeSeverity::CompatibleWithMigration:
            ++report.migrationCount;
            report.requiresMigration = true;
            break;
        case SchemaChangeSeverity::Breaking:
            ++report.breakingCount;
            report.isCompatible = false;
            break;
    }
    return true;
}

[[nodiscard]] PropertyFlags ComputeLostContractFlags(PropertyFlags baseFlags, PropertyFlags curFlags) noexcept {
    constexpr PropertyFlags kContractMask = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export |
                                            PropertyFlags::Observe | PropertyFlags::Save | PropertyFlags::Replicated |
                                            PropertyFlags::Animatable;
    const uint32_t baseContract = static_cast<uint32_t>(baseFlags & kContractMask);
    const uint32_t curContract = static_cast<uint32_t>(curFlags & kContractMask);
    return static_cast<PropertyFlags>(baseContract & ~curContract);
}

[[nodiscard]] PropertyFlags ComputeAddedContractFlags(PropertyFlags baseFlags, PropertyFlags curFlags) noexcept {
    constexpr PropertyFlags kContractMask = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export |
                                            PropertyFlags::Observe | PropertyFlags::Save | PropertyFlags::Replicated |
                                            PropertyFlags::Animatable;
    const uint32_t baseContract = static_cast<uint32_t>(baseFlags & kContractMask);
    const uint32_t curContract = static_cast<uint32_t>(curFlags & kContractMask);
    return static_cast<PropertyFlags>(curContract & ~baseContract);
}

[[nodiscard]] bool HasPersistedOrExternalContract(PropertyFlags flags) noexcept {
    return HasFlag(flags, PropertyFlags::Save) || HasFlag(flags, PropertyFlags::Observe) ||
           HasFlag(flags, PropertyFlags::Export) || HasFlag(flags, PropertyFlags::Replicated);
}

[[nodiscard]] bool PropertyMatchesNameOrAlias(const PropertyInfo& prop, StringView candidate) noexcept {
    if (candidate.IsEmpty()) {
        return false;
    }
    if (prop.name.IsValid() && prop.name.View() == candidate) {
        return true;
    }
    return prop.evolution.HasAlias(candidate);
}

[[nodiscard]] bool CompareSingleType(const ClassDB& candidate, const TypeInfo& baseType, const TypeInfo& curType,
                                     CompatibilityPolicy policy, SchemaDiffReport& report,
                                     AllocatorContext allocator) noexcept {
    const bool majorBumped = curType.semanticVersion.major > baseType.semanticVersion.major;
    const bool allowMajorBreak = (policy == CompatibilityPolicy::AllowMajorBreaking) && majorBumped;

    // Validate identifier & alias invariants on both schemas fail-closed.
    if (const Result<void> baseCheck = ValidateTypeAliasesAndNames(baseType); baseCheck.IsErr()) {
        const SchemaChangeKind kind =
                (baseCheck.Code() == ErrorCode::CyclicDependency || baseCheck.Code() == ErrorCode::AlreadyExists)
                        ? SchemaChangeKind::PropertyAliasCycle
                        : SchemaChangeKind::PropertyInvalidName;
        if (!PushDiffEntry(report, allocator, kind, SchemaChangeSeverity::Breaking, baseCheck.Code(),
                           baseType.typeGuid, 0, baseType.schemaVersion, curType.schemaVersion, VariantType::Nil,
                           VariantType::Nil, PropertyFlags::None, PropertyFlags::None, baseType.name.View(),
                           StringView(), StringView(), "baseline type failed name/alias invariant validation")) {
            return false;
        }
    }
    if (const Result<void> curCheck = ValidateTypeAliasesAndNames(curType); curCheck.IsErr()) {
        const SchemaChangeKind kind =
                (curCheck.Code() == ErrorCode::CyclicDependency || curCheck.Code() == ErrorCode::AlreadyExists)
                        ? SchemaChangeKind::PropertyAliasCycle
                        : SchemaChangeKind::PropertyInvalidName;
        if (!PushDiffEntry(report, allocator, kind, SchemaChangeSeverity::Breaking, curCheck.Code(),
                           curType.typeGuid, 0, baseType.schemaVersion, curType.schemaVersion, VariantType::Nil,
                           VariantType::Nil, PropertyFlags::None, PropertyFlags::None, curType.name.View(),
                           StringView(), StringView(), "candidate type failed name/alias invariant validation")) {
            return false;
        }
    }

    if (curType.schemaVersion < baseType.schemaVersion) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::SchemaVersionDowngraded, SchemaChangeSeverity::Breaking,
                           ErrorCode::VersionMismatch, baseType.typeGuid, 0, baseType.schemaVersion,
                           curType.schemaVersion, VariantType::Nil, VariantType::Nil, PropertyFlags::None,
                           PropertyFlags::None, baseType.name.View(), StringView(), StringView(),
                           "type schemaVersion downgraded")) {
            return false;
        }
    } else if (curType.schemaVersion > baseType.schemaVersion) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::SchemaVersionUpgraded, SchemaChangeSeverity::Info,
                           ErrorCode::Ok, baseType.typeGuid, 0, baseType.schemaVersion, curType.schemaVersion,
                           VariantType::Nil, VariantType::Nil, PropertyFlags::None, PropertyFlags::None,
                           baseType.name.View(), StringView(), StringView(), "type schemaVersion upgraded")) {
            return false;
        }
    }

    if (curType.semanticVersion < baseType.semanticVersion) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::SemanticVersionDowngraded,
                           SchemaChangeSeverity::Breaking, ErrorCode::VersionMismatch, baseType.typeGuid, 0,
                           baseType.semanticVersion.major, curType.semanticVersion.major, VariantType::Nil,
                           VariantType::Nil, PropertyFlags::None, PropertyFlags::None, baseType.name.View(),
                           StringView(), StringView(), "type semanticVersion downgraded")) {
            return false;
        }
    } else if (curType.semanticVersion > baseType.semanticVersion) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::SemanticVersionUpgraded, SchemaChangeSeverity::Info,
                           ErrorCode::Ok, baseType.typeGuid, 0, baseType.semanticVersion.major,
                           curType.semanticVersion.major, VariantType::Nil, VariantType::Nil, PropertyFlags::None,
                           PropertyFlags::None, baseType.name.View(), StringView(), StringView(),
                           "type semanticVersion upgraded")) {
            return false;
        }
    }

    if (curType.name.View() != baseType.name.View()) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeRenamed, SchemaChangeSeverity::Breaking,
                           ErrorCode::IncompatibleContent, baseType.typeGuid, 0, baseType.schemaVersion,
                           curType.schemaVersion, VariantType::Nil, VariantType::Nil, PropertyFlags::None,
                           PropertyFlags::None, baseType.name.View(), curType.name.View(), baseType.name.View(),
                           "type name changed for existing GUID")) {
            return false;
        }
    }

    // Concrete type layout compatibility (size, alignment, isTriviallyRelocatable).
    if (curType.size != 0 && curType.alignment != 0 && (curType.size % curType.alignment) != 0) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeLayoutChanged, SchemaChangeSeverity::Breaking,
                           ErrorCode::InvalidAlignment, baseType.typeGuid, 0, baseType.schemaVersion,
                           curType.schemaVersion, VariantType::Nil, VariantType::Nil, PropertyFlags::None,
                           PropertyFlags::None, baseType.name.View(), StringView(), StringView(),
                           "candidate type size is not a multiple of alignment")) {
            return false;
        }
    }
    const bool bothHaveSize = (baseType.size != 0 && curType.size != 0);
    const bool bothHaveAlign = (baseType.alignment != 0 && curType.alignment != 0);
    const bool versionUnchanged =
            (curType.schemaVersion == baseType.schemaVersion && curType.semanticVersion == baseType.semanticVersion);
    const char* layoutReason = nullptr;
    bool layoutAlwaysBreaking = false;
    if (bothHaveAlign && curType.alignment != baseType.alignment) {
        layoutReason = "type layout alignment changed for existing GUID";
        layoutAlwaysBreaking = versionUnchanged;
    } else if (bothHaveSize && curType.size < baseType.size) {
        layoutReason = "type layout size shrunk for existing GUID";
        layoutAlwaysBreaking = versionUnchanged;
    } else if (bothHaveSize && versionUnchanged && curType.size != baseType.size) {
        layoutReason = "type layout size changed without schema version bump";
        layoutAlwaysBreaking = true;
    } else if (bothHaveSize && baseType.isTriviallyRelocatable && !curType.isTriviallyRelocatable) {
        layoutReason = "type lost trivial relocatability for existing GUID";
        layoutAlwaysBreaking = versionUnchanged;
    } else if (bothHaveSize && versionUnchanged && curType.isTriviallyRelocatable != baseType.isTriviallyRelocatable) {
        layoutReason = "type trivial relocatability changed without schema version bump";
        layoutAlwaysBreaking = true;
    }
    if (layoutReason != nullptr) {
        const bool permitWithMigration = !layoutAlwaysBreaking && allowMajorBreak;
        const SchemaChangeSeverity sev =
                permitWithMigration ? SchemaChangeSeverity::CompatibleWithMigration : SchemaChangeSeverity::Breaking;
        const ErrorCode code = permitWithMigration ? ErrorCode::Ok : ErrorCode::IncompatibleContent;
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeLayoutChanged, sev, code, baseType.typeGuid, 0,
                           baseType.schemaVersion, curType.schemaVersion, VariantType::Nil, VariantType::Nil,
                           PropertyFlags::None, PropertyFlags::None, baseType.name.View(), StringView(), StringView(),
                           layoutReason)) {
            return false;
        }
    }

    // Baseline properties in ascending stableFieldId order.
    uint64_t prevFieldId = 0;
    for (size_t pStep = 0; pStep < baseType.properties.Size(); ++pStep) {
        const PropertyInfo* baseProp = nullptr;
        for (size_t i = 0; i < baseType.properties.Size(); ++i) {
            const PropertyInfo* cand = baseType.properties.TryGet(i);
            if (cand->stableFieldId > prevFieldId &&
                (baseProp == nullptr || cand->stableFieldId < baseProp->stableFieldId)) {
                baseProp = cand;
            }
        }
        if (baseProp == nullptr) {
            break;
        }
        prevFieldId = baseProp->stableFieldId;

        const PropertyInfo* curProp = candidate.FindProperty(curType.typeId, baseProp->stableFieldId);
        if (curProp == nullptr) {
            if (candidate.IsTombstoneFieldId(curType.typeId, baseProp->stableFieldId)) {
                const bool retiredAllowed = allowMajorBreak || !HasPersistedOrExternalContract(baseProp->flags);
                const SchemaChangeSeverity sev =
                        retiredAllowed ? SchemaChangeSeverity::CompatibleWithMigration : SchemaChangeSeverity::Breaking;
                const ErrorCode code = retiredAllowed ? ErrorCode::Ok : ErrorCode::IncompatibleContent;
                const char* msg = retiredAllowed ? "property retired with tombstone"
                                                 : "persisted/contract property retired with tombstone without major bump";
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyRetiredWithTombstone, sev, code,
                                   baseType.typeGuid, baseProp->stableFieldId, baseType.schemaVersion,
                                   curType.schemaVersion, baseProp->variantType, VariantType::Nil, baseProp->flags,
                                   PropertyFlags::None, baseType.name.View(), baseProp->name.View(), StringView(),
                                   msg)) {
                    return false;
                }
            } else {
                // Removing a field without adding its stableFieldId to tombstoneFieldIds is ALWAYS breaking.
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyRemovedWithoutTombstone,
                                   SchemaChangeSeverity::Breaking, ErrorCode::IncompatibleContent, baseType.typeGuid,
                                   baseProp->stableFieldId, baseType.schemaVersion, curType.schemaVersion,
                                   baseProp->variantType, VariantType::Nil, baseProp->flags, PropertyFlags::None,
                                   baseType.name.View(), baseProp->name.View(), StringView(),
                                   "property removed without recording tombstoneFieldId")) {
                    return false;
                }
            }
            continue;
        }

        // Rename & alias check.
        if (curProp->name.View() != baseProp->name.View()) {
            const bool hasAlias = curProp->evolution.HasAlias(baseProp->name.View());
            if (hasAlias) {
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyRenamedWithAlias,
                                   SchemaChangeSeverity::SafeAdditive, ErrorCode::Ok, baseType.typeGuid,
                                   baseProp->stableFieldId, baseType.schemaVersion, curType.schemaVersion,
                                   baseProp->variantType, curProp->variantType, PropertyFlags::None,
                                   PropertyFlags::None, baseType.name.View(), curProp->name.View(),
                                   baseProp->name.View(), "property renamed with legacy alias preserved")) {
                    return false;
                }
            } else {
                const bool strictAlias = (policy == CompatibilityPolicy::StrictAliasRequired);
                const SchemaChangeSeverity sev =
                        strictAlias ? SchemaChangeSeverity::Breaking : SchemaChangeSeverity::CompatibleWithMigration;
                const ErrorCode code = strictAlias ? ErrorCode::IncompatibleContent : ErrorCode::Ok;
                const char* msg = strictAlias ? "property renamed without preserving previous name as alias"
                                              : "property renamed keeping stableFieldId (no alias recorded)";
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyRenamedWithoutAlias, sev, code,
                                   baseType.typeGuid, baseProp->stableFieldId, baseType.schemaVersion,
                                   curType.schemaVersion, baseProp->variantType, curProp->variantType,
                                   PropertyFlags::None, PropertyFlags::None, baseType.name.View(), curProp->name.View(),
                                   baseProp->name.View(), msg)) {
                    return false;
                }
            }
        }

        // Type & exactTypeGuid check.
        if (curProp->variantType != baseProp->variantType || curProp->exactTypeGuid != baseProp->exactTypeGuid) {
            const bool narrowed = IsNarrowingPropertyTypeChange(baseProp->variantType, baseProp->exactTypeGuid,
                                                                curProp->variantType, curProp->exactTypeGuid);
            const SchemaChangeKind kind =
                    narrowed ? SchemaChangeKind::PropertyTypeNarrowed : SchemaChangeKind::PropertyTypeChanged;
            const SchemaChangeSeverity sev =
                    allowMajorBreak ? SchemaChangeSeverity::CompatibleWithMigration : SchemaChangeSeverity::Breaking;
            const ErrorCode code = allowMajorBreak ? ErrorCode::Ok : ErrorCode::IncompatibleContent;
            const char* msg = narrowed ? "property type narrowed for existing stableFieldId"
                                       : "property type or exactTypeGuid changed for existing stableFieldId";
            if (!PushDiffEntry(report, allocator, kind, sev, code, baseType.typeGuid, baseProp->stableFieldId,
                               baseType.schemaVersion, curType.schemaVersion, baseProp->variantType,
                               curProp->variantType, PropertyFlags::None, PropertyFlags::None, baseType.name.View(),
                               curProp->name.View(), StringView(), msg)) {
                return false;
            }
        }

        // Permission / capability flags check.
        const PropertyFlags lost = ComputeLostContractFlags(baseProp->flags, curProp->flags);
        if (lost != PropertyFlags::None) {
            const SchemaChangeSeverity sev =
                    allowMajorBreak ? SchemaChangeSeverity::CompatibleWithMigration : SchemaChangeSeverity::Breaking;
            const ErrorCode code = allowMajorBreak ? ErrorCode::Ok : ErrorCode::IncompatibleContent;
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyPermissionDowngraded, sev, code,
                               baseType.typeGuid, baseProp->stableFieldId, baseType.schemaVersion,
                               curType.schemaVersion, baseProp->variantType, curProp->variantType, lost,
                               PropertyFlags::None, baseType.name.View(), curProp->name.View(), StringView(),
                               "property permission/contract flags downgraded")) {
                return false;
            }
        }
        const PropertyFlags added = ComputeAddedContractFlags(baseProp->flags, curProp->flags);
        if (added != PropertyFlags::None) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyPermissionWidened,
                               SchemaChangeSeverity::SafeAdditive, ErrorCode::Ok, baseType.typeGuid,
                               baseProp->stableFieldId, baseType.schemaVersion, curType.schemaVersion,
                               baseProp->variantType, curProp->variantType, PropertyFlags::None, added,
                               baseType.name.View(), curProp->name.View(), StringView(),
                               "property permission/contract flags widened")) {
                return false;
            }
        }

        // Deprecation transition.
        if (!baseProp->evolution.isDeprecated && curProp->evolution.isDeprecated) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyDeprecated,
                               SchemaChangeSeverity::SafeAdditive, ErrorCode::Ok, baseType.typeGuid,
                               baseProp->stableFieldId, baseType.schemaVersion, curType.schemaVersion,
                               baseProp->variantType, curProp->variantType, PropertyFlags::None, PropertyFlags::None,
                               baseType.name.View(), curProp->name.View(), StringView(),
                               "property marked deprecated")) {
                return false;
            }
        }

        // Default value change (informational when type stayed identical).
        if (curProp->variantType == baseProp->variantType && !VariantsEqual(baseProp->defaultValue, curProp->defaultValue)) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyDefaultChanged, SchemaChangeSeverity::Info,
                               ErrorCode::Ok, baseType.typeGuid, baseProp->stableFieldId, baseType.schemaVersion,
                               curType.schemaVersion, baseProp->variantType, curProp->variantType, PropertyFlags::None,
                               PropertyFlags::None, baseType.name.View(), curProp->name.View(), StringView(),
                               "property default value changed")) {
                return false;
            }
        }
    }

    // Cross-field rename/alias cycle & hijack guard across baseline -> candidate (ALWAYS breaking).
    // Rejects swaps (A->B, B->A), multi-hop cycles (A->B->C->A), or any candidate property
    // claiming a canonical name or alias that belonged to a different stableFieldId in baseline.
    uint64_t prevCycleBaseId = 0;
    for (size_t bStep = 0; bStep < baseType.properties.Size(); ++bStep) {
        const PropertyInfo* baseProp = nullptr;
        for (size_t i = 0; i < baseType.properties.Size(); ++i) {
            const PropertyInfo* cand = baseType.properties.TryGet(i);
            if (cand->stableFieldId > prevCycleBaseId &&
                (baseProp == nullptr || cand->stableFieldId < baseProp->stableFieldId)) {
                baseProp = cand;
            }
        }
        if (baseProp == nullptr) {
            break;
        }
        prevCycleBaseId = baseProp->stableFieldId;

        for (size_t ci = 0; ci < curType.properties.Size(); ++ci) {
            const PropertyInfo* curProp = curType.properties.TryGet(ci);
            if (curProp->stableFieldId == baseProp->stableFieldId) {
                continue;
            }
            bool conflict = PropertyMatchesNameOrAlias(*curProp, baseProp->name.View());
            StringView conflictingName = baseProp->name.View();
            for (uint32_t a = 0; !conflict && a < baseProp->evolution.aliasCount; ++a) {
                const StringView baseAlias = baseProp->evolution.aliases[a].View();
                if (PropertyMatchesNameOrAlias(*curProp, baseAlias)) {
                    conflict = true;
                    conflictingName = baseAlias;
                }
            }
            if (conflict) {
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyAliasCycle,
                                   SchemaChangeSeverity::Breaking, ErrorCode::CyclicDependency, baseType.typeGuid,
                                   curProp->stableFieldId, baseType.schemaVersion, curType.schemaVersion,
                                   baseProp->variantType, curProp->variantType, PropertyFlags::None,
                                   PropertyFlags::None, baseType.name.View(), curProp->name.View(), conflictingName,
                                   "cross-field alias/rename cycle or collision with different baseline stableFieldId")) {
                    return false;
                }
            }
        }
    }

    // Newly added candidate properties in ascending stableFieldId order.
    uint64_t prevAddedFieldId = 0;
    for (size_t pStep = 0; pStep < curType.properties.Size(); ++pStep) {
        const PropertyInfo* curProp = nullptr;
        for (size_t i = 0; i < curType.properties.Size(); ++i) {
            const PropertyInfo* cand = curType.properties.TryGet(i);
            if (cand->stableFieldId > prevAddedFieldId &&
                (curProp == nullptr || cand->stableFieldId < curProp->stableFieldId)) {
                curProp = cand;
            }
        }
        if (curProp == nullptr) {
            break;
        }
        prevAddedFieldId = curProp->stableFieldId;

        bool existedInBase = false;
        for (size_t i = 0; i < baseType.properties.Size(); ++i) {
            if (baseType.properties.TryGet(i)->stableFieldId == curProp->stableFieldId) {
                existedInBase = true;
                break;
            }
        }
        if (existedInBase) {
            continue;
        }
        bool wasTombstonedInBase = false;
        for (size_t i = 0; i < baseType.tombstoneFieldIds.Size(); ++i) {
            if (*baseType.tombstoneFieldIds.TryGet(i) == curProp->stableFieldId) {
                wasTombstonedInBase = true;
                break;
            }
        }
        if (wasTombstonedInBase) {
            // Reported in tombstone section below so it isn't double-counted as safe additive.
            continue;
        }
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::PropertyAdded, SchemaChangeSeverity::SafeAdditive,
                           ErrorCode::Ok, baseType.typeGuid, curProp->stableFieldId, baseType.schemaVersion,
                           curType.schemaVersion, VariantType::Nil, curProp->variantType, PropertyFlags::None,
                           curProp->flags, baseType.name.View(), curProp->name.View(), StringView(),
                           "optional property added with default hydration")) {
            return false;
        }
    }

    // Baseline tombstones: ALWAYS forbidden to reuse or drop, even on major version bumps.
    uint64_t prevTombId = 0;
    for (size_t tbStep = 0; tbStep < baseType.tombstoneFieldIds.Size(); ++tbStep) {
        uint64_t tombId = 0;
        for (size_t i = 0; i < baseType.tombstoneFieldIds.Size(); ++i) {
            const uint64_t cand = *baseType.tombstoneFieldIds.TryGet(i);
            if (cand > prevTombId && (tombId == 0 || cand < tombId)) {
                tombId = cand;
            }
        }
        if (tombId == 0) {
            break;
        }
        prevTombId = tombId;

        if (const PropertyInfo* reused = candidate.FindProperty(curType.typeId, tombId); reused != nullptr) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::TombstoneReused, SchemaChangeSeverity::Breaking,
                               ErrorCode::IncompatibleContent, baseType.typeGuid, tombId, baseType.schemaVersion,
                               curType.schemaVersion, VariantType::Nil, reused->variantType, PropertyFlags::None,
                               PropertyFlags::None, baseType.name.View(), reused->name.View(), StringView(),
                               "baseline tombstoned stableFieldId reused by active property")) {
                return false;
            }
        } else if (!candidate.IsTombstoneFieldId(curType.typeId, tombId)) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::TombstoneDropped, SchemaChangeSeverity::Breaking,
                               ErrorCode::IncompatibleContent, baseType.typeGuid, tombId, baseType.schemaVersion,
                               curType.schemaVersion, VariantType::Nil, VariantType::Nil, PropertyFlags::None,
                               PropertyFlags::None, baseType.name.View(), StringView(), StringView(),
                               "baseline tombstoned stableFieldId dropped")) {
                return false;
            }
        }
    }

    // Newly added tombstones that were not previously tombstoned or active properties.
    uint64_t prevNewTomb = 0;
    for (size_t tbStep = 0; tbStep < curType.tombstoneFieldIds.Size(); ++tbStep) {
        uint64_t tombId = 0;
        for (size_t i = 0; i < curType.tombstoneFieldIds.Size(); ++i) {
            const uint64_t cand = *curType.tombstoneFieldIds.TryGet(i);
            if (cand > prevNewTomb && (tombId == 0 || cand < tombId)) {
                tombId = cand;
            }
        }
        if (tombId == 0) {
            break;
        }
        prevNewTomb = tombId;

        bool wasInBase = false;
        for (size_t i = 0; i < baseType.tombstoneFieldIds.Size(); ++i) {
            if (*baseType.tombstoneFieldIds.TryGet(i) == tombId) {
                wasInBase = true;
                break;
            }
        }
        for (size_t i = 0; !wasInBase && i < baseType.properties.Size(); ++i) {
            if (baseType.properties.TryGet(i)->stableFieldId == tombId) {
                wasInBase = true;
                break;
            }
        }
        if (!wasInBase) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::TombstoneAdded, SchemaChangeSeverity::SafeAdditive,
                               ErrorCode::Ok, baseType.typeGuid, tombId, baseType.schemaVersion, curType.schemaVersion,
                               VariantType::Nil, VariantType::Nil, PropertyFlags::None, PropertyFlags::None,
                               baseType.name.View(), StringView(), StringView(), "tombstoneFieldId reserved")) {
                return false;
            }
        }
    }

    // Methods compatibility.
    const MethodInfo* prevMethod = nullptr;
    for (size_t mStep = 0; mStep < baseType.methods.Size(); ++mStep) {
        const MethodInfo* baseMethod = nullptr;
        for (size_t i = 0; i < baseType.methods.Size(); ++i) {
            const MethodInfo* cand = baseType.methods.TryGet(i);
            if (prevMethod != nullptr && !LessMethodCanon(prevMethod, cand)) {
                continue;
            }
            if (baseMethod == nullptr || LessMethodCanon(cand, baseMethod)) {
                baseMethod = cand;
            }
        }
        if (baseMethod == nullptr) {
            break;
        }
        prevMethod = baseMethod;

        bool foundCompatible = false;
        for (size_t cm = 0; cm < curType.methods.Size(); ++cm) {
            const MethodInfo* curMethod = curType.methods.TryGet(cm);
            if (curMethod->name.View() != baseMethod->name.View() ||
                curMethod->returnType != baseMethod->returnType ||
                curMethod->returnTypeGuid != baseMethod->returnTypeGuid) {
                continue;
            }
            if (curMethod->parameters.Size() < baseMethod->parameters.Size()) {
                continue;
            }
            bool paramsOk = true;
            for (size_t pi = 0; pi < baseMethod->parameters.Size(); ++pi) {
                const ParameterInfo* bp = baseMethod->parameters.TryGet(pi);
                const ParameterInfo* cp = curMethod->parameters.TryGet(pi);
                if (cp->variantType != bp->variantType || cp->exactTypeGuid != bp->exactTypeGuid ||
                    cp->enumTypeGuid != bp->enumTypeGuid || cp->isMutableRef != bp->isMutableRef ||
                    (bp->hasDefaultValue && !cp->hasDefaultValue)) {
                    paramsOk = false;
                    break;
                }
            }
            for (size_t pi = baseMethod->parameters.Size(); paramsOk && pi < curMethod->parameters.Size(); ++pi) {
                if (!curMethod->parameters.TryGet(pi)->hasDefaultValue) {
                    paramsOk = false;
                    break;
                }
            }
            if (paramsOk) {
                foundCompatible = true;
                break;
            }
        }
        if (!foundCompatible) {
            const SchemaChangeSeverity sev =
                    allowMajorBreak ? SchemaChangeSeverity::CompatibleWithMigration : SchemaChangeSeverity::Breaking;
            const ErrorCode code = allowMajorBreak ? ErrorCode::Ok : ErrorCode::IncompatibleContent;
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::MethodIncompatible, sev, code, baseType.typeGuid, 0,
                               baseType.schemaVersion, curType.schemaVersion, VariantType::Nil, VariantType::Nil,
                               PropertyFlags::None, PropertyFlags::None, baseType.name.View(), baseMethod->name.View(),
                               StringView(), "baseline method removed or signature broken")) {
                return false;
            }
        }
    }

    // Signals compatibility.
    const SignalInfo* prevSig = nullptr;
    for (size_t sStep = 0; sStep < baseType.signals.Size(); ++sStep) {
        const SignalInfo* baseSig = nullptr;
        for (size_t i = 0; i < baseType.signals.Size(); ++i) {
            const SignalInfo* cand = baseType.signals.TryGet(i);
            if (prevSig != nullptr && !LessSignalCanon(prevSig, cand)) {
                continue;
            }
            if (baseSig == nullptr || LessSignalCanon(cand, baseSig)) {
                baseSig = cand;
            }
        }
        if (baseSig == nullptr) {
            break;
        }
        prevSig = baseSig;

        bool foundSig = false;
        for (size_t cs = 0; cs < curType.signals.Size(); ++cs) {
            const SignalInfo* curSig = curType.signals.TryGet(cs);
            if (curSig->name.View() != baseSig->name.View() ||
                curSig->payloadFields.Size() < baseSig->payloadFields.Size()) {
                continue;
            }
            bool fieldsOk = true;
            for (size_t fi = 0; fi < baseSig->payloadFields.Size(); ++fi) {
                const ParameterInfo* bf = baseSig->payloadFields.TryGet(fi);
                const ParameterInfo* cf = curSig->payloadFields.TryGet(fi);
                if (cf->variantType != bf->variantType || cf->exactTypeGuid != bf->exactTypeGuid ||
                    cf->enumTypeGuid != bf->enumTypeGuid) {
                    fieldsOk = false;
                    break;
                }
            }
            if (fieldsOk) {
                foundSig = true;
                break;
            }
        }
        if (!foundSig) {
            const SchemaChangeSeverity sev =
                    allowMajorBreak ? SchemaChangeSeverity::CompatibleWithMigration : SchemaChangeSeverity::Breaking;
            const ErrorCode code = allowMajorBreak ? ErrorCode::Ok : ErrorCode::IncompatibleContent;
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::SignalIncompatible, sev, code, baseType.typeGuid, 0,
                               baseType.schemaVersion, curType.schemaVersion, VariantType::Nil, VariantType::Nil,
                               PropertyFlags::None, PropertyFlags::None, baseType.name.View(), baseSig->name.View(),
                               StringView(), "baseline signal removed or payload broken")) {
                return false;
            }
        }
    }

    return true;
}

void AppendQuotedJson(String& out, StringView text, bool& ok) noexcept {
    if (!ok) {
        return;
    }
    if (!out.TryAppend(StringView("\""))) {
        ok = false;
        return;
    }
    for (size_t i = 0; i < text.Size(); ++i) {
        const unsigned char byte = static_cast<unsigned char>(text[i]);
        switch (byte) {
            case '"': ok = ok && out.TryAppend(StringView("\\\"")); break;
            case '\\': ok = ok && out.TryAppend(StringView("\\\\")); break;
            case '\b': ok = ok && out.TryAppend(StringView("\\b")); break;
            case '\f': ok = ok && out.TryAppend(StringView("\\f")); break;
            case '\n': ok = ok && out.TryAppend(StringView("\\n")); break;
            case '\r': ok = ok && out.TryAppend(StringView("\\r")); break;
            case '\t': ok = ok && out.TryAppend(StringView("\\t")); break;
            default:
                if (byte < 0x20u) {
                    char esc[8];
                    snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned int>(byte));
                    ok = ok && out.TryAppend(StringView(esc));
                } else {
                    const char ch = static_cast<char>(byte);
                    ok = ok && out.TryAppend(StringView(&ch, 1));
                }
                break;
        }
    }
    ok = ok && out.TryAppend(StringView("\""));
}

void AppendUIntJson(String& out, uint64_t value, bool& ok) noexcept {
    if (!ok) {
        return;
    }
    char buf[32];
    const int n = snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(value));
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf)) {
        ok = false;
        return;
    }
    ok = out.TryAppend(StringView(buf, static_cast<size_t>(n)));
}

void AppendFlagsArrayJson(String& out, PropertyFlags flags, bool& ok) noexcept {
    struct Entry {
        PropertyFlags flag;
        const char* name;
    };
    static constexpr Entry kFlags[] = {
        {PropertyFlags::Readable, "Readable"},     {PropertyFlags::Writable, "Writable"},
        {PropertyFlags::Export, "Export"},         {PropertyFlags::Observe, "Observe"},
        {PropertyFlags::Transient, "Transient"},   {PropertyFlags::Save, "Save"},
        {PropertyFlags::Replicated, "Replicated"}, {PropertyFlags::Animatable, "Animatable"},
    };
    ok = ok && out.TryAppend(StringView("["));
    bool first = true;
    for (size_t i = 0; i < sizeof(kFlags) / sizeof(kFlags[0]); ++i) {
        if (!HasFlag(flags, kFlags[i].flag)) {
            continue;
        }
        if (!first) {
            ok = ok && out.TryAppend(StringView(", "));
        }
        AppendQuotedJson(out, StringView(kFlags[i].name), ok);
        first = false;
    }
    ok = ok && out.TryAppend(StringView("]"));
}

[[nodiscard]] Result<void> ValidateValueForProperty(const ClassDB& targetDb, const PropertyInfo& prop,
                                                    const Variant& value, const MigrationOptions& options) noexcept {
    if (value.Validate().IsErr()) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "invalid Variant payload"));
    }
    if (value.Type() != prop.variantType) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::IncompatibleContent, "property value type mismatch"));
    }
    if (!HasFiniteVariantValue(value)) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "non-finite numeric value rejected"));
    }
    if (options.validateHintBounds && prop.hint.minValue < prop.hint.maxValue) {
        if (prop.variantType == VariantType::Int64) {
            int64_t v = 0;
            if (value.TryGetInt64(v)) {
                const double dv = static_cast<double>(v);
                if (dv < static_cast<double>(prop.hint.minValue) || dv > static_cast<double>(prop.hint.maxValue)) {
                    return Result<void>::Failure(
                            MakeEvolError(ErrorCode::InvalidArgument, "integer value outside property hint bounds"));
                }
            }
        } else if (prop.variantType == VariantType::Float64) {
            double v = 0.0;
            if (value.TryGetFloat64(v)) {
                if (v < static_cast<double>(prop.hint.minValue) || v > static_cast<double>(prop.hint.maxValue)) {
                    return Result<void>::Failure(
                            MakeEvolError(ErrorCode::InvalidArgument, "float value outside property hint bounds"));
                }
            }
        }
    }
    if (options.validateEnumValues && prop.variantType == VariantType::Int64 &&
        prop.exactTypeGuid != kInvalidTypeGuid) {
        const EnumInfo* enumInfo = targetDb.FindEnumByGuid(prop.exactTypeGuid);
        if (enumInfo != nullptr) {
            int64_t v = 0;
            if (!value.TryGetInt64(v)) {
                return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "enum value must be Int64"));
            }
            bool matched = false;
            for (size_t i = 0; i < enumInfo->values.Size(); ++i) {
                if (enumInfo->values.TryGet(i)->value == v) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidArgument, "value is not a registered enum member"));
            }
        }
    }
    return Result<void>::Success();
}

} // namespace

Result<void> ValidateSchemaEvolutionName(StringView name) noexcept {
    if (name.IsEmpty() || name.Data() == nullptr) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "schema identifier name is empty"));
    }
    if (name.Size() > kMaxSchemaFieldNameLength) {
        return Result<void>::Failure(
                MakeEvolError(ErrorCode::OutOfCapacity, "schema identifier name exceeds kMaxSchemaFieldNameLength"));
    }
    for (size_t i = 0; i < name.Size(); ++i) {
        const unsigned char byte = static_cast<unsigned char>(name[i]);
        if (byte < 0x20u || byte == 0x7Fu) {
            return Result<void>::Failure(
                    MakeEvolError(ErrorCode::InvalidEncoding, "schema identifier contains control or NUL byte",
                                  static_cast<uint32_t>(i)));
        }
    }
    return Result<void>::Success();
}

Result<void> ValidateTypeAliasesAndNames(const TypeInfo& type) noexcept {
    if (!type.name.IsValid()) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "type name is invalid"));
    }
    if (const Result<void> nameCheck = ValidateSchemaEvolutionName(type.name.View()); nameCheck.IsErr()) {
        return nameCheck;
    }
    for (size_t i = 0; i < type.properties.Size(); ++i) {
        const PropertyInfo& prop = *type.properties.TryGet(i);
        if (!prop.name.IsValid()) {
            return Result<void>::Failure(
                    MakeEvolError(ErrorCode::InvalidArgument, "property name is invalid", static_cast<uint32_t>(i)));
        }
        if (const Result<void> propNameCheck = ValidateSchemaEvolutionName(prop.name.View()); propNameCheck.IsErr()) {
            return propNameCheck;
        }
        if (prop.evolution.aliasCount > kMaxPropertyAliases) {
            return Result<void>::Failure(
                    MakeEvolError(ErrorCode::OutOfCapacity, "property alias count exceeds kMaxPropertyAliases",
                                  static_cast<uint32_t>(i)));
        }
        for (uint32_t a = 0; a < prop.evolution.aliasCount; ++a) {
            const StringName& alias = prop.evolution.aliases[a];
            if (!alias.IsValid()) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidArgument, "property alias is invalid", static_cast<uint32_t>(i)));
            }
            if (const Result<void> aliasCheck = ValidateSchemaEvolutionName(alias.View()); aliasCheck.IsErr()) {
                return aliasCheck;
            }
            if (alias.View() == prop.name.View()) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidArgument, "property self-alias rejected",
                                      static_cast<uint32_t>(i)));
            }
            for (uint32_t prevA = 0; prevA < a; ++prevA) {
                if (prop.evolution.aliases[prevA].View() == alias.View()) {
                    return Result<void>::Failure(
                            MakeEvolError(ErrorCode::AlreadyExists, "duplicate alias within property",
                                          static_cast<uint32_t>(i)));
                }
            }
        }
        for (size_t j = 0; j < i; ++j) {
            const PropertyInfo& prev = *type.properties.TryGet(j);
            if (prev.name.IsValid() && prev.name.View() == prop.name.View()) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::AlreadyExists, "duplicate property name within type",
                                      static_cast<uint32_t>(i)));
            }
            for (uint32_t a = 0; a < prop.evolution.aliasCount; ++a) {
                const StringView aliasView = prop.evolution.aliases[a].View();
                if (prev.name.IsValid() && prev.name.View() == aliasView) {
                    return Result<void>::Failure(
                            MakeEvolError(ErrorCode::CyclicDependency,
                                          "property alias collides with another property's canonical name",
                                          static_cast<uint32_t>(i)));
                }
                for (uint32_t pa = 0; pa < prev.evolution.aliasCount; ++pa) {
                    if (prev.evolution.aliases[pa].View() == aliasView) {
                        return Result<void>::Failure(
                                MakeEvolError(ErrorCode::AlreadyExists, "duplicate alias across properties",
                                              static_cast<uint32_t>(i)));
                    }
                }
            }
            for (uint32_t pa = 0; pa < prev.evolution.aliasCount; ++pa) {
                if (prev.evolution.aliases[pa].View() == prop.name.View()) {
                    return Result<void>::Failure(
                            MakeEvolError(ErrorCode::CyclicDependency,
                                          "property canonical name collides with another property's alias",
                                          static_cast<uint32_t>(i)));
                }
            }
        }
    }
    return Result<void>::Success();
}

Result<void> ImportSchemaForEvolution(ClassDB& targetDb, StringView json) noexcept {
    if (targetDb.IsFrozen()) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidState, "target ClassDB is frozen"));
    }
    if (!targetDb.Allocator().IsValid()) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "target ClassDB has no allocator"));
    }
    if (json.IsEmpty() || json.Data() == nullptr) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "schema JSON is empty"));
    }
    if (json.Size() > kMaxSchemaJsonBytes) {
        return Result<void>::Failure(
                MakeEvolError(ErrorCode::OutOfCapacity, "schema JSON exceeds kMaxSchemaJsonBytes"));
    }
    bool inString = false;
    bool escape = false;
    int32_t braceDepth = 0;
    int32_t bracketDepth = 0;
    for (size_t i = 0; i < json.Size(); ++i) {
        const unsigned char byte = static_cast<unsigned char>(json[i]);
        if (byte == 0u) {
            return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidEncoding,
                                                       "embedded NUL byte in schema JSON", static_cast<uint32_t>(i)));
        }
        if (inString) {
            if (escape) {
                escape = false;
            } else if (byte == '\\') {
                escape = true;
            } else if (byte == '"') {
                inString = false;
            } else if (byte < 0x20u) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidEncoding, "unescaped control byte in JSON string",
                                      static_cast<uint32_t>(i)));
            }
            continue;
        }
        if (byte == '"') {
            inString = true;
        } else if (byte == '{') {
            ++braceDepth;
        } else if (byte == '}') {
            --braceDepth;
            if (braceDepth < 0) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidEncoding, "unmatched closing brace in schema JSON",
                                      static_cast<uint32_t>(i)));
            }
        } else if (byte == '[') {
            ++bracketDepth;
        } else if (byte == ']') {
            --bracketDepth;
            if (bracketDepth < 0) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidEncoding, "unmatched closing bracket in schema JSON",
                                      static_cast<uint32_t>(i)));
            }
        }
    }
    if (inString || escape || braceDepth != 0 || bracketDepth != 0) {
        return Result<void>::Failure(
                MakeEvolError(ErrorCode::InvalidEncoding, "truncated or unbalanced schema JSON",
                              static_cast<uint32_t>(json.Size() <= UINT32_MAX ? json.Size() : UINT32_MAX)));
    }

    ClassDB staged(targetDb.Allocator());
    const Result<void> stagedImport = staged.ImportApiSchemaJson(json);
    if (stagedImport.IsErr()) {
        return stagedImport;
    }

    for (size_t i = 0; i < staged.EnumCount(); ++i) {
        const EnumInfo* e = staged.EnumAt(i);
        if (e == nullptr || !e->name.IsValid()) {
            return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "imported enum name is invalid"));
        }
        if (const Result<void> enumNameCheck = ValidateSchemaEvolutionName(e->name.View()); enumNameCheck.IsErr()) {
            return enumNameCheck;
        }
        for (size_t v = 0; v < e->values.Size(); ++v) {
            const EnumValueInfo* val = e->values.TryGet(v);
            if (val == nullptr || !val->name.IsValid()) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidArgument, "imported enum value name is invalid"));
            }
            if (const Result<void> valNameCheck = ValidateSchemaEvolutionName(val->name.View()); valNameCheck.IsErr()) {
                return valNameCheck;
            }
        }
    }

    for (size_t i = 0; i < staged.TypeCount(); ++i) {
        const TypeInfo* t = staged.TypeAt(i);
        if (t == nullptr) {
            return Result<void>::Failure(MakeEvolError(ErrorCode::InternalError, "staged type missing"));
        }
        if (const Result<void> typeCheck = ValidateTypeAliasesAndNames(*t); typeCheck.IsErr()) {
            return typeCheck;
        }
    }

    return targetDb.ImportApiSchemaJson(json);
}

Result<SchemaDiffReport> CompareSchemas(const ClassDB& baseline, const ClassDB& candidate, CompatibilityPolicy policy,
                                        AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "invalid allocator"));
    }
    if (!IsKnownCompatibilityPolicy(policy)) {
        return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "unknown compatibilityPolicy"));
    }

    SchemaDiffReport report;
    report.policy = policy;
    report.entries = Array<SchemaDiffEntry>(allocator);

    // 1. Baseline enums in canonical ascending enumGuid order.
    uint64_t prevEnumGuid = 0;
    for (size_t eStep = 0; eStep < baseline.EnumCount(); ++eStep) {
        const EnumInfo* baseEnum = nullptr;
        for (size_t i = 0; i < baseline.EnumCount(); ++i) {
            const EnumInfo* cand = baseline.EnumAt(i);
            if (cand->enumGuid > prevEnumGuid && (baseEnum == nullptr || cand->enumGuid < baseEnum->enumGuid)) {
                baseEnum = cand;
            }
        }
        if (baseEnum == nullptr) {
            break;
        }
        prevEnumGuid = baseEnum->enumGuid;

        const EnumInfo* curEnum = candidate.FindEnumByGuid(baseEnum->enumGuid);
        if (curEnum == nullptr) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::EnumRemoved, SchemaChangeSeverity::Breaking,
                               ErrorCode::IncompatibleContent, baseEnum->enumGuid, 0, 0, 0, VariantType::Nil,
                               VariantType::Nil, PropertyFlags::None, PropertyFlags::None, baseEnum->name.View(),
                               StringView(), StringView(), "baseline enum GUID removed")) {
                return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
            }
            continue;
        }
        if (curEnum->name.View() != baseEnum->name.View()) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::EnumRenamed, SchemaChangeSeverity::Breaking,
                               ErrorCode::IncompatibleContent, baseEnum->enumGuid, 0, 0, 0, VariantType::Nil,
                               VariantType::Nil, PropertyFlags::None, PropertyFlags::None, baseEnum->name.View(),
                               curEnum->name.View(), baseEnum->name.View(), "enum name changed for existing GUID")) {
                return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
            }
        }
        const EnumValueInfo* prevVal = nullptr;
        for (size_t vStep = 0; vStep < baseEnum->values.Size(); ++vStep) {
            const EnumValueInfo* baseVal = nullptr;
            for (size_t i = 0; i < baseEnum->values.Size(); ++i) {
                const EnumValueInfo* cand = baseEnum->values.TryGet(i);
                if (prevVal != nullptr && !LessEnumVal(prevVal, cand)) {
                    continue;
                }
                if (baseVal == nullptr || LessEnumVal(cand, baseVal)) {
                    baseVal = cand;
                }
            }
            if (baseVal == nullptr) {
                break;
            }
            prevVal = baseVal;

            bool matched = false;
            for (size_t cv = 0; cv < curEnum->values.Size(); ++cv) {
                const EnumValueInfo* curVal = curEnum->values.TryGet(cv);
                if (curVal->name.View() == baseVal->name.View()) {
                    if (curVal->value != baseVal->value) {
                        if (!PushDiffEntry(report, allocator, SchemaChangeKind::EnumValueChanged,
                                           SchemaChangeSeverity::Breaking, ErrorCode::IncompatibleContent,
                                           baseEnum->enumGuid, 0, 0, 0, VariantType::Int64, VariantType::Int64,
                                           PropertyFlags::None, PropertyFlags::None, baseEnum->name.View(),
                                           baseVal->name.View(), StringView(),
                                           "enum numeric value changed for existing member")) {
                            return Result<SchemaDiffReport>::Failure(
                                    MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
                        }
                    }
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::EnumValueRemoved,
                                   SchemaChangeSeverity::Breaking, ErrorCode::IncompatibleContent, baseEnum->enumGuid,
                                   0, 0, 0, VariantType::Int64, VariantType::Nil, PropertyFlags::None,
                                   PropertyFlags::None, baseEnum->name.View(), baseVal->name.View(), StringView(),
                                   "baseline enum value removed")) {
                    return Result<SchemaDiffReport>::Failure(
                            MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
                }
            }
        }
        // Added enum values.
        const EnumValueInfo* prevCurVal = nullptr;
        for (size_t vStep = 0; vStep < curEnum->values.Size(); ++vStep) {
            const EnumValueInfo* curVal = nullptr;
            for (size_t i = 0; i < curEnum->values.Size(); ++i) {
                const EnumValueInfo* cand = curEnum->values.TryGet(i);
                if (prevCurVal != nullptr && !LessEnumVal(prevCurVal, cand)) {
                    continue;
                }
                if (curVal == nullptr || LessEnumVal(cand, curVal)) {
                    curVal = cand;
                }
            }
            if (curVal == nullptr) {
                break;
            }
            prevCurVal = curVal;

            bool existed = false;
            for (size_t bv = 0; bv < baseEnum->values.Size(); ++bv) {
                if (baseEnum->values.TryGet(bv)->name.View() == curVal->name.View()) {
                    existed = true;
                    break;
                }
            }
            if (!existed) {
                if (!PushDiffEntry(report, allocator, SchemaChangeKind::EnumValueAdded,
                                   SchemaChangeSeverity::SafeAdditive, ErrorCode::Ok, baseEnum->enumGuid, 0, 0, 0,
                                   VariantType::Nil, VariantType::Int64, PropertyFlags::None, PropertyFlags::None,
                                   baseEnum->name.View(), curVal->name.View(), StringView(), "enum value added")) {
                    return Result<SchemaDiffReport>::Failure(
                            MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
                }
            }
        }
    }

    // Added enums.
    uint64_t prevAddedEnumGuid = 0;
    for (size_t eStep = 0; eStep < candidate.EnumCount(); ++eStep) {
        const EnumInfo* curEnum = nullptr;
        for (size_t i = 0; i < candidate.EnumCount(); ++i) {
            const EnumInfo* cand = candidate.EnumAt(i);
            if (cand->enumGuid > prevAddedEnumGuid && (curEnum == nullptr || cand->enumGuid < curEnum->enumGuid)) {
                curEnum = cand;
            }
        }
        if (curEnum == nullptr) {
            break;
        }
        prevAddedEnumGuid = curEnum->enumGuid;
        if (baseline.FindEnumByGuid(curEnum->enumGuid) == nullptr) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::EnumAdded, SchemaChangeSeverity::SafeAdditive,
                               ErrorCode::Ok, curEnum->enumGuid, 0, 0, 0, VariantType::Nil, VariantType::Nil,
                               PropertyFlags::None, PropertyFlags::None, curEnum->name.View(), StringView(),
                               StringView(), "enum added")) {
                return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
            }
        }
    }

    // 2. Baseline types in canonical ascending typeGuid order.
    uint64_t prevTypeGuid = 0;
    for (size_t tStep = 0; tStep < baseline.TypeCount(); ++tStep) {
        const TypeInfo* baseType = nullptr;
        for (size_t i = 0; i < baseline.TypeCount(); ++i) {
            const TypeInfo* cand = baseline.TypeAt(i);
            if (cand->typeGuid > prevTypeGuid && (baseType == nullptr || cand->typeGuid < baseType->typeGuid)) {
                baseType = cand;
            }
        }
        if (baseType == nullptr) {
            break;
        }
        prevTypeGuid = baseType->typeGuid;

        const TypeInfo* curType = candidate.FindByGuid(baseType->typeGuid);
        if (curType == nullptr) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeRemoved, SchemaChangeSeverity::Breaking,
                               ErrorCode::IncompatibleContent, baseType->typeGuid, 0, baseType->schemaVersion, 0,
                               VariantType::Nil, VariantType::Nil, PropertyFlags::None, PropertyFlags::None,
                               baseType->name.View(), StringView(), StringView(), "baseline type GUID removed")) {
                return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
            }
            continue;
        }
        if (!CompareSingleType(candidate, *baseType, *curType, policy, report, allocator)) {
            return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
        }
    }

    // Added types.
    uint64_t prevAddedTypeGuid = 0;
    for (size_t tStep = 0; tStep < candidate.TypeCount(); ++tStep) {
        const TypeInfo* curType = nullptr;
        for (size_t i = 0; i < candidate.TypeCount(); ++i) {
            const TypeInfo* cand = candidate.TypeAt(i);
            if (cand->typeGuid > prevAddedTypeGuid && (curType == nullptr || cand->typeGuid < curType->typeGuid)) {
                curType = cand;
            }
        }
        if (curType == nullptr) {
            break;
        }
        prevAddedTypeGuid = curType->typeGuid;
        if (baseline.FindByGuid(curType->typeGuid) == nullptr) {
            if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeAdded, SchemaChangeSeverity::SafeAdditive,
                               ErrorCode::Ok, curType->typeGuid, 0, 0, curType->schemaVersion, VariantType::Nil,
                               VariantType::Nil, PropertyFlags::None, PropertyFlags::None, curType->name.View(),
                               StringView(), StringView(), "type added")) {
                return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
            }
        }
    }

    return Result<SchemaDiffReport>::Success(std::move(report));
}

Result<SchemaDiffReport> CompareSchemas(const ClassDB& baseline, const ClassDB& candidate,
                                        AllocatorContext allocator) noexcept {
    return CompareSchemas(baseline, candidate, CompatibilityPolicy::StrictBackward, allocator);
}

Result<SchemaDiffReport> CompareTypeSchema(const ClassDB& baseline, const ClassDB& candidate, TypeGUID typeGuid,
                                           CompatibilityPolicy policy, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "invalid allocator"));
    }
    if (!IsKnownCompatibilityPolicy(policy)) {
        return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "unknown compatibilityPolicy"));
    }
    const TypeInfo* baseType = baseline.FindByGuid(typeGuid);
    const TypeInfo* curType = candidate.FindByGuid(typeGuid);
    if (baseType == nullptr && curType == nullptr) {
        return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::NotFound, "typeGuid absent from both schemas"));
    }

    SchemaDiffReport report;
    report.policy = policy;
    report.entries = Array<SchemaDiffEntry>(allocator);

    if (baseType == nullptr) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeAdded, SchemaChangeSeverity::SafeAdditive,
                           ErrorCode::Ok, curType->typeGuid, 0, 0, curType->schemaVersion, VariantType::Nil,
                           VariantType::Nil, PropertyFlags::None, PropertyFlags::None, curType->name.View(),
                           StringView(), StringView(), "type added")) {
            return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
        }
        return Result<SchemaDiffReport>::Success(std::move(report));
    }
    if (curType == nullptr) {
        if (!PushDiffEntry(report, allocator, SchemaChangeKind::TypeRemoved, SchemaChangeSeverity::Breaking,
                           ErrorCode::IncompatibleContent, baseType->typeGuid, 0, baseType->schemaVersion, 0,
                           VariantType::Nil, VariantType::Nil, PropertyFlags::None, PropertyFlags::None,
                           baseType->name.View(), StringView(), StringView(), "baseline type GUID removed")) {
            return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
        }
        return Result<SchemaDiffReport>::Success(std::move(report));
    }
    if (!CompareSingleType(candidate, *baseType, *curType, policy, report, allocator)) {
        return Result<SchemaDiffReport>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff allocation failed"));
    }
    return Result<SchemaDiffReport>::Success(std::move(report));
}

Result<String> FormatSchemaDiffJson(const SchemaDiffReport& report, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<String>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "invalid allocator"));
    }
    String out(allocator);
    bool ok = true;
    ok = ok && out.TryAppend(StringView("{\n  \"policy\": "));
    AppendQuotedJson(out, StringView(CompatibilityPolicyName(report.policy)), ok);
    ok = ok && out.TryAppend(StringView(",\n  \"compatible\": "));
    ok = ok && out.TryAppend(StringView(report.isCompatible ? "true" : "false"));
    ok = ok && out.TryAppend(StringView(",\n  \"requiresMigration\": "));
    ok = ok && out.TryAppend(StringView(report.requiresMigration ? "true" : "false"));
    ok = ok && out.TryAppend(StringView(",\n  \"counts\": {\"breaking\": "));
    AppendUIntJson(out, report.breakingCount, ok);
    ok = ok && out.TryAppend(StringView(", \"migration\": "));
    AppendUIntJson(out, report.migrationCount, ok);
    ok = ok && out.TryAppend(StringView(", \"additive\": "));
    AppendUIntJson(out, report.additiveCount, ok);
    ok = ok && out.TryAppend(StringView(", \"info\": "));
    AppendUIntJson(out, report.infoCount, ok);
    ok = ok && out.TryAppend(StringView("},\n  \"entries\": ["));
    for (size_t i = 0; i < report.entries.Size() && ok; ++i) {
        const SchemaDiffEntry& e = *report.entries.TryGet(i);
        ok = ok && out.TryAppend(StringView(i == 0 ? "\n" : ",\n"));
        ok = ok && out.TryAppend(StringView("    {\n      \"kind\": "));
        AppendQuotedJson(out, StringView(SchemaChangeKindName(e.kind)), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"severity\": "));
        AppendQuotedJson(out, StringView(SchemaChangeSeverityName(e.severity)), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"ownerGuid\": \""));
        AppendUIntJson(out, e.ownerGuid, ok);
        ok = ok && out.TryAppend(StringView("\",\n      \"stableFieldId\": \""));
        AppendUIntJson(out, e.stableFieldId, ok);
        ok = ok && out.TryAppend(StringView("\",\n      \"ownerName\": "));
        AppendQuotedJson(out, e.ownerName.View(), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"memberName\": "));
        AppendQuotedJson(out, e.memberName.View(), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"previousName\": "));
        AppendQuotedJson(out, e.previousName.View(), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"baselineType\": "));
        AppendQuotedJson(out, StringView(VariantTypeName(e.baselineVariantType)), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"candidateType\": "));
        AppendQuotedJson(out, StringView(VariantTypeName(e.candidateVariantType)), ok);
        ok = ok && out.TryAppend(StringView(",\n      \"lostFlags\": "));
        AppendFlagsArrayJson(out, e.lostFlags, ok);
        ok = ok && out.TryAppend(StringView(",\n      \"addedFlags\": "));
        AppendFlagsArrayJson(out, e.addedFlags, ok);
        ok = ok && out.TryAppend(StringView(",\n      \"reason\": "));
        AppendQuotedJson(out, e.reason.View(), ok);
        ok = ok && out.TryAppend(StringView("\n    }"));
    }
    if (!report.entries.IsEmpty()) {
        ok = ok && out.TryAppend(StringView("\n  "));
    }
    ok = ok && out.TryAppend(StringView("]\n}\n"));
    if (!ok) {
        return Result<String>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "diff JSON allocation failed"));
    }
    return Result<String>::Success(std::move(out));
}

Result<void> PropertyBag::SetById(uint64_t stableFieldId, StringView name, const Variant& value) noexcept {
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag has no allocator"));
    }
    if (stableFieldId == 0) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "stableFieldId must be non-zero"));
    }
    if (!name.IsEmpty()) {
        if (const Result<void> nameCheck = ValidateSchemaEvolutionName(name); nameCheck.IsErr()) {
            return nameCheck;
        }
    }
    Variant copied;
    if (!DeepCopyVariant(value, m_allocator, copied)) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag value copy failed"));
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PropertyBagEntry* entry = m_entries.TryGet(i);
        if (entry->stableFieldId == stableFieldId) {
            String nextName(m_allocator);
            if (!nextName.TryAssign(name)) {
                return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag name alloc failed"));
            }
            entry->name = std::move(nextName);
            entry->value = std::move(copied);
            return Result<void>::Success();
        }
    }
    PropertyBagEntry entry;
    entry.stableFieldId = stableFieldId;
    entry.name = String(m_allocator);
    if (!entry.name.TryAssign(name)) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag name alloc failed"));
    }
    entry.value = std::move(copied);
    if (!m_entries.Reserve(m_entries.Size() + 1) || !m_entries.TryPushBack(std::move(entry))) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag entry alloc failed"));
    }
    return Result<void>::Success();
}

Result<void> PropertyBag::SetByName(StringView name, const Variant& value) noexcept {
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag has no allocator"));
    }
    if (const Result<void> nameCheck = ValidateSchemaEvolutionName(name); nameCheck.IsErr()) {
        return nameCheck;
    }
    Variant copied;
    if (!DeepCopyVariant(value, m_allocator, copied)) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag value copy failed"));
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        PropertyBagEntry* entry = m_entries.TryGet(i);
        if (entry->name.View() == name) {
            entry->value = std::move(copied);
            return Result<void>::Success();
        }
    }
    PropertyBagEntry entry;
    entry.stableFieldId = 0;
    entry.name = String(m_allocator);
    if (!entry.name.TryAssign(name)) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag name alloc failed"));
    }
    entry.value = std::move(copied);
    if (!m_entries.Reserve(m_entries.Size() + 1) || !m_entries.TryPushBack(std::move(entry))) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag entry alloc failed"));
    }
    return Result<void>::Success();
}

const PropertyBagEntry* PropertyBag::FindById(uint64_t stableFieldId) const noexcept {
    if (stableFieldId == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const PropertyBagEntry* entry = m_entries.TryGet(i);
        if (entry->stableFieldId == stableFieldId) {
            return entry;
        }
    }
    return nullptr;
}

const PropertyBagEntry* PropertyBag::FindByName(StringView name) const noexcept {
    if (name.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const PropertyBagEntry* entry = m_entries.TryGet(i);
        if (entry->name.View() == name) {
            return entry;
        }
    }
    return nullptr;
}

Result<PropertyBag> PropertyBag::TryClone(AllocatorContext allocator) const noexcept {
    if (!allocator.IsValid()) {
        return Result<PropertyBag>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "invalid allocator"));
    }
    PropertyBag copy(allocator);
    copy.typeGuid = typeGuid;
    copy.schemaVersion = schemaVersion;
    copy.semanticVersion = semanticVersion;
    if (!copy.m_entries.Reserve(m_entries.Size())) {
        return Result<PropertyBag>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag clone reserve failed"));
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const PropertyBagEntry& src = *m_entries.TryGet(i);
        PropertyBagEntry dst;
        dst.stableFieldId = src.stableFieldId;
        dst.name = String(allocator);
        if (!dst.name.TryAssign(src.name.View()) || !DeepCopyVariant(src.value, allocator, dst.value) ||
            !copy.m_entries.TryPushBack(std::move(dst))) {
            return Result<PropertyBag>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag clone entry failed"));
        }
    }
    return Result<PropertyBag>::Success(std::move(copy));
}

bool PropertyBag::Equals(const PropertyBag& other) const noexcept {
    if (typeGuid != other.typeGuid || schemaVersion != other.schemaVersion || semanticVersion != other.semanticVersion ||
        m_entries.Size() != other.m_entries.Size()) {
        return false;
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const PropertyBagEntry& a = *m_entries.TryGet(i);
        const PropertyBagEntry& b = *other.m_entries.TryGet(i);
        if (a.stableFieldId != b.stableFieldId || a.name.View() != b.name.View() || !VariantsEqual(a.value, b.value)) {
            return false;
        }
    }
    return true;
}

Result<MigrationDescriptor> BuildMigrationDescriptor(const ClassDB& sourceDb, const ClassDB& targetDb,
                                                     TypeGUID typeGuid, CompatibilityPolicy policy,
                                                     AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<MigrationDescriptor>::Failure(MakeEvolError(ErrorCode::OutOfMemory, "invalid allocator"));
    }
    const TypeInfo* srcType = sourceDb.FindByGuid(typeGuid);
    const TypeInfo* dstType = targetDb.FindByGuid(typeGuid);
    if (srcType == nullptr || dstType == nullptr) {
        return Result<MigrationDescriptor>::Failure(
                MakeEvolError(ErrorCode::NotFound, "typeGuid missing from source or target schema"));
    }

    const Result<SchemaDiffReport> diff = CompareTypeSchema(sourceDb, targetDb, typeGuid, policy, allocator);
    if (diff.IsErr()) {
        return Result<MigrationDescriptor>::Failure(diff.GetError());
    }
    if (diff.Value().HasBreakingChanges()) {
        ErrorCode firstCode = ErrorCode::IncompatibleContent;
        for (size_t i = 0; i < diff.Value().entries.Size(); ++i) {
            const SchemaDiffEntry& e = *diff.Value().entries.TryGet(i);
            if (e.severity == SchemaChangeSeverity::Breaking) {
                firstCode = e.errorCode != ErrorCode::Ok ? e.errorCode : ErrorCode::IncompatibleContent;
                break;
            }
        }
        return Result<MigrationDescriptor>::Failure(
                MakeEvolError(firstCode, "breaking schema changes block migration descriptor construction"));
    }

    MigrationDescriptor desc;
    desc.typeGuid = typeGuid;
    desc.fromSchemaVersion = srcType->schemaVersion;
    desc.toSchemaVersion = dstType->schemaVersion;
    desc.fromSemanticVersion = srcType->semanticVersion;
    desc.toSemanticVersion = dstType->semanticVersion;
    desc.policy = policy;
    desc.steps = Array<MigrationStep>(allocator);

    // Build steps deterministically in ascending stableFieldId order across source and target properties.
    uint64_t prevId = 0;
    for (;;) {
        uint64_t nextId = 0;
        for (size_t i = 0; i < srcType->properties.Size(); ++i) {
            const uint64_t id = srcType->properties.TryGet(i)->stableFieldId;
            if (id > prevId && (nextId == 0 || id < nextId)) {
                nextId = id;
            }
        }
        for (size_t i = 0; i < dstType->properties.Size(); ++i) {
            const uint64_t id = dstType->properties.TryGet(i)->stableFieldId;
            if (id > prevId && (nextId == 0 || id < nextId)) {
                nextId = id;
            }
        }
        if (nextId == 0) {
            break;
        }
        prevId = nextId;

        const PropertyInfo* sp = sourceDb.FindProperty(srcType->typeId, nextId);
        const PropertyInfo* dp = targetDb.FindProperty(dstType->typeId, nextId);

        MigrationStep step;
        step.stableFieldId = nextId;
        step.sourceName = String(allocator);
        step.targetName = String(allocator);

        if (sp != nullptr && dp != nullptr) {
            step.sourceType = sp->variantType;
            step.targetType = dp->variantType;
            if (!step.sourceName.TryAssign(sp->name.View()) || !step.targetName.TryAssign(dp->name.View())) {
                return Result<MigrationDescriptor>::Failure(
                        MakeEvolError(ErrorCode::OutOfMemory, "migration step name allocation failed"));
            }
            step.kind = (sp->name.View() != dp->name.View()) ? MigrationStepKind::RenameAlias : MigrationStepKind::Keep;
        } else if (sp == nullptr && dp != nullptr) {
            step.kind = MigrationStepKind::HydrateDefault;
            step.sourceType = VariantType::Nil;
            step.targetType = dp->variantType;
            if (!step.targetName.TryAssign(dp->name.View()) ||
                !DeepCopyVariant(dp->defaultValue, allocator, step.defaultValue)) {
                return Result<MigrationDescriptor>::Failure(
                        MakeEvolError(ErrorCode::OutOfMemory, "migration default hydration allocation failed"));
            }
        } else if (sp != nullptr && dp == nullptr) {
            // Policy allowed tombstoned retirement.
            step.kind = MigrationStepKind::DropTombstoned;
            step.sourceType = sp->variantType;
            step.targetType = VariantType::Nil;
            if (!step.sourceName.TryAssign(sp->name.View())) {
                return Result<MigrationDescriptor>::Failure(
                        MakeEvolError(ErrorCode::OutOfMemory, "migration drop name allocation failed"));
            }
        }

        if (!desc.steps.Reserve(desc.steps.Size() + 1) || !desc.steps.TryPushBack(std::move(step))) {
            return Result<MigrationDescriptor>::Failure(
                    MakeEvolError(ErrorCode::OutOfMemory, "migration step append failed"));
        }
    }

    desc.isValid = true;
    return Result<MigrationDescriptor>::Success(std::move(desc));
}

Result<void> AttachFieldTransform(MigrationDescriptor& descriptor, uint64_t stableFieldId, FieldTransformFn fn,
                                  void* userContext) noexcept {
    if (!descriptor.isValid || stableFieldId == 0 || fn == nullptr) {
        return Result<void>::Failure(MakeEvolError(ErrorCode::InvalidArgument, "invalid field transform arguments"));
    }
    for (size_t i = 0; i < descriptor.steps.Size(); ++i) {
        MigrationStep* step = descriptor.steps.TryGet(i);
        if (step->stableFieldId == stableFieldId) {
            if (step->kind == MigrationStepKind::DropTombstoned) {
                return Result<void>::Failure(
                        MakeEvolError(ErrorCode::InvalidState, "cannot attach transform to tombstoned field"));
            }
            step->kind = MigrationStepKind::Transform;
            step->transform = fn;
            step->transformContext = userContext;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeEvolError(ErrorCode::NotFound, "stableFieldId not found in migration descriptor"));
}

Result<void> MigrateRecord(const ClassDB& targetDb, const MigrationDescriptor& descriptor, PropertyBag& record,
                           MigrationReport& outReport, const MigrationOptions& options) noexcept {
    const AllocatorContext allocator = record.Allocator();
    outReport = MigrationReport{};
    outReport.typeGuid = descriptor.typeGuid;
    outReport.fromSchemaVersion = record.schemaVersion;
    outReport.toSchemaVersion = descriptor.toSchemaVersion;
    outReport.failedFieldName = String(allocator);

    auto failAndRollback = [&](ErrorCode code, uint64_t fieldId, StringView fieldName,
                               const char* message) noexcept -> Result<void> {
        outReport.rolledBack = true;
        outReport.failedFieldId = fieldId;
        if (allocator.IsValid()) {
            (void)outReport.failedFieldName.TryAssign(fieldName);
        }
        outReport.error = MakeEvolError(code, message);
        return Result<void>::Failure(outReport.error);
    };

    if (!allocator.IsValid()) {
        return failAndRollback(ErrorCode::OutOfMemory, 0, StringView(), "PropertyBag has no allocator");
    }
    if (!descriptor.isValid) {
        return failAndRollback(ErrorCode::InvalidArgument, 0, StringView(), "migration descriptor is invalid");
    }
    if (descriptor.fromSchemaVersion == 0 || descriptor.toSchemaVersion < descriptor.fromSchemaVersion ||
        descriptor.toSemanticVersion < descriptor.fromSemanticVersion) {
        return failAndRollback(ErrorCode::VersionMismatch, 0, StringView(),
                               "migration descriptor downgrades schema or semantic version");
    }
    if (record.schemaVersion == 0 || !record.semanticVersion.IsValid()) {
        return failAndRollback(ErrorCode::VersionMismatch, 0, StringView(), "record schema or semantic version is zero");
    }
    if (record.typeGuid != descriptor.typeGuid) {
        return failAndRollback(ErrorCode::IncompatibleContent, 0, StringView(),
                               "record typeGuid does not match migration descriptor");
    }
    const TypeInfo* targetType = targetDb.FindByGuid(descriptor.typeGuid);
    if (targetType == nullptr) {
        return failAndRollback(ErrorCode::NotFound, 0, StringView(), "target type not registered in ClassDB");
    }
    if (const Result<void> targetValid = ValidateTypeAliasesAndNames(*targetType); targetValid.IsErr()) {
        return failAndRollback(targetValid.Code(), 0, targetType->name.View(),
                               "target schema failed alias/name validation");
    }
    if (record.schemaVersion > targetType->schemaVersion || record.semanticVersion > targetType->semanticVersion) {
        return failAndRollback(ErrorCode::VersionMismatch, 0, StringView(), "record version newer than target schema");
    }
    if (record.schemaVersion != descriptor.fromSchemaVersion) {
        const bool sameAsTarget =
                options.allowVersionMatchNoOp && record.schemaVersion == descriptor.toSchemaVersion;
        if (!sameAsTarget) {
            return failAndRollback(ErrorCode::VersionMismatch, 0, StringView(),
                                   "record schemaVersion does not match descriptor source version");
        }
    }

    auto findStepById = [&](uint64_t id) noexcept -> const MigrationStep* {
        for (size_t i = 0; i < descriptor.steps.Size(); ++i) {
            const MigrationStep* s = descriptor.steps.TryGet(i);
            if (s->stableFieldId == id) {
                return s;
            }
        }
        return nullptr;
    };

    auto findStepBySourceName = [&](StringView name) noexcept -> const MigrationStep* {
        if (name.IsEmpty()) {
            return nullptr;
        }
        for (size_t i = 0; i < descriptor.steps.Size(); ++i) {
            const MigrationStep* s = descriptor.steps.TryGet(i);
            if (!s->sourceName.IsEmpty() && s->sourceName.View() == name) {
                return s;
            }
        }
        return nullptr;
    };

    // Stage into a fresh PropertyBag so any failure leaves `record` completely untouched.
    PropertyBag staged(allocator);
    staged.typeGuid = targetType->typeGuid;
    staged.schemaVersion = targetType->schemaVersion;
    staged.semanticVersion = targetType->semanticVersion;

    for (size_t i = 0; i < record.Count(); ++i) {
        const PropertyBagEntry& src = *record.EntryAt(i);
        const PropertyInfo* targetProp = nullptr;
        const MigrationStep* step = nullptr;
        bool renamed = false;

        if (src.stableFieldId != 0) {
            step = findStepById(src.stableFieldId);
            if (targetDb.IsTombstoneFieldId(targetType->typeId, src.stableFieldId)) {
                if (step != nullptr && step->kind == MigrationStepKind::DropTombstoned) {
                    ++outReport.fieldsDropped;
                    continue;
                }
                return failAndRollback(ErrorCode::IncompatibleContent, src.stableFieldId, src.name.View(),
                                       "record contains tombstoned field without DropTombstoned step");
            }
            targetProp = targetDb.FindProperty(targetType->typeId, src.stableFieldId);
            if (targetProp != nullptr && !src.name.IsEmpty() && src.name.View() != targetProp->name.View()) {
                renamed = true;
            }
        } else {
            // Name-keyed entry: check descriptor sourceName (handles renames & tombstoned drops),
            // then canonical target property name or PropertyEvolutionInfo aliases.
            step = findStepBySourceName(src.name.View());
            if (step != nullptr) {
                if (step->kind == MigrationStepKind::DropTombstoned) {
                    ++outReport.fieldsDropped;
                    continue;
                }
                targetProp = targetDb.FindProperty(targetType->typeId, step->stableFieldId);
                if (targetProp != nullptr && src.name.View() != targetProp->name.View()) {
                    renamed = true;
                }
            }
            if (targetProp == nullptr) {
                bool matchedViaAlias = false;
                targetProp =
                        targetDb.FindPropertyByNameOrAlias(targetType->typeId, src.name.View(), &matchedViaAlias);
                if (targetProp != nullptr) {
                    renamed = matchedViaAlias;
                    step = findStepById(targetProp->stableFieldId);
                }
            }
        }

        if (targetProp == nullptr) {
            if (options.rejectUnknownFields) {
                return failAndRollback(ErrorCode::NotFound, src.stableFieldId, src.name.View(),
                                       "record contains unknown field absent from target schema");
            }
            ++outReport.fieldsDropped;
            continue;
        }

        // Prevent ambiguous collisions (e.g., bag supplies both legacy alias AND new canonical name).
        if (staged.FindById(targetProp->stableFieldId) != nullptr) {
            return failAndRollback(ErrorCode::AlreadyExists, targetProp->stableFieldId, targetProp->name.View(),
                                   "conflicting duplicate mapping for target field");
        }

        Variant finalValue;
        bool transformed = false;
        if (step != nullptr && step->kind == MigrationStepKind::Transform && step->transform != nullptr) {
            const Result<Variant> tx = step->transform(step->transformContext, src.value, *targetProp, allocator);
            if (tx.IsErr()) {
                return failAndRollback(tx.Code(), targetProp->stableFieldId, targetProp->name.View(),
                                       "field transform callback rejected value");
            }
            finalValue = tx.Value();
            transformed = true;
        } else {
            if (!DeepCopyVariant(src.value, allocator, finalValue)) {
                return failAndRollback(ErrorCode::OutOfMemory, targetProp->stableFieldId, targetProp->name.View(),
                                       "failed to copy field value during migration");
            }
        }

        const Result<void> valid = ValidateValueForProperty(targetDb, *targetProp, finalValue, options);
        if (valid.IsErr()) {
            return failAndRollback(valid.Code(), targetProp->stableFieldId, targetProp->name.View(),
                                   "migrated field value failed target schema validation");
        }

        const Result<void> setRes = staged.SetById(targetProp->stableFieldId, targetProp->name.View(), finalValue);
        if (setRes.IsErr()) {
            return failAndRollback(setRes.Code(), targetProp->stableFieldId, targetProp->name.View(),
                                   "failed to stage migrated field");
        }

        if (transformed) {
            ++outReport.fieldsTransformed;
        } else if (renamed) {
            ++outReport.fieldsRenamed;
        } else {
            ++outReport.fieldsPreserved;
        }
    }

    // Hydrate any target properties absent from the incoming record in ascending stableFieldId order.
    uint64_t prevId = 0;
    for (size_t pStep = 0; pStep < targetType->properties.Size(); ++pStep) {
        const PropertyInfo* targetProp = nullptr;
        for (size_t i = 0; i < targetType->properties.Size(); ++i) {
            const PropertyInfo* cand = targetType->properties.TryGet(i);
            if (cand->stableFieldId > prevId && (targetProp == nullptr || cand->stableFieldId < targetProp->stableFieldId)) {
                targetProp = cand;
            }
        }
        if (targetProp == nullptr) {
            break;
        }
        prevId = targetProp->stableFieldId;

        if (staged.FindById(targetProp->stableFieldId) != nullptr) {
            continue;
        }

        const MigrationStep* step = findStepById(targetProp->stableFieldId);
        const Variant& defaultSrc = (step != nullptr && step->kind == MigrationStepKind::HydrateDefault &&
                                     !step->defaultValue.IsNil())
                                            ? step->defaultValue
                                            : targetProp->defaultValue;
        Variant hydrated;
        if (!DeepCopyVariant(defaultSrc, allocator, hydrated)) {
            return failAndRollback(ErrorCode::OutOfMemory, targetProp->stableFieldId, targetProp->name.View(),
                                   "failed to allocate default hydration value");
        }
        const Result<void> valid = ValidateValueForProperty(targetDb, *targetProp, hydrated, options);
        if (valid.IsErr()) {
            return failAndRollback(valid.Code(), targetProp->stableFieldId, targetProp->name.View(),
                                   "default hydration value failed target validation");
        }
        const Result<void> setRes = staged.SetById(targetProp->stableFieldId, targetProp->name.View(), hydrated);
        if (setRes.IsErr()) {
            return failAndRollback(setRes.Code(), targetProp->stableFieldId, targetProp->name.View(),
                                   "failed to stage hydrated field");
        }
        ++outReport.fieldsHydrated;
    }

    // Canonicalize entry ordering by ascending stableFieldId for deterministic records.
    PropertyBag canonical(allocator);
    canonical.typeGuid = staged.typeGuid;
    canonical.schemaVersion = staged.schemaVersion;
    canonical.semanticVersion = staged.semanticVersion;
    uint64_t prevCanonId = 0;
    for (size_t stepIdx = 0; stepIdx < staged.Count(); ++stepIdx) {
        const PropertyBagEntry* nextEntry = nullptr;
        for (size_t i = 0; i < staged.Count(); ++i) {
            const PropertyBagEntry* cand = staged.EntryAt(i);
            if (cand->stableFieldId > prevCanonId &&
                (nextEntry == nullptr || cand->stableFieldId < nextEntry->stableFieldId)) {
                nextEntry = cand;
            }
        }
        if (nextEntry == nullptr) {
            break;
        }
        prevCanonId = nextEntry->stableFieldId;
        const Result<void> setRes = canonical.SetById(nextEntry->stableFieldId, nextEntry->name.View(), nextEntry->value);
        if (setRes.IsErr()) {
            return failAndRollback(setRes.Code(), nextEntry->stableFieldId, nextEntry->name.View(),
                                   "failed to canonicalize migrated bag");
        }
    }

    // Atomic commit.
    record = std::move(canonical);
    outReport.rolledBack = false;
    outReport.error = Error{};
    return Result<void>::Success();
}

Result<void> MigrateRecord(const ClassDB& sourceDb, const ClassDB& targetDb, PropertyBag& record,
                           MigrationReport& outReport, CompatibilityPolicy policy,
                           const MigrationOptions& options) noexcept {
    const AllocatorContext allocator = record.Allocator();
    outReport = MigrationReport{};
    outReport.typeGuid = record.typeGuid;
    outReport.fromSchemaVersion = record.schemaVersion;
    outReport.failedFieldName = String(allocator);

    if (!allocator.IsValid()) {
        outReport.rolledBack = true;
        outReport.error = MakeEvolError(ErrorCode::OutOfMemory, "PropertyBag has no allocator");
        return Result<void>::Failure(outReport.error);
    }

    const Result<MigrationDescriptor> desc =
            BuildMigrationDescriptor(sourceDb, targetDb, record.typeGuid, policy, allocator);
    if (desc.IsErr()) {
        outReport.rolledBack = true;
        outReport.error = desc.GetError();
        return Result<void>::Failure(outReport.error);
    }
    return MigrateRecord(targetDb, desc.Value(), record, outReport, options);
}

} // namespace nova
