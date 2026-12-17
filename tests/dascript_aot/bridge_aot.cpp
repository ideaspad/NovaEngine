#include "aot_bridge.hpp"

#include "daScript/nano_print.h"
#include "gameplay.das.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Mechanically prove libDaScriptNano shadowed das_config.h (no C++ exceptions).
static_assert(DAS_ENABLE_EXCEPTIONS == 0, "libDaScriptNano shadow das_config.h was not selected");

namespace nova::aot_test {

using GenEnemyState = das::ctx_gameplay::EnemyState;
using GenCoinState = das::ctx_gameplay::CoinState;
using GenShotState = das::ctx_gameplay::ShotState;
using GenParticleState = das::ctx_gameplay::ParticleState;
using GenGameState = das::ctx_gameplay::GameState;
using GenRenderSpriteCmd = das::ctx_gameplay::RenderSpriteCmd;
using GenRenderBatch = das::ctx_gameplay::RenderBatch;

static_assert(sizeof(GenEnemyState) == sizeof(EnemyState));
static_assert(sizeof(GenCoinState) == sizeof(CoinState));
static_assert(sizeof(GenShotState) == sizeof(ShotState));
static_assert(sizeof(GenParticleState) == sizeof(ParticleState));
static_assert(sizeof(GenGameState) == sizeof(GameState));
static_assert(alignof(GenGameState) == alignof(GameState));
static_assert(offsetof(GenGameState, worldKey) == offsetof(GameState, worldKey));
static_assert(offsetof(GenGameState, playerEntity) == offsetof(GameState, playerEntity));
static_assert(offsetof(GenGameState, rngState) == offsetof(GameState, rngState));
static_assert(offsetof(GenGameState, stateChecksum) == offsetof(GameState, stateChecksum));
static_assert(offsetof(GenGameState, tick) == offsetof(GameState, tick));
static_assert(offsetof(GenGameState, score) == offsetof(GameState, score));
static_assert(offsetof(GenGameState, enemies) == offsetof(GameState, enemies));
static_assert(offsetof(GenGameState, coins) == offsetof(GameState, coins));
static_assert(offsetof(GenGameState, shots) == offsetof(GameState, shots));
static_assert(offsetof(GenGameState, particles) == offsetof(GameState, particles));

static_assert(sizeof(GenRenderSpriteCmd) == sizeof(RenderSpriteCmd));
static_assert(sizeof(GenRenderBatch) == sizeof(RenderBatch));
static_assert(alignof(GenRenderBatch) == alignof(RenderBatch));
static_assert(offsetof(GenRenderBatch, batchChecksum) == offsetof(RenderBatch, batchChecksum));
static_assert(offsetof(GenRenderBatch, count) == offsetof(RenderBatch, count));
static_assert(offsetof(GenRenderBatch, clearColorRGBA) == offsetof(RenderBatch, clearColorRGBA));
static_assert(offsetof(GenRenderBatch, items) == offsetof(RenderBatch, items));

} // namespace nova::aot_test

namespace {

using namespace nova::aot_test;

das::ctx_gameplay::Standalone* g_ctx = nullptr;

void QuietNanoPrint(const char* /*text*/) {
}

} // namespace

namespace nova::aot_test {

BridgeInfo QueryScriptBridgeInfo() noexcept {
    BridgeInfo info{};
    info.mode = ScriptMode::StandaloneAot;
    info.modeName = "standalone_aot";
    info.gameStateSize = static_cast<uint32_t>(sizeof(GameState));
    info.renderBatchSize = static_cast<uint32_t>(sizeof(RenderBatch));
    info.pointerSize = static_cast<uint32_t>(sizeof(void*));
    info.runtimeCompilerPresent = false;
    return info;
}

int32_t InitializeScriptBridge(const char* /*scriptSource*/, uint32_t /*scriptLength*/) noexcept {
    ShutdownScriptBridge();
    das::das_nano_set_print(&QuietNanoPrint);
    g_ctx = new das::ctx_gameplay::Standalone();
    return g_ctx != nullptr ? kOk : kCompileFailed;
}

int32_t ResetGameplay(GameState& state, uint64_t seed, uint64_t worldKey, uint64_t playerEntity) noexcept {
    if (g_ctx == nullptr) {
        return kNotReady;
    }
    GenGameState dasState{};
    memset(&dasState, 0, sizeof(dasState));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    int32_t rc = kOk;
    if (setjmp(env) == 0) {
        rc = g_ctx->init_game(dasState, seed, worldKey, playerEntity);
    } else {
        rc = kScriptPanic;
    }
    g_ctx->throwBuf = prev;
    if (rc != kOk || g_ctx->exception != nullptr) {
        g_ctx->exception = nullptr;
        return rc == kOk ? kScriptPanic : rc;
    }
    memcpy(&state, &dasState, sizeof(GameState));
    return kOk;
}

int32_t StepGameplay(GameState& state, int32_t tick, const InputSample& input, RenderBatch& batch) noexcept {
    if (g_ctx == nullptr) {
        return kNotReady;
    }
    GenGameState dasState{};
    memcpy(&dasState, &state, sizeof(GameState));
    GenRenderBatch dasBatch{};
    memset(&dasBatch, 0, sizeof(dasBatch));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    int32_t rc = kOk;
    if (setjmp(env) == 0) {
        rc = g_ctx->step_game(dasState, tick, input.moveX, input.moveY, input.action, dasBatch);
    } else {
        rc = kScriptPanic;
    }
    g_ctx->throwBuf = prev;
    if (rc != kOk || g_ctx->exception != nullptr) {
        g_ctx->exception = nullptr;
        return rc == kOk ? kScriptPanic : rc;
    }
    memcpy(&state, &dasState, sizeof(GameState));
    memcpy(&batch, &dasBatch, sizeof(RenderBatch));
    return kOk;
}

int32_t TriggerScriptPanic(GameState& state) noexcept {
    if (g_ctx == nullptr) {
        return kNotReady;
    }
    GenGameState dasState{};
    memcpy(&dasState, &state, sizeof(GameState));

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
    return panicked ? kScriptPanic : kOk;
}

int32_t VerifyPolicyGuard() noexcept {
    // Standalone AOT + Nano tier carries zero runtime compiler frontend.
    return kUnsupported;
}

void ShutdownScriptBridge() noexcept {
    delete g_ctx;
    g_ctx = nullptr;
}

} // namespace nova::aot_test
