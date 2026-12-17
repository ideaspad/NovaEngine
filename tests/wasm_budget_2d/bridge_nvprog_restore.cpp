// Private C40-NoFusion-Oz zero-compiler-frontend .nvprog restore bridge for Tier B.
// Links libnova_das_isolated_oz.a (DAS_FUSION=0, -Oz, 44 compiler frontend TUs stripped).
// Calls Program::simulate directly (bypassing ast_parse.cpp) and supports atomic A -> B hot-swap.

#include "nvprog_host_module.hpp"

#include "daScript/ast/ast_serializer.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace nova::budget2d {
namespace {

using namespace nova::budget2d::detail;

bool g_modulesInit = false;
das::ProgramPtr g_program = nullptr;
das::Context* g_context = nullptr;
das::SimFunction* g_fnInit = nullptr;
das::SimFunction* g_fnStep = nullptr;
das::SimFunction* g_fnPanic = nullptr;
uint32_t g_loadedRuleId = 0u;
uint32_t g_swapCount = 0u;
int32_t g_compilerEntryCount = 0;
int32_t g_sourceReadCount = 0;

void ReleaseProgram() noexcept {
    g_fnInit = nullptr;
    g_fnStep = nullptr;
    g_fnPanic = nullptr;
    delete g_context;
    g_context = nullptr;
    g_program.reset();
    g_loadedRuleId = 0u;
}

} // namespace

int32_t InitScriptBackend() noexcept {
    if (g_modulesInit) {
        return kScriptOk;
    }
    g_alterModuleSemanticHash = false;
    g_hostEvents = HostEventStats{};
    g_swapCount = 0u;
    try {
        // Point dasRoot at a guaranteed nonexistent path so no .das source file can ever be read.
        das::setDasRoot("__nova_no_source_root__");
        NEED_MODULE(Module_BuiltIn);
        NEED_MODULE(Module_NovaBudgetHost);
        das::Module::Initialize();
        g_modulesInit = true;
        return kScriptOk;
    } catch (...) {
        return kScriptDeserializeFail;
    }
}

void ShutdownScriptBackend() noexcept {
    try {
        ReleaseProgram();
        if (g_modulesInit) {
            das::Module::Shutdown();
            g_modulesInit = false;
        }
    } catch (...) {
    }
    g_hostEvents = HostEventStats{};
    g_swapCount = 0u;
}

int32_t LoadScriptPackage(const uint8_t* bytes, uint32_t len) noexcept {
    if (!g_modulesInit) {
        const int32_t rc = InitScriptBackend();
        if (rc != kScriptOk) {
            return rc;
        }
    }
    NvprogEnvelopeHeader hdr{};
    const int32_t envRc = DecodeAndValidateNvprog(
        bytes,
        static_cast<size_t>(len),
        das::AstSerializer::getVersion(),
        static_cast<uint32_t>(sizeof(void*)),
        hdr);
    if (envRc != kScriptOk) {
        return envRc;
    }

    try {
        das::SerializationStorageVector storage;
        storage.write(bytes + kNvprogHeaderSize, hdr.payloadSize);
        storage.flush();
        storage.bufferPos = 0u;

        das::ProgramPtr candidateProgram = das::make_smart<das::Program>();
        bool deserOk = false;
        {
            das::AstSerializer deser(&storage, false);
            deser.quietCache = true;
            deserOk = deser.serializeScript(candidateProgram);
            if (!deserOk || deser.failed || !candidateProgram || candidateProgram->failed()) {
                if (candidateProgram) {
                    (void)candidateProgram->thisModule.release();
                    candidateProgram->library.reset();
                }
                deserOk = false;
            } else {
                deser.moduleLibrary = nullptr;
            }
        }
        if (!deserOk) {
            return kScriptDeserializeFail;
        }

        auto* candidateCtx = new das::Context(candidateProgram->getContextStackSize());
        SilentTextWriter errLog;
        // Call Program::simulate directly so ast_parse.cpp is never pulled into the link graph.
        const bool simOk = candidateProgram->simulate(*candidateCtx, errLog);
        if (!simOk) {
            delete candidateCtx;
            return kScriptSimulateFail;
        }

        das::SimFunction* fnInit = candidateCtx->findFunction("init_world");
        das::SimFunction* fnStep = candidateCtx->findFunction("step_world");
        das::SimFunction* fnPanic = candidateCtx->findFunction("trigger_panic");
        if (!fnInit || !fnStep || !fnPanic) {
            delete candidateCtx;
            return kScriptMissingExport;
        }

        // Probe ruleId via temporary WorldState without touching active game state.
        WorldState probeState{};
        vec4f probeArgs[4];
        probeArgs[0] = das::cast<WorldState*>::from(&probeState);
        probeArgs[1] = das::cast<uint64_t>::from(kDefaultSeed);
        probeArgs[2] = das::cast<uint64_t>::from(kDefaultWorldKey);
        probeArgs[3] = das::cast<uint32_t>::from(kDefaultLevelId);
        (void)candidateCtx->evalWithCatch(fnInit, probeArgs);
        if (candidateCtx->getException() != nullptr) {
            delete candidateCtx;
            return kScriptSimulateFail;
        }

        // Atomic commit: previous program stays untouched on any error above.
        const bool hadPrev = (g_context != nullptr);
        ReleaseProgram();
        g_program = candidateProgram;
        g_context = candidateCtx;
        g_fnInit = fnInit;
        g_fnStep = fnStep;
        g_fnPanic = fnPanic;
        g_loadedRuleId = probeState.ruleId;
        if (hadPrev) {
            ++g_swapCount;
        }
        return kScriptOk;
    } catch (...) {
        return kScriptDeserializeFail;
    }
}

int32_t ScriptInitWorld(WorldState& state, uint64_t seed, uint64_t worldKey, uint32_t levelId) noexcept {
    if (!g_context || !g_fnInit) {
        return kScriptNotReady;
    }
    const WorldState rollback = state;
    try {
        vec4f args[4];
        args[0] = das::cast<WorldState*>::from(&state);
        args[1] = das::cast<uint64_t>::from(seed);
        args[2] = das::cast<uint64_t>::from(worldKey);
        args[3] = das::cast<uint32_t>::from(levelId);
        const vec4f res = g_context->evalWithCatch(g_fnInit, args);
        if (g_context->getException() != nullptr) {
            g_context->restart();
            state = rollback;
            return kScriptPanic;
        }
        g_loadedRuleId = state.ruleId;
        return das::cast<int32_t>::to(res);
    } catch (...) {
        g_context->restart();
        state = rollback;
        return kScriptPanic;
    }
}

int32_t ScriptStepWorld(WorldState& state,
                        int32_t moveDir,
                        int32_t moveY,
                        int32_t actionPressed,
                        int32_t boostClicked) noexcept {
    if (!g_context || !g_fnStep) {
        return kScriptNotReady;
    }
    const WorldState rollback = state;
    try {
        vec4f args[5];
        args[0] = das::cast<WorldState*>::from(&state);
        args[1] = das::cast<int32_t>::from(moveDir);
        args[2] = das::cast<int32_t>::from(moveY);
        args[3] = das::cast<int32_t>::from(actionPressed);
        args[4] = das::cast<int32_t>::from(boostClicked);
        const vec4f res = g_context->evalWithCatch(g_fnStep, args);
        if (g_context->getException() != nullptr) {
            g_context->restart();
            state = rollback;
            return kScriptPanic;
        }
        g_loadedRuleId = state.ruleId;
        return das::cast<int32_t>::to(res);
    } catch (...) {
        g_context->restart();
        state = rollback;
        return kScriptPanic;
    }
}

int32_t ScriptTriggerPanic(WorldState& state) noexcept {
    if (!g_context || !g_fnPanic) {
        return kScriptNotReady;
    }
    const WorldState rollback = state;
    try {
        vec4f args[1];
        args[0] = das::cast<WorldState*>::from(&state);
        (void)g_context->evalWithCatch(g_fnPanic, args);
        const bool panicked = (g_context->getException() != nullptr);
        if (panicked) {
            g_context->restart();
            state = rollback;
            return kScriptPanic;
        }
        return kScriptOk;
    } catch (...) {
        g_context->restart();
        state = rollback;
        return kScriptPanic;
    }
}

ScriptRuntimeInfo QueryScriptRuntimeInfo() noexcept {
    ScriptRuntimeInfo info{};
    info.tierName = "tier_b_c40_nofusion_oz";
    info.hasCompilerFrontend = false;
    info.supportsDynamicSwap = true;
    info.compilerEntryCount = g_compilerEntryCount;
    info.sourceReadCount = g_sourceReadCount;
    info.loadedRuleId = g_loadedRuleId;
    info.swapCount = g_swapCount;
    info.hostEventsReceived = g_hostEvents.count;
    return info;
}

} // namespace nova::budget2d
