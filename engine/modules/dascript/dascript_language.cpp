#include "dascript_language.hpp"
#include <daScript/ast/ast_handle.h>
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>
#include <stdio.h>
#include <string.h>

namespace nova::script {
// Only the native binding knows the representation. No raw fields are exposed to scripts.
struct Invocation {
    HostState host;
    ScriptStateBlock& draft;
    Error error{};
};
} // namespace nova::script

MAKE_TYPE_FACTORY(HostState, nova::script::Invocation);

namespace {
using namespace nova;
using namespace nova::script;

Field* Lookup(Invocation& frame, int32_t id) {
    if (!frame.host.Resolve()) {
        frame.error = Fail(ErrorCode::InvalidHandle, "expired host");
        return nullptr;
    }
    const int index = id > 0 ? frame.draft.Index(static_cast<uint32_t>(id)) : -1;
    if (index < 0 || frame.draft.fields[index].kind != Kind::Int32) {
        frame.error = Fail(ErrorCode::InvalidArgument, "unknown host field");
        return nullptr;
    }
    return &frame.draft.fields[index];
}
int32_t ReadField(Invocation& frame, int32_t id) {
    const Field* field = Lookup(frame, id);
    return field ? field->value : 0;
}
void WriteField(Invocation& frame, int32_t id, int32_t value) {
    if (Field* field = Lookup(frame, id)) {
        field->value = value;
    }
}
int32_t OwnerScore(Invocation& frame) {
    SceneWorld* scene = frame.host.Resolve();
    const Attributes* data = scene ? scene->Data(frame.host.owner.local) : nullptr;
    if (!data) {
        frame.error = Fail(ErrorCode::InvalidHandle, "expired scene binding");
        return 0;
    }
    return data->score;
}

class Module_NovaScript final : public das::Module {
public:
    Module_NovaScript() : das::Module("nova_host") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        addAnnotation(new das::ManagedStructureAnnotation<Invocation, false>("HostState", lib));
        das::addExtern<DAS_BIND_FUN(ReadField)>(*this, lib, "read_field", das::SideEffects::accessExternal, "ReadField");
        das::addExtern<DAS_BIND_FUN(WriteField)>(*this, lib, "write_field", das::SideEffects::modifyExternal, "WriteField");
        das::addExtern<DAS_BIND_FUN(OwnerScore)>(*this, lib, "owner_score", das::SideEffects::accessExternal, "OwnerScore");
    }
};
} // namespace
REGISTER_MODULE(Module_NovaScript);

namespace nova::script {
namespace {
void InitDasCoreModules() {
    das::setDasRoot(".");
    NEED_MODULE(Module_BuiltIn);
    NEED_FUSION;
}

void RegisterNovaScriptModule() {
    if (das::Module::require("nova_host") == nullptr) {
        NEED_MODULE(Module_NovaScript);
    }
}

void FinalizeDasInit() {
    das::Module::Initialize();
}

void ShutdownDasModules() {
    try {
        das::Module::Shutdown();
    } catch (...) {
        // No exception may escape a runtime lease destructor.
    }
}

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

class Interpreter final : public ScriptContext {
public:
    Interpreter(const ScriptAsset& asset, uint64_t version, WorldKey key, AllocatorContext allocator)
        : ScriptContext(asset, version, key),
          m_lease(&InitDasCoreModules, &RegisterNovaScriptModule, &FinalizeDasInit, &ShutdownDasModules),
          m_source(allocator) {}
    ~Interpreter() override { delete m_context; }

    Result<void> Compile(const ScriptAsset& asset, ScriptDiagnostic& diagnostic) {
        if (!asset.path.StartsWith("res://") || !asset.path.EndsWith(".das") || asset.path.Size() >= sizeof(m_path) ||
            memchr(asset.path.Data(), 0, asset.path.Size()) || asset.source.IsEmpty() ||
            asset.source.Size() > 1024u * 1024u || memchr(asset.source.Data(), 0, asset.source.Size())) {
            return Fail(ErrorCode::InvalidArgument, "invalid script source or path");
        }
        memcpy(m_path, asset.path.Data(), asset.path.Size());
        memcpy(diagnostic.file, m_path, sizeof(m_path));
        if (!m_source.TryAssignCString(asset.source)) {
            return Fail(ErrorCode::OutOfMemory, "script source");
        }
        // Deny filesystem fallback. The runtime installs only builtin and nova_host.
        auto access = das::make_smart<das::FileAccess>();
        char builtin[512]{};
        snprintf(builtin, sizeof(builtin), "%s/daslib/builtin.das", das::getDasRoot().c_str());
        access->setFileInfo(builtin, das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
        access->setFileInfo(m_path, das::FileInfoPtr(new das::TextFileInfo(
            m_source.TryCStr(), static_cast<uint32_t>(asset.source.Size()), false)));
        access->lock();
        das::TextWriter log;
        m_code = das::compileDaScript(m_path, access, log, m_group, Policies());
        if (!m_code || m_code->failed()) {
            return CompilationError(diagnostic);
        }
        // Per-file options take precedence over CodeOfPolicies in the pinned compiler.
        // Never simulate a program that has overridden the host policy.
        for (const auto& option : m_code->options) {
            if (StringView(option.name.c_str()) != "gen2") {
                snprintf(diagnostic.detail, sizeof(diagnostic.detail), "unapproved option %s", option.name.c_str());
                return Fail(ErrorCode::CompileFailed, "script option");
            }
        }
        m_context = new das::Context(m_code->getContextStackSize());
        if (!das::simulateProgram(m_code, *m_context, log)) {
            return CompilationError(diagnostic);
        }
        bool unique = false;
        m_entry = m_context->findFunction("hit", unique);
        if (!m_entry || !unique || !m_entry->debugInfo ||
            !das::verifyCall<int32_t, Invocation&, int32_t>(m_entry->debugInfo, m_group)) {
            snprintf(diagnostic.detail, sizeof(diagnostic.detail), "expected hit(var HostState, int) returning int");
            return Fail(ErrorCode::CompileFailed, "entry binding");
        }
        return {};
    }

    Result<int32_t> Invoke(HostState host, ScriptStateBlock& draft, int32_t argument,
                           ScriptDiagnostic& diagnostic) noexcept override {
        if (host.owner.world != world || !host.Resolve()) {
            return Fail(ErrorCode::InvalidHandle, "world or owner mismatch");
        }
        Invocation frame{host, draft};
        try {
            vec4f args[] = {das::cast<Invocation*>::from(&frame), das::cast<int32_t>::from(argument)};
            const vec4f result = m_context->evalWithCatch(m_entry, args);
            if (const char* exception = m_context->getException()) {
                return Recover(diagnostic, exception);
            }
            if (!frame.error.IsOk()) {
                return frame.error;
            }
            return das::cast<int32_t>::to(result);
        } catch (...) {
            return Recover(diagnostic, "interpreter exception");
        }
    }

private:
    Error CompilationError(ScriptDiagnostic& diagnostic) const noexcept {
        if (m_code) {
            for (const auto& error : m_code->errors) {
                diagnostic.column = error.at.column;
                snprintf(diagnostic.detail, sizeof(diagnostic.detail), "%s", error.what.c_str());
                return Fail(ErrorCode::CompileFailed, "daScript compilation", error.at.line);
            }
        }
        snprintf(diagnostic.detail, sizeof(diagnostic.detail), "daScript rejected the program");
        return Fail(ErrorCode::CompileFailed, "daScript compilation");
    }
    Error Recover(ScriptDiagnostic& diagnostic, const char* message) noexcept {
        const uint32_t line = m_context->exceptionAt.line;
        diagnostic.column = m_context->exceptionAt.column;
        memcpy(diagnostic.file, m_path, sizeof(m_path));
        snprintf(diagnostic.detail, sizeof(diagnostic.detail), "%s", message);
        m_context->restart();
        diagnostic.error = Fail(ErrorCode::InvalidState, "daScript execution", line);
        return diagnostic.error;
    }

    // Constructed before m_group/m_code/m_context so shutdown always occurs after their destruction.
    nova::dascript::DasRuntimeLease m_lease;
    char m_path[128]{};
    String m_source;
    das::ModuleGroup m_group;
    das::ProgramPtr m_code;
    das::Context* m_context = nullptr;
    das::SimFunction* m_entry = nullptr;
};
} // namespace

DaScriptLanguage::~DaScriptLanguage() {
    m_lease.Release();
}

Result<ScriptContext*> DaScriptLanguage::Prepare(const ScriptAsset& asset, uint64_t version, WorldKey world,
                                                 ScriptDiagnostic& diagnostic) noexcept {
    diagnostic = {};
    Interpreter* next = nullptr;
    try {
        m_lease.Acquire(&InitDasCoreModules, &RegisterNovaScriptModule, &FinalizeDasInit, &ShutdownDasModules);
        next = new Interpreter(asset, version, world, m_allocator);
        const auto compiled = next->Compile(asset, diagnostic);
        if (compiled) {
            diagnostic = {};
            return next;
        }
        diagnostic.error = compiled.GetError();
    } catch (...) {
        diagnostic.error = Fail(ErrorCode::CompileFailed, "interpreter initialization");
        snprintf(diagnostic.detail, sizeof(diagnostic.detail), "exception preparing interpreter");
    }
    delete next;
    return diagnostic.error;
}
} // namespace nova::script
