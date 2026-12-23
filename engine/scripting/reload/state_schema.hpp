#pragma once

// RELOAD-02: stable-field-ID state schema and migration. Field identity is
// (TypeGUID, non-zero stableFieldId) derived from reflection metadata; neither
// byte offsets nor array indices are persisted or used for matching.

#include "reload_types.hpp"

#include "registry/class_db.hpp"
#include "value/variant.hpp"

namespace nova::reload {

struct StateField {
    uint64_t stableFieldId = 0;
    VariantType variantType = VariantType::Nil;
    TypeGUID exactTypeGuid = kInvalidTypeGuid;
    Variant defaultValue;
    char name[64]{};
    PropertyFlags flags = PropertyFlags::None;
};

struct StateSchema {
    TypeGUID typeGuid = 0;
    Array<StateField> fields;
    Array<uint64_t> tombstoneFieldIds;

    explicit StateSchema(AllocatorContext allocator) noexcept
        : fields(allocator), tombstoneFieldIds(allocator) {}
    StateSchema(StateSchema&&) noexcept = default;
    StateSchema& operator=(StateSchema&&) noexcept = default;
    StateSchema(const StateSchema&) = delete;
    StateSchema& operator=(const StateSchema&) = delete;

    [[nodiscard]] const StateField* Find(uint64_t stableFieldId) const noexcept;
    [[nodiscard]] bool IsTombstone(uint64_t stableFieldId) const noexcept;
    [[nodiscard]] size_t FieldCount() const noexcept { return fields.Size(); }
    [[nodiscard]] size_t TombstoneCount() const noexcept { return tombstoneFieldIds.Size(); }
};

struct StateEntry {
    uint64_t stableFieldId = 0;
    Variant value;
};

struct MigrationStats;

class StateInstance {
public:
    explicit StateInstance(AllocatorContext allocator) noexcept
        : m_allocator(allocator), m_fields(allocator) {}
    StateInstance(StateInstance&&) noexcept = default;
    StateInstance& operator=(StateInstance&&) noexcept = default;
    StateInstance(const StateInstance&) = delete;
    StateInstance& operator=(const StateInstance&) = delete;

    [[nodiscard]] Result<void> InitializeDefaults(const StateSchema& schema,
                                                 ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> CloneFrom(const StateInstance& source,
                                         ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] Result<void> Set(uint64_t stableFieldId, const Variant& value,
                                   ReloadDiagnostic* diagnostic = nullptr) noexcept;
    [[nodiscard]] const Variant* Find(uint64_t stableFieldId) const noexcept;
    [[nodiscard]] TypeGUID TypeGuid() const noexcept { return m_typeGuid; }
    [[nodiscard]] size_t FieldCount() const noexcept { return m_fields.Size(); }
    [[nodiscard]] Span<const StateEntry> Entries() const noexcept { return m_fields.AsSpan(); }
    void Clear() noexcept;

private:
    friend Result<void> MigrateState(AllocatorContext, const StateSchema&, const StateSchema&,
                                     const StateInstance&, StateInstance&, MigrationStats&,
                                     ReloadDiagnostic*) noexcept;

    AllocatorContext m_allocator;
    TypeGUID m_typeGuid = 0;
    Array<StateEntry> m_fields;
};

// Reads persistent (Save or Observe) properties and tombstoneFieldIds from ClassDB metadata.
[[nodiscard]] Result<StateSchema> BuildStateSchemaFromType(AllocatorContext allocator, const ClassDB& db,
                                                           TypeGUID typeGuid,
                                                           ReloadDiagnostic* diagnostic = nullptr) noexcept;
[[nodiscard]] Result<void> ValidateStateSchema(const StateSchema& schema,
                                               ReloadDiagnostic* diagnostic = nullptr) noexcept;
// Validates a candidate StateSchema against a frozen ClassDB type table (C19-01 contract):
// verifies both sides of the Save/Observe projection, exact types, capabilities and tombstones.
[[nodiscard]] Result<void> ValidateStateSchemaAgainstClassDB(const ClassDB& db, const StateSchema& schema,
                                                             ReloadDiagnostic* diagnostic = nullptr) noexcept;
// Bind an unannotated script declaration to the frozen contract. Failure never
// partially publishes permissions into the candidate.
[[nodiscard]] Result<void> BindStateSchemaToClassDB(const ClassDB& db, StateSchema& candidate,
                                                    ReloadDiagnostic* diagnostic = nullptr) noexcept;
// Preflight applies to the program itself, including programs with no live instances.
// Removing reflected or exact-typed fields requires an explicit tombstone. Fully
// dynamic scripts without a published field contract can change their local slots.
[[nodiscard]] Result<void> ValidateStateEvolution(const StateSchema& source, const StateSchema& target,
                                                  ReloadDiagnostic* diagnostic = nullptr) noexcept;
// Checks candidate ClassDB compatibility against baseline ClassDB via ClassDB::CheckCompatibilityDetailed
// and surfaces the deterministic first incompatibility in ReloadDiagnostic.
[[nodiscard]] Result<void> CheckClassDBMigrationCompatibility(const ClassDB& baselineDb,
                                                              const ClassDB& candidateDb,
                                                              ReloadDiagnostic* diagnostic = nullptr) noexcept;
[[nodiscard]] Result<void> ValidateStateInstance(const StateSchema& schema, const StateInstance& state,
                                                 ReloadDiagnostic* diagnostic = nullptr) noexcept;

struct MigrationStats {
    uint32_t preservedFields = 0;
    uint32_t addedFields = 0;
    uint32_t droppedFields = 0;
    FixedArray<uint64_t, 16> droppedIds{};
    uint32_t droppedIdCount = 0;
};

// Matches fields by stableFieldId, copies compatible values, initializes added
// fields from their declared defaults and counts dropped fields explicitly.
// On any incompatibility output, source and stats remain untouched and a
// structured Migration diagnostic is written.
[[nodiscard]] Result<void> MigrateState(AllocatorContext allocator, const StateSchema& sourceSchema,
                                        const StateSchema& targetSchema, const StateInstance& source,
                                        StateInstance& output, MigrationStats& stats,
                                        ReloadDiagnostic* diagnostic = nullptr) noexcept;

} // namespace nova::reload
