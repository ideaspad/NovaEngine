#include "state_schema.hpp"

#include <string.h>

namespace nova::reload {
namespace {

constexpr PropertyFlags kBindingCapabilities = PropertyFlags::Save | PropertyFlags::Observe |
    PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Export |
    PropertyFlags::Animatable | PropertyFlags::Replicated;

bool LosesCapability(PropertyFlags source, PropertyFlags target) noexcept {
    return (source & kBindingCapabilities & target) != (source & kBindingCapabilities);
}

void FailDiag(ReloadDiagnostic* diagnostic, ErrorCode code, ReloadPhase phase, const char* message,
              uint64_t fieldId = 0) noexcept {
    if (diagnostic != nullptr) {
        SetDiagnostic(*diagnostic, code, phase, StringView(message), 0, 0, fieldId);
    }
}

Error FailResult(ReloadDiagnostic* diagnostic, ErrorCode code, ReloadPhase phase, const char* message,
                 uint64_t fieldId = 0) noexcept {
    FailDiag(diagnostic, code, phase, message, fieldId);
    if (diagnostic != nullptr) {
        return diagnostic->error;
    }
    return Error{code, StringView("Reload"), StringView("reload failure"), 0};
}

void CopyFieldName(char (&destination)[64], StringView source) noexcept {
    const size_t limit = source.Size() < 63 ? source.Size() : 63;
    for (size_t i = 0; i < limit; ++i) {
        destination[i] = source[i];
    }
    destination[limit] = '\0';
}

size_t AppendText(char* buffer, size_t capacity, size_t at, const char* text) noexcept {
    if (text == nullptr) {
        return at;
    }
    for (size_t i = 0; text[i] != '\0' && at + 1 < capacity; ++i) {
        buffer[at++] = text[i];
    }
    buffer[at] = '\0';
    return at;
}

size_t AppendUnsigned(char* buffer, size_t capacity, size_t at, uint64_t value) noexcept {
    char digits[24]{};
    size_t count = 0;
    do {
        digits[count++] = static_cast<char>('0' + (value % 10u));
        value /= 10u;
    } while (value != 0u);
    while (count > 0u && at + 1 < capacity) {
        buffer[at++] = digits[--count];
    }
    buffer[at] = '\0';
    return at;
}

Error FailTypeChange(ReloadDiagnostic* diagnostic, uint64_t fieldId, VariantType fromType, VariantType toType,
                     TypeGUID fromGuid, TypeGUID toGuid) noexcept {
    char detail[256]{};
    size_t at = 0;
    at = AppendText(detail, sizeof(detail), at, "incompatible field type change field=");
    at = AppendUnsigned(detail, sizeof(detail), at, fieldId);
    at = AppendText(detail, sizeof(detail), at, " from=");
    at = AppendText(detail, sizeof(detail), at, VariantTypeName(fromType));
    at = AppendText(detail, sizeof(detail), at, " to=");
    at = AppendText(detail, sizeof(detail), at, VariantTypeName(toType));
    if (fromGuid != toGuid) {
        at = AppendText(detail, sizeof(detail), at, " exactFrom=");
        at = AppendUnsigned(detail, sizeof(detail), at, fromGuid);
        at = AppendText(detail, sizeof(detail), at, " exactTo=");
        at = AppendUnsigned(detail, sizeof(detail), at, toGuid);
    }
    (void)at;
    if (diagnostic != nullptr) {
        SetDiagnostic(*diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                      StringView(detail, strlen(detail)), 0, 0, fieldId);
        return diagnostic->error;
    }
    return Error{ErrorCode::IncompatibleContent, StringView("Reload"),
                 StringView("incompatible field type change"), 0};
}

} // namespace

const StateField* StateSchema::Find(uint64_t stableFieldId) const noexcept {
    for (size_t i = 0; i < fields.Size(); ++i) {
        if (fields.Data()[i].stableFieldId == stableFieldId) {
            return fields.Data() + i;
        }
    }
    return nullptr;
}

bool StateSchema::IsTombstone(uint64_t stableFieldId) const noexcept {
    if (stableFieldId == 0u) {
        return false;
    }
    for (size_t i = 0; i < tombstoneFieldIds.Size(); ++i) {
        if (tombstoneFieldIds.Data()[i] == stableFieldId) {
            return true;
        }
    }
    return false;
}

Result<void> ValidateStateSchema(const StateSchema& schema, ReloadDiagnostic* diagnostic) noexcept {
    if (schema.typeGuid == 0) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare, "state schema missing TypeGUID"));
    }
    if (schema.fields.Size() > 64) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfCapacity, ReloadPhase::Prepare, "state schema field capacity"));
    }
    if (schema.tombstoneFieldIds.Size() > 64) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfCapacity, ReloadPhase::Prepare, "state schema tombstone capacity"));
    }
    for (size_t i = 0; i < schema.tombstoneFieldIds.Size(); ++i) {
        const uint64_t tombId = schema.tombstoneFieldIds.Data()[i];
        if (tombId == 0u) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare,
                           "state schema has zero tombstoneFieldId"));
        }
        for (size_t j = 0; j < i; ++j) {
            if (schema.tombstoneFieldIds.Data()[j] == tombId) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::AlreadyExists, ReloadPhase::Prepare,
                               "duplicate tombstoneFieldId in state schema", tombId));
            }
        }
    }
    for (size_t i = 0; i < schema.fields.Size(); ++i) {
        const StateField& field = schema.fields.Data()[i];
        if (field.stableFieldId == 0) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare,
                           "state schema field has zero stableFieldId"));
        }
        if (HasForbiddenTransientSave(field.flags)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::InvalidArgument, ReloadPhase::Prepare,
                           "state schema field combines Transient and Save", field.stableFieldId));
        }
        if (schema.IsTombstone(field.stableFieldId)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "active field reuses tombstoneFieldId", field.stableFieldId));
        }
        for (size_t j = 0; j < i; ++j) {
            if (schema.fields.Data()[j].stableFieldId == field.stableFieldId) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::AlreadyExists, ReloadPhase::Prepare,
                               "duplicate stableFieldId in state schema", field.stableFieldId));
            }
        }
        if (!IsSupportedVariantType(field.variantType) || field.variantType == VariantType::Nil) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "unsupported state field type", field.stableFieldId));
        }
        if (field.defaultValue.Validate().IsErr() || field.defaultValue.Type() != field.variantType) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "state field default type mismatch", field.stableFieldId));
        }
    }
    return Result<void>::Success();
}

Result<StateSchema> BuildStateSchemaFromType(AllocatorContext allocator, const ClassDB& db, TypeGUID typeGuid,
                                             ReloadDiagnostic* diagnostic) noexcept {
    if (!allocator.IsValid()) {
        return Result<StateSchema>::Failure(Error{ErrorCode::OutOfMemory, StringView("Reload"),
                                                  StringView("allocator unavailable"), 0});
    }
    const TypeInfo* info = db.FindByGuid(typeGuid);
    if (info == nullptr) {
        return Result<StateSchema>::Failure(
            FailResult(diagnostic, ErrorCode::NotFound, ReloadPhase::Prepare, "reflection type not found"));
    }
    StateSchema schema(allocator);
    schema.typeGuid = typeGuid;
    if (!schema.fields.Reserve(info->properties.Size())) {
        return Result<StateSchema>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "state schema allocation"));
    }
    if (!schema.tombstoneFieldIds.Reserve(info->tombstoneFieldIds.Size())) {
        return Result<StateSchema>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "state tombstone allocation"));
    }
    for (size_t i = 0; i < info->tombstoneFieldIds.Size(); ++i) {
        const uint64_t tombId = *info->tombstoneFieldIds.TryGet(i);
        if (!schema.tombstoneFieldIds.TryPushBack(tombId)) {
            return Result<StateSchema>::Failure(
                FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "state tombstone push"));
        }
    }
    for (size_t i = 0; i < info->properties.Size(); ++i) {
        const PropertyInfo& property = *info->properties.TryGet(i);
        if (!HasFlag(property.flags, PropertyFlags::Save) && !HasFlag(property.flags, PropertyFlags::Observe)) {
            continue;
        }
        StateField field;
        field.stableFieldId = property.stableFieldId;
        field.variantType = property.variantType;
        field.exactTypeGuid = property.exactTypeGuid;
        field.defaultValue = property.defaultValue;
        field.flags = property.flags;
        CopyFieldName(field.name, property.name.View());
        if (!schema.fields.TryPushBack(field)) {
            return Result<StateSchema>::Failure(
                FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "state field allocation"));
        }
    }
    auto valid = ValidateStateSchema(schema, diagnostic);
    if (!valid) {
        return valid.GetError();
    }
    return Result<StateSchema>::Success(std::move(schema));
}

Result<void> ValidateStateSchemaAgainstClassDB(const ClassDB& db, const StateSchema& schema,
                                               ReloadDiagnostic* diagnostic) noexcept {
    if (!db.IsFrozen()) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::InvalidState, ReloadPhase::Prepare, "ClassDB is not frozen"));
    }
    auto valid = ValidateStateSchema(schema, diagnostic);
    if (!valid) {
        return valid;
    }
    const TypeInfo* info = db.FindByGuid(schema.typeGuid);
    if (info == nullptr) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::NotFound, ReloadPhase::Prepare, "reflection type not found in ClassDB"));
    }
    for (size_t i = 0; i < info->tombstoneFieldIds.Size(); ++i) {
        const uint64_t tombId = *info->tombstoneFieldIds.TryGet(i);
        if (schema.Find(tombId) != nullptr) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "candidate state schema reuses ClassDB tombstoneFieldId", tombId));
        }
        if (!schema.IsTombstone(tombId)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "candidate state schema dropped ClassDB tombstoneFieldId", tombId));
        }
    }
    // A candidate cannot silently stop exporting an old field or mark a
    // currently active ID as retired in only one consumer.
    uint64_t missing = 0;
    for (size_t i = 0; i < info->properties.Size(); ++i) {
        const PropertyInfo& prop = *info->properties.TryGet(i);
        if ((HasFlag(prop.flags, PropertyFlags::Save) || HasFlag(prop.flags, PropertyFlags::Observe)) &&
            schema.Find(prop.stableFieldId) == nullptr && (missing == 0 || prop.stableFieldId < missing)) {
            missing = prop.stableFieldId;
        }
    }
    if (missing != 0) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                       "candidate missing required ClassDB field", missing));
    }
    for (size_t i = 0; i < schema.tombstoneFieldIds.Size(); ++i) {
        const uint64_t id = schema.tombstoneFieldIds.Data()[i];
        if (!db.IsTombstoneFieldId(info->typeId, id)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "candidate tombstone absent from ClassDB", id));
        }
    }
    for (size_t i = 0; i < schema.fields.Size(); ++i) {
        const StateField& field = schema.fields.Data()[i];
        if (db.IsTombstoneFieldId(info->typeId, field.stableFieldId)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "candidate field is tombstoned in ClassDB", field.stableFieldId));
        }
        const PropertyInfo* prop = db.FindProperty(info->typeId, field.stableFieldId);
        if (prop == nullptr) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "candidate field absent from ClassDB", field.stableFieldId));
        }
        if (!HasFlag(prop->flags, PropertyFlags::Save) && !HasFlag(prop->flags, PropertyFlags::Observe)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "ClassDB field missing Save/Observe contract flag", field.stableFieldId));
        }
        if (prop->variantType != field.variantType || prop->exactTypeGuid != field.exactTypeGuid) {
            return Result<void>::Failure(FailTypeChange(diagnostic, field.stableFieldId,
                                                        prop->variantType, field.variantType,
                                                        prop->exactTypeGuid, field.exactTypeGuid));
        }
        // These are the two primitive types declared by the script layout
        // writer. In particular an added field must start with the same value
        // on both sides of the bridge.
        if (field.variantType == VariantType::Bool) {
            bool actual = false, expected = false;
            if (!field.defaultValue.TryGetBool(actual) || !prop->defaultValue.TryGetBool(expected) ||
                actual != expected) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                               "boolean default differs from ClassDB", field.stableFieldId));
            }
        } else if (field.variantType == VariantType::Int64) {
            int64_t actual = 0, expected = 0;
            if (!field.defaultValue.TryGetInt64(actual) || !prop->defaultValue.TryGetInt64(expected) ||
                actual != expected) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                               "integer default differs from ClassDB", field.stableFieldId));
            }
        }
        // A script describe() without permission metadata borrows the frozen
        // contract. An explicit declaration must match that same revision.
        if (field.flags != PropertyFlags::None && field.flags != prop->flags) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Prepare,
                           "candidate field flags differ from ClassDB", field.stableFieldId));
        }
    }
    return Result<void>::Success();
}

Result<void> BindStateSchemaToClassDB(const ClassDB& db, StateSchema& candidate,
                                      ReloadDiagnostic* diagnostic) noexcept {
    const auto valid = ValidateStateSchemaAgainstClassDB(db, candidate, diagnostic);
    if (!valid) {
        return valid;
    }
    // The table is frozen and every lookup was verified above. Carry the
    // capabilities forward even after the caller releases its ClassDB.
    const TypeID typeId = db.FindByGuid(candidate.typeGuid)->typeId;
    for (size_t i = 0; i < candidate.fields.Size(); ++i) {
        auto& field = candidate.fields.Data()[i];
        field.flags = db.FindProperty(typeId, field.stableFieldId)->flags;
    }
    return Result<void>::Success();
}

Result<void> CheckClassDBMigrationCompatibility(const ClassDB& baselineDb, const ClassDB& candidateDb,
                                                ReloadDiagnostic* diagnostic) noexcept {
    CompatibilityIssue firstIssue{};
    auto compat = candidateDb.CheckCompatibilityDetailed(baselineDb, firstIssue);
    if (compat.IsOk()) {
        return Result<void>::Success();
    }
    char detail[320]{};
    size_t at = 0;
    at = AppendText(detail, sizeof(detail), at, "ClassDB incompatibility: ");
    if (!firstIssue.reason.IsEmpty()) {
        for (size_t i = 0; i < firstIssue.reason.Size() && at + 1 < sizeof(detail); ++i) {
            detail[at++] = firstIssue.reason[i];
        }
        detail[at] = '\0';
    } else {
        at = AppendText(detail, sizeof(detail), at, "schema mismatch");
    }
    if (firstIssue.stableFieldId != 0u) {
        at = AppendText(detail, sizeof(detail), at, " field=");
        at = AppendUnsigned(detail, sizeof(detail), at, firstIssue.stableFieldId);
    }
    (void)at;
    const ErrorCode code = firstIssue.code != ErrorCode::Ok ? firstIssue.code : compat.Code();
    if (diagnostic != nullptr) {
        SetDiagnostic(*diagnostic, code, ReloadPhase::Migration, StringView(detail, strlen(detail)),
                      0, 0, firstIssue.stableFieldId);
        return Result<void>::Failure(diagnostic->error);
    }
    return Result<void>::Failure(Error{code, StringView("Reload"), StringView("ClassDB incompatibility"), 0});
}

Result<void> ValidateStateInstance(const StateSchema& schema, const StateInstance& state,
                                   ReloadDiagnostic* diagnostic) noexcept {
    auto schemaValid = ValidateStateSchema(schema, diagnostic);
    if (!schemaValid) {
        return schemaValid;
    }
    if (state.TypeGuid() != schema.typeGuid) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                       "state instance TypeGUID mismatch"));
    }
    if (state.FieldCount() != schema.fields.Size()) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                       "state instance field count mismatch"));
    }
    const Span<const StateEntry> entries = state.Entries();
    for (size_t i = 0; i < schema.fields.Size(); ++i) {
        const StateField& field = schema.fields.Data()[i];
        const Variant* value = state.Find(field.stableFieldId);
        if (value == nullptr || value->Type() != field.variantType) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                           "state instance missing compatible field", field.stableFieldId));
        }
    }
    for (size_t i = 0; i < entries.Size(); ++i) {
        const StateEntry& entry = entries.Data()[i];
        const StateField* field = schema.Find(entry.stableFieldId);
        if (field == nullptr || entry.value.Type() != field->variantType) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                           "state instance has unknown or mistyped field", entry.stableFieldId));
        }
        for (size_t j = 0; j < i; ++j) {
            if (entries.Data()[j].stableFieldId == entry.stableFieldId) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                               "state instance has duplicate field", entry.stableFieldId));
            }
        }
    }
    return Result<void>::Success();
}

Result<void> StateInstance::InitializeDefaults(const StateSchema& schema, ReloadDiagnostic* diagnostic) noexcept {
    auto valid = ValidateStateSchema(schema, diagnostic);
    if (!valid) {
        return valid;
    }
    Array<StateEntry> draft(m_allocator);
    if (!draft.Reserve(schema.fields.Size())) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration, "state instance allocation"));
    }
    for (size_t i = 0; i < schema.fields.Size(); ++i) {
        StateEntry entry;
        entry.stableFieldId = schema.fields.Data()[i].stableFieldId;
        entry.value = schema.fields.Data()[i].defaultValue;
        if (!draft.TryPushBack(std::move(entry))) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration, "state entry allocation"));
        }
    }
    m_typeGuid = schema.typeGuid;
    m_fields = std::move(draft);
    return Result<void>::Success();
}

Result<void> StateInstance::CloneFrom(const StateInstance& source, ReloadDiagnostic* diagnostic) noexcept {
    Array<StateEntry> draft(m_allocator);
    if (!draft.Reserve(source.m_fields.Size())) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Call, "state clone allocation"));
    }
    for (size_t i = 0; i < source.m_fields.Size(); ++i) {
        StateEntry entry;
        entry.stableFieldId = source.m_fields.Data()[i].stableFieldId;
        entry.value = source.m_fields.Data()[i].value;
        if (!draft.TryPushBack(std::move(entry))) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Call, "state clone entry allocation"));
        }
    }
    m_typeGuid = source.m_typeGuid;
    m_fields = std::move(draft);
    return Result<void>::Success();
}

const Variant* StateInstance::Find(uint64_t stableFieldId) const noexcept {
    for (size_t i = 0; i < m_fields.Size(); ++i) {
        if (m_fields.Data()[i].stableFieldId == stableFieldId) {
            return &m_fields.Data()[i].value;
        }
    }
    return nullptr;
}

Result<void> StateInstance::Set(uint64_t stableFieldId, const Variant& value, ReloadDiagnostic* diagnostic) noexcept {
    for (size_t i = 0; i < m_fields.Size(); ++i) {
        StateEntry& entry = m_fields.Data()[i];
        if (entry.stableFieldId == stableFieldId) {
            if (entry.value.Type() != value.Type()) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Call,
                               "state field value type mismatch", stableFieldId));
            }
            entry.value = value;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(
        FailResult(diagnostic, ErrorCode::NotFound, ReloadPhase::Call, "state field not found", stableFieldId));
}

void StateInstance::Clear() noexcept {
    m_typeGuid = 0;
    m_fields.Clear();
}

Result<void> ValidateStateEvolution(const StateSchema& sourceSchema, const StateSchema& targetSchema,
                                    ReloadDiagnostic* diagnostic) noexcept {
    auto sourceSchemaValid = ValidateStateSchema(sourceSchema, diagnostic);
    if (!sourceSchemaValid) {
        if (diagnostic != nullptr) {
            diagnostic->phase = ReloadPhase::Migration;
        }
        return sourceSchemaValid;
    }
    auto targetSchemaValid = ValidateStateSchema(targetSchema, diagnostic);
    if (!targetSchemaValid) {
        if (diagnostic != nullptr) {
            diagnostic->phase = ReloadPhase::Migration;
        }
        return targetSchemaValid;
    }
    if (sourceSchema.typeGuid != targetSchema.typeGuid) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                       "incompatible state TypeGUID change"));
    }
    for (size_t i = 0; i < sourceSchema.tombstoneFieldIds.Size(); ++i) {
        const uint64_t tombId = sourceSchema.tombstoneFieldIds.Data()[i];
        if (targetSchema.Find(tombId) != nullptr) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                           "candidate schema reuses tombstoneFieldId", tombId));
        }
        if (!targetSchema.IsTombstone(tombId)) {
            return Result<void>::Failure(
                FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                           "candidate schema dropped tombstoneFieldId", tombId));
        }
    }
    // Report the lowest affected stable ID, independent of registration order.
    // Unbound scripts with only local, untyped slots have no reflection contract.
    const StateField* changed = nullptr;
    const StateField* replacement = nullptr;
    for (size_t i = 0; i < sourceSchema.fields.Size(); ++i) {
        const StateField& old = sourceSchema.fields.Data()[i];
        const StateField* next = targetSchema.Find(old.stableFieldId);
        const bool published = old.flags != PropertyFlags::None || old.exactTypeGuid != kInvalidTypeGuid ||
                               sourceSchema.TombstoneCount() != 0 || targetSchema.TombstoneCount() != 0;
        const bool incompatible = next != nullptr
            ? old.variantType != next->variantType || old.exactTypeGuid != next->exactTypeGuid ||
                  LosesCapability(old.flags, next->flags)
            : published && !targetSchema.IsTombstone(old.stableFieldId);
        if (incompatible && (changed == nullptr || old.stableFieldId < changed->stableFieldId)) {
            changed = &old;
            replacement = next;
        }
    }
    if (changed == nullptr) {
        return Result<void>::Success();
    }
    if (replacement == nullptr) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                       "removed field missing tombstoneFieldId", changed->stableFieldId));
    }
    if (changed->variantType != replacement->variantType || changed->exactTypeGuid != replacement->exactTypeGuid) {
        return Result<void>::Failure(FailTypeChange(diagnostic, changed->stableFieldId,
                                                   changed->variantType, replacement->variantType,
                                                   changed->exactTypeGuid, replacement->exactTypeGuid));
    }
    return Result<void>::Failure(
        FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                   "field lost binding capability", changed->stableFieldId));
}

Result<void> MigrateState(AllocatorContext allocator, const StateSchema& sourceSchema,
                          const StateSchema& targetSchema, const StateInstance& source, StateInstance& output,
                          MigrationStats& stats, ReloadDiagnostic* diagnostic) noexcept {
    auto evolution = ValidateStateEvolution(sourceSchema, targetSchema, diagnostic);
    if (!evolution) {
        return evolution;
    }
    auto sourceValid = ValidateStateInstance(sourceSchema, source, diagnostic);
    if (!sourceValid) {
        if (diagnostic != nullptr) {
            diagnostic->phase = ReloadPhase::Migration;
        }
        return sourceValid;
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration, "migration allocator unavailable"));
    }
    StateInstance draft(allocator);
    draft.m_typeGuid = targetSchema.typeGuid;
    if (!draft.m_fields.Reserve(targetSchema.fields.Size())) {
        return Result<void>::Failure(
            FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration, "migration state allocation"));
    }
    MigrationStats draftStats{};
    for (size_t i = 0; i < targetSchema.fields.Size(); ++i) {
        const StateField& targetField = targetSchema.fields.Data()[i];
        const StateField* oldField = sourceSchema.Find(targetField.stableFieldId);
        if (oldField != nullptr) {
            const Variant* oldValue = source.Find(targetField.stableFieldId);
            if (oldValue == nullptr || oldValue->Type() != targetField.variantType) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                               "source state missing compatible field", targetField.stableFieldId));
            }
            StateEntry entry;
            entry.stableFieldId = targetField.stableFieldId;
            entry.value = *oldValue;
            if (!draft.m_fields.TryPushBack(std::move(entry))) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration,
                               "migration preserved field allocation", targetField.stableFieldId));
            }
            ++draftStats.preservedFields;
        } else {
            StateEntry entry;
            entry.stableFieldId = targetField.stableFieldId;
            entry.value = targetField.defaultValue;
            if (entry.value.Type() != targetField.variantType) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Migration,
                               "added field default type mismatch", targetField.stableFieldId));
            }
            if (!draft.m_fields.TryPushBack(std::move(entry))) {
                return Result<void>::Failure(
                    FailResult(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Migration,
                               "migration added field allocation", targetField.stableFieldId));
            }
            ++draftStats.addedFields;
        }
    }
    for (size_t i = 0; i < sourceSchema.fields.Size(); ++i) {
        const StateField& oldField = sourceSchema.fields.Data()[i];
        if (targetSchema.Find(oldField.stableFieldId) == nullptr) {
            ++draftStats.droppedFields;
            if (draftStats.droppedIdCount < draftStats.droppedIds.Size()) {
                draftStats.droppedIds[draftStats.droppedIdCount++] = oldField.stableFieldId;
            }
        }
    }
    output = std::move(draft);
    stats = draftStats;
    return Result<void>::Success();
}

} // namespace nova::reload
