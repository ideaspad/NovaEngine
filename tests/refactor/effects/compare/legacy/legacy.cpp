#include "legacy.h"

#include "vfx_system.hpp"

#include <new>

#if defined(NOVA_EFFECTS_BUILD)
#error The legacy comparison must retain the original particle clock
#endif

static_assert(sizeof(NovaFxEmitter) == 40 && sizeof(NovaFxDependency) == 16);
static_assert(sizeof(NovaFxInput) == 40 && sizeof(NovaFxReport) == 32);
static_assert(sizeof(NovaFxState) == 24 && sizeof(NovaFxParticle) == 32);

struct NovaLegacy {
    nova::HeapAllocator heap;
    nova::vfx::VfxSystem system;
    nova::vfx::EffectInstanceHandle handle{};
    NovaFxState state{};
    uint32_t burst = 0;
    uint64_t spawned = 0;
    uint64_t dropped = 0;
    uint64_t generation = 0;
    uint64_t tick = 0;
    uint64_t clockUs = 0;
    uint64_t lastEvent = 0;
};

namespace {
using namespace nova;

[[nodiscard]] uint32_t Failure(ErrorCode error) noexcept {
    switch (error) {
        case ErrorCode::OutOfMemory:
        case ErrorCode::OutOfCapacity:
        case ErrorCode::Overflow:
            return NOVA_FX_CAPACITY;
        case ErrorCode::InvalidArgument:
        case ErrorCode::AlreadyExists:
            return NOVA_FX_INVALID;
        default:
            return NOVA_FX_FAILED;
    }
}

// Match the candidate's seed, stream, initial shape and curves. Leave the
// original attribute mask and float lifetime columns untouched.
[[nodiscard]] vfx::EmitterDesc Describe(const NovaFxEmitter& source) noexcept {
    vfx::EmitterDesc desc{};
    desc.emitterId = source.localId;
    desc.simulation.maxParticles = source.capacity;
    desc.simulation.seed = source.seed;
    desc.simulation.streamId = source.localId;
    desc.lifetimeMin = static_cast<float>(static_cast<double>(source.lifetimeMs) / 1000.0);
    desc.lifetimeMax = desc.lifetimeMin;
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

[[nodiscard]] uint32_t Initialize(NovaLegacy& fx, const NovaFxEmitter& source) noexcept {
    const auto initialized = fx.system.Initialize(fx.heap.Context(), rhi::DeviceCaps{}, 1);
    if (initialized.IsErr()) {
        return Failure(initialized.Code());
    }
    const auto compiled = vfx::CompileEmitter(Describe(source));
    if (compiled.IsErr()) {
        return NOVA_FX_INVALID;
    }
    const auto created = fx.system.SpawnEmitter(compiled.Value(), fx.system.ActiveWorldKey());
    if (created.IsErr()) {
        return Failure(created.Code());
    }
    fx.handle = created.Value();
    fx.state.localId = source.localId;
    fx.burst = source.count;

    // Reserve both command queues and the step mirror without publishing a tick.
    auto ready = fx.system.StageEffectTransform(fx.handle, {});
    if (ready.IsOk()) {
        ready = fx.system.StageEffectBurst(fx.handle, 1);
    }
    fx.system.DiscardPreparedStep();
    if (ready.IsOk()) {
        ready = fx.system.PrepareFixedStep(1, 1.0f);
    }
    fx.system.DiscardPreparedStep();
    return ready.IsOk() ? NOVA_FX_OK : Failure(ready.Code());
}

[[nodiscard]] uint32_t Advance(NovaLegacy& fx, const NovaFxInput& input, bool emit) noexcept {
    auto& system = fx.system;
    if (emit && fx.burst) {
        auto staged = system.StageEffectTransform(fx.handle, {input.x, input.y, 0.0f});
        if (staged.IsOk()) {
            staged = system.StageEffectBurst(fx.handle, fx.burst);
        }
        if (staged.IsErr()) {
            system.DiscardPreparedStep();
            return Failure(staged.Code());
        }
    }
    const auto prepared = system.PrepareFixedStep(input.tick, static_cast<float>(input.deltaUs) / 1000000.0f);
    if (prepared.IsErr() || !system.CommitPreparedStep()) {
        system.DiscardPreparedStep();
        return prepared.IsErr() ? Failure(prepared.Code()) : NOVA_FX_FAILED;
    }

    // One persistent handle. Use the committed counters even when an expired
    // particle is replaced on this step and the live count stays constant.
    const auto& buffer = *system.TryGetParticleBuffer(fx.handle);
    fx.state.requested = emit ? fx.burst : 0;
    fx.state.accepted = static_cast<uint32_t>(buffer.totalSpawned - fx.spawned);
    fx.state.dropped = static_cast<uint32_t>(buffer.droppedSpawns - fx.dropped);
    fx.state.live = buffer.aliveCount;
    fx.spawned = buffer.totalSpawned;
    fx.dropped = buffer.droppedSpawns;
    return NOVA_FX_OK;
}

[[nodiscard]] uint32_t Rgba(uint32_t color) noexcept {
    return (static_cast<uint32_t>(vfx::UnpackR(color)) << 24u) | (static_cast<uint32_t>(vfx::UnpackG(color)) << 16u) |
           (static_cast<uint32_t>(vfx::UnpackB(color)) << 8u) | vfx::UnpackA(color);
}
} // namespace

uint32_t NovaLegacyCreate(uint32_t abi, uint64_t generation, const NovaFxEmitter* emitters, uint32_t emitterCount,
                          const NovaFxDependency* dependencies, uint32_t dependencyCount, NovaLegacy** out) noexcept {
    if (abi != NOVA_FX_ABI) {
        return NOVA_FX_VERSION;
    }
    if (emitterCount > NOVA_FX_MAX_EMITTERS || dependencyCount > NOVA_FX_MAX_DEPENDENCIES) {
        return NOVA_FX_CAPACITY;
    }
    if (!generation || !out || !emitters || emitterCount != 1 || (dependencyCount && !dependencies)) {
        return NOVA_FX_INVALID;
    }
    if (dependencyCount) {
        return NOVA_FX_DEPENDENCY;
    }
    const NovaFxEmitter& source = emitters[0];
    if (!source.localId || !source.capacity || !source.lifetimeMs || (!source.textureGuid && source.textureLocalId)) {
        return NOVA_FX_INVALID;
    }
    if (source.capacity > NOVA_FX_MAX_PARTICLES) {
        return NOVA_FX_CAPACITY;
    }
    NovaLegacy* candidate = new (std::nothrow) NovaLegacy;
    if (!candidate) {
        return NOVA_FX_FAILED;
    }
    const uint32_t status = Initialize(*candidate, source);
    if (status != NOVA_FX_OK) {
        delete candidate;
        return status;
    }
    candidate->generation = generation;
    *out = candidate;
    return NOVA_FX_OK;
}

uint32_t NovaLegacyStep(NovaLegacy* fx, const NovaFxInput* input, NovaFxReport* report) noexcept {
    if (!fx || !input || !report) {
        return NOVA_FX_INVALID;
    }
    if (input->generation != fx->generation || input->tick <= fx->tick) {
        return NOVA_FX_STALE;
    }
    if (!nova::vfx::IsFiniteFloat(input->x) || !nova::vfx::IsFiniteFloat(input->y) || input->paused > 1 ||
        (input->paused ? input->deltaUs != 0 || input->eventId != 0 : !input->deltaUs || input->deltaUs > 1000000)) {
        return NOVA_FX_INVALID;
    }
    if (fx->clockUs > UINT64_MAX - input->deltaUs) {
        return NOVA_FX_CAPACITY;
    }

    const bool duplicate = input->eventId && input->eventId <= fx->lastEvent;
    if (input->paused) {
        fx->state.requested = fx->state.accepted = fx->state.dropped = 0;
    } else {
        const bool emit = input->eventId && !duplicate;
        const uint32_t status = Advance(*fx, *input, emit);
        if (status != NOVA_FX_OK) {
            return status;
        }
        if (emit) {
            fx->lastEvent = input->eventId;
        }
    }
    fx->tick = input->tick;
    fx->clockUs += input->deltaUs;
    *report = {fx->generation, fx->tick, fx->clockUs, fx->state.live, duplicate ? 1u : 0u};
    return NOVA_FX_OK;
}

uint32_t NovaLegacyRead(const NovaLegacy* fx, uint64_t generation, uint64_t tick, NovaFxState* states,
                        uint32_t stateCapacity, NovaFxParticle* particles, uint32_t particleCapacity) noexcept {
    if (!fx) {
        return NOVA_FX_INVALID;
    }
    if (!tick || tick != fx->tick || generation != fx->generation) {
        return NOVA_FX_STALE;
    }
    if (!stateCapacity || particleCapacity < fx->state.live) {
        return NOVA_FX_CAPACITY;
    }
    if (!states || (fx->state.live && !particles)) {
        return NOVA_FX_INVALID;
    }
    const auto& buffer = *fx->system.TryGetParticleBuffer(fx->handle);
    *states = fx->state;
    for (uint32_t i = 0; i < fx->state.live; ++i) {
        const auto pos = buffer.positions[i];
        const auto size = buffer.sizes[i];
        particles[i] = {fx->state.localId, pos.x, pos.y, size.x, size.y, buffer.ages[i], Rgba(buffer.colorsRGBA[i])};
    }
    return NOVA_FX_OK;
}

void NovaLegacyDestroy(NovaLegacy* fx) noexcept {
    delete fx;
}
