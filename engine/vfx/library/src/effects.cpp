#include <nova/effects.h>

#include "simulation.hpp"
#include <math.h>
#include <new>
#include <stddef.h>
#include <type_traits>

// Keep the C and sequential managed rows identical, including tail padding.
static_assert(std::is_standard_layout_v<NovaFxEmitter> && sizeof(NovaFxEmitter) == 40 && alignof(NovaFxEmitter) == 8);
static_assert(offsetof(NovaFxEmitter, localId) == 0 && offsetof(NovaFxEmitter, textureGuid) == 8 &&
              offsetof(NovaFxEmitter, textureLocalId) == 16 && offsetof(NovaFxEmitter, count) == 24 &&
              offsetof(NovaFxEmitter, lifetimeMs) == 28 && offsetof(NovaFxEmitter, capacity) == 32 &&
              offsetof(NovaFxEmitter, seed) == 36);
static_assert(std::is_standard_layout_v<NovaFxDependency> && sizeof(NovaFxDependency) == 16 &&
              alignof(NovaFxDependency) == 8);
static_assert(offsetof(NovaFxDependency, emitter) == 0 && offsetof(NovaFxDependency, prerequisite) == 8);
static_assert(std::is_standard_layout_v<NovaFxInput> && sizeof(NovaFxInput) == 40 && alignof(NovaFxInput) == 8);
static_assert(offsetof(NovaFxInput, generation) == 0 && offsetof(NovaFxInput, tick) == 8 &&
              offsetof(NovaFxInput, eventId) == 16 && offsetof(NovaFxInput, deltaUs) == 24 &&
              offsetof(NovaFxInput, paused) == 28 && offsetof(NovaFxInput, x) == 32 && offsetof(NovaFxInput, y) == 36);
static_assert(std::is_standard_layout_v<NovaFxReport> && sizeof(NovaFxReport) == 32 && alignof(NovaFxReport) == 8);
static_assert(offsetof(NovaFxReport, generation) == 0 && offsetof(NovaFxReport, tick) == 8 &&
              offsetof(NovaFxReport, clockUs) == 16 && offsetof(NovaFxReport, live) == 24 &&
              offsetof(NovaFxReport, duplicate) == 28);
static_assert(std::is_standard_layout_v<NovaFxState> && sizeof(NovaFxState) == 24 && alignof(NovaFxState) == 8);
static_assert(offsetof(NovaFxState, localId) == 0 && offsetof(NovaFxState, requested) == 8 &&
              offsetof(NovaFxState, accepted) == 12 && offsetof(NovaFxState, dropped) == 16 &&
              offsetof(NovaFxState, live) == 20);
static_assert(std::is_standard_layout_v<NovaFxParticle> && sizeof(NovaFxParticle) == 32 &&
              alignof(NovaFxParticle) == 8);
static_assert(offsetof(NovaFxParticle, localId) == 0 && offsetof(NovaFxParticle, x) == 8 &&
              offsetof(NovaFxParticle, y) == 12 && offsetof(NovaFxParticle, width) == 16 &&
              offsetof(NovaFxParticle, height) == 20 && offsetof(NovaFxParticle, age) == 24 &&
              offsetof(NovaFxParticle, rgba) == 28);

struct NovaFx {
    nova::effects::Simulation* simulation = nullptr;
    uint64_t generation = 0;
    uint64_t tick = 0;
    uint64_t lastEvent = 0;
    uint64_t clockUs = 0;
    uint32_t emitterCount = 0;
    bool paused = false;
};

namespace {
struct Plan {
    NovaFxEmitter ordered[NOVA_FX_MAX_EMITTERS]{};
    uint32_t from[NOVA_FX_MAX_DEPENDENCIES]{};
    uint32_t to[NOVA_FX_MAX_DEPENDENCIES]{};

    uint32_t Validate(const NovaFxEmitter* emitters, uint32_t count, const NovaFxDependency* edges,
                      uint32_t edgeCount) noexcept {
        uint32_t particles = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const NovaFxEmitter& entry = emitters[i];
            if (!entry.localId || !entry.lifetimeMs || !entry.capacity ||
                (!entry.textureGuid && entry.textureLocalId)) {
                return NOVA_FX_INVALID;
            }
            if (entry.capacity > NOVA_FX_MAX_PARTICLES - particles) {
                return NOVA_FX_CAPACITY;
            }
            particles += entry.capacity;
            for (uint32_t j = 0; j < i; ++j) {
                if (entry.localId == emitters[j].localId) {
                    return NOVA_FX_INVALID;
                }
            }
        }

        static_assert(NOVA_FX_MAX_EMITTERS <= 64);
        uint64_t seen[NOVA_FX_MAX_EMITTERS]{};
        for (uint32_t i = 0; i < edgeCount; ++i) {
            uint32_t source = count;
            uint32_t target = count;
            for (uint32_t j = 0; j < count; ++j) {
                if (emitters[j].localId == edges[i].emitter) {
                    source = j;
                }
                if (emitters[j].localId == edges[i].prerequisite) {
                    target = j;
                }
            }
            if (source == count || target == count || (seen[source] & (uint64_t{1} << target))) {
                return NOVA_FX_DEPENDENCY;
            }
            seen[source] |= uint64_t{1} << target;
            from[i] = source;
            to[i] = target;
        }
        return NOVA_FX_OK;
    }

    // The reader also visits roots and each list of prerequisites in source order.
    uint32_t Sort(const NovaFxEmitter* emitters, uint32_t count, uint32_t edgeCount) noexcept {
        struct Visit {
            uint32_t node;
            uint32_t next;
        };
        Visit stack[NOVA_FX_MAX_EMITTERS]{};
        enum class Mark : uint8_t { Unseen, Active, Done };
        Mark marks[NOVA_FX_MAX_EMITTERS]{};
        uint32_t written = 0;
        for (uint32_t root = 0; root < count; ++root) {
            if (marks[root] == Mark::Done) {
                continue;
            }
            marks[root] = Mark::Active;
            stack[0] = {root, 0};
            uint32_t depth = 1;
            while (depth) {
                Visit& current = stack[depth - 1];
                while (current.next < edgeCount && from[current.next] != current.node) {
                    ++current.next;
                }
                if (current.next == edgeCount) {
                    ordered[written++] = emitters[current.node];
                    marks[current.node] = Mark::Done;
                    --depth;
                    continue;
                }
                const uint32_t target = to[current.next++];
                if (marks[target] == Mark::Active) {
                    return NOVA_FX_CYCLE;
                }
                if (marks[target] == Mark::Unseen) {
                    marks[target] = Mark::Active;
                    stack[depth++] = {target, 0};
                }
            }
        }
        return NOVA_FX_OK;
    }
};
} // namespace

uint32_t NovaFxCreate(uint32_t abi, uint64_t generation, const NovaFxEmitter* emitters, uint32_t emitterCount,
                      const NovaFxDependency* dependencies, uint32_t dependencyCount, NovaFx** out) noexcept {
    if (abi != NOVA_FX_ABI) {
        return NOVA_FX_VERSION;
    }
    if (emitterCount > NOVA_FX_MAX_EMITTERS || dependencyCount > NOVA_FX_MAX_DEPENDENCIES) {
        return NOVA_FX_CAPACITY;
    }
    if (!out || !generation || !emitters || !emitterCount || (dependencyCount && !dependencies)) {
        return NOVA_FX_INVALID;
    }

    Plan plan;
    const uint32_t checked = plan.Validate(emitters, emitterCount, dependencies, dependencyCount);
    if (checked != NOVA_FX_OK) {
        return checked;
    }
    const uint32_t order = plan.Sort(emitters, emitterCount, dependencyCount);
    if (order != NOVA_FX_OK) {
        return order;
    }
    NovaFx* fx = new (std::nothrow) NovaFx{};
    if (!fx) {
        return NOVA_FX_FAILED;
    }
    const uint32_t status = nova::effects::CreateSimulation(plan.ordered, emitterCount, &fx->simulation);
    if (status != NOVA_FX_OK) {
        delete fx;
        return status;
    }
    fx->generation = generation;
    fx->emitterCount = emitterCount;
    *out = fx;
    return NOVA_FX_OK;
}

uint32_t NovaFxStep(NovaFx* fx, const NovaFxInput* input, NovaFxReport* report) noexcept {
    if (!fx || !input || !report) {
        return NOVA_FX_INVALID;
    }
    if (input->generation != fx->generation || input->tick <= fx->tick) {
        return NOVA_FX_STALE;
    }
    if (!isfinite(input->x) || !isfinite(input->y) || input->paused > 1 ||
        (input->paused ? input->deltaUs != 0 || input->eventId != 0 : !input->deltaUs || input->deltaUs > 1000000)) {
        return NOVA_FX_INVALID;
    }
    if (fx->clockUs > UINT64_MAX - input->deltaUs) {
        return NOVA_FX_CAPACITY;
    }

    const bool duplicate = input->eventId != 0 && input->eventId <= fx->lastEvent;
    if (!input->paused) {
        const bool emit = input->eventId != 0 && !duplicate;
        const uint32_t status =
            nova::effects::Advance(fx->simulation, input->tick, input->deltaUs, emit, input->x, input->y);
        if (status != NOVA_FX_OK) {
            return status;
        }
        if (emit) {
            fx->lastEvent = input->eventId;
        }
    }
    fx->paused = input->paused != 0;
    fx->clockUs += input->deltaUs;
    fx->tick = input->tick;
    *report = {fx->generation, fx->tick, fx->clockUs, nova::effects::Live(fx->simulation), duplicate ? 1u : 0u};
    return NOVA_FX_OK;
}

uint32_t NovaFxRead(const NovaFx* fx, uint64_t generation, uint64_t tick, NovaFxState* states, uint32_t stateCapacity,
                    NovaFxParticle* particles, uint32_t particleCapacity) noexcept {
    if (!fx) {
        return NOVA_FX_INVALID;
    }
    if (!tick || tick != fx->tick || generation != fx->generation) {
        return NOVA_FX_STALE;
    }
    const uint32_t live = nova::effects::Live(fx->simulation);
    if (stateCapacity < fx->emitterCount || particleCapacity < live) {
        return NOVA_FX_CAPACITY;
    }
    if (!states || (live && !particles)) {
        return NOVA_FX_INVALID;
    }
    nova::effects::Snapshot(fx->simulation, states, particles);
    if (fx->paused) {
        for (uint32_t i = 0; i < fx->emitterCount; ++i) {
            states[i].requested = states[i].accepted = states[i].dropped = 0;
        }
    }
    return NOVA_FX_OK;
}

void NovaFxDestroy(NovaFx* fx) noexcept {
    if (fx) {
        nova::effects::DestroySimulation(fx->simulation);
        delete fx;
    }
}
