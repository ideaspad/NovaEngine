#pragma once

#include <stddef.h>
#include <stdint.h>

#include "memory/allocator.hpp"
#include "registry/class_db.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"
#include "value/variant.hpp"

namespace nova {

inline constexpr size_t kMaxSchemaFieldNameLength = 128;
inline constexpr size_t kMaxSchemaJsonBytes = 4u * 1024u * 1024u;

// Canonical exactTypeGuid constants for fixed-width scalar properties carried
// inside VariantType::Int64 / VariantType::Float64.
inline constexpr TypeGUID kExactTypeGuidInt8 = UINT64_C(1000008);
inline constexpr TypeGUID kExactTypeGuidInt16 = UINT64_C(1000016);
inline constexpr TypeGUID kExactTypeGuidInt32 = UINT64_C(1000032);
inline constexpr TypeGUID kExactTypeGuidInt64 = UINT64_C(1000064);
inline constexpr TypeGUID kExactTypeGuidUInt8 = UINT64_C(2000008);
inline constexpr TypeGUID kExactTypeGuidUInt16 = UINT64_C(2000016);
inline constexpr TypeGUID kExactTypeGuidUInt32 = UINT64_C(2000032);
inline constexpr TypeGUID kExactTypeGuidUInt64 = UINT64_C(2000064);
inline constexpr TypeGUID kExactTypeGuidFloat32 = UINT64_C(3000032);
inline constexpr TypeGUID kExactTypeGuidFloat64 = UINT64_C(3000064);

enum class SchemaChangeSeverity : uint8_t {
    Info = 0,
    SafeAdditive = 1,
    CompatibleWithMigration = 2,
    Breaking = 3,
};

[[nodiscard]] constexpr const char* SchemaChangeSeverityName(SchemaChangeSeverity severity) noexcept {
    switch (severity) {
        case SchemaChangeSeverity::Info: return "Info";
        case SchemaChangeSeverity::SafeAdditive: return "SafeAdditive";
        case SchemaChangeSeverity::CompatibleWithMigration: return "CompatibleWithMigration";
        case SchemaChangeSeverity::Breaking: return "Breaking";
    }
    return "Unknown";
}

enum class SchemaChangeKind : uint8_t {
    None = 0,
    SchemaVersionUpgraded,
    SchemaVersionDowngraded,
    SemanticVersionUpgraded,
    SemanticVersionDowngraded,
    EnumAdded,
    EnumRemoved,
    EnumRenamed,
    EnumValueAdded,
    EnumValueRemoved,
    EnumValueChanged,
    TypeAdded,
    TypeRemoved,
    TypeRenamed,
    PropertyAdded,
    PropertyRemovedWithoutTombstone,
    PropertyRetiredWithTombstone,
    PropertyRenamedWithAlias,
    PropertyRenamedWithoutAlias,
    PropertyTypeNarrowed,
    PropertyTypeChanged,
    PropertyPermissionDowngraded,
    PropertyPermissionWidened,
    PropertyDeprecated,
    PropertyDefaultChanged,
    TombstoneAdded,
    TombstoneReused,
    TombstoneDropped,
    MethodAdded,
    MethodIncompatible,
    SignalAdded,
    SignalIncompatible,
    PropertyAliasCycle,
    PropertyInvalidName,
    TypeLayoutChanged,
};

[[nodiscard]] constexpr const char* SchemaChangeKindName(SchemaChangeKind kind) noexcept {
    switch (kind) {
        case SchemaChangeKind::None: return "None";
        case SchemaChangeKind::SchemaVersionUpgraded: return "SchemaVersionUpgraded";
        case SchemaChangeKind::SchemaVersionDowngraded: return "SchemaVersionDowngraded";
        case SchemaChangeKind::SemanticVersionUpgraded: return "SemanticVersionUpgraded";
        case SchemaChangeKind::SemanticVersionDowngraded: return "SemanticVersionDowngraded";
        case SchemaChangeKind::EnumAdded: return "EnumAdded";
        case SchemaChangeKind::EnumRemoved: return "EnumRemoved";
        case SchemaChangeKind::EnumRenamed: return "EnumRenamed";
        case SchemaChangeKind::EnumValueAdded: return "EnumValueAdded";
        case SchemaChangeKind::EnumValueRemoved: return "EnumValueRemoved";
        case SchemaChangeKind::EnumValueChanged: return "EnumValueChanged";
        case SchemaChangeKind::TypeAdded: return "TypeAdded";
        case SchemaChangeKind::TypeRemoved: return "TypeRemoved";
        case SchemaChangeKind::TypeRenamed: return "TypeRenamed";
        case SchemaChangeKind::PropertyAdded: return "PropertyAdded";
        case SchemaChangeKind::PropertyRemovedWithoutTombstone: return "PropertyRemovedWithoutTombstone";
        case SchemaChangeKind::PropertyRetiredWithTombstone: return "PropertyRetiredWithTombstone";
        case SchemaChangeKind::PropertyRenamedWithAlias: return "PropertyRenamedWithAlias";
        case SchemaChangeKind::PropertyRenamedWithoutAlias: return "PropertyRenamedWithoutAlias";
        case SchemaChangeKind::PropertyTypeNarrowed: return "PropertyTypeNarrowed";
        case SchemaChangeKind::PropertyTypeChanged: return "PropertyTypeChanged";
        case SchemaChangeKind::PropertyPermissionDowngraded: return "PropertyPermissionDowngraded";
        case SchemaChangeKind::PropertyPermissionWidened: return "PropertyPermissionWidened";
        case SchemaChangeKind::PropertyDeprecated: return "PropertyDeprecated";
        case SchemaChangeKind::PropertyDefaultChanged: return "PropertyDefaultChanged";
        case SchemaChangeKind::TombstoneAdded: return "TombstoneAdded";
        case SchemaChangeKind::TombstoneReused: return "TombstoneReused";
        case SchemaChangeKind::TombstoneDropped: return "TombstoneDropped";
        case SchemaChangeKind::MethodAdded: return "MethodAdded";
        case SchemaChangeKind::MethodIncompatible: return "MethodIncompatible";
        case SchemaChangeKind::SignalAdded: return "SignalAdded";
        case SchemaChangeKind::SignalIncompatible: return "SignalIncompatible";
        case SchemaChangeKind::PropertyAliasCycle: return "PropertyAliasCycle";
        case SchemaChangeKind::PropertyInvalidName: return "PropertyInvalidName";
        case SchemaChangeKind::TypeLayoutChanged: return "TypeLayoutChanged";
    }
    return "Unknown";
}

// Returns true when changing a property from `from` to `to` loses representational
// width, dimensionality, or dynamic string domain (type narrowing).
[[nodiscard]] constexpr bool IsNarrowingVariantTypeChange(VariantType from, VariantType to) noexcept {
    if (from == to) {
        return false;
    }
    if (from == VariantType::Float64 && (to == VariantType::Int64 || to == VariantType::Bool)) {
        return true;
    }
    if (from == VariantType::Int64 && to == VariantType::Bool) {
        return true;
    }
    if (from == VariantType::Vec4 && (to == VariantType::Vec3 || to == VariantType::Vec2)) {
        return true;
    }
    if (from == VariantType::Vec3 && to == VariantType::Vec2) {
        return true;
    }
    if (from == VariantType::String && to == VariantType::StringName) {
        return true;
    }
    return false;
}

// Returns true when changing a scalar exactTypeGuid from `fromExact` to `toExact`
// narrows integer/floating bit width or loses sign/range representation
// (e.g. u64->u32, i64->i32, f64->f32, u64->i64, f64->i64).
[[nodiscard]] constexpr bool IsNarrowingExactTypeChange(TypeGUID fromExact, TypeGUID toExact) noexcept {
    if (fromExact == toExact || fromExact == kInvalidTypeGuid || toExact == kInvalidTypeGuid) {
        return false;
    }
    auto scalarBitWidth = [](TypeGUID g) noexcept -> uint32_t {
        switch (g) {
            case kExactTypeGuidInt8:
            case kExactTypeGuidUInt8:
                return 8u;
            case kExactTypeGuidInt16:
            case kExactTypeGuidUInt16:
                return 16u;
            case kExactTypeGuidInt32:
            case kExactTypeGuidUInt32:
            case kExactTypeGuidFloat32:
                return 32u;
            case kExactTypeGuidInt64:
            case kExactTypeGuidUInt64:
            case kExactTypeGuidFloat64:
                return 64u;
            default:
                return 0u;
        }
    };
    auto isSignedInt = [](TypeGUID g) noexcept -> bool {
        return g == kExactTypeGuidInt8 || g == kExactTypeGuidInt16 || g == kExactTypeGuidInt32 ||
               g == kExactTypeGuidInt64;
    };
    auto isUnsignedInt = [](TypeGUID g) noexcept -> bool {
        return g == kExactTypeGuidUInt8 || g == kExactTypeGuidUInt16 || g == kExactTypeGuidUInt32 ||
               g == kExactTypeGuidUInt64;
    };
    auto isFloat = [](TypeGUID g) noexcept -> bool {
        return g == kExactTypeGuidFloat32 || g == kExactTypeGuidFloat64;
    };

    const uint32_t fromBits = scalarBitWidth(fromExact);
    const uint32_t toBits = scalarBitWidth(toExact);
    if (fromBits == 0u || toBits == 0u) {
        return false;
    }
    if (isFloat(fromExact)) {
        // Float -> narrower float, or float -> any integer loses fractional/exponent range.
        return !isFloat(toExact) || toBits < fromBits;
    }
    if (isFloat(toExact)) {
        // 64-bit integers cannot be represented losslessly in f32 or f64 (53-bit significand).
        return fromBits >= 64u || (fromBits >= 32u && toBits <= 32u);
    }
    if (isSignedInt(fromExact) && isSignedInt(toExact)) {
        return toBits < fromBits;
    }
    if (isUnsignedInt(fromExact) && isUnsignedInt(toExact)) {
        return toBits < fromBits;
    }
    // Cross-sign integer conversion: unsigned -> signed of <= width loses top bit;
    // signed -> unsigned of any width loses negative range.
    if (isUnsignedInt(fromExact) && isSignedInt(toExact)) {
        return toBits <= fromBits;
    }
    if (isSignedInt(fromExact) && isUnsignedInt(toExact)) {
        return true;
    }
    return false;
}

// Returns true when changing a property's (VariantType, exactTypeGuid) narrows
// representational width, dimensionality, sign range, or string domain.
[[nodiscard]] constexpr bool IsNarrowingPropertyTypeChange(VariantType fromType, TypeGUID fromExact,
                                                           VariantType toType, TypeGUID toExact) noexcept {
    if (IsNarrowingVariantTypeChange(fromType, toType)) {
        return true;
    }
    if (IsNarrowingExactTypeChange(fromExact, toExact)) {
        return true;
    }
    if (fromType == VariantType::Int64 && fromExact == kInvalidTypeGuid && toType == VariantType::Int64 &&
        (toExact == kExactTypeGuidInt8 || toExact == kExactTypeGuidInt16 || toExact == kExactTypeGuidInt32 ||
         toExact == kExactTypeGuidUInt8 || toExact == kExactTypeGuidUInt16 || toExact == kExactTypeGuidUInt32)) {
        return true;
    }
    if (fromType == VariantType::Float64 && fromExact == kInvalidTypeGuid && toType == VariantType::Float64 &&
        toExact == kExactTypeGuidFloat32) {
        return true;
    }
    return false;
}

// Validates a schema identifier/field/alias name (non-empty, bounded by
// kMaxSchemaFieldNameLength, no embedded NUL or ASCII control characters).
[[nodiscard]] Result<void> ValidateSchemaEvolutionName(StringView name) noexcept;

// Validates all type, property, and alias names inside `type`, rejecting empty
// or oversized names, self-aliases, duplicate aliases, and intra-type alias cycles.
[[nodiscard]] Result<void> ValidateTypeAliasesAndNames(const TypeInfo& type) noexcept;

// Fail-closed JSON schema import enforcing size bounds, NUL-free UTF-8,
// structural JSON integrity, reflection ABI compatibility, bounded identifier
// lengths, and alias/name invariants. Leaves `targetDb` untouched on any error.
[[nodiscard]] Result<void> ImportSchemaForEvolution(ClassDB& targetDb, StringView json) noexcept;

struct SchemaDiffEntry {
    SchemaChangeKind kind = SchemaChangeKind::None;
    SchemaChangeSeverity severity = SchemaChangeSeverity::Info;
    ErrorCode errorCode = ErrorCode::Ok;
    TypeGUID ownerGuid = kInvalidTypeGuid;
    uint64_t stableFieldId = 0;
    uint32_t baselineVersion = 0;
    uint32_t candidateVersion = 0;
    VariantType baselineVariantType = VariantType::Nil;
    VariantType candidateVariantType = VariantType::Nil;
    PropertyFlags lostFlags = PropertyFlags::None;
    PropertyFlags addedFlags = PropertyFlags::None;
    String ownerName;
    String memberName;
    String previousName;
    String reason;
};

struct SchemaDiffReport {
    CompatibilityPolicy policy = CompatibilityPolicy::StrictBackward;
    bool isCompatible = true;
    bool requiresMigration = false;
    uint32_t breakingCount = 0;
    uint32_t migrationCount = 0;
    uint32_t additiveCount = 0;
    uint32_t infoCount = 0;
    Array<SchemaDiffEntry> entries;

    [[nodiscard]] bool HasBreakingChanges() const noexcept { return breakingCount != 0; }
};

// Produces a deterministic, canonical schema diff between `baseline` (vN) and
// `candidate` (vN+1) evaluated under `policy`.
[[nodiscard]] Result<SchemaDiffReport> CompareSchemas(const ClassDB& baseline, const ClassDB& candidate,
                                                      CompatibilityPolicy policy,
                                                      AllocatorContext allocator) noexcept;

[[nodiscard]] Result<SchemaDiffReport> CompareSchemas(const ClassDB& baseline, const ClassDB& candidate,
                                                      AllocatorContext allocator) noexcept;

// Produces a deterministic schema diff scoped to a single registered TypeGUID.
[[nodiscard]] Result<SchemaDiffReport> CompareTypeSchema(const ClassDB& baseline, const ClassDB& candidate,
                                                         TypeGUID typeGuid, CompatibilityPolicy policy,
                                                         AllocatorContext allocator) noexcept;

// Formats a SchemaDiffReport as deterministic, machine-readable JSON.
[[nodiscard]] Result<String> FormatSchemaDiffJson(const SchemaDiffReport& report,
                                                  AllocatorContext allocator) noexcept;

// Self-contained serialized/variant property bag for cross-version migration.
// Entries may carry a persistent stableFieldId, a field name, or both.
struct PropertyBagEntry {
    uint64_t stableFieldId = 0;
    String name;
    Variant value;
};

class PropertyBag {
public:
    PropertyBag() noexcept = default;
    explicit PropertyBag(AllocatorContext allocator) noexcept : m_allocator(allocator), m_entries(allocator) {}
    ~PropertyBag() = default;

    PropertyBag(const PropertyBag&) = delete;
    PropertyBag& operator=(const PropertyBag&) = delete;
    PropertyBag(PropertyBag&&) noexcept = default;
    PropertyBag& operator=(PropertyBag&&) noexcept = default;

    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t schemaVersion = 1;
    SchemaSemVer semanticVersion{};

    [[nodiscard]] AllocatorContext Allocator() const noexcept { return m_allocator; }
    [[nodiscard]] size_t Count() const noexcept { return m_entries.Size(); }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_entries.IsEmpty(); }

    [[nodiscard]] Result<void> SetById(uint64_t stableFieldId, StringView name, const Variant& value) noexcept;
    [[nodiscard]] Result<void> SetByName(StringView name, const Variant& value) noexcept;

    [[nodiscard]] const PropertyBagEntry* FindById(uint64_t stableFieldId) const noexcept;
    [[nodiscard]] const PropertyBagEntry* FindByName(StringView name) const noexcept;
    [[nodiscard]] const PropertyBagEntry* EntryAt(size_t index) const noexcept { return m_entries.TryGet(index); }

    void Clear() noexcept { m_entries.Clear(); }
    [[nodiscard]] Result<PropertyBag> TryClone(AllocatorContext allocator) const noexcept;
    [[nodiscard]] bool Equals(const PropertyBag& other) const noexcept;

private:
    AllocatorContext m_allocator{};
    Array<PropertyBagEntry> m_entries;
};

enum class MigrationStepKind : uint8_t {
    Keep = 0,
    RenameAlias = 1,
    HydrateDefault = 2,
    DropTombstoned = 3,
    Transform = 4,
};

[[nodiscard]] constexpr const char* MigrationStepKindName(MigrationStepKind kind) noexcept {
    switch (kind) {
        case MigrationStepKind::Keep: return "Keep";
        case MigrationStepKind::RenameAlias: return "RenameAlias";
        case MigrationStepKind::HydrateDefault: return "HydrateDefault";
        case MigrationStepKind::DropTombstoned: return "DropTombstoned";
        case MigrationStepKind::Transform: return "Transform";
    }
    return "Unknown";
}

using FieldTransformFn = Result<Variant> (*)(void* userContext, const Variant& oldValue,
                                             const PropertyInfo& targetProperty,
                                             AllocatorContext allocator) noexcept;

struct MigrationStep {
    MigrationStepKind kind = MigrationStepKind::Keep;
    uint64_t stableFieldId = 0;
    String sourceName;
    String targetName;
    VariantType sourceType = VariantType::Nil;
    VariantType targetType = VariantType::Nil;
    Variant defaultValue;
    FieldTransformFn transform = nullptr;
    void* transformContext = nullptr;
};

struct MigrationDescriptor {
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t fromSchemaVersion = 0;
    uint32_t toSchemaVersion = 0;
    SchemaSemVer fromSemanticVersion{};
    SchemaSemVer toSemanticVersion{};
    CompatibilityPolicy policy = CompatibilityPolicy::StrictBackward;
    Array<MigrationStep> steps;
    bool isValid = false;
};

struct MigrationOptions {
    bool validateHintBounds = true;
    bool validateEnumValues = true;
    bool rejectUnknownFields = true;
    bool allowVersionMatchNoOp = true;
};

struct MigrationReport {
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t fromSchemaVersion = 0;
    uint32_t toSchemaVersion = 0;
    uint32_t fieldsPreserved = 0;
    uint32_t fieldsRenamed = 0;
    uint32_t fieldsHydrated = 0;
    uint32_t fieldsDropped = 0;
    uint32_t fieldsTransformed = 0;
    bool rolledBack = false;
    uint64_t failedFieldId = 0;
    String failedFieldName;
    Error error{};
};

// Builds a deterministic cross-version migration descriptor for `typeGuid` from
// `sourceDb` (vN) to `targetDb` (vN+1). Fails if breaking changes violate `policy`.
[[nodiscard]] Result<MigrationDescriptor> BuildMigrationDescriptor(const ClassDB& sourceDb, const ClassDB& targetDb,
                                                                   TypeGUID typeGuid, CompatibilityPolicy policy,
                                                                   AllocatorContext allocator) noexcept;

// Attaches a deterministic custom field transformation callback to an existing
// field step in `descriptor`.
[[nodiscard]] Result<void> AttachFieldTransform(MigrationDescriptor& descriptor, uint64_t stableFieldId,
                                                FieldTransformFn fn, void* userContext) noexcept;

// Migrates `record` in place according to `descriptor` and `targetDb`.
// Transactional: stages all changes first and commits atomically; on any error,
// `record` is left completely unchanged and `outReport.rolledBack` is true.
[[nodiscard]] Result<void> MigrateRecord(const ClassDB& targetDb, const MigrationDescriptor& descriptor,
                                         PropertyBag& record, MigrationReport& outReport,
                                         const MigrationOptions& options = MigrationOptions{}) noexcept;

// Convenience overload: builds a MigrationDescriptor from `sourceDb` -> `targetDb`
// under `policy` and migrates `record` transactionally.
[[nodiscard]] Result<void> MigrateRecord(const ClassDB& sourceDb, const ClassDB& targetDb, PropertyBag& record,
                                         MigrationReport& outReport,
                                         CompatibilityPolicy policy = CompatibilityPolicy::StrictBackward,
                                         const MigrationOptions& options = MigrationOptions{}) noexcept;

} // namespace nova
