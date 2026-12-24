#pragma once

#include <stddef.h>
#include <stdint.h>

#include "hash/flat_hash_map.hpp"
#include "memory/allocator.hpp"
#include "registry/type_info.hpp"
#include "sequence/array.hpp"
#include "text/string_name.hpp"
#include "value/variant.hpp"

namespace nova {

// Structured first-incompatibility report produced by ClassDB::CheckCompatibilityDetailed.
// Non-allocating: StringViews borrow directly from the compared ClassDB instances or static literals.
struct CompatibilityIssue {
    enum class Kind : uint8_t {
        None = 0,
        EnumRemoved,
        EnumRenamed,
        EnumValueRemoved,
        EnumValueChanged,
        TypeRemoved,
        TypeRenamed,
        SchemaVersionDowngrade,
        PropertyRemoved,
        PropertyTypeChanged,
        PropertySaveFlagLost,
        PropertyObserveFlagLost,
        PropertyExportFlagLost,
        PropertyWritableFlagLost,
        TombstoneReused,
        TombstoneDropped,
        MethodIncompatible,
        SignalIncompatible,
        PropertyReadableFlagLost,
        PropertyAnimatableFlagLost,
        PropertyReplicatedFlagLost,
        SemanticVersionDowngrade,
        PropertyRemovedWithoutTombstone,
        PropertyRenamedWithoutAlias,
        PropertyTypeNarrowed,
        TypeLayoutIncompatible,
    };

    Kind kind = Kind::None;
    ErrorCode code = ErrorCode::Ok;
    TypeGUID ownerGuid = kInvalidTypeGuid;
    uint64_t stableFieldId = 0;
    uint32_t detailPosition = 0;
    StringView ownerName{};
    StringView memberName{};
    StringView reason{};
};

// Reflection metadata center (REF-01..05, docs/scripting.md §2.2-2.3).
// Persistent identity is TypeGUID / (TypeGUID, stableFieldId); TypeID,
// PropertyID, MethodID and SignalID are dense runtime identifiers and never
// appear in exported schema or persisted data.
//
// Registration is transactional: any invalid field/method/enum or allocation
// failure leaves the registry exactly as it was. Reset() increments Generation
// so cached pointers/generations obtained before rebuild are rejected.
class ClassDB {
public:
    ClassDB() noexcept = default;
    explicit ClassDB(AllocatorContext allocator) noexcept;
    ~ClassDB() = default;

    ClassDB(const ClassDB&) = delete;
    ClassDB& operator=(const ClassDB&) = delete;
    ClassDB(ClassDB&&) = delete;
    ClassDB& operator=(ClassDB&&) = delete;

    struct CachedType {
        TypeID id = kInvalidTypeId;
        uint64_t generation = 0;
        const TypeInfo* info = nullptr;
        const ClassDB* owner = nullptr;
    };

    [[nodiscard]] AllocatorContext Allocator() const noexcept { return m_allocator; }
    [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
    [[nodiscard]] bool IsFrozen() const noexcept { return m_frozen; }
    [[nodiscard]] size_t TypeCount() const noexcept { return m_types.Size(); }
    [[nodiscard]] size_t EnumCount() const noexcept { return m_enums.Size(); }

    [[nodiscard]] Result<StringName> InternName(StringView text) noexcept;
    [[nodiscard]] Result<TypeID> RegisterType(const TypeInfo& info) noexcept;
    [[nodiscard]] Result<void> RegisterEnum(const EnumInfo& info) noexcept;
    [[nodiscard]] Result<void> Freeze() noexcept;
    void Reset() noexcept;

    [[nodiscard]] const TypeInfo* FindById(TypeID id) const noexcept;
    [[nodiscard]] const TypeInfo* FindByGuid(TypeGUID guid) const noexcept;
    [[nodiscard]] const TypeInfo* FindByName(StringName name) const noexcept;
    [[nodiscard]] const TypeInfo* FindByName(StringView name) const noexcept;
    [[nodiscard]] const EnumInfo* FindEnumByGuid(TypeGUID guid) const noexcept;
    [[nodiscard]] const EnumInfo* FindEnumByName(StringView name) const noexcept;
    [[nodiscard]] const PropertyInfo* FindProperty(TypeID typeId, uint64_t stableFieldId) const noexcept;
    [[nodiscard]] const PropertyInfo* FindPropertyByName(TypeID typeId, StringView name) const noexcept;
    [[nodiscard]] const PropertyInfo* FindPropertyByNameOrAlias(TypeID typeId, StringView name,
                                                                bool* outMatchedViaAlias = nullptr) const noexcept;
    [[nodiscard]] bool IsTombstoneFieldId(TypeID typeId, uint64_t stableFieldId) const noexcept;
    [[nodiscard]] const MethodInfo* FindMethod(TypeID typeId, MethodID methodId) const noexcept;
    [[nodiscard]] const TypeInfo* TypeAt(size_t index) const noexcept;
    [[nodiscard]] const EnumInfo* EnumAt(size_t index) const noexcept;

    [[nodiscard]] Result<MethodID> ResolveMethod(TypeID typeId, StringName name,
                                                 Span<const VariantType> argTypes) const noexcept;

    [[nodiscard]] Result<CachedType> CacheType(TypeID id) const noexcept;
    [[nodiscard]] const TypeInfo* Resolve(const CachedType& cached) const noexcept;

    // Canonical, deterministic JSON generated from persistent metadata only.
    // Sorted by TypeGUID/enum GUID/stableFieldId/signature; paths, timestamps
    // and runtime dense IDs never appear in the output or its digest.
    [[nodiscard]] Result<String> ExportApiSchemaJson() const noexcept;

    // Imports a canonical/exported API schema JSON document into this registry.
    // Transactional: fails cleanly without modifying *this if validation fails.
    [[nodiscard]] Result<void> ImportApiSchemaJson(StringView json) noexcept;

    // Deterministic 64-bit FNV-1a signature over the canonical exported API schema.
    [[nodiscard]] Result<uint64_t> ComputeSchemaHash() const noexcept;

    // Checks backwards compatibility of this registry against an earlier baseline
    // in canonical sorted order. Rejects removed TypeGUID/EnumGUID, schemaVersion
    // downgrade, renamed GUIDs, incompatible concrete type layout changes
    // (alignment change, size shrink, lost trivial relocatability, or same-version
    // layout mutation), removed/renumbered enum values, removed/retyped/narrowed
    // stableFieldId properties (including exactTypeGuid changes), lost contract
    // flags, tombstoned field ID reuse or drop, or incompatible methods/signals.
    [[nodiscard]] Result<void> CheckCompatibilityWith(const ClassDB& baseline) const noexcept;
    [[nodiscard]] Result<void> CheckCompatibilityDetailed(const ClassDB& baseline,
                                                          CompatibilityIssue& outFirstIssue) const noexcept;

    // Strict ABI layout check: rejects any change in size, alignment, or
    // isTriviallyRelocatable for existing baseline TypeGUIDs in canonical order
    // (including additive size growth across schemaVersion bumps).
    [[nodiscard]] Result<void> CheckLayoutCompatibilityWith(const ClassDB& baseline,
                                                            CompatibilityIssue& outFirstIssue) const noexcept;

private:
    friend struct ClassDBValidationAccess;

    AllocatorContext m_allocator{};
    StringInternTable m_names;
    Array<TypeInfo> m_types;
    FlatHashMap<TypeGUID, TypeID> m_typeByGuid;
    FlatHashMap<StringName, TypeID> m_typeByName;
    Array<EnumInfo> m_enums;
    FlatHashMap<TypeGUID, uint32_t> m_enumByGuid;
    FlatHashMap<StringName, uint32_t> m_enumByName;
    uint64_t m_generation = 1;
    uint64_t m_nextMethodId = 1;
    uint64_t m_nextSignalId = 1;
    bool m_frozen = false;
};

// Validates a remote/persisted schema header against this engine's compiled
// reflection schema version and ABI major/minor.
[[nodiscard]] Result<void> ValidateReflectionAbi(uint32_t schemaVersion, uint32_t abiMajor,
                                                 uint32_t abiMinor) noexcept;

} // namespace nova
