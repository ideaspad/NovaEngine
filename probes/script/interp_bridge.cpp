#include "script_bridge.hpp"

#include "daScript/ast/ast_handle.h"
#include "daScript/daScript.h"
#include "nova_embedded_builtin_das.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

MAKE_TYPE_FACTORY(HostState, nova::script_probe::HostState);

namespace das {

struct HostStateAnnotation : ManagedStructureAnnotation<nova::script_probe::HostState, false> {
    explicit HostStateAnnotation(ModuleLibrary& ml)
        : ManagedStructureAnnotation("HostState", ml) {
        addField<DAS_BIND_MANAGED_FIELD(tick)>("tick", "tick");
        addField<DAS_BIND_MANAGED_FIELD(score)>("score", "score");
        addField<DAS_BIND_MANAGED_FIELD(x)>("x", "x");
        addField<DAS_BIND_MANAGED_FIELD(y)>("y", "y");
        addField<DAS_BIND_MANAGED_FIELD(actionSeq)>("actionSeq", "actionSeq");
        addField<DAS_BIND_MANAGED_FIELD(events)>("events", "events");
        addField<DAS_BIND_MANAGED_FIELD(worldKey)>("worldKey", "worldKey");
        addField<DAS_BIND_MANAGED_FIELD(entityHandle)>("entityHandle", "entityHandle");
        addField<DAS_BIND_MANAGED_FIELD(lastError)>("lastError", "lastError");
        addField<DAS_BIND_MANAGED_FIELD(reserved)>("reserved", "reserved");
    }
};

} // namespace das

namespace {

using namespace nova::script_probe;

struct EventCollector {
    int32_t count = 0;
    int32_t lastScore = 0;
    int32_t lastX = 0;
    uint64_t lastWorldKey = 0;
    uint64_t lastEntityHandle = 0;
};

EventCollector g_events{};
HostBindings g_bindings{};
HostState g_state{};
bool g_ready = false;
bool g_modulesInit = false;
bool g_runtimeInit = false;

das::ModuleGroup* g_moduleGroup = nullptr;
das::ProgramPtr g_program = nullptr;
das::Context* g_context = nullptr;
das::SimFunction* g_fnStep = nullptr;
das::SimFunction* g_fnPanic = nullptr;

// Silent printer so probe diagnostics never corrupt structured stdout streams.
class SilentTextWriter final : public das::TextWriter {
public:
    void output() override {
        clear();
    }
};

void DefaultScoreEventSink(uint64_t worldKey,
                           uint64_t entityHandle,
                           int32_t /*tick*/,
                           int32_t score,
                           int32_t x,
                           void* userData) noexcept {
    auto* collector = static_cast<EventCollector*>(userData);
    if (collector == nullptr) {
        return;
    }
    if (collector->count < INT32_MAX) {
        ++collector->count;
    }
    collector->lastScore = score;
    collector->lastX = x;
    collector->lastWorldKey = worldKey;
    collector->lastEntityHandle = entityHandle;
}

void ResetCompiledState() noexcept {
    try {
        g_fnStep = nullptr;
        g_fnPanic = nullptr;
        delete g_context;
        g_context = nullptr;
        g_program = nullptr;
        delete g_moduleGroup;
        g_moduleGroup = nullptr;
    } catch (...) {
        g_fnStep = nullptr;
        g_fnPanic = nullptr;
        g_context = nullptr;
        g_program = nullptr;
        g_moduleGroup = nullptr;
    }
    g_runtimeInit = false;
}

void SafeRestartContext(das::Context* ctx) noexcept {
    if (ctx == nullptr) {
        return;
    }
    try {
        ctx->restart();
    } catch (...) {
    }
}

bool NovaHostValidateEntity(uint64_t worldKey, uint64_t entityHandle) {
    return worldKey == kDefaultWorldKey && entityHandle == kDefaultEntityHandle;
}

void NovaHostEmitScoreEvent(uint64_t worldKey,
                            uint64_t entityHandle,
                            int32_t tick,
                            int32_t score,
                            int32_t x) {
    if (g_bindings.onScoreEvent) {
        g_bindings.onScoreEvent(worldKey, entityHandle, tick, score, x, g_bindings.userData);
    }
}

class Module_NovaHost final : public das::Module {
public:
    Module_NovaHost() : das::Module("nova_host") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        addAnnotation(new das::HostStateAnnotation(lib));
        das::addExtern<DAS_BIND_FUN(NovaHostValidateEntity)>(
            *this, lib, "nova_host_validate_entity",
            das::SideEffects::accessExternal, "NovaHostValidateEntity");
        das::addExtern<DAS_BIND_FUN(NovaHostEmitScoreEvent)>(
            *this, lib, "nova_host_emit_score_event",
            das::SideEffects::modifyExternal, "NovaHostEmitScoreEvent");
    }
};

} // namespace

REGISTER_MODULE(Module_NovaHost);

namespace {

// Host A gameplay script (mirrors probes/script/host_a.das byte-for-byte).
const char* const kHostAScript =
    "options gen2\n"
    "require nova_host\n"
    "\n"
    "[export]\n"
    "def step_host_a(var state : HostState; tick : int; clicks : int) : int {\n"
    "    if (!nova_host_validate_entity(state.worldKey, state.entityHandle)) {\n"
    "        state.lastError = -40\n"
    "        return -40\n"
    "    }\n"
    "    state.tick = tick\n"
    "    state.events = 0\n"
    "    for (i in range(clicks)) {\n"
    "        state.actionSeq += 1\n"
    "        state.score += 10\n"
    "        state.x += 16\n"
    "        state.events += 1\n"
    "        nova_host_emit_score_event(state.worldKey, state.entityHandle, state.tick, state.score, state.x)\n"
    "    }\n"
    "    state.lastError = 0\n"
    "    return 0\n"
    "}\n"
    "\n"
    "[export]\n"
    "def trigger_panic(var state : HostState) : int {\n"
    "    panic(\"nova_injected_script_panic\")\n"
    "    return state.score\n"
    "}\n";

const char* const kPolicyGlobalScript =
    "options gen2\n"
    "var forbidden_global : int = 1\n"
    "[export]\n"
    "def test_fn() : int { return forbidden_global }\n";

const char* const kPolicyInitScript =
    "options gen2\n"
    "[init]\n"
    "def forbidden_init() {}\n"
    "[export]\n"
    "def test_fn() : int { return 0 }\n";

const char* const kPolicyUnsafeScript =
    "options gen2\n"
    "[export]\n"
    "def test_fn() : int {\n"
    "    var x = 1\n"
    "    unsafe {\n"
    "        var p = addr(x)\n"
    "        return *p\n"
    "    }\n"
    "}\n";

das::CodeOfPolicies MakeNovaPolicies() {
    das::CodeOfPolicies policies;
    policies.no_unsafe = true;
    policies.no_global_variables = true;
    policies.no_init = true;
    policies.no_init_check = false;
    policies.stack = 64u * 1024u;
    policies.max_heap_allocated = 4u * 1024u * 1024u;
    policies.max_string_heap_allocated = 512u * 1024u;
    policies.fail_on_no_aot = false;
    policies.version_2_syntax = true;
    return policies;
}

das::FileAccessPtr MakeInMemoryFileAccess(const char* scriptName, const char* scriptSource) {
    if (scriptName == nullptr || scriptSource == nullptr || kNovaBuiltinDasLen == 0u) {
        return nullptr;
    }
    const size_t srcLen = strlen(scriptSource);
    if (srcLen == 0u || srcLen > UINT32_MAX) {
        return nullptr;
    }
    auto fAccess = das::make_smart<das::FsFileAccess>();
    if (!fAccess) {
        return nullptr;
    }
    char builtinPath[512];
    const int written = snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    if (written < 0 || static_cast<size_t>(written) >= sizeof(builtinPath)) {
        return nullptr;
    }
    fAccess->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fAccess->setFileInfo(
        scriptName,
        das::FileInfoPtr(new das::TextFileInfo(scriptSource, static_cast<uint32_t>(srcLen), false)));
    return fAccess;
}

int32_t EnsureRuntime() noexcept {
    if (g_runtimeInit) {
        return kOk;
    }
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (ValidateHostStateLayout(layout) != kOk) {
        return kBadLayout;
    }
    g_bindings.onScoreEvent = &DefaultScoreEventSink;
    g_bindings.userData = &g_events;
    if (ValidateHostBindings(g_bindings) != kOk) {
        return kMissingBinding;
    }

    try {
        ResetCompiledState();
        if (!g_modulesInit) {
            das::setDasRoot(".");
            NEED_MODULE(Module_BuiltIn);
            NEED_FUSION;
            NEED_MODULE(Module_NovaHost);
            das::Module::Initialize();
            g_modulesInit = true;
        }

        g_moduleGroup = new das::ModuleGroup();
        auto fAccess = MakeInMemoryFileAccess("host_a.das", kHostAScript);
        if (!fAccess) {
            ResetCompiledState();
            return kScriptCompileFailed;
        }

        das::TextWriter errLog;
        const das::CodeOfPolicies policies = MakeNovaPolicies();
        g_program = das::compileDaScript("host_a.das", fAccess, errLog, *g_moduleGroup, policies);
        if (!g_program || g_program->failed()) {
            if (g_program) {
                for (const auto& err : g_program->errors) {
                    fprintf(stderr, "[interp compile err] %d: %s (%s)\n",
                            static_cast<int>(err.cerr), err.what.c_str(), err.extra.c_str());
                }
            }
            fprintf(stderr, "[interp errLog]\n%s\n", errLog.str().c_str());
            fflush(stderr);
            ResetCompiledState();
            return kScriptCompileFailed;
        }

        const uint32_t stackSize = g_program->getContextStackSize();
        if (stackSize == 0u) {
            ResetCompiledState();
            return kScriptCompileFailed;
        }
        g_context = new das::Context(stackSize);
        if (!das::simulateProgram(g_program, *g_context, errLog)) {
            for (const auto& err : g_program->errors) {
                fprintf(stderr, "[interp sim err] %d: %s\n", static_cast<int>(err.cerr), err.what.c_str());
            }
            fprintf(stderr, "[interp simLog]\n%s\n", errLog.str().c_str());
            fflush(stderr);
            ResetCompiledState();
            return kScriptCompileFailed;
        }

        g_fnStep = g_context->findFunction("step_host_a");
        g_fnPanic = g_context->findFunction("trigger_panic");
        if (g_fnStep == nullptr || g_fnPanic == nullptr) {
            fprintf(stderr, "[interp missing fn] step=%p panic=%p\n",
                    static_cast<void*>(g_fnStep), static_cast<void*>(g_fnPanic));
            fflush(stderr);
            ResetCompiledState();
            return kScriptCompileFailed;
        }
        g_runtimeInit = true;
        return kOk;
    } catch (const das::exception& ex) {
        fprintf(stderr, "[interp das::exception] %s\n", ex.what());
        fflush(stderr);
        ResetCompiledState();
        return kScriptCompileFailed;
    } catch (...) {
        fprintf(stderr, "[interp unknown exception]\n");
        fflush(stderr);
        ResetCompiledState();
        return kScriptCompileFailed;
    }
}

void ShutdownRuntime() noexcept {
    ResetCompiledState();
    try {
        if (g_modulesInit) {
            das::Module::Shutdown();
            g_modulesInit = false;
        }
    } catch (...) {
        g_modulesInit = false;
    }
    g_state = HostState{};
    g_events = EventCollector{};
    g_bindings = HostBindings{};
    g_ready = false;
}

} // namespace

NOVA_SCRIPT_EXPORT int32_t nova_reset() noexcept {
    const int32_t initRc = EnsureRuntime();
    if (initRc != kOk) {
        return initRc;
    }
    g_state = HostState{};
    g_events = EventCollector{};
    g_ready = true;
    return kOk;
}

NOVA_SCRIPT_EXPORT int32_t nova_step(int32_t tick, int32_t clicks) noexcept {
    if (!g_ready || !g_runtimeInit || g_context == nullptr || g_fnStep == nullptr) {
        return kNotReady;
    }
    const int32_t inputRc = ValidateStepInput(g_state, tick, clicks, g_events.count);
    if (inputRc != kOk) {
        return inputRc;
    }
    if (ValidateHostBindings(g_bindings) != kOk) {
        return kMissingBinding;
    }

    const HostState rollbackState = g_state;
    const EventCollector rollbackEvents = g_events;
    try {
        vec4f args[3];
        args[0] = das::cast<HostState*>::from(&g_state);
        args[1] = das::cast<int32_t>::from(tick);
        args[2] = das::cast<int32_t>::from(clicks);
        const vec4f result = g_context->evalWithCatch(g_fnStep, args);
        if (g_context->getException() != nullptr) {
            SafeRestartContext(g_context);
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = kScriptPanic;
            return kScriptPanic;
        }
        const int32_t rc = das::cast<int32_t>::to(result);
        if (rc != kOk) {
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = rc;
            return rc;
        }
        return kOk;
    } catch (...) {
        SafeRestartContext(g_context);
        g_state = rollbackState;
        g_events = rollbackEvents;
        g_state.lastError = kScriptPanic;
        return kScriptPanic;
    }
}

NOVA_SCRIPT_EXPORT int32_t nova_read(int32_t field) noexcept {
    if (!g_ready) {
        return kNotReady;
    }
    switch (field) {
        case 0:
            return g_state.tick;
        case 1:
            return g_state.score;
        case 2:
            return g_state.x;
        case 3:
            return g_state.y;
        case 4:
            return g_state.actionSeq;
        case 5:
            return g_state.events;
        default:
            return kUnknownField;
    }
}

NOVA_SCRIPT_EXPORT int32_t nova_layout_info(int32_t query) noexcept {
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (query == -1) {
        return static_cast<int32_t>(layout.structSize);
    }
    if (query == -2) {
        return static_cast<int32_t>(layout.structAlign);
    }
    if (query == -3) {
        return static_cast<int32_t>(layout.pointerSize);
    }
    if (query == -4) {
        return static_cast<int32_t>(layout.fieldCount);
    }
    if (query >= 0 && static_cast<uint32_t>(query) < layout.fieldCount) {
        return static_cast<int32_t>(layout.fields[query].offset);
    }
    return kUnknownField;
}

NOVA_SCRIPT_EXPORT int32_t nova_check_layout_case(int32_t badCase) noexcept {
    HostStateLayout candidate = ExpectedHostStateLayout();
    if (badCase == 1) {
        candidate.fields[6].offset += 4u; // misalign worldKey (28 instead of 24)
    } else if (badCase == 2) {
        candidate.structSize = 44u; // truncated struct size
    } else if (badCase == 3) {
        candidate.structAlign = 4u; // lowered struct alignment
    } else if (badCase != 0) {
        return kUnknownField;
    }
    return ValidateHostStateLayout(candidate);
}

NOVA_SCRIPT_EXPORT int32_t nova_select_program(int32_t programId) noexcept {
    const int32_t initRc = EnsureRuntime();
    if (initRc != kOk) {
        return initRc;
    }
    if (programId == 0) {
        return kOk;
    }
    return kUnknownProgram;
}

NOVA_SCRIPT_EXPORT int32_t nova_inject_panic() noexcept {
    if (!g_ready || !g_runtimeInit || g_context == nullptr || g_fnPanic == nullptr) {
        return kNotReady;
    }
    const HostState rollbackState = g_state;
    const EventCollector rollbackEvents = g_events;
    try {
        vec4f args[1];
        args[0] = das::cast<HostState*>::from(&g_state);
        (void)g_context->evalWithCatch(g_fnPanic, args);
        if (g_context->getException() != nullptr) {
            SafeRestartContext(g_context);
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = kScriptPanic;
            return kScriptPanic;
        }
        return kOk;
    } catch (...) {
        SafeRestartContext(g_context);
        g_state = rollbackState;
        g_events = rollbackEvents;
        g_state.lastError = kScriptPanic;
        return kScriptPanic;
    }
}

NOVA_SCRIPT_EXPORT int32_t nova_test_missing_binding() noexcept {
    const HostBindings empty{};
    return ValidateHostBindings(empty);
}

NOVA_SCRIPT_EXPORT int32_t nova_test_policy(int32_t policyCase) noexcept {
    const int32_t initRc = EnsureRuntime();
    if (initRc != kOk) {
        return initRc;
    }
    const char* src = nullptr;
    const char* name = nullptr;
    if (policyCase == 1) {
        src = kPolicyGlobalScript;
        name = "policy_global.das";
    } else if (policyCase == 2) {
        src = kPolicyInitScript;
        name = "policy_init.das";
    } else if (policyCase == 3) {
        src = kPolicyUnsafeScript;
        name = "policy_unsafe.das";
    } else {
        return kUnknownField;
    }
    try {
        das::ModuleGroup group;
        auto fAccess = MakeInMemoryFileAccess(name, src);
        if (!fAccess) {
            return kScriptPolicyRejected;
        }
        SilentTextWriter silentOut;
        const das::CodeOfPolicies policies = MakeNovaPolicies();
        auto prog = das::compileDaScript(name, fAccess, silentOut, group, policies);
        if (!prog || prog->failed()) {
            return kScriptPolicyRejected;
        }
        return kOk;
    } catch (...) {
        return kScriptPolicyRejected;
    }
}

NOVA_SCRIPT_EXPORT int32_t nova_event_count() noexcept {
    return g_events.count;
}

NOVA_SCRIPT_EXPORT int32_t nova_last_event_score() noexcept {
    return g_events.lastScore;
}

NOVA_SCRIPT_EXPORT int32_t nova_shutdown() noexcept {
    ShutdownRuntime();
    return kOk;
}
