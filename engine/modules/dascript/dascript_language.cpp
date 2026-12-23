#include "dascript_language.hpp"
#include <daScript/ast/ast_handle.h>
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>
#include <stdio.h>
#include <string.h>
#if NOVA_DASCRIPT_DEV_INSPECT
#include <time.h>
#endif

namespace nova::script {
// Only the native binding knows the representation. No raw fields are exposed to scripts.
struct Invocation {
    HostState host;
    ScriptStateBlock& draft;
    Error error{};
};

class DasLanguageDiagnosticRecorder final {
public:
    static void RecordDiagnostic(DaScriptLanguage* owner, const nova::dascript::StructuredScriptDiagnostic& diag) noexcept {
        if (owner == nullptr) {
            return;
        }
        owner->m_lastDiagnostic = diag;
#if NOVA_DASCRIPT_DEV_INSPECT
        if (!diag.IsOk()) {
            auto& dev = owner->m_dev;
            dev.errorHistory[dev.errorHistoryHead] = diag;
            dev.errorHistoryHead = (dev.errorHistoryHead + 1u) % nova::dascript::kMaxDevErrorHistory;
            if (dev.errorHistoryCount < nova::dascript::kMaxDevErrorHistory) {
                ++dev.errorHistoryCount;
            }
            ++dev.totalErrorCount;
        }
#endif
    }

    static uint64_t LastKnownGoodGeneration(const DaScriptLanguage* owner) noexcept {
        return owner != nullptr ? owner->m_lastKnownGoodGeneration : 0u;
    }

    static void MarkKnownGood(DaScriptLanguage* owner, uint64_t version, const ScriptAsset& asset,
                              uint64_t prepareDurationNs) noexcept {
        if (owner == nullptr) {
            return;
        }
        owner->m_lastKnownGoodGeneration = version;
        owner->m_lastDiagnostic = nova::dascript::StructuredScriptDiagnostic{};
        owner->m_lastDiagnostic.lastKnownGoodGeneration = version;
        owner->m_lastDiagnostic.attemptedGeneration = version;
        nova::dascript::detail::CopyViewBounded(owner->m_lastDiagnostic.sourceFile,
                                                sizeof(owner->m_lastDiagnostic.sourceFile), asset.path);
#if NOVA_DASCRIPT_DEV_INSPECT
        auto& dev = owner->m_dev;
        nova::dascript::detail::CopyViewBounded(dev.activeSourceFile, sizeof(dev.activeSourceFile), asset.path);
        dev.boundTypeGuid = asset.defaults.typeGuid;
        dev.boundFieldCount = asset.defaults.count <= kFields ? asset.defaults.count : kFields;
        for (uint32_t i = 0u; i < dev.boundFieldCount; ++i) {
            nova::dascript::DevBoundFieldInfo& info = dev.boundFields[i];
            info = nova::dascript::DevBoundFieldInfo{};
            info.stableFieldId = asset.defaults.fields[i].id;
            info.intValue = asset.defaults.fields[i].value;
            info.defaultIntValue = asset.defaults.fields[i].value;
            info.flags = asset.defaults.fields[i].usage;
            info.valueKind = nova::dascript::DevFieldValueKind::Int64;
            info.hasLiveValue = true;
            info.readOnly = false;
        }
        dev.lastReloadDurationNs = prepareDurationNs;
        dev.lastReloadGeneration = version;
        if (version > 1u) {
            ++dev.reloadSuccessCount;
        }
        if (dev.watchCallback != nullptr) {
            nova::dascript::DevWatchEvent ev{};
            ev.kind = version > 1u ? nova::dascript::DevWatchEventKind::ReloadCommitted
                                   : nova::dascript::DevWatchEventKind::Load;
            ev.programId = owner->m_id;
            ev.generation = version;
            ev.durationNs = prepareDurationNs;
            ev.diagnostic = owner->m_lastDiagnostic;
            dev.watchCallback(dev.watchUserData, ev);
        }
#else
        (void)prepareDurationNs;
#endif
    }

#if NOVA_DASCRIPT_DEV_INSPECT
    static uint64_t SampleClockNs(const DaScriptLanguage* owner) noexcept {
        if (owner != nullptr && owner->m_dev.clockFn != nullptr) {
            return owner->m_dev.clockFn(owner->m_dev.clockUserData);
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

    static void RecordPrepareFailure(DaScriptLanguage* owner, uint64_t attemptedGen, uint64_t durationNs) noexcept {
        if (owner == nullptr) {
            return;
        }
        auto& dev = owner->m_dev;
        ++dev.reloadFailureCount;
        if (dev.watchCallback != nullptr) {
            nova::dascript::DevWatchEvent ev{};
            ev.kind = nova::dascript::DevWatchEventKind::ReloadRejected;
            ev.programId = owner->m_id;
            ev.generation = attemptedGen;
            ev.durationNs = durationNs;
            ev.diagnostic = owner->m_lastDiagnostic;
            dev.watchCallback(dev.watchUserData, ev);
        }
    }

    static void RecordInvokeTiming(DaScriptLanguage* owner, const ScriptStateBlock& state, uint64_t version,
                                   uint64_t durationNs, bool failed) noexcept {
        if (owner == nullptr) {
            return;
        }
        auto& dev = owner->m_dev;
        ++dev.stepCount;
        dev.lastStepDurationNs = durationNs;
        if (durationNs > dev.maxStepDurationNs) {
            dev.maxStepDurationNs = durationNs;
        }
        dev.totalStepDurationNs += durationNs;
        if (!failed) {
            dev.boundTypeGuid = state.typeGuid;
            dev.boundFieldCount = state.count <= kFields ? state.count : kFields;
            for (uint32_t i = 0u; i < dev.boundFieldCount; ++i) {
                dev.boundFields[i].stableFieldId = state.fields[i].id;
                dev.boundFields[i].intValue = state.fields[i].value;
                dev.boundFields[i].flags = state.fields[i].usage;
                dev.boundFields[i].hasLiveValue = true;
            }
        }
        if (dev.watchCallback != nullptr) {
            nova::dascript::DevWatchEvent ev{};
            ev.kind = failed ? nova::dascript::DevWatchEventKind::RuntimeError
                             : nova::dascript::DevWatchEventKind::StepCompleted;
            ev.programId = owner->m_id;
            ev.generation = version;
            ev.durationNs = durationNs;
            ev.diagnostic = owner->m_lastDiagnostic;
            dev.watchCallback(dev.watchUserData, ev);
        }
    }
#endif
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
    Interpreter(DaScriptLanguage* owner, const ScriptAsset& asset, uint64_t version, WorldKey key,
                AllocatorContext allocator)
        : ScriptContext(asset, version, key),
          m_owner(owner),
          m_lease(&InitDasCoreModules, &RegisterNovaScriptModule, &FinalizeDasInit, &ShutdownDasModules),
          m_source(allocator) {}
    ~Interpreter() override { delete m_context; }

    Result<void> Compile(const ScriptAsset& asset, ScriptDiagnostic& diagnostic) {
        if (!asset.path.StartsWith("res://") || !asset.path.EndsWith(".das") || asset.path.Size() >= sizeof(m_path) ||
            memchr(asset.path.Data(), 0, asset.path.Size()) || asset.source.IsEmpty() ||
            asset.source.Size() > 1024u * 1024u || memchr(asset.source.Data(), 0, asset.source.Size())) {
            RecordStructured(ErrorCode::InvalidArgument, nova::dascript::DiagnosticCategory::InputValidation,
                             0u, 0u, "invalid script source or path");
            return Fail(ErrorCode::InvalidArgument, "invalid script source or path");
        }
        memcpy(m_path, asset.path.Data(), asset.path.Size());
        memcpy(diagnostic.file, m_path, sizeof(m_path));
        if (!m_source.TryAssignCString(asset.source)) {
            RecordStructured(ErrorCode::OutOfMemory, nova::dascript::DiagnosticCategory::Capacity,
                             0u, 0u, "script source allocation failed");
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
            return CompilationError(diagnostic, log, false);
        }
        // Per-file options take precedence over CodeOfPolicies in the pinned compiler.
        // Never simulate a program that has overridden the host policy.
        for (const auto& option : m_code->options) {
            if (StringView(option.name.c_str()) != "gen2") {
                snprintf(diagnostic.detail, sizeof(diagnostic.detail), "unapproved option %s", option.name.c_str());
                RecordStructured(ErrorCode::CompileFailed, nova::dascript::DiagnosticCategory::Policy,
                                 0u, 0u, diagnostic.detail);
                return Fail(ErrorCode::CompileFailed, "script option");
            }
        }
        m_context = new das::Context(m_code->getContextStackSize());
        if (!das::simulateProgram(m_code, *m_context, log)) {
            return CompilationError(diagnostic, log, true);
        }
        bool unique = false;
        m_entry = m_context->findFunction("hit", unique);
        if (!m_entry || !unique || !m_entry->debugInfo ||
            !das::verifyCall<int32_t, Invocation&, int32_t>(m_entry->debugInfo, m_group)) {
            snprintf(diagnostic.detail, sizeof(diagnostic.detail), "expected hit(var HostState, int) returning int");
            RecordStructured(ErrorCode::CompileFailed, nova::dascript::DiagnosticCategory::Binding,
                             0u, 0u, diagnostic.detail);
            return Fail(ErrorCode::CompileFailed, "entry binding");
        }
        return {};
    }

    Result<int32_t> Invoke(HostState host, ScriptStateBlock& draft, int32_t argument,
                           ScriptDiagnostic& diagnostic) noexcept override {
        if (host.owner.world != world || !host.Resolve()) {
            RecordStructured(ErrorCode::InvalidHandle, nova::dascript::DiagnosticCategory::RuntimeContract,
                             0u, 0u, "world or owner mismatch");
            return Fail(ErrorCode::InvalidHandle, "world or owner mismatch");
        }
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tStartNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
#endif
        Invocation frame{host, draft};
        try {
            vec4f args[] = {das::cast<Invocation*>::from(&frame), das::cast<int32_t>::from(argument)};
            const vec4f result = m_context->evalWithCatch(m_entry, args);
            if (const char* exception = m_context->getException()) {
                const Error err = Recover(diagnostic, exception);
#if NOVA_DASCRIPT_DEV_INSPECT
                const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
                DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                    m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true);
#endif
                return err;
            }
            if (!frame.error.IsOk()) {
                RecordStructured(frame.error.code, nova::dascript::DiagnosticCategory::RuntimeContract,
                                 0u, 0u, frame.error.message.Data());
#if NOVA_DASCRIPT_DEV_INSPECT
                const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
                DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                    m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true);
#endif
                return frame.error;
            }
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
            DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, false);
#endif
            return das::cast<int32_t>::to(result);
        } catch (...) {
            const Error err = Recover(diagnostic, "interpreter exception");
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
            DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true);
#endif
            return err;
        }
    }

private:
    void RecordStructured(ErrorCode code, nova::dascript::DiagnosticCategory category,
                          uint32_t line, uint32_t column, const char* message) const noexcept {
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.line = line;
        s.column = column;
        s.programId = m_owner != nullptr ? m_owner->Id() : 0u;
        s.lastKnownGoodGeneration = DasLanguageDiagnosticRecorder::LastKnownGoodGeneration(m_owner);
        s.attemptedGeneration = program.version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), m_path);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), message);
        DasLanguageDiagnosticRecorder::RecordDiagnostic(m_owner, s);
    }

    Error CompilationError(ScriptDiagnostic& diagnostic, das::TextWriter& log, bool isLinkStage) const noexcept {
        if (m_code) {
            for (const auto& error : m_code->errors) {
                diagnostic.column = error.at.column;
                snprintf(diagnostic.detail, sizeof(diagnostic.detail), "%s", error.what.c_str());
                const auto category = isLinkStage ? nova::dascript::DiagnosticCategory::LinkSimulate
                                                  : nova::dascript::detail::ClassifyCompileMessage(error.what.c_str());
                RecordStructured(ErrorCode::CompileFailed, category, error.at.line, error.at.column,
                                 error.what.c_str());
                return Fail(ErrorCode::CompileFailed, isLinkStage ? "daScript link/simulate" : "daScript compilation",
                            error.at.line);
            }
        }
        const auto logText = log.str();
        const char* fallback = !logText.empty() ? logText.c_str()
                                                : (isLinkStage ? "daScript link/simulate failed"
                                                               : "daScript rejected the program");
        snprintf(diagnostic.detail, sizeof(diagnostic.detail), "%s", fallback);
        RecordStructured(ErrorCode::CompileFailed,
                         isLinkStage ? nova::dascript::DiagnosticCategory::LinkSimulate
                                     : nova::dascript::DiagnosticCategory::Compile,
                         0u, 0u, fallback);
        return Fail(ErrorCode::CompileFailed, isLinkStage ? "daScript link/simulate" : "daScript compilation");
    }

    Error Recover(ScriptDiagnostic& diagnostic, const char* message) noexcept {
        const uint32_t line = m_context->exceptionAt.line;
        const uint32_t column = m_context->exceptionAt.column;
        diagnostic.column = column;
        memcpy(diagnostic.file, m_path, sizeof(m_path));
        snprintf(diagnostic.detail, sizeof(diagnostic.detail), "%s", message);
        RecordStructured(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::RuntimeException,
                         line, column, message);
        m_context->restart();
        diagnostic.error = Fail(ErrorCode::InvalidState, "daScript execution", line);
        return diagnostic.error;
    }

    DaScriptLanguage* m_owner = nullptr;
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
#if NOVA_DASCRIPT_DEV_INSPECT
    const uint64_t tStartNs = DasLanguageDiagnosticRecorder::SampleClockNs(this);
#endif
    Interpreter* next = nullptr;
    try {
        m_lease.Acquire(&InitDasCoreModules, &RegisterNovaScriptModule, &FinalizeDasInit, &ShutdownDasModules);
        next = new Interpreter(this, asset, version, world, m_allocator);
        const auto compiled = next->Compile(asset, diagnostic);
        if (compiled) {
            diagnostic = {};
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(this);
            const uint64_t elapsed = tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u;
#else
            const uint64_t elapsed = 0u;
#endif
            DasLanguageDiagnosticRecorder::MarkKnownGood(this, version, asset, elapsed);
            return next;
        }
        diagnostic.error = compiled.GetError();
    } catch (...) {
        diagnostic.error = Fail(ErrorCode::CompileFailed, "interpreter initialization");
        snprintf(diagnostic.detail, sizeof(diagnostic.detail), "exception preparing interpreter");
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = ErrorCode::CompileFailed;
        s.category = nova::dascript::DiagnosticCategory::Internal;
        s.programId = m_id;
        s.lastKnownGoodGeneration = m_lastKnownGoodGeneration;
        s.attemptedGeneration = version;
        nova::dascript::detail::CopyViewBounded(s.sourceFile, sizeof(s.sourceFile), asset.path);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), diagnostic.detail);
        DasLanguageDiagnosticRecorder::RecordDiagnostic(this, s);
    }
#if NOVA_DASCRIPT_DEV_INSPECT
    {
        const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(this);
        DasLanguageDiagnosticRecorder::RecordPrepareFailure(
            this, version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u);
    }
#endif
    delete next;
    return diagnostic.error;
}

#if NOVA_DASCRIPT_DEV_INSPECT
bool DaScriptLanguage::InspectDevSnapshot(nova::dascript::DevScriptInspectSnapshot& out) const noexcept {
    out = nova::dascript::DevScriptInspectSnapshot{};
    out.programId = m_id;
    out.currentVersion = static_cast<uint32_t>(m_lastKnownGoodGeneration);
    out.activeGeneration = m_lastKnownGoodGeneration;
    out.boundTypeGuid = m_dev.boundTypeGuid;
    nova::dascript::detail::CopyUtf8Bounded(out.activeSourceFile, sizeof(out.activeSourceFile),
                                            m_dev.activeSourceFile);
    out.lastReloadDurationNs = m_dev.lastReloadDurationNs;
    out.lastReloadGeneration = m_dev.lastReloadGeneration;
    out.reloadSuccessCount = m_dev.reloadSuccessCount;
    out.reloadFailureCount = m_dev.reloadFailureCount;
    out.stepCount = m_dev.stepCount;
    out.lastStepDurationNs = m_dev.lastStepDurationNs;
    out.maxStepDurationNs = m_dev.maxStepDurationNs;
    out.totalStepDurationNs = m_dev.totalStepDurationNs;
    out.errorHistoryCount = m_dev.errorHistoryCount;
    out.totalErrorCount = m_dev.totalErrorCount;
    out.boundFieldCount = m_dev.boundFieldCount;
    for (uint32_t i = 0u; i < m_dev.boundFieldCount; ++i) {
        out.boundFields[i] = m_dev.boundFields[i];
    }
    return true;
}

bool DaScriptLanguage::QueryDevErrorHistory(Span<nova::dascript::StructuredScriptDiagnostic> outEntries,
                                            uint32_t& outCount) const noexcept {
    outCount = 0u;
    const uint32_t count = m_dev.errorHistoryCount;
    if (count == 0u) {
        return true;
    }
    if (outEntries.Data() == nullptr || outEntries.Size() < count) {
        return false;
    }
    const uint32_t oldest = (m_dev.errorHistoryHead + nova::dascript::kMaxDevErrorHistory - count) %
                            nova::dascript::kMaxDevErrorHistory;
    for (uint32_t i = 0u; i < count; ++i) {
        outEntries[i] = m_dev.errorHistory[(oldest + i) % nova::dascript::kMaxDevErrorHistory];
    }
    outCount = count;
    return true;
}

void DaScriptLanguage::ResetDevErrorHistory() noexcept {
    m_dev.errorHistoryHead = 0u;
    m_dev.errorHistoryCount = 0u;
    m_dev.totalErrorCount = 0u;
}

void DaScriptLanguage::RegisterDevWatch(nova::dascript::DevWatchCallback callback, void* userData) noexcept {
    m_dev.watchCallback = callback;
    m_dev.watchUserData = userData;
}

void DaScriptLanguage::UnregisterDevWatch() noexcept {
    m_dev.watchCallback = nullptr;
    m_dev.watchUserData = nullptr;
}

void DaScriptLanguage::SetDevClock(nova::dascript::DevMonotonicClockFn clockFn, void* userData) noexcept {
    m_dev.clockFn = clockFn;
    m_dev.clockUserData = userData;
}
#endif

} // namespace nova::script
