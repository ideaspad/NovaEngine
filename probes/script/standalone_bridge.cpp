#include "script_bridge.hpp"

#include "daScript/nano_print.h"
#include "host_a_nano.das.h"

#include <new>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

// Mechanically prove nano/include shadowed das_config.h (DAS_ENABLE_EXCEPTIONS == 0).
static_assert(DAS_ENABLE_EXCEPTIONS == 0, "libDaScriptNano shadow das_config.h was not selected");

// Mechanically prove the x64-generated Standalone AOT HostState struct matches
// nova::script_probe::HostState byte-for-byte on BOTH Windows x64 and Emscripten wasm32.
namespace nova::script_probe {

using GenHostState = das::ctx_host_a_nano::HostState;
using GenScoreEvent = das::ctx_host_a_nano::ScoreEventRecord;
using GenEventBatch = das::ctx_host_a_nano::StepEventBatch;

static_assert(std::is_standard_layout_v<GenHostState>);
static_assert(std::is_trivially_copyable_v<GenHostState>);
static_assert(std::is_trivially_copyable_v<GenEventBatch>);
static_assert(sizeof(GenHostState) == sizeof(HostState));
static_assert(alignof(GenHostState) == alignof(HostState));
static_assert(offsetof(GenHostState, tick) == offsetof(HostState, tick));
static_assert(offsetof(GenHostState, score) == offsetof(HostState, score));
static_assert(offsetof(GenHostState, x) == offsetof(HostState, x));
static_assert(offsetof(GenHostState, y) == offsetof(HostState, y));
static_assert(offsetof(GenHostState, actionSeq) == offsetof(HostState, actionSeq));
static_assert(offsetof(GenHostState, events) == offsetof(HostState, events));
static_assert(offsetof(GenHostState, worldKey) == offsetof(HostState, worldKey));
static_assert(offsetof(GenHostState, entityHandle) == offsetof(HostState, entityHandle));
static_assert(offsetof(GenHostState, lastError) == offsetof(HostState, lastError));
static_assert(offsetof(GenHostState, reserved) == offsetof(HostState, reserved));
static_assert(sizeof(GenScoreEvent) == 32u);
static_assert(sizeof(GenEventBatch) == 1032u);
static_assert(sizeof(GenEventBatch::items) / sizeof(GenScoreEvent) == static_cast<size_t>(kMaxClicksPerTick));

} // namespace nova::script_probe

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
int32_t g_activeProgramId = 0;
das::ctx_host_a_nano::Standalone* g_ctx = nullptr;

void QuietNanoPrint(const char* /*text*/) {
}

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

int32_t EnsureRuntime() noexcept {
    if (g_ctx != nullptr) {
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
    das::das_nano_set_print(&QuietNanoPrint);
    g_ctx = new (std::nothrow) das::ctx_host_a_nano::Standalone();
    if (g_ctx == nullptr) {
        return kNotReady;
    }
    g_activeProgramId = 0;
    return kOk;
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
    if (!g_ready || g_ctx == nullptr) {
        return kNotReady;
    }
    const int32_t inputRc = ValidateStepInput(g_state, tick, clicks, g_events.count);
    if (inputRc != kOk) {
        return inputRc;
    }
    if (ValidateHostBindings(g_bindings) != kOk) {
        return kMissingBinding;
    }

    GenHostState dasState{};
    memcpy(&dasState, &g_state, sizeof(HostState));
    GenEventBatch batch{};
    memset(&batch, 0, sizeof(batch));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    volatile int32_t rc = kOk;
    if (setjmp(env) == 0) {
        rc = g_ctx->step_host_a(dasState, tick, clicks, batch);
    } else {
        rc = kScriptPanic;
    }
    g_ctx->throwBuf = prev;

    const int32_t stepRc = rc;
    if (stepRc != kOk || g_ctx->exception != nullptr) {
        g_ctx->exception = nullptr;
        const int32_t failRc = (stepRc == kOk) ? kScriptPanic : stepRc;
        g_state.lastError = failRc;
        return failRc;
    }

    if (batch.count < 0 || batch.count > kMaxClicksPerTick || g_events.count > INT32_MAX - batch.count) {
        g_state.lastError = kLimit;
        return kLimit;
    }

    memcpy(&g_state, &dasState, sizeof(HostState));
    for (int32_t i = 0; i < batch.count; ++i) {
        const GenScoreEvent& ev = batch.items[i];
        g_bindings.onScoreEvent(ev.worldKey, ev.entityHandle, ev.tick, ev.score, ev.x, g_bindings.userData);
    }
    return kOk;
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
        candidate.fields[6].offset += 4u;
    } else if (badCase == 2) {
        candidate.structSize = 44u;
    } else if (badCase == 3) {
        candidate.structAlign = 4u;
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
    // Static program table: only pre-linked "host_a" (programId == 0) is known.
    if (programId == 0) {
        g_activeProgramId = 0;
        return kOk;
    }
    // Reject unknown program while leaving already-loaded host_a context intact.
    return kUnknownProgram;
}

NOVA_SCRIPT_EXPORT int32_t nova_inject_panic() noexcept {
    if (!g_ready || g_ctx == nullptr) {
        return kNotReady;
    }
    GenHostState dasState{};
    memcpy(&dasState, &g_state, sizeof(HostState));

    jmp_buf env;
    jmp_buf* prev = g_ctx->throwBuf;
    g_ctx->throwBuf = &env;
    g_ctx->exception = nullptr;

    volatile bool panicked = false;
    if (setjmp(env) == 0) {
        (void)g_ctx->trigger_panic(dasState);
        panicked = (g_ctx->exception != nullptr);
    } else {
        panicked = true;
    }
    g_ctx->throwBuf = prev;
    g_ctx->exception = nullptr;

    if (panicked) {
        g_state.lastError = kScriptPanic;
        return kScriptPanic;
    }
    return kOk;
}

NOVA_SCRIPT_EXPORT int32_t nova_test_missing_binding() noexcept {
    const HostBindings empty{};
    return ValidateHostBindings(empty);
}

NOVA_SCRIPT_EXPORT int32_t nova_test_policy(int32_t /*policyCase*/) noexcept {
    // Standalone + Nano tier carries no runtime compiler frontend.
    return kUnsupported;
}

NOVA_SCRIPT_EXPORT int32_t nova_event_count() noexcept {
    return g_events.count;
}

NOVA_SCRIPT_EXPORT int32_t nova_last_event_score() noexcept {
    return g_events.lastScore;
}

NOVA_SCRIPT_EXPORT int32_t nova_shutdown() noexcept {
    delete g_ctx;
    g_ctx = nullptr;
    g_state = HostState{};
    g_events = EventCollector{};
    g_bindings = HostBindings{};
    g_activeProgramId = 0;
    g_ready = false;
    return kOk;
}
