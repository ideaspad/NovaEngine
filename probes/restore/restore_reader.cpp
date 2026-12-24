#include "restore_bridge.hpp"
#include "restore_host_module.hpp"

#include "daScript/ast/ast_serializer.h"
#include "daScript/misc/performance_time.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

using namespace nova::restore_probe;
using namespace nova::restore_probe::detail;

constexpr uint32_t kMaxRestoredContextStackBytes = 16u * 1024u * 1024u;

struct ScopedContext final {
    das::Context* ptr = nullptr;

    ScopedContext() noexcept = default;
    explicit ScopedContext(das::Context* p) noexcept : ptr(p) {}
    ScopedContext(const ScopedContext&) = delete;
    ScopedContext& operator=(const ScopedContext&) = delete;

    ~ScopedContext() noexcept {
        if (ptr) {
            try {
                delete ptr;
            } catch (...) {
            }
            ptr = nullptr;
        }
    }

    das::Context* release() noexcept {
        das::Context* out = ptr;
        ptr = nullptr;
        return out;
    }
};

HostState g_state{};
bool g_ready = false;
bool g_modulesInit = false;
bool g_programLoaded = false;

das::ProgramPtr g_program = nullptr;
das::Context* g_context = nullptr;
das::SimFunction* g_fnStep = nullptr;
das::SimFunction* g_fnPanic = nullptr;

int32_t g_compilerEntryCount = 0;
int32_t g_sourceReadCount = 0;
int32_t g_timingValidateUs = 0;
int32_t g_timingDeserializeUs = 0;
int32_t g_timingSimulateUs = 0;
int32_t g_timingTotalUs = 0;

[[nodiscard]] int32_t ClampTimingUs(int64_t us) noexcept {
    if (us <= 0) {
        return 0;
    }
    if (us > static_cast<int64_t>(INT32_MAX)) {
        return INT32_MAX;
    }
    return static_cast<int32_t>(us);
}

void RestartContextSafe(das::Context* ctx) noexcept {
    if (!ctx) {
        return;
    }
    try {
        ctx->restart();
    } catch (...) {
    }
}

int32_t EnsureModulesInitialized() noexcept {
    if (g_modulesInit) {
        return kOk;
    }
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (ValidateHostStateLayout(layout) != kOk) {
        return kBadLayout;
    }
    g_bindings.onScoreEvent = &DefaultScoreEventSink;
    g_bindings.userData = &g_events;
    if (ValidateBindings(g_bindings) != kOk) {
        return kMissingBinding;
    }
    try {
        // Point dasRoot at a guaranteed nonexistent path so no .das source file can ever be read.
        das::setDasRoot("__nova_no_source_root__");
        NEED_MODULE(Module_BuiltIn);
#if defined(DAS_FUSION) && (DAS_FUSION > 0)
        NEED_FUSION;
#endif
        NEED_MODULE(Module_NovaHost);
        das::Module::Initialize();
        g_modulesInit = true;
        return kOk;
    } catch (...) {
        return kDeserializeFailed;
    }
}

void ReleaseLoadedProgram() noexcept {
    g_fnStep = nullptr;
    g_fnPanic = nullptr;
    das::Context* oldCtx = g_context;
    g_context = nullptr;
    g_programLoaded = false;
    g_ready = false;
    try {
        delete oldCtx;
    } catch (...) {
    }
    try {
        g_program.reset();
    } catch (...) {
    }
}

void ShutdownRuntime() noexcept {
    try {
        ReleaseLoadedProgram();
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
    g_timingValidateUs = 0;
    g_timingDeserializeUs = 0;
    g_timingSimulateUs = 0;
    g_timingTotalUs = 0;
}

} // namespace

NOVA_RESTORE_EXPORT void* nova_alloc(uint32_t sizeBytes) noexcept {
    if (!IsValidAllocSize(sizeBytes)) {
        return nullptr;
    }
    return calloc(1u, static_cast<size_t>(sizeBytes));
}

NOVA_RESTORE_EXPORT void nova_free(void* ptr) noexcept {
    if (ptr) {
        free(ptr);
    }
}

NOVA_RESTORE_EXPORT int32_t nova_restore_load(const uint8_t* envelopeBytes,
                                              uint32_t totalLength,
                                              int32_t allowCrossTarget) noexcept {
    const uint64_t tStart = ref_time_ticks();

    const int32_t modRc = EnsureModulesInitialized();
    if (modRc != kOk) {
        g_timingValidateUs = 0;
        g_timingDeserializeUs = 0;
        g_timingSimulateUs = 0;
        g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
        return modRc;
    }

    const HostStateLayout layout = ExpectedHostStateLayout();
    const uint64_t expectedLayoutDigest = ComputeHostStateLayoutDigest(layout);
    const uint64_t expectedBindingDigest = ComputeCanonicalBindingDigest();

    EnvelopeHeader header{};
    const int32_t envRc = DecodeAndValidateEnvelope(
        envelopeBytes,
        static_cast<size_t>(totalLength),
        das::AstSerializer::getVersion(),
        static_cast<uint32_t>(sizeof(void*)),
        expectedLayoutDigest,
        expectedBindingDigest,
        allowCrossTarget != 0,
        header);
    const uint64_t tValidated = ref_time_ticks();
    g_timingValidateUs = ClampTimingUs(get_time_usec(tStart));
    g_timingDeserializeUs = 0;
    g_timingSimulateUs = 0;
    if (envRc != kOk) {
        g_timingTotalUs = g_timingValidateUs;
        return envRc;
    }

    try {
        das::SerializationStorageVector storage;
        storage.write(envelopeBytes + kEnvelopeHeaderSize, header.payloadSize);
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
        const uint64_t tDeserialized = ref_time_ticks();
        g_timingDeserializeUs = ClampTimingUs(get_time_usec(tValidated));

        if (!deserOk) {
            g_timingSimulateUs = 0;
            g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
            return kDeserializeFailed;
        }

        const uint32_t stackSize = candidateProgram->getContextStackSize();
        if (stackSize == 0u || stackSize > kMaxRestoredContextStackBytes) {
            g_timingSimulateUs = 0;
            g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
            return kSimulateFailed;
        }

        ScopedContext candidateCtx(new das::Context(stackSize));
        SilentTextWriter errLog;
#if defined(NOVA_RESTORE_FULL_SHELL)
        // Full-library restore shell (C30): uses the official Tutorial 14 entry point
        // das::simulateProgram(...) from src/ast/ast_parse.cpp.
        const bool simOk = das::simulateProgram(candidateProgram, *candidateCtx.ptr, errLog);
#else
        // Isolated reader shell (C40): calls Program::simulate directly, bypassing the
        // one-line das::simulateProgram wrapper in src/ast/ast_parse.cpp.
        const bool simOk = candidateProgram->simulate(*candidateCtx.ptr, errLog);
#endif
        g_timingSimulateUs = ClampTimingUs(get_time_usec(tDeserialized));
        if (!simOk) {
            g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
            return kSimulateFailed;
        }

        das::SimFunction* fnStep = candidateCtx.ptr->findFunction("step_host_a");
        das::SimFunction* fnPanic = candidateCtx.ptr->findFunction("trigger_panic");
        if (!fnStep || !fnPanic) {
            g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
            return kMissingFunction;
        }

        // Atomic commit: replace previous program only after full validation + deserialize + simulate.
        ReleaseLoadedProgram();
        g_program = candidateProgram;
        g_context = candidateCtx.release();
        g_fnStep = fnStep;
        g_fnPanic = fnPanic;
        g_programLoaded = true;
        g_ready = false;
        g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
        return kOk;
    } catch (...) {
        g_timingTotalUs = ClampTimingUs(get_time_usec(tStart));
        return kDeserializeFailed;
    }
}

NOVA_RESTORE_EXPORT int32_t nova_reset() noexcept {
    if (!g_programLoaded || !g_context || !g_fnStep) {
        return kNotReady;
    }
    g_bindings.onScoreEvent = &DefaultScoreEventSink;
    g_bindings.userData = &g_events;
    if (ValidateBindings(g_bindings) != kOk) {
        return kMissingBinding;
    }
    g_state = HostState{};
    g_events = EventCollector{};
    g_ready = true;
    return kOk;
}

NOVA_RESTORE_EXPORT int32_t nova_step(int32_t tick, int32_t clicks) noexcept {
    if (!g_ready || !g_programLoaded || !g_context || !g_fnStep) {
        return kNotReady;
    }
    if (g_state.tick < 0) {
        return kNotReady;
    }
    if (g_state.tick == INT32_MAX) {
        return kLimit;
    }
    if (tick != g_state.tick + 1) {
        return kBadTick;
    }
    if (tick > nova::script_probe::kMaxTicks || clicks < 0 || clicks > nova::script_probe::kMaxClicksPerTick) {
        return kLimit;
    }
    if (ValidateBindings(g_bindings) != kOk) {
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
            RestartContextSafe(g_context);
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = kScriptPanic;
            return kScriptPanic;
        }
        return das::cast<int32_t>::to(result);
    } catch (...) {
        RestartContextSafe(g_context);
        g_state = rollbackState;
        g_events = rollbackEvents;
        g_state.lastError = kScriptPanic;
        return kScriptPanic;
    }
}

NOVA_RESTORE_EXPORT int32_t nova_read(int32_t field) noexcept {
    if (!g_ready) {
        return kNotReady;
    }
    switch (field) {
        case kFieldTick:
            return g_state.tick;
        case kFieldScore:
            return g_state.score;
        case kFieldX:
            return g_state.x;
        case kFieldY:
            return g_state.y;
        case kFieldActionSeq:
            return g_state.actionSeq;
        case kFieldEvents:
            return g_state.events;
        default:
            return kUnknownField;
    }
}

NOVA_RESTORE_EXPORT int32_t nova_layout_info(int32_t query) noexcept {
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (query == kLayoutQueryStructSize) {
        return static_cast<int32_t>(layout.structSize);
    }
    if (query == kLayoutQueryStructAlign) {
        return static_cast<int32_t>(layout.structAlign);
    }
    if (query == kLayoutQueryPointerSize) {
        return static_cast<int32_t>(layout.pointerSize);
    }
    if (query == kLayoutQueryFieldCount) {
        return static_cast<int32_t>(layout.fieldCount);
    }
    if (query >= 0 &&
        static_cast<uint32_t>(query) < layout.fieldCount &&
        static_cast<uint32_t>(query) < nova::script_probe::kHostStateFieldCount) {
        return static_cast<int32_t>(layout.fields[query].offset);
    }
    return kUnknownField;
}

NOVA_RESTORE_EXPORT uint32_t nova_serializer_version() noexcept {
    return das::AstSerializer::getVersion();
}

NOVA_RESTORE_EXPORT uint32_t nova_binding_digest_lo() noexcept {
    return static_cast<uint32_t>(ComputeCanonicalBindingDigest() & 0xFFFFFFFFULL);
}

NOVA_RESTORE_EXPORT uint32_t nova_binding_digest_hi() noexcept {
    return static_cast<uint32_t>((ComputeCanonicalBindingDigest() >> 32u) & 0xFFFFFFFFULL);
}

NOVA_RESTORE_EXPORT int32_t nova_compiler_entry_count() noexcept {
    return g_compilerEntryCount;
}

NOVA_RESTORE_EXPORT int32_t nova_source_read_count() noexcept {
    return g_sourceReadCount;
}

NOVA_RESTORE_EXPORT int32_t nova_restore_timing_us(int32_t stage) noexcept {
    switch (stage) {
        case kTimingStageValidate:
            return g_timingValidateUs;
        case kTimingStageDeserialize:
            return g_timingDeserializeUs;
        case kTimingStageSimulate:
            return g_timingSimulateUs;
        case kTimingStageTotal:
            return g_timingTotalUs;
        default:
            return kUnknownField;
    }
}

NOVA_RESTORE_EXPORT int32_t nova_event_count() noexcept {
    return g_events.count;
}

NOVA_RESTORE_EXPORT int32_t nova_last_event_tick() noexcept {
    return g_events.lastTick;
}

NOVA_RESTORE_EXPORT int32_t nova_last_event_score() noexcept {
    return g_events.lastScore;
}

NOVA_RESTORE_EXPORT int32_t nova_last_event_x() noexcept {
    return g_events.lastX;
}

NOVA_RESTORE_EXPORT uint32_t nova_last_event_world_lo() noexcept {
    return static_cast<uint32_t>(g_events.lastWorldKey & 0xFFFFFFFFULL);
}

NOVA_RESTORE_EXPORT uint32_t nova_last_event_world_hi() noexcept {
    return static_cast<uint32_t>((g_events.lastWorldKey >> 32u) & 0xFFFFFFFFULL);
}

NOVA_RESTORE_EXPORT uint32_t nova_last_event_entity_lo() noexcept {
    return static_cast<uint32_t>(g_events.lastEntityHandle & 0xFFFFFFFFULL);
}

NOVA_RESTORE_EXPORT uint32_t nova_last_event_entity_hi() noexcept {
    return static_cast<uint32_t>((g_events.lastEntityHandle >> 32u) & 0xFFFFFFFFULL);
}

NOVA_RESTORE_EXPORT int32_t nova_inject_panic() noexcept {
    if (!g_ready || !g_programLoaded || !g_context || !g_fnPanic) {
        return kNotReady;
    }
    const HostState rollbackState = g_state;
    const EventCollector rollbackEvents = g_events;
    try {
        vec4f args[1];
        args[0] = das::cast<HostState*>::from(&g_state);
        (void)g_context->evalWithCatch(g_fnPanic, args);
        if (g_context->getException() != nullptr) {
            RestartContextSafe(g_context);
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = kScriptPanic;
            return kScriptPanic;
        }
        return kOk;
    } catch (...) {
        RestartContextSafe(g_context);
        g_state = rollbackState;
        g_events = rollbackEvents;
        g_state.lastError = kScriptPanic;
        return kScriptPanic;
    }
}

NOVA_RESTORE_EXPORT int32_t nova_test_missing_binding() noexcept {
    const HostBindings empty{};
    return ValidateBindings(empty);
}

NOVA_RESTORE_EXPORT int32_t nova_shutdown() noexcept {
    ShutdownRuntime();
    return kOk;
}
