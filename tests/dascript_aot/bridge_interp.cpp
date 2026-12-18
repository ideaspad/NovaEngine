#include "aot_bridge.hpp"
#include "../../engine/modules/dascript/dascript_runtime_lease.hpp"

#include "daScript/daScript.h"
#include "nova_embedded_builtin_das.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova::aot_test;

nova::dascript::DasRuntimeLease g_runtimeLease;
bool g_runtimeInit = false;
das::ModuleGroup* g_moduleGroup = nullptr;
das::ProgramPtr g_program = nullptr;
das::Context* g_context = nullptr;
das::SimFunction* g_fnInit = nullptr;
das::SimFunction* g_fnStep = nullptr;
das::SimFunction* g_fnPanic = nullptr;

void InitAotInterpCore() {
    das::setDasRoot(".");
    NEED_MODULE(Module_BuiltIn);
    NEED_FUSION;
}

void FinalizeAotInterpInit() {
    das::Module::Initialize();
}

void ShutdownAotInterpModules() {
    try {
        das::Module::Shutdown();
    } catch (...) {
    }
}

class SilentTextWriter final : public das::TextWriter {
public:
    void output() override {
        clear();
    }
};

SilentTextWriter g_silentOut;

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

das::FileAccessPtr MakeInMemoryFileAccess(const char* scriptName, const char* scriptSource, uint32_t scriptLength) {
    auto fAccess = das::make_smart<das::FsFileAccess>();
    char builtinPath[512];
    snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    fAccess->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fAccess->setFileInfo(
        scriptName,
        das::FileInfoPtr(new das::TextFileInfo(scriptSource, scriptLength, false)));
    return fAccess;
}

bool CheckFieldOffset(const das::StructurePtr& st, const char* fieldName, size_t expectedOffset) {
    if (!st) {
        return false;
    }
    const auto* field = st->findField(fieldName);
    if (!field) {
        return false;
    }
    return static_cast<size_t>(field->offset) == expectedOffset;
}

bool ValidateInterpreterStructLayouts(const das::ProgramPtr& prog) {
    if (!prog || !prog->thisModule) {
        return false;
    }
    const auto gs = prog->thisModule->findStructure("GameState");
    const auto rb = prog->thisModule->findStructure("RenderBatch");
    const auto cmd = prog->thisModule->findStructure("RenderSpriteCmd");
    if (!gs || !rb || !cmd) {
        return false;
    }
    if (static_cast<size_t>(gs->getSizeOf()) != sizeof(GameState) ||
        static_cast<size_t>(rb->getSizeOf()) != sizeof(RenderBatch) ||
        static_cast<size_t>(cmd->getSizeOf()) != sizeof(RenderSpriteCmd)) {
        return false;
    }
    return CheckFieldOffset(gs, "worldKey", offsetof(GameState, worldKey)) &&
           CheckFieldOffset(gs, "playerEntity", offsetof(GameState, playerEntity)) &&
           CheckFieldOffset(gs, "rngState", offsetof(GameState, rngState)) &&
           CheckFieldOffset(gs, "stateChecksum", offsetof(GameState, stateChecksum)) &&
           CheckFieldOffset(gs, "tick", offsetof(GameState, tick)) &&
           CheckFieldOffset(gs, "score", offsetof(GameState, score)) &&
           CheckFieldOffset(gs, "enemies", offsetof(GameState, enemies)) &&
           CheckFieldOffset(gs, "coins", offsetof(GameState, coins)) &&
           CheckFieldOffset(gs, "shots", offsetof(GameState, shots)) &&
           CheckFieldOffset(gs, "particles", offsetof(GameState, particles)) &&
           CheckFieldOffset(rb, "batchChecksum", offsetof(RenderBatch, batchChecksum)) &&
           CheckFieldOffset(rb, "count", offsetof(RenderBatch, count)) &&
           CheckFieldOffset(rb, "clearColorRGBA", offsetof(RenderBatch, clearColorRGBA)) &&
           CheckFieldOffset(rb, "items", offsetof(RenderBatch, items));
}

} // namespace

namespace nova::aot_test {

BridgeInfo QueryScriptBridgeInfo() noexcept {
    BridgeInfo info{};
    info.mode = ScriptMode::Interpreter;
    info.modeName = "interpreter";
    info.gameStateSize = static_cast<uint32_t>(sizeof(GameState));
    info.renderBatchSize = static_cast<uint32_t>(sizeof(RenderBatch));
    info.pointerSize = static_cast<uint32_t>(sizeof(void*));
    info.runtimeCompilerPresent = true;
    return info;
}

int32_t InitializeScriptBridge(const char* scriptSource, uint32_t scriptLength) noexcept {
    if (scriptSource == nullptr || scriptLength == 0u) {
        return kCompileFailed;
    }
    ShutdownScriptBridge();
    try {
        g_runtimeLease.Acquire(&InitAotInterpCore, nullptr, &FinalizeAotInterpInit, &ShutdownAotInterpModules);
        g_moduleGroup = new das::ModuleGroup();
        auto fAccess = MakeInMemoryFileAccess("gameplay.das", scriptSource, scriptLength);
        das::TextWriter errLog;
        const das::CodeOfPolicies policies = MakeNovaPolicies();
        g_program = das::compileDaScript("gameplay.das", fAccess, errLog, *g_moduleGroup, policies);
        if (!g_program || g_program->failed()) {
            fprintf(stderr, "[interp compile err]\n%s\n", errLog.str().c_str());
            fflush(stderr);
            return kCompileFailed;
        }
        if (!ValidateInterpreterStructLayouts(g_program)) {
            fprintf(stderr, "[interp layout mismatch]\n");
            fflush(stderr);
            return kLayoutMismatch;
        }
        g_context = new das::Context(g_program->getContextStackSize());
        if (!das::simulateProgram(g_program, *g_context, errLog)) {
            fprintf(stderr, "[interp sim err]\n%s\n", errLog.str().c_str());
            fflush(stderr);
            return kCompileFailed;
        }
        g_fnInit = g_context->findFunction("init_game");
        g_fnStep = g_context->findFunction("step_game");
        g_fnPanic = g_context->findFunction("trigger_panic");
        if (!g_fnInit || !g_fnStep || !g_fnPanic) {
            fprintf(stderr, "[interp missing exports]\n");
            fflush(stderr);
            return kCompileFailed;
        }
        g_runtimeInit = true;
        return kOk;
    } catch (const das::exception& ex) {
        fprintf(stderr, "[interp das::exception] %s\n", ex.what());
        fflush(stderr);
        return kCompileFailed;
    } catch (...) {
        fprintf(stderr, "[interp unknown exception]\n");
        fflush(stderr);
        return kCompileFailed;
    }
}

int32_t ResetGameplay(GameState& state, uint64_t seed, uint64_t worldKey, uint64_t playerEntity) noexcept {
    if (!g_runtimeInit || !g_context || !g_fnInit) {
        return kNotReady;
    }
    GameState candidate{};
    memset(&candidate, 0, sizeof(GameState));
    try {
        vec4f args[4];
        args[0] = das::cast<void*>::from(&candidate);
        args[1] = das::cast<uint64_t>::from(seed);
        args[2] = das::cast<uint64_t>::from(worldKey);
        args[3] = das::cast<uint64_t>::from(playerEntity);
        const vec4f result = g_context->evalWithCatch(g_fnInit, args);
        if (g_context->getException() != nullptr) {
            g_context->restart();
            return kScriptPanic;
        }
        const int32_t rc = das::cast<int32_t>::to(result);
        if (rc != kOk) {
            return rc;
        }
        state = candidate;
        return kOk;
    } catch (...) {
        g_context->restart();
        return kScriptPanic;
    }
}

int32_t StepGameplay(GameState& state, int32_t tick, const InputSample& input, RenderBatch& batch) noexcept {
    if (!g_runtimeInit || !g_context || !g_fnStep) {
        return kNotReady;
    }
    const GameState rollback = state;
    memset(&batch, 0, sizeof(RenderBatch));
    try {
        vec4f args[6];
        args[0] = das::cast<void*>::from(&state);
        args[1] = das::cast<int32_t>::from(tick);
        args[2] = das::cast<int32_t>::from(input.moveX);
        args[3] = das::cast<int32_t>::from(input.moveY);
        args[4] = das::cast<int32_t>::from(input.action);
        args[5] = das::cast<void*>::from(&batch);
        const vec4f result = g_context->evalWithCatch(g_fnStep, args);
        if (g_context->getException() != nullptr) {
            g_context->restart();
            state = rollback;
            return kScriptPanic;
        }
        return das::cast<int32_t>::to(result);
    } catch (...) {
        g_context->restart();
        state = rollback;
        return kScriptPanic;
    }
}

int32_t TriggerScriptPanic(GameState& state) noexcept {
    if (!g_runtimeInit || !g_context || !g_fnPanic) {
        return kNotReady;
    }
    const GameState rollback = state;
    try {
        vec4f args[1];
        args[0] = das::cast<void*>::from(&state);
        (void)g_context->evalWithCatch(g_fnPanic, args);
        if (g_context->getException() != nullptr) {
            g_context->restart();
            state = rollback;
            return kScriptPanic;
        }
        return kOk;
    } catch (...) {
        g_context->restart();
        state = rollback;
        return kScriptPanic;
    }
}

int32_t VerifyPolicyGuard() noexcept {
    if (!g_runtimeInit) {
        return kNotReady;
    }
    const char* const scripts[3] = {kPolicyGlobalScript, kPolicyInitScript, kPolicyUnsafeScript};
    const char* const names[3] = {"policy_global.das", "policy_init.das", "policy_unsafe.das"};
    for (int i = 0; i < 3; ++i) {
        try {
            das::ModuleGroup group;
            auto fAccess = MakeInMemoryFileAccess(names[i], scripts[i], static_cast<uint32_t>(strlen(scripts[i])));
            const das::CodeOfPolicies policies = MakeNovaPolicies();
            auto prog = das::compileDaScript(names[i], fAccess, g_silentOut, group, policies);
            if (prog && !prog->failed()) {
                return kOk;
            }
        } catch (...) {
            // Rejected by policy as expected.
        }
    }
    return kPolicyRejected;
}

void ShutdownScriptBridge() noexcept {
    try {
        g_fnInit = nullptr;
        g_fnStep = nullptr;
        g_fnPanic = nullptr;
        delete g_context;
        g_context = nullptr;
        g_program = nullptr;
        delete g_moduleGroup;
        g_moduleGroup = nullptr;
        g_runtimeLease.Release();
    } catch (...) {
    }
    g_runtimeInit = false;
}

} // namespace nova::aot_test
