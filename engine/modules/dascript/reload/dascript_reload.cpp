#include "dascript_reload.hpp"
#include "../dascript_runtime_lease.hpp"

#include <daScript/ast/ast_handle.h>
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>

#include <stdio.h>
#include <string.h>

namespace nova::reload {
// Neither annotation exposes pointers, offsets or mutators for the active state.
// Only the schema export can declare fields. Calls borrow ReloadSession's draft.
struct LayoutWriter {
    StateSchema& schema;
    ErrorCode error = ErrorCode::Ok;
};
struct DraftAccess {
    StateInstance& state;
    ErrorCode error = ErrorCode::Ok;
    uint64_t field = 0;
};
} // namespace nova::reload

MAKE_TYPE_FACTORY(ReloadLayout, nova::reload::LayoutWriter);
MAKE_TYPE_FACTORY(ReloadState, nova::reload::DraftAccess);

namespace {
using namespace nova;
using namespace nova::reload;

void Declare(LayoutWriter& writer, uint64_t id, TypeGUID exactTypeGuid, const Variant& value) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    StateField field;
    field.stableFieldId = id;
    field.variantType = value.Type();
    field.exactTypeGuid = exactTypeGuid;
    field.defaultValue = value;
    auto& fields = writer.schema.fields;
    if (fields.Size() == 64) {
        writer.error = ErrorCode::OutOfCapacity;
    } else if (!fields.Reserve(fields.Size() + 1) || !fields.TryPushBack(field)) {
        writer.error = ErrorCode::OutOfMemory;
    }
}

void DefineInt(LayoutWriter& writer, uint64_t id, int64_t value) {
    Declare(writer, id, kInvalidTypeGuid, Variant::FromInt64(value));
}
void DefineBool(LayoutWriter& writer, uint64_t id, bool value) {
    Declare(writer, id, kInvalidTypeGuid, Variant::FromBool(value));
}
void DefineIntTyped(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, int64_t value) {
    Declare(writer, id, exactTypeGuid, Variant::FromInt64(value));
}
void DefineBoolTyped(LayoutWriter& writer, uint64_t id, uint64_t exactTypeGuid, bool value) {
    Declare(writer, id, exactTypeGuid, Variant::FromBool(value));
}
void DefineTombstone(LayoutWriter& writer, uint64_t id) {
    if (writer.error != ErrorCode::Ok) {
        return;
    }
    auto& tombstones = writer.schema.tombstoneFieldIds;
    if (tombstones.Size() == 64) {
        writer.error = ErrorCode::OutOfCapacity;
    } else if (!tombstones.Reserve(tombstones.Size() + 1) || !tombstones.TryPushBack(id)) {
        writer.error = ErrorCode::OutOfMemory;
    }
}

void Reject(DraftAccess& draft, uint64_t id) {
    if (draft.error == ErrorCode::Ok) {
        draft.error = ErrorCode::IncompatibleContent;
        draft.field = id;
    }
}
int64_t ReadInt(DraftAccess& draft, uint64_t id) {
    const auto* field = draft.state.Find(id);
    int64_t value = 0;
    if (!field || !field->TryGetInt64(value)) {
        Reject(draft, id);
    }
    return value;
}
bool ReadBool(DraftAccess& draft, uint64_t id) {
    const auto* field = draft.state.Find(id);
    bool value = false;
    if (!field || !field->TryGetBool(value)) {
        Reject(draft, id);
    }
    return value;
}
void WriteInt(DraftAccess& draft, uint64_t id, int64_t value) {
    if (!draft.state.Set(id, Variant::FromInt64(value))) {
        Reject(draft, id);
    }
}
void WriteBool(DraftAccess& draft, uint64_t id, bool value) {
    if (!draft.state.Set(id, Variant::FromBool(value))) {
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
        das::addExtern<DAS_BIND_FUN(DefineTombstone)>(*this, lib, "define_tombstone", modify, "DefineTombstone");
        das::addExtern<DAS_BIND_FUN(ReadInt)>(*this, lib, "read_int", read, "ReadInt");
        das::addExtern<DAS_BIND_FUN(ReadBool)>(*this, lib, "read_bool", read, "ReadBool");
        das::addExtern<DAS_BIND_FUN(WriteInt)>(*this, lib, "write_int", modify, "WriteInt");
        das::addExtern<DAS_BIND_FUN(WriteBool)>(*this, lib, "write_bool", modify, "WriteBool");
    }
};
} // namespace
REGISTER_MODULE(Module_NovaReload);

namespace nova::reload {
namespace {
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
    }
    ~DaScriptReloadProgram() override { delete m_context; }

    ProgramId Id() const noexcept override { return m_program; }
    const StateSchema& Schema() const noexcept override { return m_schema; }
    bool SupportsMethod(const MethodSignature& signature) const noexcept override {
        return m_click && signature == kDaScriptClick;
    }

    Result<void> Compile(StringView source, const ClassDB* frozenClassDb, ReloadDiagnostic& diagnostic) {
        if (!m_text.TryAssignCString(source)) {
            return Failure(diagnostic, ErrorCode::OutOfMemory, ReloadPhase::Prepare, "copying script");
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
            return CompilerFailure(diagnostic);
        }
        for (const auto& option : m_code->options) {
            if (StringView(option.name.c_str()) != "gen2") {
                return Failure(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Prepare, "unapproved option");
            }
        }
        m_context = new das::Context(m_code->getContextStackSize());
        if (!das::simulateProgram(m_code, *m_context, log)) {
            return CompilerFailure(diagnostic);
        }
        bool unique = false;
        auto* describe = m_context->findFunction("describe", unique);
        if (!describe || !unique || !describe->debugInfo ||
            !das::verifyCall<void, LayoutWriter&>(describe->debugInfo, m_group)) {
            return Failure(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Prepare,
                           "expected describe(var ReloadLayout)");
        }
        LayoutWriter writer{m_schema};
        vec4f args[] = {das::cast<LayoutWriter*>::from(&writer)};
        m_context->evalWithCatch(describe, args);
        if (const char* error = m_context->getException()) {
            return Failure(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Prepare, error,
                           m_context->exceptionAt.line);
        }
        if (writer.error != ErrorCode::Ok) {
            return Failure(diagnostic, writer.error, ReloadPhase::Prepare, "invalid script layout");
        }
        auto valid = ValidateStateSchema(m_schema, &diagnostic);
        if (!valid) {
            return valid;
        }
        if (frozenClassDb != nullptr) {
            return ValidateStateSchemaAgainstClassDB(*frozenClassDb, m_schema, &diagnostic);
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
                return {};
            }
        } catch (...) {
            return Failure(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Binding, "binding exception");
        }
        return Failure(diagnostic, ErrorCode::IncompatibleContent, ReloadPhase::Binding,
                       "expected click(var ReloadState, int) returning int");
    }

    Result<int32_t> Invoke(StateInstance& draft, const MethodSignature& signature, int32_t argument,
                           ReloadDiagnostic& diagnostic) noexcept override {
        // A prepared migration already captured the previous state. Do not
        // accept writes that would be silently lost at the next tick boundary.
        if (m_session.PreparedProgramCount() || m_session.ProgramVersion(m_program) != m_version ||
            !m_session.InFlightCalls() || m_busy || !SupportsMethod(signature)) {
            return Failure(diagnostic, ErrorCode::InvalidState, ReloadPhase::Call, "inactive or draining program");
        }
        struct Guard {
            bool& busy;
            ~Guard() { busy = false; }
        } guard{m_busy};
        m_busy = true;
        DraftAccess frame{draft};
        try {
            vec4f args[] = {das::cast<DraftAccess*>::from(&frame), das::cast<int32_t>::from(argument)};
            const auto result = m_context->evalWithCatch(m_click, args);
            if (const char* error = m_context->getException()) {
                return Recover(diagnostic, error);
            }
            if (frame.error != ErrorCode::Ok) {
                return Failure(diagnostic, frame.error, ReloadPhase::Call, "invalid field access", 0, frame.field);
            }
            return das::cast<int32_t>::to(result);
        } catch (...) {
            return Recover(diagnostic, "interpreter exception");
        }
    }

private:
    Error Failure(ReloadDiagnostic& diagnostic, ErrorCode code, ReloadPhase phase, const char* message,
                  uint32_t line = 0, uint64_t field = 0) const noexcept {
        // PreparePrograms wraps factory errors. Include location in the copied
        // detail so callers retain compiler provenance after candidate disposal.
        char detail[320]{};
        snprintf(detail, sizeof(detail), "%s:%u %.170s", m_path, line, message);
        SetDiagnostic(diagnostic, code, phase, detail, m_program, 0, field, m_path, line);
        return diagnostic.error;
    }
    Error CompilerFailure(ReloadDiagnostic& diagnostic) const noexcept {
        if (m_code) {
            for (const auto& error : m_code->errors) {
                return Failure(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Prepare, error.what.c_str(),
                               error.at.line);
            }
        }
        return Failure(diagnostic, ErrorCode::CompileFailed, ReloadPhase::Prepare, "daScript compilation failed");
    }
    Error Recover(ReloadDiagnostic& diagnostic, const char* message) noexcept {
        Failure(diagnostic, ErrorCode::InvalidState, ReloadPhase::Call, message, m_context->exceptionAt.line);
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
    auto reject = [&](ErrorCode code, const char* detail) noexcept {
        SetDiagnostic(diagnostic, code, ReloadPhase::Prepare, detail, program);
        return diagnostic.error;
    };
    if (!context || !program || !version) {
        return reject(ErrorCode::InvalidArgument, "invalid reload request");
    }
    auto& factory = *static_cast<DaScriptReloadFactory*>(context);
    const DaScriptSource* source = nullptr;
    for (size_t i = 0; i < factory.m_sources.Size(); ++i) {
        const auto& item = factory.m_sources[i];
        if (item.program == program) {
            if (source) {
                return reject(ErrorCode::AlreadyExists, "duplicate script candidate");
            }
            source = &item;
        }
    }
    if (!source) {
        return reject(ErrorCode::MissingDependency, "missing script candidate");
    }
    const auto path = source->path;
    const auto text = source->source;
    if (!source->typeGuid || !path.StartsWith("res://") || !path.EndsWith(".das") || path.Size() >= 128 ||
        memchr(path.Data(), 0, path.Size()) || text.IsEmpty() || text.Size() > 1024u * 1024u ||
        memchr(text.Data(), 0, text.Size())) {
        return reject(ErrorCode::InvalidArgument, "invalid script asset");
    }
    try {
        if (!nova::dascript::DasRuntimeLease::IsManagedActive() && das::daScriptEnvironment::getBound()) {
            return reject(ErrorCode::InvalidState, "interpreter already owned by another host");
        }
        auto* candidate = new DaScriptReloadProgram(factory.m_allocator, factory.m_session, *source, version);
        Unique<IReloadProgram> owner(candidate, [](IReloadProgram* p, void*) noexcept { delete p; }, nullptr);
        auto result = candidate->Compile(text, source->frozenClassDb, diagnostic);
        if (!result) {
            return result.GetError();
        }
        return owner;
    } catch (...) {
        return reject(ErrorCode::CompileFailed, "daScript prepare exception");
    }
}

Result<void> DaScriptReloadFactory::Register(ProgramId program, ReloadDiagnostic& diagnostic) noexcept {
    auto initial = Prepare(this, program, 1, diagnostic);
    if (!initial) {
        return initial.GetError();
    }
    return m_session.RegisterProgram(static_cast<Unique<IReloadProgram>&&>(initial.Value()), &diagnostic);
}
} // namespace nova::reload
