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
// Neither annotation exposes pointers, offsets or mutators for the active state.
// Only the schema export can declare fields. Calls borrow ReloadSession's draft.
struct LayoutWriter {
    StateSchema& schema;
    ErrorCode error = ErrorCode::Ok;
    uint64_t badField = 0u;
};
struct DraftAccess {
    StateInstance& state;
    const StateSchema* schema = nullptr;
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

void DeclareWithFlags(LayoutWriter& writer, uint64_t id, TypeGUID exactTypeGuid, const Variant& value,
                      PropertyFlags flags) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    StateField field;
    field.stableFieldId = id;
    field.variantType = value.Type();
    field.exactTypeGuid = exactTypeGuid;
    field.defaultValue = value;
    field.flags = flags;
    auto& fields = writer.schema.fields;
    if (fields.Size() == 64) {
        writer.error = ErrorCode::OutOfCapacity;
        writer.badField = id;
    } else if (!fields.Reserve(fields.Size() + 1) || !fields.TryPushBack(field)) {
        writer.error = ErrorCode::OutOfMemory;
        writer.badField = id;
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
void DefineTombstone(LayoutWriter& writer, uint64_t id) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    auto& tombstones = writer.schema.tombstoneFieldIds;
    if (tombstones.Size() == 64) {
        writer.error = ErrorCode::OutOfCapacity;
        writer.badField = id;
    } else if (!tombstones.Reserve(tombstones.Size() + 1) || !tombstones.TryPushBack(id)) {
        writer.error = ErrorCode::OutOfMemory;
        writer.badField = id;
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
        das::addExtern<DAS_BIND_FUN(DefineTombstone)>(*this, lib, "define_tombstone", modify, "DefineTombstone");
        das::addExtern<DAS_BIND_FUN(ReadInt)>(*this, lib, "read_int", read, "ReadInt");
        das::addExtern<DAS_BIND_FUN(ReadBool)>(*this, lib, "read_bool", read, "ReadBool");
        das::addExtern<DAS_BIND_FUN(ReadFloat)>(*this, lib, "read_float", read, "ReadFloat");
        das::addExtern<DAS_BIND_FUN(WriteInt)>(*this, lib, "write_int", modify, "WriteInt");
        das::addExtern<DAS_BIND_FUN(WriteBool)>(*this, lib, "write_bool", modify, "WriteBool");
        das::addExtern<DAS_BIND_FUN(WriteFloat)>(*this, lib, "write_float", modify, "WriteFloat");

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
    StructuredScriptDiagnostic lastDiag{};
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
        : m_session(session), m_program(source.program), m_version(version), m_schema(allocator), m_text(allocator) {
        m_schema.typeGuid = source.typeGuid;
        memcpy(m_path, source.path.Data(), source.path.Size());
        if (SessionDiagSlot* slot = FindOrCreateSessionSlot(&m_session)) {
            ++slot->liveProgramCount;
        }
    }
    ~DaScriptReloadProgram() override {
        delete m_context;
        if (SessionDiagSlot* slot = FindSessionSlot(&m_session)) {
            if (slot->liveProgramCount > 0u) {
                --slot->liveProgramCount;
            }
        }
    }

    ProgramId Id() const noexcept override { return m_program; }
    const StateSchema& Schema() const noexcept override { return m_schema; }
    bool SupportsMethod(const MethodSignature& signature) const noexcept override {
        return m_click && signature == kDaScriptClick;
    }

    Result<void> Compile(StringView source, const ClassDB* frozenClassDb, ReloadDiagnostic& diagnostic,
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
        LayoutWriter writer{m_schema};
        vec4f args[] = {das::cast<LayoutWriter*>::from(&writer)};
        m_context->evalWithCatch(describe, args);
        if (const char* error = m_context->getException()) {
            return Failure(diagnostic, structuredOut, ErrorCode::CompileFailed, DiagnosticCategory::RuntimeException,
                           ReloadPhase::Prepare, error, m_context->exceptionAt.line, m_context->exceptionAt.column);
        }
        if (writer.error != ErrorCode::Ok) {
            return Failure(diagnostic, structuredOut, writer.error, DiagnosticCategory::Schema,
                           ReloadPhase::Prepare, "invalid script layout", 0u, 0u, writer.badField);
        }
        auto valid = ValidateStateSchema(m_schema, &diagnostic);
        if (!valid) {
            RecordExternalSchemaError(diagnostic, structuredOut, DiagnosticCategory::Schema);
            return valid;
        }
        if (frozenClassDb != nullptr) {
            auto bound = BindStateSchemaToClassDB(*frozenClassDb, m_schema, &diagnostic);
            if (!bound) {
                RecordExternalSchemaError(diagnostic, structuredOut, DiagnosticCategory::Schema);
            }
            return bound;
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
        DraftAccess frame{draft, &m_schema};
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
    const ReloadSession& m_session;
    ProgramId m_program;
    uint64_t m_version;
    StateSchema m_schema;
    char m_path[128]{};
    String m_text;
    das::ModuleGroup m_group;
    das::ProgramPtr m_code;
    das::Context* m_context = nullptr;
    das::SimFunction* m_click = nullptr;
    bool m_busy = false;
};
} // namespace

Result<Unique<IReloadProgram>> DaScriptReloadFactory::Prepare(void* context, ProgramId program, uint64_t version,
                                                              ReloadDiagnostic& diagnostic) noexcept {
    ClearDiagnostic(diagnostic);
    auto reject = [&](DaScriptReloadFactory* fac, ErrorCode code, DiagnosticCategory category, const char* detail,
                      StringView file = {}) noexcept {
        SetDiagnostic(diagnostic, code, ReloadPhase::Prepare, detail, program, 0, 0, file, 0);
        StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.programId = program;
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
        auto* candidate = new DaScriptReloadProgram(factory.m_allocator, factory.m_session, *source, version);
        Unique<IReloadProgram> owner(candidate, [](IReloadProgram* p, void*) noexcept { delete p; }, nullptr);
        auto result = candidate->Compile(text, source->frozenClassDb, diagnostic, &factory.m_lastDiagnostic);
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
