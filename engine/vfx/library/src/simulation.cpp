#include "simulation.hpp"

#include "engine/vfx/vfx_system.hpp"

#include <new>

namespace nova::effects {

struct Simulation {
    struct Emitter {
        vfx::EffectInstanceHandle handle{};
        uint32_t burst = 0;
        uint64_t spawned = 0;
        uint64_t dropped = 0;
        NovaFxState state{};
    };

    // The allocator must outlive both the current and staged particle columns.
    HeapAllocator heap;
    vfx::VfxSystem system;
    Emitter emitters[NOVA_FX_MAX_EMITTERS]{};
    uint32_t count = 0;
    uint32_t live = 0;
};

namespace {

[[nodiscard]] uint32_t Failure(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::OutOfCapacity:
        case ErrorCode::OutOfMemory:
        case ErrorCode::Overflow:
            return NOVA_FX_CAPACITY;
        case ErrorCode::InvalidArgument:
        case ErrorCode::AlreadyExists:
            return NOVA_FX_INVALID;
        default:
            return NOVA_FX_FAILED;
    }
}

[[nodiscard]] vfx::EmitterDesc Describe(const NovaFxEmitter& source) noexcept {
    vfx::EmitterDesc desc{};
    desc.emitterId = source.localId;
    desc.simulation.maxParticles = source.capacity;
    desc.simulation.seed = source.seed;
    desc.simulation.streamId = source.localId;
    desc.lifetimeMin = static_cast<float>(static_cast<double>(source.lifetimeMs) / 1000.0);
    desc.lifetimeMax = desc.lifetimeMin;

    // Private Effects particles reserve Custom0 for two integer clocks. Each
    // pair is (whole seconds, remaining microseconds), exact even at UINT32_MAX ms.
    desc.attributeMask |= vfx::Attr_Custom0;
    desc.initialCustom0 = {0.0f, 0.0f, static_cast<float>(source.lifetimeMs / 1000u),
                           static_cast<float>((source.lifetimeMs % 1000u) * 1000u)};

    // VfxStyle defaults. A zero-radius circle samples a direction without offsetting the anchor.
    desc.initShape.kind = vfx::InitShapeKind::Circle;
    desc.radialSpeedMin = 100.0f;
    desc.radialSpeedMax = 100.0f;
    desc.sizeOverLife.keyCount = 2;
    desc.sizeOverLife.keys[0] = {0.0f, {8.0f, 8.0f}};
    desc.sizeOverLife.keys[1] = {1.0f, {0.0f, 0.0f}};
    desc.alphaOverLife.keyCount = 2;
    desc.alphaOverLife.keys[0] = {0.0f, 1.0f};
    desc.alphaOverLife.keys[1] = {1.0f, 0.0f};
    return desc;
}

[[nodiscard]] uint32_t Initialize(Simulation& sim, const NovaFxEmitter* ordered, uint32_t count) noexcept {
    const Result<void> initialized = sim.system.Initialize(sim.heap.Context(), rhi::DeviceCaps{}, count);
    if (initialized.IsErr()) {
        return Failure(initialized.Code());
    }
    uint32_t capacity = 0;
    for (uint32_t index = 0; index < count; ++index) {
        const NovaFxEmitter& source = ordered[index];
        if (source.capacity > NOVA_FX_MAX_PARTICLES - capacity) {
            return NOVA_FX_CAPACITY;
        }
        capacity += source.capacity;
        const Result<vfx::CompiledEmitter> compiled = vfx::CompileEmitter(Describe(source));
        if (compiled.IsErr()) {
            return NOVA_FX_INVALID;
        }
        const Result<vfx::EffectInstanceHandle> created =
            sim.system.SpawnEmitter(compiled.Value(), sim.system.ActiveWorldKey());
        if (created.IsErr()) {
            return Failure(created.Code());
        }
        Simulation::Emitter& emitter = sim.emitters[index];
        emitter.handle = created.Value();
        emitter.state.localId = source.localId;
        emitter.burst = source.count;
    }
    sim.count = count;

    // VfxSystem reserves each command queue for the full slot count on first use.
    // Discard the commands before warming the staging mirror. The trial produces no births.
    const vfx::EffectInstanceHandle first = sim.emitters[0].handle;
    Result<void> prepared = sim.system.StageEffectTransform(first, {});
    if (prepared.IsOk()) {
        prepared = sim.system.StageEffectBurst(first, 1);
    }
    sim.system.DiscardPreparedStep();
    if (prepared.IsOk()) {
        prepared = sim.system.PrepareFixedStep(1, 1.0f);
    }
    sim.system.DiscardPreparedStep();
    return prepared.IsOk() ? NOVA_FX_OK : Failure(prepared.Code());
}

// These persistent handles are never replaced or retired during the group's lifetime.
[[nodiscard]] const vfx::ParticleBufferSoA& Buffer(const Simulation& sim, const Simulation::Emitter& emitter) noexcept {
    return *sim.system.TryGetParticleBuffer(emitter.handle);
}

[[nodiscard]] uint32_t PublicColor(uint32_t color) noexcept {
    return (static_cast<uint32_t>(vfx::UnpackR(color)) << 24u) | (static_cast<uint32_t>(vfx::UnpackG(color)) << 16u) |
           (static_cast<uint32_t>(vfx::UnpackB(color)) << 8u) | vfx::UnpackA(color);
}

} // namespace

uint32_t CreateSimulation(const NovaFxEmitter* ordered, uint32_t count, Simulation** out) noexcept {
    if (ordered == nullptr || out == nullptr || count == 0 || count > NOVA_FX_MAX_EMITTERS) {
        return NOVA_FX_INVALID;
    }
    Simulation* candidate = new (std::nothrow) Simulation;
    if (candidate == nullptr) {
        return NOVA_FX_CAPACITY;
    }
    const uint32_t result = Initialize(*candidate, ordered, count);
    if (result != NOVA_FX_OK) {
        delete candidate;
        return result;
    }
    *out = candidate;
    return NOVA_FX_OK;
}

void DestroySimulation(Simulation* sim) noexcept {
    delete sim;
}

uint32_t Advance(Simulation* sim, uint64_t tick, uint32_t deltaUs, bool emit, float x, float y) noexcept {
    if (sim == nullptr || deltaUs == 0 || deltaUs > 1000000 || !vfx::IsFiniteFloat(x) || !vfx::IsFiniteFloat(y)) {
        return NOVA_FX_INVALID;
    }
    vfx::VfxSystem& system = sim->system;
    if (emit) {
        for (uint32_t index = 0; index < sim->count; ++index) {
            const Simulation::Emitter& emitter = sim->emitters[index];
            if (emitter.burst == 0) {
                continue;
            }
            Result<void> staged = system.StageEffectTransform(emitter.handle, {x, y, 0.0f});
            if (staged.IsOk()) {
                staged = system.StageEffectBurst(emitter.handle, emitter.burst);
            }
            if (staged.IsErr()) {
                system.DiscardPreparedStep();
                return Failure(staged.Code());
            }
        }
    }
    const Result<void> prepared = system.PrepareFixedStep(tick, static_cast<float>(deltaUs) / 1000000.0f);
    if (prepared.IsErr() || !system.CommitPreparedStep()) {
        system.DiscardPreparedStep();
        return prepared.IsErr() ? Failure(prepared.Code()) : NOVA_FX_FAILED;
    }

    // Derive births and drops from the committed counters, even when a death
    // and a replacement occur on the same tick and the live count stays fixed.
    sim->live = 0;
    for (uint32_t index = 0; index < sim->count; ++index) {
        Simulation::Emitter& emitter = sim->emitters[index];
        const vfx::ParticleBufferSoA& buffer = Buffer(*sim, emitter);
        NovaFxState& state = emitter.state;
        state.requested = emit ? emitter.burst : 0;
        state.accepted = static_cast<uint32_t>(buffer.totalSpawned - emitter.spawned);
        state.dropped = static_cast<uint32_t>(buffer.droppedSpawns - emitter.dropped);
        state.live = buffer.aliveCount;
        emitter.spawned = buffer.totalSpawned;
        emitter.dropped = buffer.droppedSpawns;
        sim->live += state.live;
    }
    return NOVA_FX_OK;
}

uint32_t Live(const Simulation* sim) noexcept {
    return sim->live;
}

void Snapshot(const Simulation* sim, NovaFxState* states, NovaFxParticle* particles) noexcept {
    uint32_t row = 0;
    for (uint32_t index = 0; index < sim->count; ++index) {
        const Simulation::Emitter& emitter = sim->emitters[index];
        states[index] = emitter.state;
        const vfx::ParticleBufferSoA& buffer = Buffer(*sim, emitter);
        for (uint32_t particle = 0; particle < buffer.aliveCount; ++particle) {
            const vfx::Vec3 position = buffer.positions[particle];
            const Vec2 size = buffer.sizes[particle];
            particles[row++] = {emitter.state.localId,
                                position.x,
                                position.y,
                                size.x,
                                size.y,
                                buffer.ages[particle],
                                PublicColor(buffer.colorsRGBA[particle])};
        }
    }
}

} // namespace nova::effects
