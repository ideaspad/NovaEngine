#pragma once

// Private bridge header for TASK-001-08 restore writer and readers (C30 / C40).
// NEVER included by public headers. Contains daScript host module binding only.
// ADR-0012: third-party daScript headers are permitted inside this private bridge,
// while project code here uses zero STL containers/strings/algorithms.

#include "restore_envelope.hpp"

#include "daScript/ast/ast_handle.h"
#include "daScript/daScript.h"

#include <limits.h>
#include <stdint.h>

static_assert(sizeof(nova::restore_probe::HostState) == 48u);
static_assert(alignof(nova::restore_probe::HostState) == 8u);
static_assert(nova::restore_probe::ValidateHostStateLayout(nova::restore_probe::ExpectedHostStateLayout()) ==
              nova::restore_probe::kOk);

MAKE_TYPE_FACTORY(HostState, nova::restore_probe::HostState);

namespace das {

struct HostStateAnnotation : ManagedStructureAnnotation<nova::restore_probe::HostState, false> {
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

namespace nova::restore_probe::detail {

struct EventCollector {
    int32_t count = 0;
    int32_t lastTick = 0;
    int32_t lastScore = 0;
    int32_t lastX = 0;
    uint64_t lastWorldKey = 0;
    uint64_t lastEntityHandle = 0;
};

inline EventCollector g_events{};
inline HostBindings g_bindings{};

inline void DefaultScoreEventSink(uint64_t worldKey,
                                  uint64_t entityHandle,
                                  int32_t tick,
                                  int32_t score,
                                  int32_t x,
                                  void* userData) noexcept {
    auto* collector = static_cast<EventCollector*>(userData);
    if (!collector) {
        return;
    }
    if (collector->count < INT32_MAX) {
        ++collector->count;
    }
    collector->lastTick = tick;
    collector->lastScore = score;
    collector->lastX = x;
    collector->lastWorldKey = worldKey;
    collector->lastEntityHandle = entityHandle;
}

[[nodiscard]] inline int32_t ValidateBindings(const HostBindings& bindings) noexcept {
    if (!bindings.onScoreEvent) {
        return kMissingBinding;
    }
    return kOk;
}

inline bool NovaHostValidateEntity(uint64_t worldKey, uint64_t entityHandle) {
    return worldKey == nova::script_probe::kDefaultWorldKey &&
           entityHandle == nova::script_probe::kDefaultEntityHandle;
}

inline void NovaHostEmitScoreEvent(uint64_t worldKey,
                                   uint64_t entityHandle,
                                   int32_t tick,
                                   int32_t score,
                                   int32_t x) {
    if (g_bindings.onScoreEvent) {
        g_bindings.onScoreEvent(worldKey, entityHandle, tick, score, x, g_bindings.userData);
    }
}

// Optional extra extern used ONLY in the writer's --alter-module-hash negative test
// to change Module_NovaHost::getOwnSemanticHash() inside the daScript stream.
inline int32_t NovaHostSchemaSalt() {
    return 1;
}

inline bool g_alterModuleSemanticHash = false;

struct ScopedAlterModuleHash final {
    bool prev = false;
    explicit ScopedAlterModuleHash(bool enable) noexcept : prev(g_alterModuleSemanticHash) {
        g_alterModuleSemanticHash = enable;
    }
    ScopedAlterModuleHash(const ScopedAlterModuleHash&) = delete;
    ScopedAlterModuleHash& operator=(const ScopedAlterModuleHash&) = delete;
    ~ScopedAlterModuleHash() noexcept {
        g_alterModuleSemanticHash = prev;
    }
};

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
        if (g_alterModuleSemanticHash) {
            das::addExtern<DAS_BIND_FUN(NovaHostSchemaSalt)>(
                *this, lib, "nova_host_schema_salt_negative_test",
                das::SideEffects::none, "NovaHostSchemaSalt");
        }
    }
};

class SilentTextWriter final : public das::TextWriter {
public:
    void output() override {
        clear();
    }
};

} // namespace nova::restore_probe::detail

using Module_NovaHost = nova::restore_probe::detail::Module_NovaHost;
REGISTER_MODULE(Module_NovaHost);
