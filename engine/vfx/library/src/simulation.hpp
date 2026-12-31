#pragma once

#include <nova/effects.h>

namespace nova::effects {

struct Simulation;

// The owner supplies a validated dependency order. No source pointers are retained.
[[nodiscard]] uint32_t CreateSimulation(const NovaFxEmitter* ordered, uint32_t count, Simulation** out) noexcept;
void DestroySimulation(Simulation* sim) noexcept;

// Only the owner advances the group. A failed attempt leaves the published tick available.
[[nodiscard]] uint32_t Advance(Simulation* sim, uint64_t tick, uint32_t deltaUs, bool emit, float x, float y) noexcept;
[[nodiscard]] uint32_t Live(const Simulation* sim) noexcept;

// Storage is checked by the public entry point: one state per emitter and Live() particle rows.
void Snapshot(const Simulation* sim, NovaFxState* states, NovaFxParticle* particles) noexcept;

} // namespace nova::effects
