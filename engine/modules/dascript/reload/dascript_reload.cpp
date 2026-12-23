#include "dascript_reload.hpp"
#include "../dascript_runtime_lease.hpp"

#include <daScript/ast/ast_handle.h>
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>

#include <stdio.h>
#include <string.h>
#if NOVA_DASCRIPT_DEV_INSPECT
#include <time.h>
#endif

namespace nova::reload {
struct FieldAliasEntry {
    uint64_t stableFieldId = 0u;
    char name[64]{};
    uint32_t aliasCount = 0u;
    char aliases[kMaxPropertyAliases][64]{};
};

struct FieldAliasTable {
    FieldAliasEntry entries[64]{};
    uint32_t count = 0u;
    bool hasExplicitNamesOrAliases = false;
};

// Neither annotation exposes pointers, offsets or mutators for the active state.
// Only the schema export can declare fields. Calls borrow ReloadSession's draft.
struct LayoutWriter {
    StateSchema& schema;
    FieldAliasTable* aliases = nullptr;
    ErrorCode error = ErrorCode::Ok;
    uint64_t badField = 0u;
    char errorMessage[192]{};
};
struct DraftAccess {
    StateInstance& state;
    const StateSchema* schema = nullptr;
    const FieldAliasTable* aliases = nullptr;
    ErrorCode error = ErrorCode::Ok;
    uint64_t field = 0;
};
} // namespace nova::reload

MAKE_TYPE_FACTORY(ReloadLayout, nova::reload::LayoutWriter);
MAKE_TYPE_FACTORY(ReloadState, nova::reload::DraftAccess);

namespace {
using namespace nova;
using namespace nova::reload;
using namespace nova::dascript;

void FailLayout(LayoutWriter& writer, ErrorCode code, uint64_t id, const char* msg) noexcept {
    if (writer.error == ErrorCode::Ok) {
        writer.error = code;
        writer.badField = id;
        nova::dascript::detail::CopyUtf8Bounded(writer.errorMessage, sizeof(writer.errorMessage), msg);
    }
}

bool IsValidFieldIdentifier(const char* text) noexcept {
    if (text == nullptr || text[0] == '\0') {
        return false;
    }
    size_t len = 0u;
    for (; text[len] != '\0'; ++len) {
        if (len >= 63u) {
            return false;
        }
        const unsigned char c = static_cast<unsigned char>(text[len]);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        if (!ok) {
            return false;
        }
    }
    return len > 0u;
}

FieldAliasEntry* FindAliasEntryMut(FieldAliasTable& table, uint64_t id) noexcept {
    for (uint32_t i = 0u; i < table.count && i < 64u; ++i) {
        if (table.entries[i].stableFieldId == id) {
            return &table.entries[i];
        }
    }
    return nullptr;
}

const FieldAliasEntry* FindAliasEntryConst(const FieldAliasTable& table, uint64_t id) noexcept {
    for (uint32_t i = 0u; i < table.count && i < 64u; ++i) {
        if (table.entries[i].stableFieldId == id) {
            return &table.entries[i];
        }
    }
    return nullptr;
}

FieldAliasEntry* FindOrCreateAliasEntry(FieldAliasTable& table, uint64_t id) noexcept {
    if (FieldAliasEntry* existing = FindAliasEntryMut(table, id)) {
        return existing;
    }
    if (table.count >= 64u) {
        return nullptr;
    }
    FieldAliasEntry& entry = table.entries[table.count++];
    entry = FieldAliasEntry{};
    entry.stableFieldId = id;
    return &entry;
}

bool ResolveFieldNameInTable(const FieldAliasTable& table, StringView nameOrAlias,
                             uint64_t& outStableFieldId, bool* outMatchedViaAlias = nullptr) noexcept {
    if (outMatchedViaAlias != nullptr) {
        *outMatchedViaAlias = false;
    }
    if (nameOrAlias.IsEmpty()) {
        return false;
    }
    for (uint32_t i = 0u; i < table.count && i < 64u; ++i) {
        const FieldAliasEntry& entry = table.entries[i];
        if (entry.name[0] != '\0' && StringView(entry.name) == nameOrAlias) {
            outStableFieldId = entry.stableFieldId;
            if (outMatchedViaAlias != nullptr) {
                *outMatchedViaAlias = false;
            }
            return true;
        }
    }
    for (uint32_t i = 0u; i < table.count && i < 64u; ++i) {
        const FieldAliasEntry& entry = table.entries[i];
        for (uint32_t a = 0u; a < entry.aliasCount && a < kMaxPropertyAliases; ++a) {
            if (entry.aliases[a][0] != '\0' && StringView(entry.aliases[a]) == nameOrAlias) {
                outStableFieldId = entry.stableFieldId;
                if (outMatchedViaAlias != nullptr) {
                    *outMatchedViaAlias = true;
                }
                return true;
            }
        }
    }
    return false;
}

bool ValidateAliasTable(const StateSchema& schema, const FieldAliasTable& table,
                        ErrorCode& outCode, uint64_t& outFieldId, char* outMsg, size_t outMsgCap) noexcept {
    outCode = ErrorCode::Ok;
    outFieldId = 0u;
    auto fail = [&](ErrorCode code, uint64_t fid, const char* msg) noexcept {
        outCode = code;
        outFieldId = fid;
        nova::dascript::detail::CopyUtf8Bounded(outMsg, outMsgCap, msg);
        return false;
    };
    for (uint32_t i = 0u; i < table.count && i < 64u; ++i) {
        const FieldAliasEntry& entry = table.entries[i];
        if (entry.stableFieldId == 0u || schema.Find(entry.stableFieldId) == nullptr) {
            return fail(ErrorCode::NotFound, entry.stableFieldId, "alias declared for unknown stableFieldId");
        }
        if (entry.name[0] != '\0' && !IsValidFieldIdentifier(entry.name)) {
            return fail(ErrorCode::InvalidArgument, entry.stableFieldId, "invalid field name identifier");
        }
        if (entry.aliasCount > kMaxPropertyAliases) {
            return fail(ErrorCode::OutOfCapacity, entry.stableFieldId, "field alias count exceeds maximum");
        }
        for (uint32_t a = 0u; a < entry.aliasCount; ++a) {
            if (!IsValidFieldIdentifier(entry.aliases[a])) {
                return fail(ErrorCode::InvalidArgument, entry.stableFieldId, "field alias is empty or invalid");
            }
            if (entry.name[0] != '\0' && strcmp(entry.aliases[a], entry.name) == 0) {
                return fail(ErrorCode::InvalidArgument, entry.stableFieldId,
                            "field alias matches its own canonical name");
            }
            for (uint32_t pa = 0u; pa < a; ++pa) {
                if (strcmp(entry.aliases[pa], entry.aliases[a]) == 0) {
                    return fail(ErrorCode::AlreadyExists, entry.stableFieldId, "duplicate alias on same field");
                }
            }
        }
        for (uint32_t j = 0u; j < i; ++j) {
            const FieldAliasEntry& prev = table.entries[j];
            if (entry.name[0] != '\0' && prev.name[0] != '\0' && strcmp(prev.name, entry.name) == 0) {
                return fail(ErrorCode::AlreadyExists, entry.stableFieldId, "duplicate canonical field name");
            }
            for (uint32_t a = 0u; a < entry.aliasCount; ++a) {
                if (prev.name[0] != '\0' && strcmp(prev.name, entry.aliases[a]) == 0) {
                    return fail(ErrorCode::AlreadyExists, entry.stableFieldId,
                                "field alias collides with another field canonical name");
                }
                for (uint32_t pa = 0u; pa < prev.aliasCount; ++pa) {
                    if (strcmp(prev.aliases[pa], entry.aliases[a]) == 0) {
                        return fail(ErrorCode::AlreadyExists, entry.stableFieldId,
                                    "field alias collides with another field alias");
                    }
                }
            }
            if (entry.name[0] != '\0') {
                for (uint32_t pa = 0u; pa < prev.aliasCount; ++pa) {
                    if (strcmp(prev.aliases[pa], entry.name) == 0) {
                        return fail(ErrorCode::AlreadyExists, entry.stableFieldId,
                                    "field canonical name collides with another field alias");
                    }
                }
            }
        }
    }
    return true;
}

void DeclareWithFlags(LayoutWriter& writer, uint64_t id, TypeGUID exactTypeGuid, const Variant& value,
                      PropertyFlags flags, const char* fieldName = nullptr) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    if (fieldName != nullptr && !IsValidFieldIdentifier(fieldName)) {
        FailLayout(writer, ErrorCode::InvalidArgument, id, "invalid field name identifier");
        return;
    }
    StateField field;
    field.stableFieldId = id;
    field.variantType = value.Type();
    field.exactTypeGuid = exactTypeGuid;
    field.defaultValue = value;
    field.flags = flags;
    if (fieldName != nullptr) {
        nova::dascript::detail::CopyUtf8Bounded(field.name, sizeof(field.name), fieldName);
    }
    auto& fields = writer.schema.fields;
    if (fields.Size() == 64) {
        FailLayout(writer, ErrorCode::OutOfCapacity, id, "script layout exceeds 64-field limit");
    } else if (!fields.Reserve(fields.Size() + 1) || !fields.TryPushBack(field)) {
        FailLayout(writer, ErrorCode::OutOfMemory, id, "script layout allocation failed");
    } else if (fieldName != nullptr && writer.aliases != nullptr) {
        FieldAliasEntry* entry = FindOrCreateAliasEntry(*writer.aliases, id);
        if (entry == nullptr) {
            FailLayout(writer, ErrorCode::OutOfCapacity, id, "field alias table capacity exceeded");
            return;
        }
        nova::dascript::detail::CopyUtf8Bounded(entry->name, sizeof(entry->name), fieldName);
        writer.aliases->hasExplicitNamesOrAliases = true;
    }
}

void DefineInt(LayoutWriter& writer, uint64_t id, int64_t value) {
    DeclareWithFlags(writer, id, kInvalidTypeGuid, Variant::FromInt64(value), PropertyFlags::None);
}
void DefineBool(LayoutWriter& writer, uint64_t id, bool value) {
    DeclareWithFlags(writer, id, kInvalidTypeGuid, Variant::FromBool(value), PropertyFlags::None);
}
void DefineIntTyped(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, int64_t value) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromInt64(value), PropertyFlags::None);
}
void DefineBoolTyped(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, bool value) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromBool(value), PropertyFlags::None);
}
void DefineFloatTyped(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, double value) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromFloat64(value), PropertyFlags::None);
}
void DefineIntWithFlags(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, int64_t value, uint32_t flags) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromInt64(value), static_cast<PropertyFlags>(flags));
}
void DefineBoolWithFlags(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, bool value, uint32_t flags) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromBool(value), static_cast<PropertyFlags>(flags));
}
void DefineFloatWithFlags(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, double value, uint32_t flags) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromFloat64(value), static_cast<PropertyFlags>(flags));
}
void DefineIntNamed(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, const char* name, int64_t value,
                    uint32_t flags) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromInt64(value), static_cast<PropertyFlags>(flags), name);
}
void DefineBoolNamed(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, const char* name, bool value,
                     uint32_t flags) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromBool(value), static_cast<PropertyFlags>(flags), name);
}
void DefineFloatNamed(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, const char* name, double value,
                      uint32_t flags) {
    DeclareWithFlags(writer, id, exactTypeGuid, Variant::FromFloat64(value), static_cast<PropertyFlags>(flags), name);
}
void DefineFieldAlias(LayoutWriter& writer, uint64_t id, const char* alias) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    if (id == 0u || !IsValidFieldIdentifier(alias)) {
        FailLayout(writer, ErrorCode::InvalidArgument, id, "invalid field alias declaration");
        return;
    }
    if (writer.aliases == nullptr) {
        FailLayout(writer, ErrorCode::InternalError, id, "alias table unavailable");
        return;
    }
    FieldAliasEntry* entry = FindOrCreateAliasEntry(*writer.aliases, id);
    if (entry == nullptr) {
        FailLayout(writer, ErrorCode::OutOfCapacity, id, "field alias table capacity exceeded");
        return;
    }
    if (entry->name[0] != '\0' && strcmp(entry->name, alias) == 0) {
        FailLayout(writer, ErrorCode::InvalidArgument, id, "field alias matches its own canonical name");
        return;
    }
    for (uint32_t i = 0u; i < entry->aliasCount; ++i) {
        if (strcmp(entry->aliases[i], alias) == 0) {
            FailLayout(writer, ErrorCode::AlreadyExists, id, "duplicate alias on same field");
            return;
        }
    }
    if (entry->aliasCount >= kMaxPropertyAliases) {
        FailLayout(writer, ErrorCode::OutOfCapacity, id, "field alias count exceeds maximum");
        return;
    }
    nova::dascript::detail::CopyUtf8Bounded(entry->aliases[entry->aliasCount++], 64u, alias);
    writer.aliases->hasExplicitNamesOrAliases = true;
}
void DefineTombstone(LayoutWriter& writer, uint64_t id) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    auto& tombstones = writer.schema.tombstoneFieldIds;
    if (tombstones.Size() == 64) {
        FailLayout(writer, ErrorCode::OutOfCapacity, id, "tombstone table capacity exceeded");
    } else if (!tombstones.Reserve(tombstones.Size() + 1) || !tombstones.TryPushBack(id)) {
        FailLayout(writer, ErrorCode::OutOfMemory, id, "tombstone allocation failed");
    }
}

void Reject(DraftAccess& draft, uint64_t id) {
    if (draft.error == ErrorCode::Ok) {
        draft.error = ErrorCode::IncompatibleContent;
        draft.field = id;
    }
}

bool CheckFieldAccess(DraftAccess& draft, uint64_t id, bool write) {
    if (draft.schema == nullptr) {
        return true;
    }
    const StateField* meta = draft.schema->Find(id);
    if (meta == nullptr) {
        Reject(draft, id);
        return false;
    }
    if (meta->flags != PropertyFlags::None) {
        const PropertyFlags required = write ? PropertyFlags::Writable : PropertyFlags::Readable;
        if (!HasFlag(meta->flags, required)) {
            Reject(draft, id);
            return false;
        }
    }
    return true;
}

int64_t ReadInt(DraftAccess& draft, uint64_t id) {
    if (!CheckFieldAccess(draft, id, false)) {
        return 0;
    }
    const auto* field = draft.state.Find(id);
    int64_t value = 0;
    if (!field || !field->TryGetInt64(value)) {
        Reject(draft, id);
    }
    return value;
}
bool ReadBool(DraftAccess& draft, uint64_t id) {
    if (!CheckFieldAccess(draft, id, false)) {
        return false;
    }
    const auto* field = draft.state.Find(id);
    bool value = false;
    if (!field || !field->TryGetBool(value)) {
        Reject(draft, id);
    }
    return value;
}
double ReadFloat(DraftAccess& draft, uint64_t id) {
    if (!CheckFieldAccess(draft, id, false)) {
        return 0.0;
    }
    const auto* field = draft.state.Find(id);
    double value = 0.0;
    if (!field || !field->TryGetFloat64(value)) {
        Reject(draft, id);
    }
    return value;
}
void WriteInt(DraftAccess& draft, uint64_t id, int64_t value) {
    if (!CheckFieldAccess(draft, id, true)) {
        return;
    }
    if (!draft.state.Set(id, Variant::FromInt64(value))) {
        Reject(draft, id);
    }
}
void WriteBool(DraftAccess& draft, uint64_t id, bool value) {
    if (!CheckFieldAccess(draft, id, true)) {
        return;
    }
    if (!draft.state.Set(id, Variant::FromBool(value))) {
        Reject(draft, id);
    }
}
void WriteFloat(DraftAccess& draft, uint64_t id, double value) {
    if (!CheckFieldAccess(draft, id, true)) {
        return;
    }
    if (!draft.state.Set(id, Variant::FromFloat64(value))) {
        Reject(draft, id);
    }
}

bool ResolveDraftName(DraftAccess& draft, const char* name, uint64_t& outId) {
    if (name == nullptr || name[0] == '\0' || draft.aliases == nullptr) {
        Reject(draft, 0u);
        return false;
    }
    if (!ResolveFieldNameInTable(*draft.aliases, StringView(name), outId)) {
        Reject(draft, 0u);
        return false;
    }
    return true;
}

int64_t ReadIntByName(DraftAccess& draft, const char* name) {
    uint64_t id = 0u;
    if (!ResolveDraftName(draft, name, id)) {
        return 0;
    }
    return ReadInt(draft, id);
}
bool ReadBoolByName(DraftAccess& draft, const char* name) {
    uint64_t id = 0u;
    if (!ResolveDraftName(draft, name, id)) {
        return false;
    }
    return ReadBool(draft, id);
}
double ReadFloatByName(DraftAccess& draft, const char* name) {
    uint64_t id = 0u;
    if (!ResolveDraftName(draft, name, id)) {
        return 0.0;
    }
    return ReadFloat(draft, id);
}
void WriteIntByName(DraftAccess& draft, const char* name, int64_t value) {
    uint64_t id = 0u;
    if (!ResolveDraftName(draft, name, id)) {
        return;
    }
    WriteInt(draft, id, value);
}
void WriteBoolByName(DraftAccess& draft, const char* name, bool value) {
    uint64_t id = 0u;
    if (!ResolveDraftName(draft, name, id)) {
        return;
    }
    WriteBool(draft, id, value);
}
void WriteFloatByName(DraftAccess& draft, const char* name, double value) {
    uint64_t id = 0u;
    if (!ResolveDraftName(draft, name, id)) {
        return;
    }
    WriteFloat(draft, id, value);
}

class Module_NovaReload final : public das::Module {
public:
    Module_NovaReload() : das::Module("nova_reload") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        addAnnotation(new das::ManagedStructureAnnotation<LayoutWriter, false>("ReloadLayout", lib));
        addAnnotation(new das::ManagedStructureAnnotation<DraftAccess, false>("ReloadState", lib));
        const auto modify = das::SideEffects::modifyExternal;
        const auto read = das::SideEffects::accessExternal;
        das::addExtern<DAS_BIND_FUN(DefineInt)>(*this, lib, "define_int", modify, "DefineInt");
        das::addExtern<DAS_BIND_FUN(DefineBool)>(*this, lib, "define_bool", modify, "DefineBool");
        das::addExtern<DAS_BIND_FUN(DefineIntTyped)>(*this, lib, "define_int_typed", modify, "DefineIntTyped");
        das::addExtern<DAS_BIND_FUN(DefineBoolTyped)>(*this, lib, "define_bool_typed", modify, "DefineBoolTyped");
        das::addExtern<DAS_BIND_FUN(DefineFloatTyped)>(*this, lib, "define_float_typed", modify, "DefineFloatTyped");
        das::addExtern<DAS_BIND_FUN(DefineIntWithFlags)>(*this, lib, "define_int_with_flags", modify, "DefineIntWithFlags");
        das::addExtern<DAS_BIND_FUN(DefineBoolWithFlags)>(*this, lib, "define_bool_with_flags", modify, "DefineBoolWithFlags");
        das::addExtern<DAS_BIND_FUN(DefineFloatWithFlags)>(*this, lib, "define_float_with_flags", modify, "DefineFloatWithFlags");
        das::addExtern<DAS_BIND_FUN(DefineIntNamed)>(*this, lib, "define_int_named", modify, "DefineIntNamed");
        das::addExtern<DAS_BIND_FUN(DefineBoolNamed)>(*this, lib, "define_bool_named", modify, "DefineBoolNamed");
        das::addExtern<DAS_BIND_FUN(DefineFloatNamed)>(*this, lib, "define_float_named", modify, "DefineFloatNamed");
        das::addExtern<DAS_BIND_FUN(DefineFieldAlias)>(*this, lib, "define_field_alias", modify, "DefineFieldAlias");
        das::addExtern<DAS_BIND_FUN(DefineTombstone)>(*this, lib, "define_tombstone", modify, "DefineTombstone");
        das::addExtern<DAS_BIND_FUN(ReadInt)>(*this, lib, "read_int", read, "ReadInt");
        das::addExtern<DAS_BIND_FUN(ReadBool)>(*this, lib, "read_bool", read, "ReadBool");
        das::addExtern<DAS_BIND_FUN(ReadFloat)>(*this, lib, "read_float", read, "ReadFloat");
        das::addExtern<DAS_BIND_FUN(WriteInt)>(*this, lib, "write_int", modify, "WriteInt");
        das::addExtern<DAS_BIND_FUN(WriteBool)>(*this, lib, "write_bool", modify, "WriteBool");
        das::addExtern<DAS_BIND_FUN(WriteFloat)>(*this, lib, "write_float", modify, "WriteFloat");
        das::addExtern<DAS_BIND_FUN(ReadIntByName)>(*this, lib, "read_int_by_name", read, "ReadIntByName");
        das::addExtern<DAS_BIND_FUN(ReadBoolByName)>(*this, lib, "read_bool_by_name", read, "ReadBoolByName");
        das::addExtern<DAS_BIND_FUN(ReadFloatByName)>(*this, lib, "read_float_by_name", read, "ReadFloatByName");
        das::addExtern<DAS_BIND_FUN(WriteIntByName)>(*this, lib, "write_int_by_name", modify, "WriteIntByName");
        das::addExtern<DAS_BIND_FUN(WriteBoolByName)>(*this, lib, "write_bool_by_name", modify, "WriteBoolByName");
        das::addExtern<DAS_BIND_FUN(WriteFloatByName)>(*this, lib, "write_float_by_name", modify, "WriteFloatByName");

        das::addConstant<uint32_t>(*this, "RELOAD_FLAG_READABLE", static_cast<uint32_t>(PropertyFlags::Readable));
        das::addConstant<uint32_t>(*this, "RELOAD_FLAG_WRITABLE", static_cast<uint32_t>(PropertyFlags::Writable));
        das::addConstant<uint32_t>(*this, "RELOAD_FLAG_EXPORT", static_cast<uint32_t>(PropertyFlags::Export));
        das::addConstant<uint32_t>(*this, "RELOAD_FLAG_OBSERVE", static_cast<uint32_t>(PropertyFlags::Observe));
        das::addConstant<uint32_t>(*this, "RELOAD_FLAG_TRANSIENT", static_cast<uint32_t>(PropertyFlags::Transient));
        das::addConstant<uint32_t>(*this, "RELOAD_FLAG_SAVE", static_cast<uint32_t>(PropertyFlags::Save));
    }
};
} // namespace
REGISTER_MODULE(Module_NovaReload);

namespace nova::reload {
namespace {

constexpr uint32_t kMaxTrackedReloadSessions = 32u;
constexpr uint32_t kMaxLiveProgramsPerSession = 64u;

class DaScriptReloadProgram;

#if NOVA_DASCRIPT_DEV_INSPECT
constexpr uint32_t kMaxTrackedProgramsPerSession = 16u;

struct TrackedProgramPath {
    ProgramId program = 0u;
    uint64_t version = 0u;
    uint64_t committedVersion = 0u;
    char sourceFile[128]{};
    char pendingSourceFile[128]{};
};

struct ReloadSessionDevState {
    uint64_t lastReloadDurationNs = 0u;
    uint64_t lastReloadGeneration = 0u;
    uint32_t reloadSuccessCount = 0u;
    uint32_t reloadFailureCount = 0u;

    uint64_t stepCount = 0u;
    uint64_t lastStepDurationNs = 0u;
    uint64_t maxStepDurationNs = 0u;
    uint64_t totalStepDurationNs = 0u;

    StructuredScriptDiagnostic errorHistory[kMaxDevErrorHistory]{};
    uint32_t errorHistoryHead = 0u;
    uint32_t errorHistoryCount = 0u;
    uint32_t totalErrorCount = 0u;

    TrackedProgramPath paths[kMaxTrackedProgramsPerSession]{};
    uint32_t pathCount = 0u;

    DevWatchCallback watchCallback = nullptr;
    void* watchUserData = nullptr;
    DevMonotonicClockFn clockFn = nullptr;
    void* clockUserData = nullptr;
};
#endif

struct SessionDiagSlot {
    const ReloadSession* session = nullptr;
    uint32_t liveProgramCount = 0u;
    const DaScriptReloadProgram* livePrograms[kMaxLiveProgramsPerSession]{};
    StructuredScriptDiagnostic lastDiag{};
    DaScriptEvolutionSummary lastEvolution{};
#if NOVA_DASCRIPT_DEV_INSPECT
    ReloadSessionDevState dev{};
#endif
};

SessionDiagSlot g_sessionSlots[kMaxTrackedReloadSessions]{};
uint32_t g_nextEvictSlot = 0u;

SessionDiagSlot* FindSessionSlot(const ReloadSession* session) noexcept {
    if (session == nullptr) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < kMaxTrackedReloadSessions; ++i) {
        if (g_sessionSlots[i].session == session) {
            return &g_sessionSlots[i];
        }
    }
    return nullptr;
}

SessionDiagSlot* FindOrCreateSessionSlot(const ReloadSession* session) noexcept {
    if (session == nullptr) {
        return nullptr;
    }
    if (SessionDiagSlot* existing = FindSessionSlot(session)) {
        return existing;
    }
    for (uint32_t i = 0u; i < kMaxTrackedReloadSessions; ++i) {
        if (g_sessionSlots[i].session == nullptr) {
            g_sessionSlots[i] = SessionDiagSlot{};
            g_sessionSlots[i].session = session;
            return &g_sessionSlots[i];
        }
    }
    for (uint32_t i = 0u; i < kMaxTrackedReloadSessions; ++i) {
        const uint32_t idx = (g_nextEvictSlot + i) % kMaxTrackedReloadSessions;
        if (g_sessionSlots[idx].liveProgramCount == 0u) {
            g_nextEvictSlot = (idx + 1u) % kMaxTrackedReloadSessions;
            g_sessionSlots[idx] = SessionDiagSlot{};
            g_sessionSlots[idx].session = session;
            return &g_sessionSlots[idx];
        }
    }
    return nullptr;
}

void RecordSessionDiagnostic(const ReloadSession* session, const StructuredScriptDiagnostic& diag) noexcept {
    SessionDiagSlot* slot = FindOrCreateSessionSlot(session);
    if (slot == nullptr) {
        return;
    }
    slot->lastDiag = diag;
#if NOVA_DASCRIPT_DEV_INSPECT
    if (!diag.IsOk()) {
        auto& dev = slot->dev;
        dev.errorHistory[dev.errorHistoryHead] = diag;
        dev.errorHistoryHead = (dev.errorHistoryHead + 1u) % kMaxDevErrorHistory;
        if (dev.errorHistoryCount < kMaxDevErrorHistory) {
            ++dev.errorHistoryCount;
        }
        ++dev.totalErrorCount;
    }
#endif
}

#if NOVA_DASCRIPT_DEV_INSPECT
uint64_t SampleReloadClockNs(const SessionDiagSlot* slot) noexcept {
    if (slot != nullptr && slot->dev.clockFn != nullptr) {
        return slot->dev.clockFn(slot->dev.clockUserData);
    }
#if defined(CLOCK_MONOTONIC)
    struct timespec ts{};
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    }
#else
    struct timespec ts{};
    if (timespec_get(&ts, TIME_UTC) == TIME_UTC) {
        return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
    }
#endif
    return 0u;
}

void RecordTrackedProgramPath(SessionDiagSlot* slot, ProgramId program, uint64_t version, const char* path,
                              bool isInitialCommit) noexcept {
    if (slot == nullptr || program == 0u) {
        return;
    }
    auto& dev = slot->dev;
    for (uint32_t i = 0u; i < dev.pathCount && i < kMaxTrackedProgramsPerSession; ++i) {
        if (dev.paths[i].program == program) {
            dev.paths[i].version = version;
            if (isInitialCommit) {
                dev.paths[i].committedVersion = version;
                nova::dascript::detail::CopyUtf8Bounded(dev.paths[i].sourceFile, sizeof(dev.paths[i].sourceFile), path);
            } else {
                nova::dascript::detail::CopyUtf8Bounded(dev.paths[i].pendingSourceFile,
                                                        sizeof(dev.paths[i].pendingSourceFile), path);
            }
            return;
        }
    }
    if (dev.pathCount < kMaxTrackedProgramsPerSession) {
        TrackedProgramPath& entry = dev.paths[dev.pathCount++];
        entry.program = program;
        entry.version = version;
        if (isInitialCommit) {
            entry.committedVersion = version;
            nova::dascript::detail::CopyUtf8Bounded(entry.sourceFile, sizeof(entry.sourceFile), path);
        } else {
            nova::dascript::detail::CopyUtf8Bounded(entry.pendingSourceFile, sizeof(entry.pendingSourceFile), path);
        }
    }
}

void SyncCommittedReloadState(SessionDiagSlot* slot, const ReloadSession& session, ProgramId programId) noexcept {
    if (slot == nullptr || programId == 0u) {
        return;
    }
    const uint64_t liveVersion = session.ProgramVersion(programId);
    auto& dev = slot->dev;
    for (uint32_t i = 0u; i < dev.pathCount && i < kMaxTrackedProgramsPerSession; ++i) {
        if (dev.paths[i].program == programId) {
            if (liveVersion > dev.paths[i].committedVersion) {
                if (dev.paths[i].committedVersion > 0u) {
                    ++dev.reloadSuccessCount;
                }
                dev.paths[i].committedVersion = liveVersion;
                if (dev.paths[i].pendingSourceFile[0] != '\0') {
                    nova::dascript::detail::CopyUtf8Bounded(dev.paths[i].sourceFile, sizeof(dev.paths[i].sourceFile),
                                                            dev.paths[i].pendingSourceFile);
                    dev.paths[i].pendingSourceFile[0] = '\0';
                }
                dev.lastReloadGeneration = liveVersion;
            }
            return;
        }
    }
}

void EmitReloadWatch(SessionDiagSlot* slot, DevWatchEventKind kind, ProgramId program, uint64_t generation,
                     uint64_t durationNs, const StructuredScriptDiagnostic& diag) noexcept {
    if (slot == nullptr || slot->dev.watchCallback == nullptr) {
        return;
    }
    DevWatchEvent ev{};
    ev.kind = kind;
    ev.programId = program;
    ev.generation = generation;
    ev.durationNs = durationNs;
    ev.diagnostic = diag;
    slot->dev.watchCallback(slot->dev.watchUserData, ev);
}

void PopulateBoundFieldsFromSchema(const StateSchema* schema, const StateInstance* instance,
                                   DevScriptInspectSnapshot& out) noexcept {
    out.boundFieldCount = 0u;
    if (schema == nullptr) {
        return;
    }
    out.boundTypeGuid = schema->typeGuid;
    const size_t n = schema->fields.Size() < kMaxDevBoundFields ? schema->fields.Size() : kMaxDevBoundFields;
    for (size_t i = 0u; i < n; ++i) {
        const StateField& f = schema->fields.Data()[i];
        DevBoundFieldInfo& dst = out.boundFields[out.boundFieldCount++];
        dst = DevBoundFieldInfo{};
        dst.stableFieldId = f.stableFieldId;
        dst.exactTypeGuid = f.exactTypeGuid;
        dst.flags = static_cast<uint32_t>(f.flags);
        dst.readOnly = (f.flags != PropertyFlags::None) && !HasFlag(f.flags, PropertyFlags::Writable);
        if (f.variantType == VariantType::Bool) {
            dst.valueKind = DevFieldValueKind::Bool;
            bool b = false;
            (void)f.defaultValue.TryGetBool(b);
            dst.defaultIntValue = b ? 1 : 0;
            dst.intValue = dst.defaultIntValue;
        } else if (f.variantType == VariantType::Float64) {
            dst.valueKind = DevFieldValueKind::Float64;
            double d = 0.0;
            (void)f.defaultValue.TryGetFloat64(d);
            dst.defaultFloatValue = d;
            dst.floatValue = d;
        } else {
            dst.valueKind = DevFieldValueKind::Int64;
            int64_t iv = 0;
            (void)f.defaultValue.TryGetInt64(iv);
            dst.defaultIntValue = iv;
            dst.intValue = iv;
        }
        if (instance != nullptr) {
            if (const Variant* live = instance->Find(f.stableFieldId)) {
                dst.hasLiveValue = true;
                if (dst.valueKind == DevFieldValueKind::Bool) {
                    bool b = false;
                    if (live->TryGetBool(b)) {
                        dst.intValue = b ? 1 : 0;
                    }
                } else if (dst.valueKind == DevFieldValueKind::Float64) {
                    double d = 0.0;
                    if (live->TryGetFloat64(d)) {
                        dst.floatValue = d;
                    }
                } else {
                    int64_t iv = 0;
                    if (live->TryGetInt64(iv)) {
                        dst.intValue = iv;
                    }
                }
            }
        }
    }
}
#endif

void InitDasReloadCore() {
    das::setDasRoot(".");
    NEED_MODULE(Module_BuiltIn);
    NEED_FUSION;
}
void RegisterNovaReloadModule() {
    if (das::Module::require("nova_reload") == nullptr) {
        NEED_MODULE(Module_NovaReload);
    }
}
void FinalizeDasReloadInit() {
    das::Module::Initialize();
}
void ShutdownDasReload() {
    try {
        das::Module::Shutdown();
    } catch (...) {
        // No interpreter exception may escape a Nova destructor.
    }
}

// One managed reference per program, including unpublished candidates. Constructed
// before the module group and consequently released after its destruction.
class RuntimeLease {
public:
    RuntimeLease() : m_lease(&InitDasReloadCore, &RegisterNovaReloadModule, &FinalizeDasReloadInit, &ShutdownDasReload) {}
    ~RuntimeLease() = default;
    RuntimeLease(const RuntimeLease&) = delete;
    RuntimeLease& operator=(const RuntimeLease&) = delete;

private:
    nova::dascript::DasRuntimeLease m_lease;
};

das::CodeOfPolicies Policies() {
    das::CodeOfPolicies policy;
    policy.no_unsafe = true;
    policy.no_global_variables = true;
    policy.no_init = true;
    policy.no_init_check = false;
    policy.stack = 64u * 1024u;
    policy.max_heap_allocated = 4u * 1024u * 1024u;
    policy.max_string_heap_allocated = 512u * 1024u;
    policy.fail_on_no_aot = false;
    policy.version_2_syntax = true;
    return policy;
}

class DaScriptReloadProgram final : public IReloadProgram {
public:
    DaScriptReloadProgram(AllocatorContext allocator, const ReloadSession& session,
                          const DaScriptSource& source, uint64_t version)
        : m_allocator(allocator),
          m_session(session),
          m_program(source.program),
          m_version(version),
          m_schema(allocator),
          m_reflectionDb(allocator),
          m_text(allocator) {
        m_schema.typeGuid = source.typeGuid;
        memcpy(m_path, source.path.Data(), source.path.Size());
        if (SessionDiagSlot* slot = FindOrCreateSessionSlot(&m_session)) {
            ++slot->liveProgramCount;
            for (uint32_t i = 0u; i < kMaxLiveProgramsPerSession; ++i) {
                if (slot->livePrograms[i] == nullptr) {
                    slot->livePrograms[i] = this;
                    break;
                }
            }
        }
    }
    ~DaScriptReloadProgram() override {
        delete m_context;
        if (SessionDiagSlot* slot = FindSessionSlot(&m_session)) {
            if (slot->liveProgramCount > 0u) {
                --slot->liveProgramCount;
            }
            for (uint32_t i = 0u; i < kMaxLiveProgramsPerSession; ++i) {
                if (slot->livePrograms[i] == this) {
                    slot->livePrograms[i] = nullptr;
                    break;
                }
            }
        }
    }

    ProgramId Id() const noexcept override { return m_program; }
    uint64_t Version() const noexcept { return m_version; }
    const StateSchema& Schema() const noexcept override { return m_schema; }
    const FieldAliasTable& Aliases() const noexcept { return m_aliases; }
    bool HasExplicitNamesOrAliases() const noexcept { return m_aliases.hasExplicitNamesOrAliases; }
    bool HasReflectionDb() const noexcept { return m_hasReflectionDb; }
    const ClassDB& ReflectionDb() const noexcept { return m_reflectionDb; }
    bool SupportsMethod(const MethodSignature& signature) const noexcept override {
        return m_click && signature == kDaScriptClick;
    }

    Result<void> Compile(StringView source, const ClassDB* frozenClassDb, CompatibilityPolicy policy,
                         StringView inheritedTypeName, ReloadDiagnostic& diagnostic,
                         StructuredScriptDiagnostic* structuredOut) {
        if (!m_text.TryAssignCString(source)) {
            return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                           ReloadPhase::Prepare, "copying script");
        }
        auto access = das::make_smart<das::FileAccess>();
        char builtin[512]{};
        snprintf(builtin, sizeof(builtin), "%s/daslib/builtin.das", das::getDasRoot().c_str());
        access->setFileInfo(builtin, das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
        access->setFileInfo(m_path, das::FileInfoPtr(new das::TextFileInfo(
            m_text.TryCStr(), static_cast<uint32_t>(source.Size()), false)));
        access->lock();
        das::TextWriter log;
        m_code = das::compileDaScript(m_path, access, log, m_group, Policies());
        if (!m_code || m_code->failed()) {
            return CompilerFailure(diagnostic, structuredOut, log, false);
        }
        for (const auto& option : m_code->options) {
            if (StringView(option.name.c_str()) != "gen2") {
                return Failure(diagnostic, structuredOut, ErrorCode::CompileFailed, DiagnosticCategory::Policy,
                               ReloadPhase::Prepare, "unapproved option");
            }
        }
        m_context = new das::Context(m_code->getContextStackSize());
        if (!das::simulateProgram(m_code, *m_context, log)) {
            return CompilerFailure(diagnostic, structuredOut, log, true);
        }
        bool unique = false;
        auto* describe = m_context->findFunction("describe", unique);
        if (!describe || !unique || !describe->debugInfo ||
            !das::verifyCall<void, LayoutWriter&>(describe->debugInfo, m_group)) {
            return Failure(diagnostic, structuredOut, ErrorCode::CompileFailed, DiagnosticCategory::Binding,
                           ReloadPhase::Prepare, "expected describe(var ReloadLayout)");
        }
        LayoutWriter writer{m_schema, &m_aliases};
        vec4f args[] = {das::cast<LayoutWriter*>::from(&writer)};
        m_context->evalWithCatch(describe, args);
        if (const char* error = m_context->getException()) {
            return Failure(diagnostic, structuredOut, ErrorCode::CompileFailed, DiagnosticCategory::RuntimeException,
                           ReloadPhase::Prepare, error, m_context->exceptionAt.line, m_context->exceptionAt.column);
        }
        if (writer.error != ErrorCode::Ok) {
            const char* msg = writer.errorMessage[0] != '\0' ? writer.errorMessage : "invalid script layout";
            return Failure(diagnostic, structuredOut, writer.error, DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, msg, 0u, 0u, writer.badField);
        }
        auto valid = ValidateStateSchema(m_schema, &diagnostic);
        if (!valid) {
            RecordExternalSchemaError(diagnostic, structuredOut, DiagnosticCategory::Schema);
            return valid;
        }
        ErrorCode aliasCode = ErrorCode::Ok;
        uint64_t badAliasField = 0u;
        char aliasErr[192]{};
        if (!ValidateAliasTable(m_schema, m_aliases, aliasCode, badAliasField, aliasErr, sizeof(aliasErr))) {
            return Failure(diagnostic, structuredOut, aliasCode, DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, aliasErr, 0u, 0u, badAliasField);
        }
        if (frozenClassDb != nullptr) {
            auto bound = BindStateSchemaToClassDB(*frozenClassDb, m_schema, &diagnostic);
            if (!bound) {
                RecordExternalSchemaError(diagnostic, structuredOut, DiagnosticCategory::Schema);
                return bound;
            }
            auto synced = SyncAndCloneClassDB(*frozenClassDb, diagnostic, structuredOut);
            if (!synced) {
                return synced;
            }
            return {};
        }
        auto synth = SynthesizeReflectionDb(policy, inheritedTypeName, diagnostic, structuredOut);
        if (!synth) {
            return synth;
        }
        return {};
    }

    Result<void> Bind(ReloadDiagnostic& diagnostic) noexcept override {
        try {
            bool unique = false;
            auto* entry = m_context->findFunction("click", unique);
            if (entry && unique && entry->debugInfo &&
                das::verifyCall<int32_t, DraftAccess&, int32_t>(entry->debugInfo, m_group)) {
                m_click = entry;
#if NOVA_DASCRIPT_DEV_INSPECT
                if (SessionDiagSlot* slot = FindOrCreateSessionSlot(&m_session)) {
                    RecordTrackedProgramPath(slot, m_program, m_version, m_path, m_version == 1u);
                }
#endif
                return {};
            }
        } catch (...) {
            return Failure(diagnostic, nullptr, ErrorCode::CompileFailed, DiagnosticCategory::Binding,
                           ReloadPhase::Binding, "binding exception");
        }
        return Failure(diagnostic, nullptr, ErrorCode::IncompatibleContent, DiagnosticCategory::Binding,
                       ReloadPhase::Binding, "expected click(var ReloadState, int) returning int");
    }

    Result<int32_t> Invoke(StateInstance& draft, const MethodSignature& signature, int32_t argument,
                           ReloadDiagnostic& diagnostic) noexcept override {
        // A prepared migration already captured the previous state. Do not
        // accept writes that would be silently lost at the next tick boundary.
        if (m_session.PreparedProgramCount() || m_session.ProgramVersion(m_program) != m_version ||
            !m_session.InFlightCalls() || m_busy || !SupportsMethod(signature)) {
            return Failure(diagnostic, nullptr, ErrorCode::InvalidState, DiagnosticCategory::RuntimeContract,
                           ReloadPhase::Call, "inactive or draining program");
        }
        struct Guard {
            bool& busy;
            ~Guard() { busy = false; }
        } guard{m_busy};
        m_busy = true;
#if NOVA_DASCRIPT_DEV_INSPECT
        SessionDiagSlot* devSlot = FindOrCreateSessionSlot(&m_session);
        SyncCommittedReloadState(devSlot, m_session, m_program);
        const uint64_t tStartNs = SampleReloadClockNs(devSlot);
#endif
        DraftAccess frame{draft, &m_schema, &m_aliases};
        try {
            vec4f args[] = {das::cast<DraftAccess*>::from(&frame), das::cast<int32_t>::from(argument)};
            const auto result = m_context->evalWithCatch(m_click, args);
            if (const char* error = m_context->getException()) {
                const Error err = Recover(diagnostic, error);
#if NOVA_DASCRIPT_DEV_INSPECT
                RecordStepTiming(devSlot, tStartNs, true, true);
#endif
                return err;
            }
            if (frame.error != ErrorCode::Ok) {
                const Error err = Failure(diagnostic, nullptr, frame.error, DiagnosticCategory::RuntimeContract,
                                          ReloadPhase::Call, "invalid field access", 0u, 0u, frame.field);
#if NOVA_DASCRIPT_DEV_INSPECT
                RecordStepTiming(devSlot, tStartNs, true, false);
#endif
                return err;
            }
#if NOVA_DASCRIPT_DEV_INSPECT
            RecordStepTiming(devSlot, tStartNs, false, false);
#endif
            return das::cast<int32_t>::to(result);
        } catch (...) {
            const Error err = Recover(diagnostic, "interpreter exception");
#if NOVA_DASCRIPT_DEV_INSPECT
            RecordStepTiming(devSlot, tStartNs, true, true);
#endif
            return err;
        }
    }

private:
    Result<void> SyncAndCloneClassDB(const ClassDB& sourceDb, ReloadDiagnostic& diagnostic,
                                     StructuredScriptDiagnostic* structuredOut) noexcept {
        const TypeInfo* srcType = sourceDb.FindByGuid(m_schema.typeGuid);
        if (srcType == nullptr) {
            return Failure(diagnostic, structuredOut, ErrorCode::NotFound, DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, "reflection type not found in ClassDB");
        }
        // Validate any script-declared names/aliases against frozenClassDb and import canonical
        // names + PropertyEvolutionInfo aliases for runtime name/alias lookup.
        for (size_t i = 0u; i < m_schema.fields.Size(); ++i) {
            StateField& field = m_schema.fields.Data()[i];
            const PropertyInfo* prop = sourceDb.FindProperty(srcType->typeId, field.stableFieldId);
            if (prop == nullptr) {
                continue;
            }
            if (field.name[0] != '\0' && StringView(field.name) != prop->name.View()) {
                return Failure(diagnostic, structuredOut, ErrorCode::IncompatibleContent, DiagnosticCategory::Schema,
                               ReloadPhase::Prepare, "script field name differs from ClassDB", 0u, 0u,
                               field.stableFieldId);
            }
            nova::dascript::detail::CopyViewBounded(field.name, sizeof(field.name), prop->name.View());
            FieldAliasEntry* entry = FindOrCreateAliasEntry(m_aliases, field.stableFieldId);
            if (entry == nullptr) {
                return Failure(diagnostic, structuredOut, ErrorCode::OutOfCapacity, DiagnosticCategory::Schema,
                               ReloadPhase::Prepare, "field alias table capacity exceeded", 0u, 0u,
                               field.stableFieldId);
            }
            for (uint32_t a = 0u; a < entry->aliasCount; ++a) {
                if (!prop->evolution.HasAlias(StringView(entry->aliases[a]))) {
                    return Failure(diagnostic, structuredOut, ErrorCode::IncompatibleContent,
                                   DiagnosticCategory::Schema, ReloadPhase::Prepare,
                                   "script field alias absent from ClassDB", 0u, 0u, field.stableFieldId);
                }
            }
            nova::dascript::detail::CopyViewBounded(entry->name, sizeof(entry->name), prop->name.View());
            for (uint32_t a = 0u; a < prop->evolution.aliasCount && a < kMaxPropertyAliases; ++a) {
                const StringView aliasView = prop->evolution.aliases[a].View();
                bool alreadyPresent = false;
                for (uint32_t j = 0u; j < entry->aliasCount; ++j) {
                    if (StringView(entry->aliases[j]) == aliasView) {
                        alreadyPresent = true;
                        break;
                    }
                }
                if (!alreadyPresent && entry->aliasCount < kMaxPropertyAliases) {
                    nova::dascript::detail::CopyViewBounded(entry->aliases[entry->aliasCount++], 64u, aliasView);
                }
            }
        }
        ErrorCode aliasCode = ErrorCode::Ok;
        uint64_t badAliasField = 0u;
        char aliasErr[192]{};
        if (!ValidateAliasTable(m_schema, m_aliases, aliasCode, badAliasField, aliasErr, sizeof(aliasErr))) {
            return Failure(diagnostic, structuredOut, aliasCode, DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, aliasErr, 0u, 0u, badAliasField);
        }

        // Clone enums and the target TypeInfo into m_reflectionDb so it outlives the caller's ClassDB.
        m_reflectionDb.Reset();
        for (size_t e = 0u; e < sourceDb.EnumCount(); ++e) {
            const EnumInfo* srcEnum = sourceDb.EnumAt(e);
            if (srcEnum == nullptr) {
                continue;
            }
            EnumInfo clonedEnum;
            clonedEnum.enumGuid = srcEnum->enumGuid;
            auto ename = m_reflectionDb.InternName(srcEnum->name.View());
            if (!ename) {
                return Failure(diagnostic, structuredOut, ename.Code(), DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "cloning enum name");
            }
            clonedEnum.name = ename.Value();
            clonedEnum.values = Array<EnumValueInfo>(m_allocator);
            if (!clonedEnum.values.Reserve(srcEnum->values.Size())) {
                return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "cloning enum values");
            }
            for (size_t v = 0u; v < srcEnum->values.Size(); ++v) {
                const EnumValueInfo* srcVal = srcEnum->values.TryGet(v);
                auto vname = m_reflectionDb.InternName(srcVal->name.View());
                if (!vname || !clonedEnum.values.TryPushBack(EnumValueInfo{vname.Value(), srcVal->value})) {
                    return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                                   ReloadPhase::Prepare, "cloning enum entry");
                }
            }
            auto regEnum = m_reflectionDb.RegisterEnum(clonedEnum);
            if (!regEnum) {
                return Failure(diagnostic, structuredOut, regEnum.Code(), DiagnosticCategory::Schema,
                               ReloadPhase::Prepare, "registering cloned enum");
            }
        }

        TypeInfo clonedType;
        clonedType.typeGuid = srcType->typeGuid;
        clonedType.schemaVersion = srcType->schemaVersion;
        clonedType.semanticVersion = srcType->semanticVersion;
        clonedType.compatibilityPolicy = srcType->compatibilityPolicy;
        clonedType.size = srcType->size;
        clonedType.alignment = srcType->alignment;
        clonedType.isTriviallyRelocatable = srcType->isTriviallyRelocatable;
        auto tname = m_reflectionDb.InternName(srcType->name.View());
        if (!tname) {
            return Failure(diagnostic, structuredOut, tname.Code(), DiagnosticCategory::Capacity,
                           ReloadPhase::Prepare, "cloning reflection type name");
        }
        clonedType.name = tname.Value();
        clonedType.properties = Array<PropertyInfo>(m_allocator);
        clonedType.methods = Array<MethodInfo>(m_allocator);
        clonedType.signals = Array<SignalInfo>(m_allocator);
        clonedType.tombstoneFieldIds = Array<uint64_t>(m_allocator);

        if (!clonedType.properties.Reserve(srcType->properties.Size()) ||
            !clonedType.tombstoneFieldIds.Reserve(srcType->tombstoneFieldIds.Size())) {
            return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                           ReloadPhase::Prepare, "cloning reflection properties");
        }
        for (size_t i = 0u; i < srcType->properties.Size(); ++i) {
            const PropertyInfo* sp = srcType->properties.TryGet(i);
            PropertyInfo dp;
            dp.stableFieldId = sp->stableFieldId;
            auto pname = m_reflectionDb.InternName(sp->name.View());
            if (!pname) {
                return Failure(diagnostic, structuredOut, pname.Code(), DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "cloning property name");
            }
            dp.name = pname.Value();
            dp.variantType = sp->variantType;
            dp.exactTypeGuid = sp->exactTypeGuid;
            dp.byteOffset = sp->byteOffset;
            dp.flags = sp->flags;
            dp.hint.minValue = sp->hint.minValue;
            dp.hint.maxValue = sp->hint.maxValue;
            dp.hint.step = sp->hint.step;
            if (sp->hint.group.IsValid()) {
                auto g = m_reflectionDb.InternName(sp->hint.group.View());
                if (!g) {
                    return Failure(diagnostic, structuredOut, g.Code(), DiagnosticCategory::Capacity,
                                   ReloadPhase::Prepare, "cloning property hint group");
                }
                dp.hint.group = g.Value();
            }
            if (sp->hint.tooltip.IsValid()) {
                auto tt = m_reflectionDb.InternName(sp->hint.tooltip.View());
                if (!tt) {
                    return Failure(diagnostic, structuredOut, tt.Code(), DiagnosticCategory::Capacity,
                                   ReloadPhase::Prepare, "cloning property hint tooltip");
                }
                dp.hint.tooltip = tt.Value();
            }
            dp.evolution.isDeprecated = sp->evolution.isDeprecated;
            dp.evolution.introducedInVersion = sp->evolution.introducedInVersion;
            dp.evolution.deprecatedInVersion = sp->evolution.deprecatedInVersion;
            if (sp->evolution.deprecationMessage.IsValid()) {
                auto dm = m_reflectionDb.InternName(sp->evolution.deprecationMessage.View());
                if (!dm) {
                    return Failure(diagnostic, structuredOut, dm.Code(), DiagnosticCategory::Capacity,
                                   ReloadPhase::Prepare, "cloning deprecation message");
                }
                dp.evolution.deprecationMessage = dm.Value();
            }
            for (uint32_t a = 0u; a < sp->evolution.aliasCount && a < kMaxPropertyAliases; ++a) {
                auto aname = m_reflectionDb.InternName(sp->evolution.aliases[a].View());
                if (!aname || !dp.evolution.TryAddAlias(aname.Value())) {
                    return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Schema,
                                   ReloadPhase::Prepare, "cloning property alias", 0u, 0u, sp->stableFieldId);
                }
            }
            if (sp->defaultValue.Type() == VariantType::String) {
                if (!dp.defaultValue.TrySetString(m_allocator, sp->defaultValue.AsStringView())) {
                    return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                                   ReloadPhase::Prepare, "cloning string default");
                }
            } else if (sp->defaultValue.Type() == VariantType::StringName) {
                StringName sn;
                if (sp->defaultValue.TryGetStringName(sn) && sn.IsValid()) {
                    auto isn = m_reflectionDb.InternName(sn.View());
                    if (!isn) {
                        return Failure(diagnostic, structuredOut, isn.Code(), DiagnosticCategory::Capacity,
                                       ReloadPhase::Prepare, "cloning StringName default");
                    }
                    dp.defaultValue.SetStringName(isn.Value());
                }
            } else if (dp.defaultValue.TryCopyFrom(sp->defaultValue).IsErr()) {
                return Failure(diagnostic, structuredOut, ErrorCode::InvalidArgument, DiagnosticCategory::Schema,
                               ReloadPhase::Prepare, "cloning property default", 0u, 0u, sp->stableFieldId);
            }
            if (!clonedType.properties.TryPushBack(dp)) {
                return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "pushing cloned property");
            }
        }
        for (size_t t = 0u; t < srcType->tombstoneFieldIds.Size(); ++t) {
            if (!clonedType.tombstoneFieldIds.TryPushBack(*srcType->tombstoneFieldIds.TryGet(t))) {
                return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "pushing cloned tombstone");
            }
        }
        auto reg = m_reflectionDb.RegisterType(clonedType);
        if (!reg) {
            char msg[192]{};
            nova::dascript::detail::CopyViewBounded(msg, sizeof(msg), reg.GetError().message);
            return Failure(diagnostic, structuredOut, reg.Code(), DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, msg[0] != '\0' ? msg : "cloned ClassDB registration failed");
        }
        auto frz = m_reflectionDb.Freeze();
        if (!frz) {
            return Failure(diagnostic, structuredOut, frz.Code(), DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, "freezing cloned ClassDB failed");
        }
        m_hasReflectionDb = true;
        return {};
    }

    Result<void> SynthesizeReflectionDb(CompatibilityPolicy policy, StringView inheritedTypeName,
                                        ReloadDiagnostic& diagnostic,
                                        StructuredScriptDiagnostic* structuredOut) noexcept {
        m_reflectionDb.Reset();
        TypeInfo ti;
        ti.typeGuid = m_schema.typeGuid;
        ti.schemaVersion = m_version > 0u ? static_cast<uint32_t>(m_version) : 1u;
        ti.semanticVersion = SchemaSemVer{1u, m_version > 0u ? static_cast<uint32_t>(m_version - 1u) : 0u, 0u};
        ti.compatibilityPolicy = policy;
        ti.size = 0u;
        ti.alignment = 0u;
        char typeNameBuf[64]{};
        StringView useTypeName = inheritedTypeName;
        if (useTypeName.IsEmpty()) {
            snprintf(typeNameBuf, sizeof(typeNameBuf), "ScriptType_%llu",
                     static_cast<unsigned long long>(m_schema.typeGuid));
            useTypeName = StringView(typeNameBuf);
        }
        auto tname = m_reflectionDb.InternName(useTypeName);
        if (!tname) {
            return Failure(diagnostic, structuredOut, tname.Code(), DiagnosticCategory::Capacity,
                           ReloadPhase::Prepare, "synthesizing type name");
        }
        ti.name = tname.Value();
        ti.properties = Array<PropertyInfo>(m_allocator);
        ti.methods = Array<MethodInfo>(m_allocator);
        ti.signals = Array<SignalInfo>(m_allocator);
        ti.tombstoneFieldIds = Array<uint64_t>(m_allocator);

        if (!ti.properties.Reserve(m_schema.fields.Size()) ||
            !ti.tombstoneFieldIds.Reserve(m_schema.tombstoneFieldIds.Size())) {
            return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                           ReloadPhase::Prepare, "synthesizing reflection arrays");
        }
        for (size_t i = 0u; i < m_schema.fields.Size(); ++i) {
            const StateField& f = m_schema.fields.Data()[i];
            PropertyInfo prop;
            prop.stableFieldId = f.stableFieldId;
            prop.variantType = f.variantType;
            prop.exactTypeGuid = f.exactTypeGuid;
            prop.flags = f.flags;
            prop.defaultValue = f.defaultValue;
            prop.evolution.introducedInVersion = 1u;

            char fallbackName[64]{};
            const char* useName = f.name;
            if (useName[0] == '\0') {
                snprintf(fallbackName, sizeof(fallbackName), "field_%llu",
                         static_cast<unsigned long long>(f.stableFieldId));
                useName = fallbackName;
            }
            auto pname = m_reflectionDb.InternName(StringView(useName));
            if (!pname) {
                return Failure(diagnostic, structuredOut, pname.Code(), DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "synthesizing property name", 0u, 0u, f.stableFieldId);
            }
            prop.name = pname.Value();
            if (const FieldAliasEntry* ae = FindAliasEntryConst(m_aliases, f.stableFieldId)) {
                for (uint32_t a = 0u; a < ae->aliasCount && a < kMaxPropertyAliases; ++a) {
                    auto aname = m_reflectionDb.InternName(StringView(ae->aliases[a]));
                    if (!aname || !prop.evolution.TryAddAlias(aname.Value())) {
                        return Failure(diagnostic, structuredOut, ErrorCode::AlreadyExists, DiagnosticCategory::Schema,
                                       ReloadPhase::Prepare, "duplicate or invalid field alias", 0u, 0u,
                                       f.stableFieldId);
                    }
                }
            }
            if (!ti.properties.TryPushBack(prop)) {
                return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "pushing synthesized property", 0u, 0u, f.stableFieldId);
            }
        }
        for (size_t t = 0u; t < m_schema.tombstoneFieldIds.Size(); ++t) {
            if (!ti.tombstoneFieldIds.TryPushBack(m_schema.tombstoneFieldIds.Data()[t])) {
                return Failure(diagnostic, structuredOut, ErrorCode::OutOfMemory, DiagnosticCategory::Capacity,
                               ReloadPhase::Prepare, "pushing synthesized tombstone");
            }
        }
        auto reg = m_reflectionDb.RegisterType(ti);
        if (!reg) {
            char msg[192]{};
            nova::dascript::detail::CopyViewBounded(msg, sizeof(msg), reg.GetError().message);
            return Failure(diagnostic, structuredOut, reg.Code(), DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, msg[0] != '\0' ? msg : "synthesized ClassDB validation failed");
        }
        auto frz = m_reflectionDb.Freeze();
        if (!frz) {
            return Failure(diagnostic, structuredOut, frz.Code(), DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, "freezing synthesized ClassDB failed");
        }
        m_hasReflectionDb = true;
        return {};
    }

#if NOVA_DASCRIPT_DEV_INSPECT
    void RecordStepTiming(SessionDiagSlot* slot, uint64_t tStartNs, bool failed, bool runtimeExc) const noexcept {
        if (slot == nullptr) {
            return;
        }
        const uint64_t tEndNs = SampleReloadClockNs(slot);
        const uint64_t elapsed = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
        auto& dev = slot->dev;
        ++dev.stepCount;
        dev.lastStepDurationNs = elapsed;
        if (elapsed > dev.maxStepDurationNs) {
            dev.maxStepDurationNs = elapsed;
        }
        dev.totalStepDurationNs += elapsed;
        if (!failed) {
            StructuredScriptDiagnostic ok{};
            ok.lastKnownGoodGeneration = m_version;
            ok.attemptedGeneration = m_version;
            ok.programId = m_program;
            nova::dascript::detail::CopyUtf8Bounded(ok.sourceFile, sizeof(ok.sourceFile), m_path);
            EmitReloadWatch(slot, DevWatchEventKind::StepCompleted, m_program, m_version, elapsed, ok);
        } else {
            EmitReloadWatch(slot, runtimeExc ? DevWatchEventKind::RuntimeError : DevWatchEventKind::StepFailed,
                            m_program, m_version, elapsed, slot->lastDiag);
        }
    }
#endif

    void RecordExternalSchemaError(const ReloadDiagnostic& diagnostic, StructuredScriptDiagnostic* structuredOut,
                                   DiagnosticCategory category) const noexcept {
        StructuredScriptDiagnostic s{};
        s.code = diagnostic.error.code;
        s.category = category;
        s.line = diagnostic.line;
        s.column = 0u;
        s.programId = m_program;
        s.fieldId = diagnostic.fieldId;
        s.lastKnownGoodGeneration = m_session.ProgramVersion(m_program);
        s.attemptedGeneration = m_version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), m_path);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), diagnostic.detail);
        if (structuredOut != nullptr) {
            *structuredOut = s;
        }
        RecordSessionDiagnostic(&m_session, s);
    }

    Error Failure(ReloadDiagnostic& diagnostic, StructuredScriptDiagnostic* structuredOut, ErrorCode code,
                  DiagnosticCategory category, ReloadPhase phase, const char* message,
                  uint32_t line = 0u, uint32_t column = 0u, uint64_t field = 0u) const noexcept {
        // PreparePrograms wraps factory errors. Include location in the copied
        // detail so callers retain compiler provenance after candidate disposal.
        char detail[320]{};
        snprintf(detail, sizeof(detail), "%s:%u %.170s", m_path, line, message);
        SetDiagnostic(diagnostic, code, phase, detail, m_program, 0, field, m_path, line);
        StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.line = line;
        s.column = column;
        s.programId = m_program;
        s.fieldId = field;
        s.lastKnownGoodGeneration = m_session.ProgramVersion(m_program);
        s.attemptedGeneration = m_version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), m_path);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), message);
        if (structuredOut != nullptr) {
            *structuredOut = s;
        }
        RecordSessionDiagnostic(&m_session, s);
        return diagnostic.error;
    }

    Error CompilerFailure(ReloadDiagnostic& diagnostic, StructuredScriptDiagnostic* structuredOut,
                          das::TextWriter& log, bool isLinkStage) const noexcept {
        if (m_code) {
            for (const auto& error : m_code->errors) {
                const DiagnosticCategory cat = isLinkStage
                                                   ? DiagnosticCategory::LinkSimulate
                                                   : nova::dascript::detail::ClassifyCompileMessage(error.what.c_str());
                return Failure(diagnostic, structuredOut, ErrorCode::CompileFailed, cat, ReloadPhase::Prepare,
                               error.what.c_str(), error.at.line, error.at.column);
            }
        }
        const auto logText = log.str();
        const char* fallback = !logText.empty() ? logText.c_str()
                                                : (isLinkStage ? "daScript link/simulate failed"
                                                               : "daScript compilation failed");
        return Failure(diagnostic, structuredOut, ErrorCode::CompileFailed,
                       isLinkStage ? DiagnosticCategory::LinkSimulate : DiagnosticCategory::Compile,
                       ReloadPhase::Prepare, fallback);
    }

    Error Recover(ReloadDiagnostic& diagnostic, const char* message) noexcept {
        Failure(diagnostic, nullptr, ErrorCode::InvalidState, DiagnosticCategory::RuntimeException,
                ReloadPhase::Call, message, m_context->exceptionAt.line, m_context->exceptionAt.column);
        try {
            m_context->restart();
        } catch (...) {
            m_click = nullptr;
        }
        return diagnostic.error;
    }

    RuntimeLease m_lease;
    AllocatorContext m_allocator;
    const ReloadSession& m_session;
    ProgramId m_program;
    uint64_t m_version;
    StateSchema m_schema;
    FieldAliasTable m_aliases{};
    ClassDB m_reflectionDb;
    bool m_hasReflectionDb = false;
    char m_path[128]{};
    String m_text;
    das::ModuleGroup m_group;
    das::ProgramPtr m_code;
    das::Context* m_context = nullptr;
    das::SimFunction* m_click = nullptr;
    bool m_busy = false;
};

const DaScriptReloadProgram* FindActiveProgram(const ReloadSession& session, ProgramId program) noexcept {
    if (program == 0u) {
        return nullptr;
    }
    const uint64_t activeVersion = session.ProgramVersion(program);
    if (activeVersion == 0u) {
        return nullptr;
    }
    const SessionDiagSlot* slot = FindSessionSlot(&session);
    if (slot == nullptr) {
        return nullptr;
    }
    for (uint32_t i = 0u; i < kMaxLiveProgramsPerSession; ++i) {
        const DaScriptReloadProgram* prog = slot->livePrograms[i];
        if (prog != nullptr && prog->Id() == program && prog->Version() == activeVersion) {
            return prog;
        }
    }
    return nullptr;
}

bool IsC19OnlyBreakingKind(SchemaChangeKind kind) noexcept {
    switch (kind) {
        case SchemaChangeKind::SchemaVersionDowngraded:
        case SchemaChangeKind::SemanticVersionDowngraded:
        case SchemaChangeKind::TypeRenamed:
        case SchemaChangeKind::PropertyRenamedWithoutAlias:
        case SchemaChangeKind::EnumRemoved:
        case SchemaChangeKind::EnumRenamed:
        case SchemaChangeKind::EnumValueRemoved:
        case SchemaChangeKind::EnumValueChanged:
        case SchemaChangeKind::MethodIncompatible:
        case SchemaChangeKind::SignalIncompatible:
            return true;
        default:
            return false;
    }
}

void PopulateEvolutionSummary(const SchemaDiffReport& rep, TypeGUID typeGuid, DaScriptEvolutionSummary& out,
                              ErrorCode& firstBreakingCode, bool& hasC19OnlyBreaking) noexcept {
    out = DaScriptEvolutionSummary{};
    out.typeGuid = typeGuid;
    out.policy = rep.policy;
    out.hasDiff = true;
    out.isCompatible = rep.isCompatible;
    out.requiresMigration = rep.requiresMigration;
    out.breakingCount = rep.breakingCount;
    out.migrationCount = rep.migrationCount;
    out.additiveCount = rep.additiveCount;
    out.infoCount = rep.infoCount;
    firstBreakingCode = ErrorCode::IncompatibleContent;
    hasC19OnlyBreaking = false;

    for (size_t i = 0u; i < rep.entries.Size(); ++i) {
        const SchemaDiffEntry& e = *rep.entries.TryGet(i);
        if (e.kind == SchemaChangeKind::PropertyRenamedWithAlias) {
            ++out.renamedWithAliasCount;
        } else if (e.kind == SchemaChangeKind::PropertyAdded) {
            ++out.addedFieldCount;
        } else if (e.kind == SchemaChangeKind::PropertyTypeNarrowed) {
            ++out.narrowedTypeCount;
        } else if (e.kind == SchemaChangeKind::PropertyPermissionDowngraded) {
            ++out.permissionDowngradeCount;
        }
        if (e.severity == SchemaChangeSeverity::Breaking) {
            if (IsC19OnlyBreakingKind(e.kind)) {
                hasC19OnlyBreaking = true;
            }
            if (out.firstBreakingKind == SchemaChangeKind::None) {
                out.firstBreakingKind = e.kind;
                out.firstBreakingFieldId = e.stableFieldId;
                firstBreakingCode = e.errorCode != ErrorCode::Ok ? e.errorCode : ErrorCode::IncompatibleContent;
                nova::dascript::detail::CopyViewBounded(out.firstBreakingReason, sizeof(out.firstBreakingReason),
                                                        e.reason.View());
            }
        }
    }
}
} // namespace

Result<Unique<IReloadProgram>> DaScriptReloadFactory::Prepare(void* context, ProgramId program, uint64_t version,
                                                              ReloadDiagnostic& diagnostic) noexcept {
    ClearDiagnostic(diagnostic);
    auto reject = [&](DaScriptReloadFactory* fac, ErrorCode code, DiagnosticCategory category, const char* detail,
                      StringView file = {}, uint64_t fieldId = 0u) noexcept {
        SetDiagnostic(diagnostic, code, ReloadPhase::Prepare, detail, program, 0, fieldId, file, 0);
        StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.programId = program;
        s.fieldId = fieldId;
        s.attemptedGeneration = version;
        if (fac != nullptr) {
            s.lastKnownGoodGeneration = fac->m_session.ProgramVersion(program);
        }
        nova::dascript::detail::CopyViewBounded(s.sourceFile, sizeof(s.sourceFile), file);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), detail);
        if (fac != nullptr) {
            fac->m_lastDiagnostic = s;
            RecordSessionDiagnostic(&fac->m_session, s);
#if NOVA_DASCRIPT_DEV_INSPECT
            if (SessionDiagSlot* slot = FindSessionSlot(&fac->m_session)) {
                ++slot->dev.reloadFailureCount;
                EmitReloadWatch(slot, DevWatchEventKind::ReloadRejected, program, version, 0u, s);
            }
#endif
        }
        return diagnostic.error;
    };
    if (!context || !program || !version) {
        return reject(static_cast<DaScriptReloadFactory*>(context), ErrorCode::InvalidArgument,
                      DiagnosticCategory::InputValidation, "invalid reload request");
    }
    auto& factory = *static_cast<DaScriptReloadFactory*>(context);
    factory.m_lastDiagnostic = StructuredScriptDiagnostic{};
    factory.m_lastEvolution = DaScriptEvolutionSummary{};
#if NOVA_DASCRIPT_DEV_INSPECT
    SessionDiagSlot* devSlot = FindOrCreateSessionSlot(&factory.m_session);
    const uint64_t tStartNs = SampleReloadClockNs(devSlot);
#endif
    const DaScriptSource* source = nullptr;
    for (size_t i = 0; i < factory.m_sources.Size(); ++i) {
        const auto& item = factory.m_sources[i];
        if (item.program == program) {
            if (source) {
                return reject(&factory, ErrorCode::AlreadyExists, DiagnosticCategory::InputValidation,
                              "duplicate script candidate", item.path);
            }
            source = &item;
        }
    }
    if (!source) {
        return reject(&factory, ErrorCode::MissingDependency, DiagnosticCategory::InputValidation,
                      "missing script candidate");
    }
    const auto path = source->path;
    const auto text = source->source;
    if (!source->typeGuid || !path.StartsWith("res://") || !path.EndsWith(".das") || path.Size() >= 128 ||
        memchr(path.Data(), 0, path.Size()) || text.IsEmpty() || text.Size() > 1024u * 1024u ||
        memchr(text.Data(), 0, text.Size())) {
        return reject(&factory, ErrorCode::InvalidArgument, DiagnosticCategory::InputValidation,
                      "invalid script asset", path);
    }
    try {
        if (!nova::dascript::DasRuntimeLease::IsManagedActive() && das::daScriptEnvironment::getBound()) {
            return reject(&factory, ErrorCode::InvalidState, DiagnosticCategory::Internal,
                          "interpreter already owned by another host", path);
        }
        StringView inheritedTypeName{};
        const DaScriptReloadProgram* activeProg = version > 1u ? FindActiveProgram(factory.m_session, program) : nullptr;
        if (activeProg != nullptr && activeProg->HasReflectionDb() &&
            activeProg->Schema().typeGuid == source->typeGuid) {
            if (const TypeInfo* activeType = activeProg->ReflectionDb().FindByGuid(source->typeGuid)) {
                inheritedTypeName = activeType->name.View();
            }
        }
        auto* candidate = new DaScriptReloadProgram(factory.m_allocator, factory.m_session, *source, version);
        Unique<IReloadProgram> owner(candidate, [](IReloadProgram* p, void*) noexcept { delete p; }, nullptr);
        auto result = candidate->Compile(text, source->frozenClassDb, source->compatibilityPolicy, inheritedTypeName,
                                         diagnostic, &factory.m_lastDiagnostic);
        if (!result) {
#if NOVA_DASCRIPT_DEV_INSPECT
            if (devSlot != nullptr) {
                const uint64_t tEndNs = SampleReloadClockNs(devSlot);
                const uint64_t elapsed = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
                ++devSlot->dev.reloadFailureCount;
                EmitReloadWatch(devSlot, DevWatchEventKind::ReloadRejected, program, version, elapsed,
                                factory.m_lastDiagnostic);
            }
#endif
            return result.GetError();
        }

        // C19 reflection schema evolution preflight against the active program's baseline schema.
        if (version > 1u && candidate->HasReflectionDb()) {
            if (activeProg != nullptr && activeProg->HasReflectionDb() &&
                activeProg->Schema().typeGuid == candidate->Schema().typeGuid) {
                auto diffRes = CompareTypeSchema(activeProg->ReflectionDb(), candidate->ReflectionDb(),
                                                 source->typeGuid, source->compatibilityPolicy, factory.m_allocator);
                if (!diffRes) {
                    return reject(&factory, diffRes.Code(), DiagnosticCategory::Migration,
                                  "C19 schema comparison failed", path);
                }
                DaScriptEvolutionSummary summary{};
                ErrorCode firstBreakCode = ErrorCode::IncompatibleContent;
                bool hasC19OnlyBreaking = false;
                PopulateEvolutionSummary(diffRes.Value(), source->typeGuid, summary, firstBreakCode,
                                         hasC19OnlyBreaking);
                factory.m_lastEvolution = summary;
                if (SessionDiagSlot* slot = FindOrCreateSessionSlot(&factory.m_session)) {
                    slot->lastEvolution = summary;
                }
                const bool enforceInPrepare =
                    hasC19OnlyBreaking ||
                    source->compatibilityPolicy != CompatibilityPolicy::StrictBackward ||
                    candidate->HasExplicitNamesOrAliases() ||
                    activeProg->HasExplicitNamesOrAliases();
                if (diffRes.Value().HasBreakingChanges() && enforceInPrepare) {
                    const char* reason = summary.firstBreakingReason[0] != '\0'
                                             ? summary.firstBreakingReason
                                             : "breaking C19 schema evolution rejected";
                    return reject(&factory, firstBreakCode, DiagnosticCategory::Migration, reason, path,
                                  summary.firstBreakingFieldId);
                }
                if (!diffRes.Value().HasBreakingChanges()) {
                    auto migDesc = BuildMigrationDescriptor(activeProg->ReflectionDb(), candidate->ReflectionDb(),
                                                            source->typeGuid, source->compatibilityPolicy,
                                                            factory.m_allocator);
                    if (!migDesc) {
                        return reject(&factory, migDesc.Code(), DiagnosticCategory::Migration,
                                      "C19 migration descriptor build failed", path);
                    }
                }
            }
        }

        factory.m_lastDiagnostic = StructuredScriptDiagnostic{};
        factory.m_lastDiagnostic.programId = program;
        factory.m_lastDiagnostic.lastKnownGoodGeneration = factory.m_session.ProgramVersion(program);
        factory.m_lastDiagnostic.attemptedGeneration = version;
        nova::dascript::detail::CopyViewBounded(factory.m_lastDiagnostic.sourceFile,
                                                sizeof(factory.m_lastDiagnostic.sourceFile), path);
#if NOVA_DASCRIPT_DEV_INSPECT
        if (devSlot != nullptr) {
            const uint64_t tEndNs = SampleReloadClockNs(devSlot);
            const uint64_t elapsed = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
            devSlot->dev.lastReloadDurationNs = elapsed;
            if (version == 1u) {
                devSlot->dev.lastReloadGeneration = 1u;
            }
            EmitReloadWatch(devSlot,
                            version > 1u ? DevWatchEventKind::ReloadPrepared : DevWatchEventKind::Load,
                            program, version, elapsed, factory.m_lastDiagnostic);
        }
#endif
        return owner;
    } catch (...) {
        return reject(&factory, ErrorCode::CompileFailed, DiagnosticCategory::Internal,
                      "daScript prepare exception", path);
    }
}

Result<void> DaScriptReloadFactory::Register(ProgramId program, ReloadDiagnostic& diagnostic) noexcept {
    if (m_session.ActiveProgramCount() == 0u) {
        if (SessionDiagSlot* slot = FindSessionSlot(&m_session)) {
            if (slot->liveProgramCount == 0u) {
                slot->lastDiag = StructuredScriptDiagnostic{};
                slot->lastEvolution = DaScriptEvolutionSummary{};
#if NOVA_DASCRIPT_DEV_INSPECT
                const DevWatchCallback savedCb = slot->dev.watchCallback;
                void* savedCbUser = slot->dev.watchUserData;
                const DevMonotonicClockFn savedClock = slot->dev.clockFn;
                void* savedClockUser = slot->dev.clockUserData;
                slot->dev = ReloadSessionDevState{};
                slot->dev.watchCallback = savedCb;
                slot->dev.watchUserData = savedCbUser;
                slot->dev.clockFn = savedClock;
                slot->dev.clockUserData = savedClockUser;
#endif
            }
        }
    }
    auto initial = Prepare(this, program, 1, diagnostic);
    if (!initial) {
        return initial.GetError();
    }
    return m_session.RegisterProgram(static_cast<Unique<IReloadProgram>&&>(initial.Value()), &diagnostic);
}

bool QueryLastReloadEvolutionSummary(const ReloadSession& session, DaScriptEvolutionSummary& out) noexcept {
    out = DaScriptEvolutionSummary{};
    const SessionDiagSlot* slot = FindSessionSlot(&session);
    if (slot == nullptr || !slot->lastEvolution.hasDiff) {
        return false;
    }
    out = slot->lastEvolution;
    return true;
}

bool ResolveActiveFieldByNameOrAlias(const ReloadSession& session, ProgramId program, StringView nameOrAlias,
                                     uint64_t& outStableFieldId, bool* outMatchedViaAlias) noexcept {
    outStableFieldId = 0u;
    if (outMatchedViaAlias != nullptr) {
        *outMatchedViaAlias = false;
    }
    const DaScriptReloadProgram* active = FindActiveProgram(session, program);
    if (active == nullptr) {
        return false;
    }
    if (ResolveFieldNameInTable(active->Aliases(), nameOrAlias, outStableFieldId, outMatchedViaAlias)) {
        return true;
    }
    if (active->HasReflectionDb()) {
        const TypeInfo* ti = active->ReflectionDb().FindByGuid(active->Schema().typeGuid);
        if (ti != nullptr) {
            bool matchedAlias = false;
            const PropertyInfo* prop = active->ReflectionDb().FindPropertyByNameOrAlias(ti->typeId, nameOrAlias,
                                                                                        &matchedAlias);
            if (prop != nullptr) {
                outStableFieldId = prop->stableFieldId;
                if (outMatchedViaAlias != nullptr) {
                    *outMatchedViaAlias = matchedAlias;
                }
                return true;
            }
        }
    }
    return false;
}

Result<SchemaDiffReport> CompareActiveProgramSchema(const ReloadSession& session, ProgramId program,
                                                    const ClassDB& candidateDb, CompatibilityPolicy policy,
                                                    AllocatorContext allocator) noexcept {
    const DaScriptReloadProgram* active = FindActiveProgram(session, program);
    if (active == nullptr || !active->HasReflectionDb()) {
        return Result<SchemaDiffReport>::Failure(
            Error{ErrorCode::NotFound, StringView("DaScriptReload"),
                  StringView("active program reflection schema not found"), 0u});
    }
    return CompareTypeSchema(active->ReflectionDb(), candidateDb, active->Schema().typeGuid, policy, allocator);
}

Result<String> FormatActiveProgramSchemaDiffJson(const ReloadSession& session, ProgramId program,
                                                 const ClassDB& candidateDb, CompatibilityPolicy policy,
                                                 AllocatorContext allocator) noexcept {
    auto diff = CompareActiveProgramSchema(session, program, candidateDb, policy, allocator);
    if (!diff) {
        return Result<String>::Failure(diff.GetError());
    }
    return FormatSchemaDiffJson(diff.Value(), allocator);
}

Result<void> ExportInstanceToPropertyBag(const ReloadSession& session, InstanceHandle instance, ProgramId program,
                                         PropertyBag& outBag) noexcept {
    const DaScriptReloadProgram* active = FindActiveProgram(session, program);
    const StateInstance* state = session.InstanceState(instance);
    if (active == nullptr || !active->HasReflectionDb() || state == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("DaScriptReload"),
                  StringView("active program or instance state not found"), 0u});
    }
    const TypeInfo* ti = active->ReflectionDb().FindByGuid(active->Schema().typeGuid);
    if (ti == nullptr) {
        return Result<void>::Failure(
            Error{ErrorCode::NotFound, StringView("DaScriptReload"),
                  StringView("active reflection type missing"), 0u});
    }
    outBag.Clear();
    outBag.typeGuid = ti->typeGuid;
    outBag.schemaVersion = ti->schemaVersion;
    outBag.semanticVersion = ti->semanticVersion;
    const Span<const StateEntry> entries = state->Entries();
    for (size_t i = 0u; i < entries.Size(); ++i) {
        const StateEntry& e = entries.Data()[i];
        const PropertyInfo* prop = active->ReflectionDb().FindProperty(ti->typeId, e.stableFieldId);
        const StringView name = prop != nullptr ? prop->name.View() : StringView();
        auto setRes = outBag.SetById(e.stableFieldId, name, e.value);
        if (!setRes) {
            return setRes;
        }
    }
    return Result<void>::Success();
}

Result<void> MigratePropertyBagForProgram(const ReloadSession& session, ProgramId program, const ClassDB& targetDb,
                                          PropertyBag& record, MigrationReport& outReport,
                                          CompatibilityPolicy policy, const MigrationOptions& options) noexcept {
    const DaScriptReloadProgram* active = FindActiveProgram(session, program);
    if (active == nullptr || !active->HasReflectionDb()) {
        outReport = MigrationReport{};
        outReport.rolledBack = true;
        outReport.error = Error{ErrorCode::NotFound, StringView("DaScriptReload"),
                                StringView("active program reflection schema not found"), 0u};
        return Result<void>::Failure(outReport.error);
    }
    return MigrateRecord(active->ReflectionDb(), targetDb, record, outReport, policy, options);
}

#if NOVA_DASCRIPT_DEV_INSPECT
bool InspectReloadInstanceDevSnapshot(const ReloadSession& session, InstanceHandle instance,
                                      ProgramId programId, DevScriptInspectSnapshot& out) noexcept {
    if (!nova::dascript::InspectReloadDevSnapshot(session, programId, out)) {
        return false;
    }
    const StateSchema* schema = session.ActiveSchema(programId);
    const StateInstance* state = session.InstanceState(instance);
    if (schema != nullptr && state != nullptr) {
        PopulateBoundFieldsFromSchema(schema, state, out);
    }
    return true;
}
#endif

} // namespace nova::reload

namespace nova::dascript {

bool QueryReloadSessionDiagnostic(const nova::reload::ReloadSession& session,
                                  StructuredScriptDiagnostic& out) noexcept {
    out = StructuredScriptDiagnostic{};
    if (const nova::reload::SessionDiagSlot* slot = nova::reload::FindSessionSlot(&session)) {
        out = slot->lastDiag;
        return true;
    }
    return false;
}

#if NOVA_DASCRIPT_DEV_INSPECT
bool InspectReloadDevSnapshot(const nova::reload::ReloadSession& session, uint32_t programId,
                              DevScriptInspectSnapshot& out) noexcept {
    out = DevScriptInspectSnapshot{};
    nova::reload::SessionDiagSlot* slot = nova::reload::FindSessionSlot(&session);
    const uint64_t version = session.ProgramVersion(programId);
    const nova::reload::StateSchema* schema = session.ActiveSchema(programId);
    if (slot == nullptr && version == 0u && schema == nullptr) {
        return false;
    }
    if (slot != nullptr) {
        nova::reload::SyncCommittedReloadState(slot, session, programId);
    }
    out.programId = programId;
    out.currentVersion = static_cast<uint32_t>(version);
    out.activeGeneration = version;
    const nova::reload::MigrationStats& mig = session.LastMigrationStats();
    out.lastPreservedFieldCount = mig.preservedFields;
    out.lastAddedFieldCount = mig.addedFields;
    out.lastDroppedFieldCount = mig.droppedFields;
    if (slot != nullptr) {
        out.lastReloadDurationNs = slot->dev.lastReloadDurationNs;
        out.lastReloadGeneration = slot->dev.lastReloadGeneration;
        out.reloadSuccessCount = slot->dev.reloadSuccessCount;
        out.reloadFailureCount = slot->dev.reloadFailureCount;
        out.stepCount = slot->dev.stepCount;
        out.lastStepDurationNs = slot->dev.lastStepDurationNs;
        out.maxStepDurationNs = slot->dev.maxStepDurationNs;
        out.totalStepDurationNs = slot->dev.totalStepDurationNs;
        out.errorHistoryCount = slot->dev.errorHistoryCount;
        out.totalErrorCount = slot->dev.totalErrorCount;
        for (uint32_t i = 0u; i < slot->dev.pathCount && i < nova::reload::kMaxTrackedProgramsPerSession; ++i) {
            if (slot->dev.paths[i].program == programId) {
                detail::CopyUtf8Bounded(out.activeSourceFile, sizeof(out.activeSourceFile),
                                        slot->dev.paths[i].sourceFile);
                break;
            }
        }
    }
    nova::reload::PopulateBoundFieldsFromSchema(schema, nullptr, out);
    return true;
}

bool QueryReloadDevErrorHistory(const nova::reload::ReloadSession& session,
                                Span<StructuredScriptDiagnostic> outEntries,
                                uint32_t& outCount) noexcept {
    outCount = 0u;
    const nova::reload::SessionDiagSlot* slot = nova::reload::FindSessionSlot(&session);
    if (slot == nullptr) {
        return false;
    }
    const uint32_t count = slot->dev.errorHistoryCount;
    if (count == 0u) {
        return true;
    }
    if (outEntries.Data() == nullptr || outEntries.Size() < count) {
        return false;
    }
    const uint32_t oldest = (slot->dev.errorHistoryHead + kMaxDevErrorHistory - count) % kMaxDevErrorHistory;
    for (uint32_t i = 0u; i < count; ++i) {
        outEntries[i] = slot->dev.errorHistory[(oldest + i) % kMaxDevErrorHistory];
    }
    outCount = count;
    return true;
}

void ResetReloadDevErrorHistory(const nova::reload::ReloadSession& session) noexcept {
    if (nova::reload::SessionDiagSlot* slot = nova::reload::FindSessionSlot(&session)) {
        slot->dev.errorHistoryHead = 0u;
        slot->dev.errorHistoryCount = 0u;
        slot->dev.totalErrorCount = 0u;
    }
}

bool RegisterReloadDevWatch(const nova::reload::ReloadSession& session,
                            DevWatchCallback callback, void* userData) noexcept {
    nova::reload::SessionDiagSlot* slot = nova::reload::FindOrCreateSessionSlot(&session);
    if (slot == nullptr) {
        return false;
    }
    slot->dev.watchCallback = callback;
    slot->dev.watchUserData = userData;
    return true;
}

void UnregisterReloadDevWatch(const nova::reload::ReloadSession& session) noexcept {
    if (nova::reload::SessionDiagSlot* slot = nova::reload::FindSessionSlot(&session)) {
        slot->dev.watchCallback = nullptr;
        slot->dev.watchUserData = nullptr;
    }
}

bool SetReloadDevClock(const nova::reload::ReloadSession& session,
                       DevMonotonicClockFn clockFn, void* userData) noexcept {
    nova::reload::SessionDiagSlot* slot = nova::reload::FindOrCreateSessionSlot(&session);
    if (slot == nullptr) {
        return false;
    }
    slot->dev.clockFn = clockFn;
    slot->dev.clockUserData = userData;
    return true;
}
#endif

} // namespace nova::dascript
