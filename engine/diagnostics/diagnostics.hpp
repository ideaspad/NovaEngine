#pragma once

// Nova Diagnostics umbrella header (TASK-005-09, DIAG-01..06).
// Every included header also compiles standalone with ONLY Foundation.

#include <type_traits>

#include "diag_profile.hpp"
#include "memory_pressure.hpp"
#include "debug_draw.hpp"
#include "telemetry.hpp"
#include "log_crash.hpp"

namespace nova::diag {

static_assert(NOVA_DIAG_IS_DEBUG + NOVA_DIAG_IS_DEVELOPMENT + NOVA_DIAG_IS_SHIPPING == 1,
              "Exactly one diagnostics build profile must be active");
#if NOVA_DIAG_IS_SHIPPING
static_assert(CurrentBuildProfile() == BuildProfile::Shipping, "Shipping profile mismatch");
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 0, "Shipping builds must compile out DebugDraw");
static_assert(NOVA_DIAG_ENABLE_HEAVY_TRACE == 0, "Shipping builds must compile out heavy trace");
#elif NOVA_DIAG_IS_DEBUG
static_assert(CurrentBuildProfile() == BuildProfile::Debug, "Debug profile mismatch");
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 1 && NOVA_DIAG_ENABLE_HEAVY_TRACE == 1);
#else
static_assert(CurrentBuildProfile() == BuildProfile::Development, "Development profile mismatch");
static_assert(NOVA_DIAG_ENABLE_DEBUG_DRAW == 1 && NOVA_DIAG_ENABLE_HEAVY_TRACE == 1);
#endif

static_assert(sizeof(BuildProfile) == 1u && sizeof(MetricState) == 1u && sizeof(UnavailableReason) == 1u &&
                  sizeof(AssertTier) == 1u && sizeof(AssertAction) == 1u && sizeof(MemoryTag) == 1u &&
                  sizeof(PressureLevel) == 1u && sizeof(LogLevel) == 1u,
              "Diagnostics enum ABI width invariant");
static_assert(std::is_trivially_copyable_v<ColorRGBA8> && sizeof(ColorRGBA8) == 4u && alignof(ColorRGBA8) == 1u,
              "ColorRGBA8 ABI layout invariant");
static_assert(std::is_trivially_copyable_v<SessionIdParts> && sizeof(SessionIdParts) == 8u,
              "SessionIdParts ABI layout invariant");
static_assert(std::is_trivially_copyable_v<MetricValue> && std::is_trivially_copyable_v<MemoryTagStats> &&
                  std::is_trivially_copyable_v<MemoryGlobalSummary> && std::is_trivially_copyable_v<RedactionStats> &&
                  std::is_trivially_copyable_v<LogRecord>,
              "Diagnostics wire/snapshot structs must remain trivially copyable");
static_assert(!std::is_copy_constructible_v<StructuredLogger> && !std::is_copy_assignable_v<StructuredLogger>,
              "StructuredLogger must be non-copyable");
static_assert(IsGpuEstimateTag(MemoryTag::RHI_GPU_Est) && !IsGpuEstimateTag(MemoryTag::Core),
              "GPU estimate tag separation invariant");
static_assert(!MetricValue::Unavailable(UnavailableReason::NoSamples).IsAvailable() &&
                  MetricValue::Available(1.0).IsAvailable(),
              "MetricValue availability invariant");
static_assert(!IsValidSessionId(0u) && IsValidSessionId(1u) &&
                  CombineSessionId64(SplitSessionId64(UINT64_C(0x1122334455667788)).low,
                                     SplitSessionId64(UINT64_C(0x1122334455667788)).high) ==
                      UINT64_C(0x1122334455667788),
              "SessionId64 split/combine lossless roundtrip invariant");

} // namespace nova::diag
