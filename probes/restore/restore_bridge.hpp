#pragma once

#if !defined(__cplusplus)
#error "restore_bridge.hpp requires C++ compilation"
#endif

#include "restore_envelope.hpp"

#include <stdint.h>

#ifndef NOVA_RESTORE_EXPORT
#if defined(__EMSCRIPTEN__)
#define NOVA_RESTORE_EXPORT extern "C" __attribute__((used, visibility("default")))
#elif defined(_WIN32)
#define NOVA_RESTORE_EXPORT extern "C" __declspec(dllexport)
#else
#define NOVA_RESTORE_EXPORT extern "C" __attribute__((visibility("default")))
#endif
#endif

namespace nova::restore_probe {

constexpr uint32_t kRestoreBridgeAbiVersion = 1u;

constexpr int32_t kFieldTick = 0;
constexpr int32_t kFieldScore = 1;
constexpr int32_t kFieldX = 2;
constexpr int32_t kFieldY = 3;
constexpr int32_t kFieldActionSeq = 4;
constexpr int32_t kFieldEvents = 5;
constexpr int32_t kReadableFieldCount = 6;

constexpr int32_t kLayoutQueryStructSize = -1;
constexpr int32_t kLayoutQueryStructAlign = -2;
constexpr int32_t kLayoutQueryPointerSize = -3;
constexpr int32_t kLayoutQueryFieldCount = -4;

constexpr int32_t kTimingStageValidate = 0;
constexpr int32_t kTimingStageDeserialize = 1;
constexpr int32_t kTimingStageSimulate = 2;
constexpr int32_t kTimingStageTotal = 3;

} // namespace nova::restore_probe

// Public C ABI shared by both the full-library restore shell (C30) and the
// isolated reader shell (C40). Zero daScript or STL types cross this boundary.
// Single-instance, single-threaded probe contract: all calls are noexcept and
// return explicit error codes on failure.

// Memory helpers for passing binary envelopes across the WASM/JS boundary.
// nova_alloc returns nullptr for sizeBytes == 0 or sizeBytes > kMaxEnvelopeTotalBytes.
// Returned buffer is zero-initialized and owned by the caller until nova_free.
NOVA_RESTORE_EXPORT void* nova_alloc(uint32_t sizeBytes) noexcept;
NOVA_RESTORE_EXPORT void nova_free(void* ptr) noexcept;

// REST-01 / REST-02 / REST-03 program restore entry.
// Validates envelope header, digests, and checksum, deserializes via AstSerializer
// WITHOUT reading any .das source file, simulates, and binds step_host_a / trigger_panic.
// Borrows envelopeBytes[0..totalLength) for the duration of the call only.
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
