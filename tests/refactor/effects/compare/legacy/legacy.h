#ifndef NOVA_TESTS_EFFECTS_COMPARE_LEGACY_H
#define NOVA_TESTS_EFFECTS_COMPARE_LEGACY_H

#include <nova/effects.h>

#if defined(NOVA_FX_LEGACY_BUILD)
#define NOVA_LEGACY_API __declspec(dllexport)
#else
#define NOVA_LEGACY_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#define NOVA_LEGACY_NOEXCEPT noexcept
#else
#define NOVA_LEGACY_NOEXCEPT
#endif

typedef struct NovaLegacy NovaLegacy;

// Test-only CPU baseline for the single-emitter, no-dependency workload.
// Use the Effects ABI v1 input, ownership, status and readback conventions.
// The reported clock tracks supplied microseconds. Particle lifetimes follow
// the original float simulation, including any rounding at the expiry step.
NOVA_LEGACY_API uint32_t __cdecl NovaLegacyCreate(uint32_t abi, uint64_t generation, const NovaFxEmitter* emitters,
                                                  uint32_t emitterCount, const NovaFxDependency* dependencies,
                                                  uint32_t dependencyCount, NovaLegacy** out) NOVA_LEGACY_NOEXCEPT;
NOVA_LEGACY_API uint32_t __cdecl NovaLegacyStep(NovaLegacy* fx, const NovaFxInput* input,
                                                NovaFxReport* report) NOVA_LEGACY_NOEXCEPT;
NOVA_LEGACY_API uint32_t __cdecl NovaLegacyRead(const NovaLegacy* fx, uint64_t generation, uint64_t tick,
                                                NovaFxState* states, uint32_t stateCapacity, NovaFxParticle* particles,
                                                uint32_t particleCapacity) NOVA_LEGACY_NOEXCEPT;
NOVA_LEGACY_API void __cdecl NovaLegacyDestroy(NovaLegacy* fx) NOVA_LEGACY_NOEXCEPT;

#ifdef __cplusplus
}
#endif
#undef NOVA_LEGACY_NOEXCEPT
#undef NOVA_LEGACY_API
#endif // NOVA_TESTS_EFFECTS_COMPARE_LEGACY_H
