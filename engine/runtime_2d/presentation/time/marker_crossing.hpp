#pragma once

// P05 Marker, Loop Boundary & Ping-Pong Crossing Evaluator (time-events.md §4.1).
// Computes exact crossing counts BEFORE enumerating so huge frame jumps never expand unbounded arrays.

#include "time_types.hpp"

namespace nova::presentation::time {

enum class LoopMode : uint8_t {
    OneShot = 0u,
    Loop = 1u,
    PingPong = 2u
};

enum class MarkerEventKind : uint8_t {
    Marker = 0u,
    LapEndMarker = 1u,
    LapBoundary = 2u,
    LapStartMarker = 3u,
    OneShotComplete = 4u,
    PingPongTurn = 5u
};

struct MarkerSpec {
    uint32_t markerId = 0u;
    int64_t localTimeUnits = 0; // Must be in [0, durationUnits]
};

struct MarkerCrossingEvent {
    int64_t unwrappedTimeUnits = 0;
    int64_t lapIndex = 0;
    uint32_t markerId = 0u;
    MarkerEventKind kind = MarkerEventKind::Marker;
    uint64_t fractionNum = 0u;
    uint64_t fractionDen = 1u;
    bool isReverse = false;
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
};

// Evaluate marker & loop-boundary crossings over (oldTime, newTime] (forward) or [newTime, oldTime) (reverse).
// - Rejects durationUnits < 0, infinite zero-duration loops, unsorted or out-of-range markers.
// - Prewarm suppresses all external events (outCount = 0, outRequiredCount = 0).
// - Computes exact outRequiredCount BEFORE writing outEvents; if outRequiredCount > outEvents.Size(),
//   returns ErrorCode::OutOfCapacity with outCount = 0 (zero partial writes).
[[nodiscard]] Result<void> EvaluateMarkerCrossings(const MarkerEvalRequest& req,
                                                   Span<MarkerCrossingEvent> outEvents, size_t& outCount,
                                                   size_t& outRequiredCount) noexcept;

} // namespace nova::presentation::time
