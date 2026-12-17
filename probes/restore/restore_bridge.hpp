#pragma once

#include "restore_envelope.hpp"

#include <stdint.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_RESTORE_EXPORT extern "C" __attribute__((used, visibility("default")))
#elif defined(_WIN32)
#define NOVA_RESTORE_EXPORT extern "C" __declspec(dllexport)
#else
#define NOVA_RESTORE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

// Public C ABI shared by both the full-library restore shell (C30) and the
// isolated reader shell (C40). Zero daScript or STL types cross this boundary.

// Memory helpers for passing binary envelopes across the WASM/JS boundary.
NOVA_RESTORE_EXPORT void* nova_alloc(uint32_t sizeBytes) noexcept;
NOVA_RESTORE_EXPORT void nova_free(void* ptr) noexcept;

// REST-01 / REST-02 / REST-03 program restore entry.
// Validates envelope header, digests, and checksum, deserializes via AstSerializer
// WITHOUT reading any .das source file, simulates, and binds step_host_a / trigger_panic.
// On failure, any previously loaded active program and state remain untouched.
NOVA_RESTORE_EXPORT int32_t nova_restore_load(const uint8_t* envelopeBytes,
                                              uint32_t totalLength,
                                              int32_t allowCrossTarget) noexcept;

// Standard M0 replay C ABI (matches TASK-001-00 / TASK-001-01).
NOVA_RESTORE_EXPORT int32_t nova_reset() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_step(int32_t tick, int32_t clicks) noexcept;
NOVA_RESTORE_EXPORT int32_t nova_read(int32_t field) noexcept;

// Layout, digest, and serializer metadata inspection.
NOVA_RESTORE_EXPORT int32_t nova_layout_info(int32_t query) noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_serializer_version() noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_binding_digest_lo() noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_binding_digest_hi() noexcept;

// Runtime provenance & timing counters (REST-02).
// compiler_entry_count and source_read_count must remain 0 during restore and execution.
NOVA_RESTORE_EXPORT int32_t nova_compiler_entry_count() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_source_read_count() noexcept;
// stage: 0=validate_us, 1=deserialize_us, 2=simulate_us, 3=total_load_us.
NOVA_RESTORE_EXPORT int32_t nova_restore_timing_us(int32_t stage) noexcept;

// Host binding event verification (REST-03).
NOVA_RESTORE_EXPORT int32_t nova_event_count() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_last_event_tick() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_last_event_score() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_last_event_x() noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_last_event_world_lo() noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_last_event_world_hi() noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_last_event_entity_lo() noexcept;
NOVA_RESTORE_EXPORT uint32_t nova_last_event_entity_hi() noexcept;

// Negative & recovery checks.
NOVA_RESTORE_EXPORT int32_t nova_inject_panic() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_test_missing_binding() noexcept;
NOVA_RESTORE_EXPORT int32_t nova_shutdown() noexcept;
