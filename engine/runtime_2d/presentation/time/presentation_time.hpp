#pragma once

// P05 Presentation 4-Domain Time & Event Confirmation Queue — Umbrella Header.
// Every included header also compiles standalone and obeys ADR-0012 (zero STL containers/algorithms).

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "time_types.hpp"
#include "clock_domains.hpp"
#include "marker_crossing.hpp"
#include "confirmation_queue.hpp"
#include "presentation_scheduler.hpp"
#include "contract_interop.hpp"

namespace nova::presentation::time {

// ============================================================================
// Umbrella Cross-Header ABI, Timebase & Contract Interop Invariants
// ============================================================================

static_assert(kTimeUnitsPerSecond == INT64_C(1440000000) &&
                  kTimeUnitsPerSecond == kTimeUnitsPerMillisecond * INT64_C(1000) &&
                  kTimeUnitsPerMillisecond == kTimeUnitsPerMicrosecond * INT64_C(1000) &&
                  kTimeUnitsPerSecond == kTimeUnitsPer128thSecond * INT64_C(128) &&
                  kTimeUnitsPerSecond == kTimeUnitsPer120thSecond * INT64_C(120) &&
                  kTimeUnitsPerSecond == kTimeUnitsPer60thSecond * INT64_C(60),
              "P05 exact integer timebase divisibility invariant");
static_assert(kRateZero == 0u && kRateHalf * 2u == kRateOne && kRateOne == kRateScale &&
                  kRateDouble == kRateOne * 2u && kRateOne < kMaxPlaybackRateFixed,
              "P05 Q16.16 fixed-point rate constant invariant");

static_assert(sizeof(ClockDomain) == 1u && std::is_same_v<std::underlying_type_t<ClockDomain>, uint8_t> &&
                  sizeof(PlaybackDirection) == 1u &&
                  std::is_same_v<std::underlying_type_t<PlaybackDirection>, int8_t> && sizeof(QueueId) == 1u &&
                  std::is_same_v<std::underlying_type_t<QueueId>, uint8_t>,
              "P05 core enum ABI width invariant");

static_assert(std::is_trivially_copyable_v<Uint128> && std::is_standard_layout_v<Uint128> && sizeof(Uint128) == 16u &&
                  alignof(Uint128) == 8u,
              "Uint128 ABI layout invariant");
static_assert(std::is_trivially_copyable_v<FactKey> && std::is_standard_layout_v<FactKey> && sizeof(FactKey) == 48u &&
                  alignof(FactKey) == 8u && !FactKey{}.IsValid(),
              "FactKey ABI layout & null-sentinel invariant");
static_assert(std::is_trivially_copyable_v<PlaybackRootId> && std::is_standard_layout_v<PlaybackRootId> &&
                  sizeof(PlaybackRootId) == 32u && alignof(PlaybackRootId) == 8u && !PlaybackRootId{}.IsValid(),
              "PlaybackRootId ABI layout & null-sentinel invariant");
static_assert(std::is_trivially_copyable_v<QueueOverflowDetail> && std::is_standard_layout_v<QueueOverflowDetail> &&
                  std::is_trivially_copyable_v<WorldTimeObservation> &&
                  std::is_standard_layout_v<WorldTimeObservation> &&
                  std::is_trivially_copyable_v<PlaybackRootState> && std::is_standard_layout_v<PlaybackRootState> &&
                  std::is_trivially_copyable_v<SubstepPlan> && std::is_standard_layout_v<SubstepPlan> &&
                  std::is_trivially_copyable_v<TimeTraceRecord> && std::is_standard_layout_v<TimeTraceRecord> &&
                  std::is_trivially_copyable_v<WorldClockConfig> && std::is_standard_layout_v<WorldClockConfig>,
              "P05 value/observation structs must remain trivially copyable and standard layout");
static_assert(std::is_nothrow_default_constructible_v<WorldClockController> &&
                  std::is_nothrow_destructible_v<WorldClockController>,
              "WorldClockController lifetime invariant");

static_assert(FromContractClockDomain(ToContractClockDomain(ClockDomain::FixedUpdate)) == ClockDomain::FixedUpdate &&
                  FromContractClockDomain(ToContractClockDomain(ClockDomain::Presentation)) ==
                      ClockDomain::Presentation &&
                  FromContractClockDomain(ToContractClockDomain(ClockDomain::UiUnscaled)) == ClockDomain::UiUnscaled &&
                  FromContractClockDomain(ToContractClockDomain(ClockDomain::Instance)) == ClockDomain::Instance &&
                  FromContractClockDomain(ToContractClockDomain(ClockDomain::MonotonicWall)) ==
                      ClockDomain::MonotonicWall,
              "P05 <-> P01 ClockDomain roundtrip invariant");
static_assert(FromContractError(ToContractError(ErrorCode::Ok)) == ErrorCode::Ok &&
                  FromContractError(ToContractError(ErrorCode::OutOfCapacity)) == ErrorCode::OutOfCapacity &&
                  FromContractError(ToContractError(ErrorCode::DeviceLost)) == ErrorCode::DeviceLost,
              "P05 <-> P01 ErrorCode roundtrip invariant");
static_assert(FromContractFactKey(ToContractFactKey(FactKey{1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u})) ==
                  FactKey{1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u} &&
                  !ToContractFactKey(FactKey{1u, 2u, 3u, static_cast<uint32_t>(UINT16_MAX) + 1u, 5u, 6u, 7u, 8u, 9u})
                       .IsValid(),
              "P05 <-> P01 FactKey roundtrip & narrowing fail-closed invariant");
static_assert(FromContractPresentationHandle(ToContractPresentationHandle(PlaybackRootId{1u, 2u, 3u, 4u, 5u},
                                                                          contract::ObjectKind::EffectInstance)) ==
                      PlaybackRootId{1u, 2u, 3u, 4u, 5u} &&
                  !ToContractPresentationHandle(
                       PlaybackRootId{1u, 2u, 3u, 4u, static_cast<uint64_t>(UINT32_MAX) + 1u},
                       contract::ObjectKind::EffectInstance)
                       .IsValid(),
              "P05 <-> P01 PresentationHandle roundtrip & narrowing fail-closed invariant");
static_assert(FromContractDeviceAdvanceKey(ToContractDeviceAdvanceKey(
                      DeviceAdvanceKey{1u, DeviceGroupKey{2u, 3u, 4u, 5u, 6u}, 7u, 8u})) ==
                      DeviceAdvanceKey{1u, DeviceGroupKey{2u, 3u, 4u, 5u, 6u}, 7u, 8u} &&
                  !ToContractDeviceAdvanceKey(
                       DeviceAdvanceKey{1u, DeviceGroupKey{2u, 3u, 4u, static_cast<uint64_t>(UINT32_MAX) + 1u, 6u}, 7u,
                                        8u})
                       .IsValid(),
              "P05 <-> P01 DeviceAdvanceKey roundtrip & narrowing fail-closed invariant");

} // namespace nova::presentation::time
