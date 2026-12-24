#pragma once

// P05 Marker, Loop Boundary & Ping-Pong Crossing Evaluator (time-events.md §4.1).
// Computes exact crossing counts BEFORE enumerating so huge frame jumps never expand unbounded arrays.
// Strictly STL-free (ADR-0012).

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "time_types.hpp"

namespace nova::presentation::time {

enum class LoopMode : uint8_t {
    OneShot = 0u,
    Loop = 1u,
    PingPong = 2u
};

[[nodiscard]] constexpr bool IsValidLoopMode(LoopMode mode) noexcept {
    return mode == LoopMode::OneShot || mode == LoopMode::Loop || mode == LoopMode::PingPong;
}

enum class MarkerEventKind : uint8_t {
    Marker = 0u,
    LapEndMarker = 1u,
    LapBoundary = 2u,
    LapStartMarker = 3u,
    OneShotComplete = 4u,
    PingPongTurn = 5u
};

[[nodiscard]] constexpr bool IsValidMarkerEventKind(MarkerEventKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(MarkerEventKind::PingPongTurn);
}

struct MarkerSpec {
    uint32_t markerId = 0u;
    int64_t localTimeUnits = 0; // Must be in [0, durationUnits]

    [[nodiscard]] constexpr bool IsWithinDuration(int64_t durationUnits) const noexcept {
        return durationUnits >= 0 && localTimeUnits >= 0 && localTimeUnits <= durationUnits;
    }
};

struct MarkerCrossingEvent {
    int64_t unwrappedTimeUnits = 0;
    int64_t lapIndex = 0;
    uint32_t markerId = 0u;
    MarkerEventKind kind = MarkerEventKind::Marker;
    uint64_t fractionNum = 0u;
    uint64_t fractionDen = 1u;
    bool isReverse = false;

    [[nodiscard]] constexpr bool HasValidFraction() const noexcept {
        return fractionDen > 0u && fractionNum <= fractionDen;
    }
};

struct MarkerEvalRequest {
    int64_t durationUnits = 0;
    LoopMode loopMode = LoopMode::OneShot;
    uint32_t maxLaps = 1u; // For Loop/PingPong: 0 = infinite, > 0 = finite lap count. For OneShot: ignored (1).
    Span<const MarkerSpec> markers{};
    int64_t oldTimeUnits = 0;
    int64_t newTimeUnits = 0;
    bool prewarming = false;
    bool zeroDurationAlreadySettled = false;

    [[nodiscard]] constexpr bool HasValidConfiguration() const noexcept {
        if (durationUnits < 0 || !IsValidLoopMode(loopMode)) {
            return false;
        }
        if (durationUnits == 0 && loopMode != LoopMode::OneShot && maxLaps == 0u) {
            return false;
        }
        return true;
    }
};

// Evaluate marker & loop-boundary crossings over (oldTime, newTime] (forward) or [newTime, oldTime) (reverse).
// - Rejects durationUnits < 0, infinite zero-duration loops, unsorted or out-of-range markers.
// - Prewarm suppresses all external events (outCount = 0, outRequiredCount = 0).
// - Computes exact outRequiredCount BEFORE writing outEvents; if outRequiredCount > outEvents.Size(),
//   returns ErrorCode::OutOfCapacity with outCount = 0 (zero partial writes).
[[nodiscard]] Result<void> EvaluateMarkerCrossings(const MarkerEvalRequest& req,
                                                   Span<MarkerCrossingEvent> outEvents, size_t& outCount,
                                                   size_t& outRequiredCount) noexcept;

// ============================================================================
// ABI, Layout & Value-Type Compile-Time Invariants
// ============================================================================

static_assert(sizeof(LoopMode) == 1u && std::is_same_v<std::underlying_type_t<LoopMode>, uint8_t>,
              "LoopMode ABI width invariant");
static_assert(static_cast<uint8_t>(LoopMode::OneShot) == 0u && static_cast<uint8_t>(LoopMode::Loop) == 1u &&
                  static_cast<uint8_t>(LoopMode::PingPong) == 2u,
              "LoopMode enumerator value invariant");
static_assert(IsValidLoopMode(LoopMode::OneShot) && IsValidLoopMode(LoopMode::Loop) &&
                  IsValidLoopMode(LoopMode::PingPong) && !IsValidLoopMode(static_cast<LoopMode>(3u)),
              "LoopMode validation invariant");

static_assert(sizeof(MarkerEventKind) == 1u && std::is_same_v<std::underlying_type_t<MarkerEventKind>, uint8_t>,
              "MarkerEventKind ABI width invariant");
static_assert(static_cast<uint8_t>(MarkerEventKind::Marker) == 0u &&
                  static_cast<uint8_t>(MarkerEventKind::LapEndMarker) == 1u &&
                  static_cast<uint8_t>(MarkerEventKind::LapBoundary) == 2u &&
                  static_cast<uint8_t>(MarkerEventKind::LapStartMarker) == 3u &&
                  static_cast<uint8_t>(MarkerEventKind::OneShotComplete) == 4u &&
                  static_cast<uint8_t>(MarkerEventKind::PingPongTurn) == 5u,
              "MarkerEventKind enumerator value invariant");
static_assert(IsValidMarkerEventKind(MarkerEventKind::Marker) &&
                  IsValidMarkerEventKind(MarkerEventKind::PingPongTurn) &&
                  !IsValidMarkerEventKind(static_cast<MarkerEventKind>(6u)),
              "MarkerEventKind validation invariant");

static_assert(std::is_trivially_copyable_v<MarkerSpec> && std::is_standard_layout_v<MarkerSpec> &&
                  std::is_aggregate_v<MarkerSpec>,
              "MarkerSpec value-type invariant");
static_assert(sizeof(MarkerSpec) == 16u && alignof(MarkerSpec) == 8u && offsetof(MarkerSpec, markerId) == 0u &&
                  offsetof(MarkerSpec, localTimeUnits) == 8u,
              "MarkerSpec ABI layout invariant");
static_assert(MarkerSpec{1u, 0}.IsWithinDuration(10) && MarkerSpec{1u, 10}.IsWithinDuration(10) &&
                  !MarkerSpec{1u, -1}.IsWithinDuration(10) && !MarkerSpec{1u, 11}.IsWithinDuration(10) &&
                  !MarkerSpec{1u, 0}.IsWithinDuration(-1),
              "MarkerSpec duration bounds invariant");

static_assert(std::is_trivially_copyable_v<MarkerCrossingEvent> && std::is_standard_layout_v<MarkerCrossingEvent> &&
                  std::is_aggregate_v<MarkerCrossingEvent>,
              "MarkerCrossingEvent value-type invariant");
static_assert(sizeof(MarkerCrossingEvent) == 48u && alignof(MarkerCrossingEvent) == 8u &&
                  offsetof(MarkerCrossingEvent, unwrappedTimeUnits) == 0u &&
                  offsetof(MarkerCrossingEvent, lapIndex) == 8u && offsetof(MarkerCrossingEvent, markerId) == 16u &&
                  offsetof(MarkerCrossingEvent, kind) == 20u && offsetof(MarkerCrossingEvent, fractionNum) == 24u &&
                  offsetof(MarkerCrossingEvent, fractionDen) == 32u &&
                  offsetof(MarkerCrossingEvent, isReverse) == 40u,
              "MarkerCrossingEvent ABI layout invariant");
static_assert(MarkerCrossingEvent{}.fractionDen == 1u && MarkerCrossingEvent{}.HasValidFraction() &&
                  !(MarkerCrossingEvent{0, 0, 0u, MarkerEventKind::Marker, 0u, 0u, false}.HasValidFraction()) &&
                  !(MarkerCrossingEvent{0, 0, 0u, MarkerEventKind::Marker, 2u, 1u, false}.HasValidFraction()),
              "MarkerCrossingEvent fraction bounds invariant");

static_assert(std::is_trivially_copyable_v<MarkerEvalRequest> && std::is_standard_layout_v<MarkerEvalRequest> &&
                  std::is_aggregate_v<MarkerEvalRequest>,
              "MarkerEvalRequest value-type invariant");
static_assert(MarkerEvalRequest{}.loopMode == LoopMode::OneShot && MarkerEvalRequest{}.maxLaps == 1u &&
                  MarkerEvalRequest{}.HasValidConfiguration() &&
                  !(MarkerEvalRequest{-1, LoopMode::OneShot, 1u, {}, 0, 0, false, false}.HasValidConfiguration()) &&
                  !(MarkerEvalRequest{0, LoopMode::Loop, 0u, {}, 0, 0, false, false}.HasValidConfiguration()) &&
                  !(MarkerEvalRequest{0, LoopMode::PingPong, 0u, {}, 0, 0, false, false}.HasValidConfiguration()) &&
                  !(MarkerEvalRequest{10, static_cast<LoopMode>(3u), 1u, {}, 0, 0, false, false}
                        .HasValidConfiguration()),
              "MarkerEvalRequest configuration bounds invariant");

} // namespace nova::presentation::time
