#include "aot_bridge.hpp"

#include "daScript/nano_print.h"
#include "gameplay.das.h"

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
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
StepDigestTrace g_stepTrace{};
StepDigest g_lastDigest{};
BridgeEdgeCaseReport g_edgeReport{};
uint32_t g_traceRunSeq = 0u;
bool g_inSelfCheck = false;

void QuietNanoPrint(const char* /*text*/) {
}

void EmitTraceSummaryIfActive() noexcept {
    if (!g_inSelfCheck && g_stepTrace.totalRecorded > 0u) {
        printf("BRIDGE_TRACE_SUMMARY mode=standalone_aot run=%u steps=%u total=%u "
               "initialDigest=%016llx rollingDigest=%016llx lastStepDigest=%016llx\n",
               static_cast<unsigned>(g_traceRunSeq),
               static_cast<unsigned>(g_stepTrace.count),
               static_cast<unsigned>(g_stepTrace.totalRecorded),
               static_cast<unsigned long long>(g_stepTrace.initialStateDigest),
               static_cast<unsigned long long>(g_stepTrace.rollingDigest),
               static_cast<unsigned long long>(g_lastDigest.stepDigest));
    }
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
    if (g_ctx == nullptr) {
        return kCompileFailed;
    }
    g_edgeReport = RunBridgeEdgeCaseSelfChecks();
    printf("BRIDGE_EDGE_CHECKS mode=standalone_aot ok=%d uuid128=%d uuidHiBit=%d nullHandle=%d "
           "staleHandle=%d emptyWorld=%d unbound=%d rollback=%d uuidDigest=%016llx "
           "emptyDigest=%016llx summaryDigest=%016llx\n",
           g_edgeReport.passed ? 1 : 0,
           g_edgeReport.uuid128RoundTripOk ? 1 : 0,
           g_edgeReport.uuid128HighBitSensitiveOk ? 1 : 0,
           g_edgeReport.nullHandleRejectedOk ? 1 : 0,
           g_edgeReport.staleHandleRejectedOk ? 1 : 0,
           g_edgeReport.emptyWorldStepOk ? 1 : 0,
           g_edgeReport.unboundWorldRejectedOk ? 1 : 0,
           g_edgeReport.errorRollbackParityOk ? 1 : 0,
           static_cast<unsigned long long>(g_edgeReport.uuid128StepDigest),
           static_cast<unsigned long long>(g_edgeReport.emptyWorldRollingDigest),
           static_cast<unsigned long long>(g_edgeReport.summaryDigest));
    ResetStepTrace();
    g_traceRunSeq = 0u;
    if (!g_edgeReport.passed) {
        ShutdownScriptBridge();
        return kCompileFailed;
    }
    return kOk;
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
    EmitTraceSummaryIfActive();
    memcpy(&state, &dasState, sizeof(GameState));
    ResetTrace(g_stepTrace, ComputeCanonicalGameStateDigest(state));
    g_lastDigest = StepDigest{};
    if (!g_inSelfCheck) {
        ++g_traceRunSeq;
    }
    return kOk;
}

int32_t ResetGameplayUuid128(GameState& state, uint64_t seed, Uuid128 worldAndPlayerUuid) noexcept {
    if (!worldAndPlayerUuid.HasBothHalves()) {
        return kMissingBinding;
    }
    return ResetGameplay(state, seed, worldAndPlayerUuid.hi, worldAndPlayerUuid.lo);
}

int32_t StepGameplay(GameState& state, int32_t tick, const InputSample& input, RenderBatch& batch) noexcept {
    memset(&batch, 0, sizeof(RenderBatch));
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
        const int32_t errRc = (rc == kOk) ? kScriptPanic : rc;
        g_lastDigest = RecordTraceStep(g_stepTrace, tick, errRc, state, batch);
        return errRc;
    }
    memcpy(&state, &dasState, sizeof(GameState));
    memcpy(&batch, &dasBatch, sizeof(RenderBatch));
    g_lastDigest = RecordTraceStep(g_stepTrace, tick, kOk, state, batch);
    return kOk;
}

int32_t StepGameplayWithHandleCheck(GameState& state,
                                    int32_t tick,
                                    const InputSample& input,
                                    RenderBatch& batch,
                                    EntityHandle expectedHandle) noexcept {
    memset(&batch, 0, sizeof(RenderBatch));
    if (g_ctx == nullptr) {
        return kNotReady;
    }
    const int32_t handleRc = ValidateActiveEntityHandle(state, expectedHandle);
    if (handleRc != kOk) {
        g_lastDigest = RecordTraceStep(g_stepTrace, tick, handleRc, state, batch);
        return handleRc;
    }
    return StepGameplay(state, tick, input, batch);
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

const StepDigestTrace& GetLastStepTrace() noexcept {
    return g_stepTrace;
}

StepDigest GetLastStepDigest() noexcept {
    return g_lastDigest;
}

void ResetStepTrace() noexcept {
    ResetTrace(g_stepTrace, 0u);
    g_lastDigest = StepDigest{};
}

BridgeEdgeCaseReport RunBridgeEdgeCaseSelfChecks() noexcept {
    if (g_ctx == nullptr) {
        return BridgeEdgeCaseReport{};
    }
    const bool prevSelfCheck = g_inSelfCheck;
    g_inSelfCheck = true;
    const BridgeEdgeCaseReport report = ExecuteStandardBridgeEdgeCases();
    g_inSelfCheck = prevSelfCheck;
    return report;
}

BridgeEdgeCaseReport GetLastEdgeCaseReport() noexcept {
    return g_edgeReport;
}

void ShutdownScriptBridge() noexcept {
    EmitTraceSummaryIfActive();
    ResetStepTrace();
    g_traceRunSeq = 0u;
    delete g_ctx;
    g_ctx = nullptr;
}

} // namespace nova::aot_test
