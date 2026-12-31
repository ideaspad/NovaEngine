#ifndef NOVA_EFFECTS_PUBLIC_EFFECTS_H
#define NOVA_EFFECTS_PUBLIC_EFFECTS_H

#include <stdint.h>

#if defined(_WIN32)
#if defined(NOVA_EFFECTS_BUILD)
#define NOVA_FX_API __declspec(dllexport)
#else
#define NOVA_FX_API __declspec(dllimport)
#endif
#define NOVA_FX_CALL __cdecl
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_FX_API __attribute__((visibility("default")))
#define NOVA_FX_CALL
#else
#define NOVA_FX_API
#define NOVA_FX_CALL
#endif

#ifdef __cplusplus
extern "C" {
#define NOVA_FX_NOEXCEPT noexcept
#else
#define NOVA_FX_NOEXCEPT
#endif

enum {
    NOVA_FX_ABI = 1,
    NOVA_FX_MAX_EMITTERS = 64,
    NOVA_FX_MAX_DEPENDENCIES = 512,
    NOVA_FX_MAX_PARTICLES = 65536,
    NOVA_FX_OK = 0,
    NOVA_FX_INVALID = 1,
    NOVA_FX_CAPACITY = 2,
    NOVA_FX_DEPENDENCY = 3,
    NOVA_FX_CYCLE = 4,
    NOVA_FX_STALE = 5,
    NOVA_FX_FAILED = 6,
    NOVA_FX_VERSION = 7
};

typedef struct NovaFx NovaFx;

// Zero textureGuid denotes an untextured emitter. A nonzero textureLocalId
// selects a slice. V1 drops excess births, never live particles.
typedef struct NovaFxEmitter {
    uint64_t localId;
    uint64_t textureGuid;
    uint64_t textureLocalId;
    uint32_t count;
    uint32_t lifetimeMs;
    uint32_t capacity;
    uint32_t seed;
} NovaFxEmitter;

typedef struct NovaFxDependency {
    uint64_t emitter;
    uint64_t prerequisite;
} NovaFxDependency;

typedef struct NovaFxInput {
    uint64_t generation;
    uint64_t tick;
    uint64_t eventId;
    uint32_t deltaUs;
    uint32_t paused;
    float x;
    float y;
} NovaFxInput;

typedef struct NovaFxReport {
    uint64_t generation;
    uint64_t tick;
    uint64_t clockUs;
    uint32_t live;
    uint32_t duplicate;
} NovaFxReport;

// Per-step counts. Particle rows for each state are contiguous, in state order.
typedef struct NovaFxState {
    uint64_t localId;
    uint32_t requested;
    uint32_t accepted;
    uint32_t dropped;
    uint32_t live;
} NovaFxState;

// Local centre, extent, age in seconds and 0xRRGGBBAA. The row number is
// meaningful only within this snapshot. A view can transform it independently.
typedef struct NovaFxParticle {
    uint64_t localId;
    float x;
    float y;
    float width;
    float height;
    float age;
    uint32_t rgba;
} NovaFxParticle;

// One owner, serialized access. All pointer arguments are borrowed for a call
// and must refer to disjoint storage. Create copies the plan. Provide a fresh
// nonzero generation for each replacement. On failure no output is changed.
// Execution visits prerequisites first, in depth-first declaration order.
NOVA_FX_API uint32_t NOVA_FX_CALL NovaFxCreate(uint32_t abi, uint64_t generation, const NovaFxEmitter* emitters,
                                               uint32_t emitterCount, const NovaFxDependency* dependencies,
                                               uint32_t dependencyCount, NovaFx** out) NOVA_FX_NOEXCEPT;

// One strictly increasing nonzero tick per call. deltaUs is 1..1000000.
// Pause with paused=1, deltaUs=eventId=0. A paused tick leaves the clock unchanged.
// A new nonzero eventId emits once at step end. IDs <= the last accepted ID
// advance time without emitting again. A rejected call consumes no tick or ID.
NOVA_FX_API uint32_t NOVA_FX_CALL NovaFxStep(NovaFx* fx, const NovaFxInput* input,
                                             NovaFxReport* report) NOVA_FX_NOEXCEPT;

// Copy the current published tick into caller-owned storage. Use emitterCount
// states and report.live particle slots. A null particle buffer is valid at zero live.
NOVA_FX_API uint32_t NOVA_FX_CALL NovaFxRead(const NovaFx* fx, uint64_t generation, uint64_t tick, NovaFxState* states,
                                             uint32_t stateCapacity, NovaFxParticle* particles,
                                             uint32_t particleCapacity) NOVA_FX_NOEXCEPT;

// Destroy once after the final call. No other copies of the handle remain valid.
NOVA_FX_API void NOVA_FX_CALL NovaFxDestroy(NovaFx* fx) NOVA_FX_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef NOVA_FX_NOEXCEPT
#undef NOVA_FX_CALL
#undef NOVA_FX_API
#endif // NOVA_EFFECTS_PUBLIC_EFFECTS_H
