// Private Standalone Nano AOT bridge for Tier A (P0-5 Web 2D WASM budget).
// ADR-0012: vendor daScript Nano headers stay confined to this private .cpp;
// zero STL containers/strings/aliases, zero C++ exceptions, zero compiler frontend.

#include "world_contract.hpp"

#include "daScript/nano_print.h"
#include "rules_a.das.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static_assert(DAS_ENABLE_EXCEPTIONS == 0, "libDaScriptNano shadow das_config.h must disable exceptions");

namespace nova::budget2d {

using GenWorldEntity = das::ctx_rules_a::WorldEntity;
using GenWorldState = das::ctx_rules_a::WorldState;

static_assert(sizeof(GenWorldEntity) == sizeof(WorldEntity));
static_assert(alignof(GenWorldEntity) == alignof(WorldEntity));
static_assert(offsetof(GenWorldEntity, x) == offsetof(WorldEntity, x));
static_assert(offsetof(GenWorldEntity, y) == offsetof(WorldEntity, y));
static_assert(offsetof(GenWorldEntity, vx) == offsetof(WorldEntity, vx));
static_assert(offsetof(GenWorldEntity, vy) == offsetof(WorldEntity, vy));
static_assert(offsetof(GenWorldEntity, kind) == offsetof(WorldEntity, kind));
static_assert(offsetof(GenWorldEntity, active) == offsetof(WorldEntity, active));
static_assert(offsetof(GenWorldEntity, radius) == offsetof(WorldEntity, radius));
static_assert(offsetof(GenWorldEntity, value) == offsetof(WorldEntity, value));

static_assert(sizeof(GenWorldState) == sizeof(WorldState));
static_assert(alignof(GenWorldState) == alignof(WorldState));
static_assert(offsetof(GenWorldState, worldKey) == offsetof(WorldState, worldKey));
static_assert(offsetof(GenWorldState, rngState) == offsetof(WorldState, rngState));
static_assert(offsetof(GenWorldState, stateChecksum) == offsetof(WorldState, stateChecksum));
static_assert(offsetof(GenWorldState, levelId) == offsetof(WorldState, levelId));
static_assert(offsetof(GenWorldState, tick) == offsetof(WorldState, tick));
static_assert(offsetof(GenWorldState, score) == offsetof(WorldState, score));
static_assert(offsetof(GenWorldState, scoreDelta) == offsetof(WorldState, scoreDelta));
static_assert(offsetof(GenWorldState, playerX) == offsetof(WorldState, playerX));
static_assert(offsetof(GenWorldState, playerY) == offsetof(WorldState, playerY));
static_assert(offsetof(GenWorldState, playerVx) == offsetof(WorldState, playerVx));
static_assert(offsetof(GenWorldState, playerVy) == offsetof(WorldState, playerVy));
static_assert(offsetof(GenWorldState, boostClicks) == offsetof(WorldState, boostClicks));
static_assert(offsetof(GenWorldState, actionCount) == offsetof(WorldState, actionCount));
static_assert(offsetof(GenWorldState, lastBoostTick) == offsetof(WorldState, lastBoostTick));
static_assert(offsetof(GenWorldState, ruleId) == offsetof(WorldState, ruleId));
static_assert(offsetof(GenWorldState, activeObjects) == offsetof(WorldState, activeObjects));
static_assert(offsetof(GenWorldState, coinsCollected) == offsetof(WorldState, coinsCollected));
static_assert(offsetof(GenWorldState, gameOver) == offsetof(WorldState, gameOver));
static_assert(offsetof(GenWorldState, eventCount) == offsetof(WorldState, eventCount));
static_assert(offsetof(GenWorldState, entities) == offsetof(WorldState, entities));

namespace {

das::ctx_rules_a::Standalone* g_ctx = nullptr;

void QuietNanoPrint(const char* /*text*/) {
}

} // namespace

int32_t InitScriptBackend() noexcept {
    ShutdownScriptBackend();
    das::das_nano_set_print(&QuietNanoPrint);
    g_ctx = new das::ctx_rules_a::Standalone();
    return g_ctx != nullptr ? kScriptOk : kScriptNotReady;
}

void ShutdownScriptBackend() noexcept {
    delete g_ctx;
    g_ctx = nullptr;
}

int32_t LoadScriptPackage(const uint8_t* /*bytes*/, uint32_t /*len*/) noexcept {
    return kScriptUnsupported;
}

int32_t ScriptInitWorld(WorldState& state, uint64_t seed, uint64_t worldKey, uint32_t levelId) noexcept {
    if (g_ctx == nullptr) {
        return kScriptNotReady;
    }
    GenWorldState dasState{};
    memset(&dasState, 0, sizeof(dasState));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    int32_t rc = kScriptOk;
    if (setjmp(env) == 0) {
        rc = g_ctx->init_world(dasState, seed, worldKey, levelId);
    } else {
        rc = kScriptPanic;
    }
    g_ctx->throwBuf = prev;
    if (rc != kScriptOk || g_ctx->exception != nullptr) {
        g_ctx->exception = nullptr;
        return rc == kScriptOk ? kScriptPanic : rc;
    }
    memcpy(&state, &dasState, sizeof(WorldState));
    return kScriptOk;
}

int32_t ScriptStepWorld(WorldState& state,
                        int32_t moveDir,
                        int32_t moveY,
                        int32_t actionPressed,
                        int32_t boostClicked) noexcept {
    if (g_ctx == nullptr) {
        return kScriptNotReady;
    }
    GenWorldState dasState{};
    memcpy(&dasState, &state, sizeof(WorldState));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    int32_t rc = kScriptOk;
    if (setjmp(env) == 0) {
        rc = g_ctx->step_world(dasState, moveDir, moveY, actionPressed, boostClicked);
    } else {
        rc = kScriptPanic;
    }
    g_ctx->throwBuf = prev;
    if (rc != kScriptOk || g_ctx->exception != nullptr) {
        g_ctx->exception = nullptr;
        return rc == kScriptOk ? kScriptPanic : rc;
    }
    memcpy(&state, &dasState, sizeof(WorldState));
    return kScriptOk;
}

int32_t ScriptTriggerPanic(WorldState& state) noexcept {
    if (g_ctx == nullptr) {
        return kScriptNotReady;
    }
    GenWorldState dasState{};
    memcpy(&dasState, &state, sizeof(WorldState));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    bool panicked = false;
    if (setjmp(env) == 0) {
        (void)g_ctx->trigger_panic(dasState);
        panicked = (g_ctx->exception != nullptr);
    } else {
        panicked = true;
    }
    g_ctx->throwBuf = prev;
    g_ctx->exception = nullptr;
    return panicked ? kScriptPanic : kScriptOk;
}

ScriptRuntimeInfo QueryScriptRuntimeInfo() noexcept {
    ScriptRuntimeInfo info{};
    info.tierName = "tier_a_nano_aot";
    info.hasCompilerFrontend = false;
    info.supportsDynamicSwap = false;
    info.compilerEntryCount = 0;
    info.sourceReadCount = 0;
    info.loadedRuleId = g_ctx != nullptr ? kRuleIdA : 0u;
    info.swapCount = 0u;
    info.hostEventsReceived = 0u;
    return info;
}

} // namespace nova::budget2d
