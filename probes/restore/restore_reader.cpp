#include "restore_bridge.hpp"
#include "restore_host_module.hpp"

#include "daScript/ast/ast_serializer.h"
#include "daScript/misc/performance_time.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

using namespace nova::restore_probe;
using namespace nova::restore_probe::detail;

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
    delete g_context;
    g_context = nullptr;
    g_program.reset();
    g_programLoaded = false;
    g_ready = false;
}

void ShutdownRuntime() noexcept {
    try {
        ReleaseLoadedProgram();
        if (g_modulesInit) {
            das::Module::Shutdown();
            g_modulesInit = false;
        }
    } catch (...) {
    }
    g_state = HostState{};
    g_events = EventCollector{};
}

} // namespace

NOVA_RESTORE_EXPORT void* nova_alloc(uint32_t sizeBytes) noexcept {
    if (sizeBytes == 0u || sizeBytes > kMaxEnvelopePayloadBytes + kEnvelopeHeaderSize) {
        return nullptr;
    }
    return malloc(sizeBytes);
}

NOVA_RESTORE_EXPORT void nova_free(void* ptr) noexcept {
    free(ptr);
}

NOVA_RESTORE_EXPORT int32_t nova_restore_load(const uint8_t* envelopeBytes,
                                              uint32_t totalLength,
                                              int32_t allowCrossTarget) noexcept {
    const uint64_t tStart = ref_time_ticks();

    const int32_t modRc = EnsureModulesInitialized();
    if (modRc != kOk) {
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
    g_timingValidateUs = static_cast<int32_t>(get_time_usec(tStart));
    if (envRc != kOk) {
        g_timingDeserializeUs = 0;
        g_timingSimulateUs = 0;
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
        g_timingDeserializeUs = static_cast<int32_t>(get_time_usec(tValidated));

        if (!deserOk) {
            g_timingSimulateUs = 0;
            g_timingTotalUs = static_cast<int32_t>(get_time_usec(tStart));
            return kDeserializeFailed;
        }

        auto* candidateCtx = new das::Context(candidateProgram->getContextStackSize());
        SilentTextWriter errLog;
#if defined(NOVA_RESTORE_FULL_SHELL)
        // Full-library restore shell (C30): uses the official Tutorial 14 entry point
        // das::simulateProgram(...) from src/ast/ast_parse.cpp.
        const bool simOk = das::simulateProgram(candidateProgram, *candidateCtx, errLog);
#else
        // Isolated reader shell (C40): calls Program::simulate directly, bypassing the
        // one-line das::simulateProgram wrapper in src/ast/ast_parse.cpp.
        const bool simOk = candidateProgram->simulate(*candidateCtx, errLog);
#endif
        g_timingSimulateUs = static_cast<int32_t>(get_time_usec(tDeserialized));
        if (!simOk) {
            delete candidateCtx;
            g_timingTotalUs = static_cast<int32_t>(get_time_usec(tStart));
            return kSimulateFailed;
        }

        das::SimFunction* fnStep = candidateCtx->findFunction("step_host_a");
        das::SimFunction* fnPanic = candidateCtx->findFunction("trigger_panic");
        if (!fnStep || !fnPanic) {
            delete candidateCtx;
            g_timingTotalUs = static_cast<int32_t>(get_time_usec(tStart));
            return kMissingFunction;
        }

        // Atomic commit: replace previous program only after full validation + deserialize + simulate.
        ReleaseLoadedProgram();
        g_program = candidateProgram;
        g_context = candidateCtx;
        g_fnStep = fnStep;
        g_fnPanic = fnPanic;
        g_programLoaded = true;
        g_ready = false;
        g_timingTotalUs = static_cast<int32_t>(get_time_usec(tStart));
        return kOk;
    } catch (...) {
        g_timingTotalUs = static_cast<int32_t>(get_time_usec(tStart));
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
            g_context->restart();
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = kScriptPanic;
            return kScriptPanic;
        }
        return das::cast<int32_t>::to(result);
    } catch (...) {
        g_context->restart();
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

NOVA_RESTORE_EXPORT int32_t nova_layout_info(int32_t query) noexcept {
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
        case 0:
            return g_timingValidateUs;
        case 1:
            return g_timingDeserializeUs;
        case 2:
            return g_timingSimulateUs;
        case 3:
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
            g_context->restart();
            g_state = rollbackState;
            g_events = rollbackEvents;
            g_state.lastError = kScriptPanic;
            return kScriptPanic;
        }
        return kOk;
    } catch (...) {
        g_context->restart();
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
