#include "dascript_language.hpp"
#include <daScript/ast/ast_handle.h>
#include <daScript/daScript.h>
#include <nova_embedded_builtin_das.h>
#include <new>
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
        nova::dascript::StructuredScriptDiagnostic sanitized = diag;
        nova::dascript::detail::SanitizeDiagnostic(sanitized);
        owner->m_lastDiagnostic = sanitized;
#if NOVA_DASCRIPT_DEV_INSPECT
        if (!sanitized.IsOk()) {
            auto& dev = owner->m_dev;
            dev.errorHistory[dev.errorHistoryHead] = sanitized;
            dev.errorHistoryHead = (dev.errorHistoryHead + 1u) % nova::dascript::kMaxDevErrorHistory;
            if (dev.errorHistoryCount < nova::dascript::kMaxDevErrorHistory) {
                ++dev.errorHistoryCount;
            }
            ++dev.totalErrorCount;
        }
#endif
    }

    static void RegisterActiveContext(DaScriptLanguage* owner) noexcept {
        if (owner != nullptr) {
            ++owner->m_activeContexts;
        }
    }

    static void UnregisterActiveContext(DaScriptLanguage* owner) noexcept {
        if (owner != nullptr && owner->m_activeContexts > 0u) {
            --owner->m_activeContexts;
        }
    }

    static void MarkInvokeOk(DaScriptLanguage* owner, uint64_t version, const char* sourceFile) noexcept {
        if (owner == nullptr) {
            return;
        }
        nova::dascript::StructuredScriptDiagnostic ok{};
        ok.programId = owner->m_id;
        ok.lastKnownGoodGeneration = owner->m_lastKnownGoodGeneration;
        ok.attemptedGeneration = version;
        nova::dascript::detail::CopyUtf8Bounded(ok.sourceFile, sizeof(ok.sourceFile), sourceFile);
        owner->m_lastDiagnostic = ok;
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
    if (!frame.error.IsOk()) {
        return nullptr;
    }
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
    if (!frame.error.IsOk()) {
        return 0;
    }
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

constexpr uint32_t kMaxContextStackBytes = 4u * 1024u * 1024u;

class Interpreter final : public ScriptContext {
public:
    Interpreter(DaScriptLanguage* owner, const ScriptAsset& asset, uint64_t version, WorldKey key,
                AllocatorContext allocator)
        : ScriptContext(asset, version, key),
          m_owner(owner),
          m_lease(&InitDasCoreModules, &RegisterNovaScriptModule, &FinalizeDasInit, &ShutdownDasModules),
          m_source(allocator) {
        DasLanguageDiagnosticRecorder::RegisterActiveContext(m_owner);
    }
    ~Interpreter() override {
        delete m_context;
        m_context = nullptr;
        DasLanguageDiagnosticRecorder::UnregisterActiveContext(m_owner);
    }

    Result<void> Compile(const ScriptAsset& asset, ScriptDiagnostic& diagnostic) {
        if (asset.path.Data() == nullptr || asset.path.IsEmpty() || !asset.path.StartsWith("res://") ||
            !asset.path.EndsWith(".das") || asset.path.Size() >= sizeof(m_path) ||
            memchr(asset.path.Data(), 0, asset.path.Size()) != nullptr || asset.source.Data() == nullptr ||
            asset.source.IsEmpty() || asset.source.Size() > DaScriptLanguage::kMaxScriptSourceBytes ||
            memchr(asset.source.Data(), 0, asset.source.Size()) != nullptr) {
            nova::dascript::detail::CopyViewBounded(diagnostic.file, sizeof(diagnostic.file), asset.path);
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "invalid script source or path");
            RecordStructured(ErrorCode::InvalidArgument, nova::dascript::DiagnosticCategory::InputValidation,
                             0u, 0u, "invalid script source or path", diagnostic.file);
            return Fail(ErrorCode::InvalidArgument, "invalid script source or path");
        }
        memcpy(m_path, asset.path.Data(), asset.path.Size());
        m_path[asset.path.Size()] = '\0';
        memcpy(diagnostic.file, m_path, sizeof(m_path));
        if (!m_source.TryAssignCString(asset.source) || m_source.TryCStr() == nullptr) {
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "script source allocation failed");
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
                char optionMsg[256]{};
                snprintf(optionMsg, sizeof(optionMsg), "unapproved option %s", option.name.c_str());
                nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail), optionMsg);
                RecordStructured(ErrorCode::CompileFailed, nova::dascript::DiagnosticCategory::Policy,
                                 0u, 0u, diagnostic.detail);
                return Fail(ErrorCode::CompileFailed, "script option");
            }
        }
        const uint32_t stackSize = m_code->getContextStackSize();
        if (stackSize == 0u || stackSize > kMaxContextStackBytes) {
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "daScript context stack size out of bounds");
            RecordStructured(ErrorCode::OutOfCapacity, nova::dascript::DiagnosticCategory::Capacity,
                             0u, 0u, diagnostic.detail);
            return Fail(ErrorCode::OutOfCapacity, "context stack budget");
        }
        delete m_context;
        m_context = new (std::nothrow) das::Context(stackSize);
        if (m_context == nullptr) {
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "daScript context allocation failed");
            RecordStructured(ErrorCode::OutOfMemory, nova::dascript::DiagnosticCategory::Capacity,
                             0u, 0u, diagnostic.detail);
            return Fail(ErrorCode::OutOfMemory, "context allocation");
        }
        if (!das::simulateProgram(m_code, *m_context, log)) {
            return CompilationError(diagnostic, log, true);
        }
        bool unique = false;
        m_entry = m_context->findFunction("hit", unique);
        if (!m_entry || !unique || !m_entry->debugInfo ||
            !das::verifyCall<int32_t, Invocation&, int32_t>(m_entry->debugInfo, m_group)) {
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "expected hit(var HostState, int) returning int");
            RecordStructured(ErrorCode::CompileFailed, nova::dascript::DiagnosticCategory::Binding,
                             0u, 0u, diagnostic.detail);
            return Fail(ErrorCode::CompileFailed, "entry binding");
        }
        return {};
    }

    Result<int32_t> Invoke(HostState host, ScriptStateBlock& draft, int32_t argument,
                           ScriptDiagnostic& diagnostic) noexcept override {
        if (m_context == nullptr || m_entry == nullptr) {
            memcpy(diagnostic.file, m_path, sizeof(m_path));
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "uninitialized daScript context");
            RecordStructured(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::Internal,
                             0u, 0u, diagnostic.detail);
            diagnostic.error = Fail(ErrorCode::InvalidState, "uninitialized daScript context");
            return diagnostic.error;
        }
        if (host.owner.world != world || !host.Resolve()) {
            memcpy(diagnostic.file, m_path, sizeof(m_path));
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                    "world or owner mismatch");
            RecordStructured(ErrorCode::InvalidHandle, nova::dascript::DiagnosticCategory::RuntimeContract,
                             0u, 0u, diagnostic.detail);
            diagnostic.error = Fail(ErrorCode::InvalidHandle, "world or owner mismatch");
            return diagnostic.error;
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
                memcpy(diagnostic.file, m_path, sizeof(m_path));
                nova::dascript::detail::CopyViewBounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                        frame.error.message);
                diagnostic.error = frame.error;
                RecordStructured(frame.error.code, nova::dascript::DiagnosticCategory::RuntimeContract,
                                 0u, 0u, diagnostic.detail);
#if NOVA_DASCRIPT_DEV_INSPECT
                const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
                DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                    m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true);
#endif
                return frame.error;
            }
            DasLanguageDiagnosticRecorder::MarkInvokeOk(m_owner, program.version, m_path);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
            DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, false);
#endif
            return das::cast<int32_t>::to(result);
        } catch (const std::bad_alloc&) {
            const Error err = Recover(diagnostic, "interpreter out of memory", ErrorCode::OutOfMemory,
                                      nova::dascript::DiagnosticCategory::Capacity);
#if NOVA_DASCRIPT_DEV_INSPECT
            const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(m_owner);
            DasLanguageDiagnosticRecorder::RecordInvokeTiming(
                m_owner, draft, program.version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u, true);
#endif
            return err;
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
                          uint32_t line, uint32_t column, const char* message,
                          const char* sourceOverride = nullptr) const noexcept {
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.line = nova::dascript::detail::SanitizeLine(line);
        s.column = nova::dascript::detail::SanitizeColumn(s.line, column);
        s.programId = m_owner != nullptr ? m_owner->Id() : 0u;
        s.lastKnownGoodGeneration = DasLanguageDiagnosticRecorder::LastKnownGoodGeneration(m_owner);
        s.attemptedGeneration = program.version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile),
                                                sourceOverride != nullptr ? sourceOverride : m_path);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), message);
        DasLanguageDiagnosticRecorder::RecordDiagnostic(m_owner, s);
    }

    Error CompilationError(ScriptDiagnostic& diagnostic, das::TextWriter& log, bool isLinkStage) const noexcept {
        if (m_code) {
            for (const auto& error : m_code->errors) {
                const uint32_t safeLine = nova::dascript::detail::SanitizeLine(error.at.line);
                const uint32_t safeCol = nova::dascript::detail::SanitizeColumn(safeLine, error.at.column);
                diagnostic.column = safeCol;
                nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail), error.what.c_str());
                const auto category = isLinkStage ? nova::dascript::DiagnosticCategory::LinkSimulate
                                                  : nova::dascript::detail::ClassifyCompileMessage(error.what.c_str());
                RecordStructured(ErrorCode::CompileFailed, category, safeLine, safeCol, error.what.c_str());
                return Fail(ErrorCode::CompileFailed, isLinkStage ? "daScript link/simulate" : "daScript compilation",
                            safeLine);
            }
        }
        const char* staticFallback = isLinkStage ? "daScript link/simulate failed" : "daScript rejected the program";
        try {
            const auto logText = log.str();
            const char* fallback = !logText.empty() ? logText.c_str() : staticFallback;
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail), fallback);
            const auto category = isLinkStage ? nova::dascript::DiagnosticCategory::LinkSimulate
                                              : nova::dascript::detail::ClassifyCompileMessage(fallback);
            RecordStructured(ErrorCode::CompileFailed, category, 0u, 0u, fallback);
        } catch (...) {
            nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail), staticFallback);
            RecordStructured(ErrorCode::CompileFailed,
                             isLinkStage ? nova::dascript::DiagnosticCategory::LinkSimulate
                                         : nova::dascript::DiagnosticCategory::Compile,
                             0u, 0u, staticFallback);
        }
        return Fail(ErrorCode::CompileFailed, isLinkStage ? "daScript link/simulate" : "daScript compilation");
    }

    Error Recover(ScriptDiagnostic& diagnostic, const char* message,
                  ErrorCode code = ErrorCode::InvalidState,
                  nova::dascript::DiagnosticCategory category =
                      nova::dascript::DiagnosticCategory::RuntimeException) noexcept {
        const uint32_t rawLine = m_context != nullptr ? m_context->exceptionAt.line : 0u;
        const uint32_t rawCol = m_context != nullptr ? m_context->exceptionAt.column : 0u;
        const uint32_t line = nova::dascript::detail::SanitizeLine(rawLine);
        const uint32_t column = nova::dascript::detail::SanitizeColumn(line, rawCol);
        const char* safeMessage = (message != nullptr && message[0] != '\0') ? message : "daScript runtime exception";
        diagnostic.column = column;
        memcpy(diagnostic.file, m_path, sizeof(m_path));
        nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail), safeMessage);
        RecordStructured(code, category, line, column, safeMessage);
        if (m_context != nullptr) {
            try {
                m_context->restart();
            } catch (...) {
                // Keep Recover noexcept even if daScript restart throws.
            }
        }
        diagnostic.error = Fail(code, "daScript execution", line);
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

Result<void> DaScriptLanguage::Shutdown() noexcept {
    if (m_activeContexts > 0u) {
        return Fail(ErrorCode::InvalidState, "active daScript contexts remain");
    }
    m_lease.Release();
    m_lastKnownGoodGeneration = 0u;
    m_lastDiagnostic = nova::dascript::StructuredScriptDiagnostic{};
#if NOVA_DASCRIPT_DEV_INSPECT
    const nova::dascript::DevWatchCallback savedWatch = m_dev.watchCallback;
    void* savedWatchUser = m_dev.watchUserData;
    const nova::dascript::DevMonotonicClockFn savedClock = m_dev.clockFn;
    void* savedClockUser = m_dev.clockUserData;
    m_dev = DevInspectState{};
    m_dev.watchCallback = savedWatch;
    m_dev.watchUserData = savedWatchUser;
    m_dev.clockFn = savedClock;
    m_dev.clockUserData = savedClockUser;
#endif
    return {};
}

Result<ScriptContext*> DaScriptLanguage::Prepare(const ScriptAsset& asset, uint64_t version, WorldKey world,
                                                 ScriptDiagnostic& diagnostic) noexcept {
    diagnostic = {};
#if NOVA_DASCRIPT_DEV_INSPECT
    const uint64_t tStartNs = DasLanguageDiagnosticRecorder::SampleClockNs(this);
#endif
    auto rejectDirect = [&](ErrorCode code, nova::dascript::DiagnosticCategory category,
                            const char* message, const char* detail) noexcept -> Result<ScriptContext*> {
        nova::dascript::detail::CopyViewBounded(diagnostic.file, sizeof(diagnostic.file), asset.path);
        nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail), detail);
        diagnostic.error = Fail(code, message);
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = code;
        s.category = category;
        s.programId = m_id;
        s.lastKnownGoodGeneration = m_lastKnownGoodGeneration;
        s.attemptedGeneration = version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), diagnostic.file);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), diagnostic.detail);
        DasLanguageDiagnosticRecorder::RecordDiagnostic(this, s);
#if NOVA_DASCRIPT_DEV_INSPECT
        const uint64_t tEndNs = DasLanguageDiagnosticRecorder::SampleClockNs(this);
        DasLanguageDiagnosticRecorder::RecordPrepareFailure(
            this, version, tEndNs >= tStartNs ? (tEndNs - tStartNs) : 0u);
#endif
        return diagnostic.error;
    };

    if (!m_allocator.IsValid()) {
        return rejectDirect(ErrorCode::InvalidState, nova::dascript::DiagnosticCategory::Internal,
                            "invalid script allocator", "invalid script allocator");
    }
    if (version == 0u || world == 0u || asset.guid == 0u || asset.language != m_id || !asset.defaults.Validate()) {
        return rejectDirect(ErrorCode::InvalidArgument, nova::dascript::DiagnosticCategory::InputValidation,
                            "invalid script prepare request", "invalid script prepare request");
    }
    if (asset.path.Data() == nullptr || asset.path.IsEmpty() || !asset.path.StartsWith("res://") ||
        !asset.path.EndsWith(".das") || asset.path.Size() >= sizeof(diagnostic.file) ||
        memchr(asset.path.Data(), 0, asset.path.Size()) != nullptr || asset.source.Data() == nullptr ||
        asset.source.IsEmpty() || asset.source.Size() > kMaxScriptSourceBytes ||
        memchr(asset.source.Data(), 0, asset.source.Size()) != nullptr) {
        return rejectDirect(ErrorCode::InvalidArgument, nova::dascript::DiagnosticCategory::InputValidation,
                            "invalid script source or path", "invalid script source or path");
    }
    if (m_activeContexts >= m_maxActiveContexts) {
        return rejectDirect(ErrorCode::OutOfCapacity, nova::dascript::DiagnosticCategory::Capacity,
                            "daScript context pool exhausted", "daScript context pool exhausted");
    }

    const bool wasLeaseActive = m_lease.IsActive();
    Interpreter* next = nullptr;
    try {
        m_lease.Acquire(&InitDasCoreModules, &RegisterNovaScriptModule, &FinalizeDasInit, &ShutdownDasModules);
        if (!m_lease.IsActive()) {
            return rejectDirect(ErrorCode::OutOfCapacity, nova::dascript::DiagnosticCategory::Capacity,
                                "daScript runtime lease exhausted", "daScript runtime lease exhausted");
        }
        next = new (std::nothrow) Interpreter(this, asset, version, world, m_allocator);
        if (next == nullptr) {
            if (!wasLeaseActive && m_activeContexts == 0u) {
                m_lease.Release();
            }
            return rejectDirect(ErrorCode::OutOfMemory, nova::dascript::DiagnosticCategory::Capacity,
                                "interpreter allocation failed", "interpreter allocation failed");
        }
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
    } catch (const std::bad_alloc&) {
        diagnostic.error = Fail(ErrorCode::OutOfMemory, "interpreter out of memory");
        nova::dascript::detail::CopyViewBounded(diagnostic.file, sizeof(diagnostic.file), asset.path);
        nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                "out of memory preparing interpreter");
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = ErrorCode::OutOfMemory;
        s.category = nova::dascript::DiagnosticCategory::Capacity;
        s.programId = m_id;
        s.lastKnownGoodGeneration = m_lastKnownGoodGeneration;
        s.attemptedGeneration = version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), diagnostic.file);
        nova::dascript::detail::CopyUtf8Bounded(s.message, sizeof(s.message), diagnostic.detail);
        DasLanguageDiagnosticRecorder::RecordDiagnostic(this, s);
    } catch (...) {
        diagnostic.error = Fail(ErrorCode::CompileFailed, "interpreter initialization");
        nova::dascript::detail::CopyViewBounded(diagnostic.file, sizeof(diagnostic.file), asset.path);
        nova::dascript::detail::CopyUtf8Bounded(diagnostic.detail, sizeof(diagnostic.detail),
                                                "exception preparing interpreter");
        nova::dascript::StructuredScriptDiagnostic s{};
        s.code = ErrorCode::CompileFailed;
        s.category = nova::dascript::DiagnosticCategory::Internal;
        s.programId = m_id;
        s.lastKnownGoodGeneration = m_lastKnownGoodGeneration;
        s.attemptedGeneration = version;
        nova::dascript::detail::CopyUtf8Bounded(s.sourceFile, sizeof(s.sourceFile), diagnostic.file);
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
    if (!wasLeaseActive && m_activeContexts == 0u) {
        m_lease.Release();
    }
    return diagnostic.error;
}

#if NOVA_DASCRIPT_DEV_INSPECT
bool DaScriptLanguage::InspectDevSnapshot(nova::dascript::DevScriptInspectSnapshot& out) const noexcept {
    static_assert(kFields <= nova::dascript::kMaxDevBoundFields,
                  "ScriptStateBlock kFields must fit DevScriptInspectSnapshot::boundFields");
    out = nova::dascript::DevScriptInspectSnapshot{};
    out.programId = m_id;
    out.currentVersion = m_lastKnownGoodGeneration > 0xFFFFFFFFu
                             ? 0xFFFFFFFFu
                             : static_cast<uint32_t>(m_lastKnownGoodGeneration);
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
    const uint32_t fieldCount = m_dev.boundFieldCount <= kFields ? m_dev.boundFieldCount : kFields;
    out.boundFieldCount = fieldCount;
    for (uint32_t i = 0u; i < fieldCount; ++i) {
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
    for (uint32_t i = 0u; i < nova::dascript::kMaxDevErrorHistory; ++i) {
        m_dev.errorHistory[i] = nova::dascript::StructuredScriptDiagnostic{};
    }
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
