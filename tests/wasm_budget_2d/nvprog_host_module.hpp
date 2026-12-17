#pragma once

// Private bridge header for Tier B .nvprog writer and zero-frontend restore reader.
// NEVER included by public headers or own engine/app TUs (ADR-0012).

#include "nvprog_envelope.hpp"

#include "daScript/ast/ast_handle.h"
#include "daScript/daScript.h"

#include <stdint.h>

MAKE_TYPE_FACTORY(WorldState, nova::budget2d::WorldState);

namespace das {

struct BudgetWorldStateAnnotation : ManagedStructureAnnotation<nova::budget2d::WorldState, false> {
    explicit BudgetWorldStateAnnotation(ModuleLibrary& ml)
        : ManagedStructureAnnotation("WorldState", ml) {
        addField<DAS_BIND_MANAGED_FIELD(worldKey)>("worldKey", "worldKey");
        addField<DAS_BIND_MANAGED_FIELD(rngState)>("rngState", "rngState");
        addField<DAS_BIND_MANAGED_FIELD(stateChecksum)>("stateChecksum", "stateChecksum");
        addField<DAS_BIND_MANAGED_FIELD(levelId)>("levelId", "levelId");
        addField<DAS_BIND_MANAGED_FIELD(tick)>("tick", "tick");
        addField<DAS_BIND_MANAGED_FIELD(score)>("score", "score");
        addField<DAS_BIND_MANAGED_FIELD(scoreDelta)>("scoreDelta", "scoreDelta");
        addField<DAS_BIND_MANAGED_FIELD(playerX)>("playerX", "playerX");
        addField<DAS_BIND_MANAGED_FIELD(playerY)>("playerY", "playerY");
        addField<DAS_BIND_MANAGED_FIELD(playerVx)>("playerVx", "playerVx");
        addField<DAS_BIND_MANAGED_FIELD(playerVy)>("playerVy", "playerVy");
        addField<DAS_BIND_MANAGED_FIELD(boostClicks)>("boostClicks", "boostClicks");
        addField<DAS_BIND_MANAGED_FIELD(actionCount)>("actionCount", "actionCount");
        addField<DAS_BIND_MANAGED_FIELD(lastBoostTick)>("lastBoostTick", "lastBoostTick");
        addField<DAS_BIND_MANAGED_FIELD(ruleId)>("ruleId", "ruleId");
        addField<DAS_BIND_MANAGED_FIELD(activeObjects)>("activeObjects", "activeObjects");
        addField<DAS_BIND_MANAGED_FIELD(coinsCollected)>("coinsCollected", "coinsCollected");
        addField<DAS_BIND_MANAGED_FIELD(gameOver)>("gameOver", "gameOver");
        addField<DAS_BIND_MANAGED_FIELD(eventCount)>("eventCount", "eventCount");
    }
};

} // namespace das

namespace nova::budget2d::detail {

struct HostEventStats {
    uint32_t count = 0u;
    uint32_t lastRuleId = 0u;
    int32_t lastTick = 0;
    int32_t lastScore = 0;
    int32_t lastPlayerX = 0;
};

inline HostEventStats g_hostEvents{};
inline bool g_alterModuleSemanticHash = false;

inline void NovaWriteEntity(WorldState& st,
                            int32_t index,
                            int32_t x,
                            int32_t y,
                            int32_t vx,
                            int32_t vy,
                            int32_t kind,
                            int32_t active,
                            int32_t radius,
                            int32_t value) {
    if (index < 0 || static_cast<uint32_t>(index) >= kMaxWorldEntities) {
        return;
    }
    WorldEntity& e = st.entities[static_cast<uint32_t>(index)];
    e.x = x;
    e.y = y;
    e.vx = vx;
    e.vy = vy;
    e.kind = kind;
    e.active = active;
    e.radius = radius;
    e.value = value;
}

inline int32_t NovaReadEntityField(WorldState& st, int32_t index, int32_t field) {
    if (index < 0 || static_cast<uint32_t>(index) >= kMaxWorldEntities) {
        return 0;
    }
    const WorldEntity& e = st.entities[static_cast<uint32_t>(index)];
    switch (field) {
        case 0: return e.x;
        case 1: return e.y;
        case 2: return e.vx;
        case 3: return e.vy;
        case 4: return e.kind;
        case 5: return e.active;
        case 6: return e.radius;
        case 7: return e.value;
        default: return 0;
    }
}

inline uint64_t NovaComputeWorldChecksum(WorldState& st) {
    return ComputeWorldChecksum(st);
}

inline void NovaEmitScoreEvent(uint64_t /*worldKey*/,
                               uint32_t ruleId,
                               int32_t tick,
                               int32_t score,
                               int32_t px) {
    ++g_hostEvents.count;
    g_hostEvents.lastRuleId = ruleId;
    g_hostEvents.lastTick = tick;
    g_hostEvents.lastScore = score;
    g_hostEvents.lastPlayerX = px;
}

inline int32_t NovaBudgetSchemaSaltNegative() {
    return 1;
}

class Module_NovaBudgetHost final : public das::Module {
public:
    Module_NovaBudgetHost() : das::Module("nova_budget_host") {
        das::ModuleLibrary lib(this);
        lib.addBuiltInModule();
        addAnnotation(new das::BudgetWorldStateAnnotation(lib));
        das::addExtern<DAS_BIND_FUN(NovaWriteEntity)>(
            *this, lib, "nova_write_entity",
            das::SideEffects::modifyArgument, "NovaWriteEntity");
        das::addExtern<DAS_BIND_FUN(NovaReadEntityField)>(
            *this, lib, "nova_read_entity_field",
            das::SideEffects::none, "NovaReadEntityField");
        das::addExtern<DAS_BIND_FUN(NovaComputeWorldChecksum)>(
            *this, lib, "nova_compute_world_checksum",
            das::SideEffects::none, "NovaComputeWorldChecksum");
        das::addExtern<DAS_BIND_FUN(NovaEmitScoreEvent)>(
            *this, lib, "nova_emit_score_event",
            das::SideEffects::modifyExternal, "NovaEmitScoreEvent");
        if (g_alterModuleSemanticHash) {
            das::addExtern<DAS_BIND_FUN(NovaBudgetSchemaSaltNegative)>(
                *this, lib, "nova_budget_schema_salt_negative",
                das::SideEffects::none, "NovaBudgetSchemaSaltNegative");
        }
    }
};

class SilentTextWriter final : public das::TextWriter {
public:
    void output() override {
        clear();
    }
};

} // namespace nova::budget2d::detail

using Module_NovaBudgetHost = nova::budget2d::detail::Module_NovaBudgetHost;
REGISTER_MODULE(Module_NovaBudgetHost);
