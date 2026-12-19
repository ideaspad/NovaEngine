#include "marker_crossing.hpp"

namespace nova::presentation::time {

namespace {

constexpr uint32_t kSyntheticBoundaryMarkerId = UINT32_MAX;

[[nodiscard]] bool IsCrossing(int64_t coord, int64_t oldT, int64_t newT, bool forward) noexcept {
    if (forward) {
        return coord > oldT && coord <= newT;
    }
    return coord >= newT && coord < oldT;
}

void ComputeCrossingFraction(int64_t coord, int64_t oldT, int64_t newT, uint64_t& outNum, uint64_t& outDen) noexcept {
    if (oldT == newT) {
        outNum = 0u;
        outDen = 1u;
        return;
    }
    if (newT > oldT) {
        outNum = static_cast<uint64_t>(coord - oldT);
        outDen = static_cast<uint64_t>(newT - oldT);
    } else {
        outNum = static_cast<uint64_t>(oldT - coord);
        outDen = static_cast<uint64_t>(oldT - newT);
    }
}

[[nodiscard]] Result<void> ValidateMarkers(int64_t durationUnits, Span<const MarkerSpec> markers) noexcept {
    for (size_t i = 0u; i < markers.Size(); ++i) {
        if (markers[i].localTimeUnits < 0 || markers[i].localTimeUnits > durationUnits) {
            return MakeTimeError(ErrorCode::InvalidArgument, "marker local time outside [0, duration]",
                                 static_cast<uint32_t>(i + 1u));
        }
        if (i > 0u && markers[i].localTimeUnits < markers[i - 1u].localTimeUnits) {
            return MakeTimeError(ErrorCode::InvalidArgument, "markers must be sorted ascending",
                                 static_cast<uint32_t>(i + 1u));
        }
    }
    return Result<void>::Success();
}

// Compute effective lap span [firstLap, lastLap] covering [minT, maxT] clamped to valid lap range.
// Returns false if no valid lap overlaps the interval.
[[nodiscard]] bool ComputeLapRange(int64_t durationUnits, LoopMode mode, uint32_t maxLaps, int64_t minT, int64_t maxT,
                                   int64_t& outFirstLap, int64_t& outLastLap, int64_t& outEffectiveMaxLap) noexcept {
    const int64_t maxValidLap =
        (mode == LoopMode::OneShot)
            ? 0
            : (maxLaps == 0u ? (std::numeric_limits<int64_t>::max() / durationUnits - 1)
                             : static_cast<int64_t>(maxLaps) - 1);
    outEffectiveMaxLap = maxValidLap;
    if (maxValidLap < 0 || maxT < 0) {
        return false;
    }
    int64_t firstLap = 0;
    if (!DivFloor(minT, durationUnits, firstLap)) {
        return false;
    }
    int64_t lastLap = 0;
    if (!DivFloor(maxT, durationUnits, lastLap)) {
        return false;
    }
    // Include adjacent boundary lap for exact multiples of D (e.g. coord == (k+1)*D belongs to lap k end).
    if (firstLap > 0) {
        --firstLap;
    }
    if (firstLap < 0) {
        firstLap = 0;
    }
    if (lastLap > maxValidLap) {
        lastLap = maxValidLap;
    }
    if (firstLap > lastLap) {
        return false;
    }
    outFirstLap = firstLap;
    outLastLap = lastLap;
    return true;
}

// Emits (or counts when emit == false) all crossing events in deterministic order.
// Returns false if counting overflows size_t.
[[nodiscard]] bool RunPass(const MarkerEvalRequest& req, int64_t firstLap, int64_t lastLap, int64_t maxValidLap,
                           bool forward, bool emit, Span<MarkerCrossingEvent> outEvents, size_t& ioCount) noexcept {
    const int64_t D = req.durationUnits;
    const int64_t oldT = req.oldTimeUnits;
    const int64_t newT = req.newTimeUnits;

    auto push = [&](int64_t coord, int64_t lap, uint32_t markerId, MarkerEventKind kind) noexcept -> bool {
        if (!emit) {
            if (ioCount == SIZE_MAX) {
                return false;
            }
            ++ioCount;
            return true;
        }
        if (ioCount >= outEvents.Size()) {
            return false;
        }
        MarkerCrossingEvent ev{};
        ev.unwrappedTimeUnits = coord;
        ev.lapIndex = lap;
        ev.markerId = markerId;
        ev.kind = kind;
        ev.isReverse = !forward;
        ComputeCrossingFraction(coord, oldT, newT, ev.fractionNum, ev.fractionDen);
        outEvents[ioCount++] = ev;
        return true;
    };

    if (forward) {
        for (int64_t k = firstLap; k <= lastLap; ++k) {
            int64_t lapBase = 0;
            if (!CheckedMul(k, D, lapBase)) {
                return false;
            }
            const bool isFinalLap = (req.loopMode == LoopMode::OneShot) ||
                                    (req.maxLaps > 0u && k == maxValidLap);

            // 1. Start marker (m == 0) on lap 0 if crossed (for k > 0, lap k start marker is emitted right after
            // lap k-1 boundary below so ordering at k*D is strictly: endMarker -> boundary -> nextLapStartMarker).
            if (k == 0) {
                for (size_t i = 0u; i < req.markers.Size(); ++i) {
                    if (req.markers[i].localTimeUnits == 0 && IsCrossing(lapBase, oldT, newT, true)) {
                        if (!push(lapBase, k, req.markers[i].markerId, MarkerEventKind::LapStartMarker)) {
                            return false;
                        }
                    }
                }
            }

            // 2. Strictly internal markers (0 < m < D) in ascending order.
            // For PingPong odd laps, physical timeline runs D -> 0 so marker at local m occurs at (D - m) within lap k.
            const bool pingPongOdd = (req.loopMode == LoopMode::PingPong) && ((k & 1) != 0);
            if (!pingPongOdd) {
                for (size_t i = 0u; i < req.markers.Size(); ++i) {
                    const int64_t m = req.markers[i].localTimeUnits;
                    if (m > 0 && m < D) {
                        const int64_t coord = lapBase + m;
                        if (IsCrossing(coord, oldT, newT, true)) {
                            if (!push(coord, k, req.markers[i].markerId, MarkerEventKind::Marker)) {
                                return false;
                            }
                        }
                    }
                }
            } else {
                for (size_t i = req.markers.Size(); i > 0u; --i) {
                    const MarkerSpec& spec = req.markers[i - 1u];
                    if (spec.localTimeUnits > 0 && spec.localTimeUnits < D) {
                        const int64_t coord = lapBase + (D - spec.localTimeUnits);
                        if (IsCrossing(coord, oldT, newT, true)) {
                            if (!push(coord, k, spec.markerId, MarkerEventKind::Marker)) {
                                return false;
                            }
                        }
                    }
                }
            }

            // 3. Lap end coordinate: lapBase + D.
            int64_t lapEnd = 0;
            if (!CheckedAdd(lapBase, D, lapEnd)) {
                return false;
            }
            if (IsCrossing(lapEnd, oldT, newT, true)) {
                // 3a. End marker (m == D, or m == 0 on PingPong odd arriving at 0).
                const int64_t arrivingLocal = pingPongOdd ? 0 : D;
                for (size_t i = 0u; i < req.markers.Size(); ++i) {
                    if (req.markers[i].localTimeUnits == arrivingLocal) {
                        if (!push(lapEnd, k, req.markers[i].markerId, MarkerEventKind::LapEndMarker)) {
                            return false;
                        }
                    }
                }
                // 3b. Boundary / completion / PingPong turn (turn belongs strictly to arriving segment).
                if (isFinalLap) {
                    if (!push(lapEnd, k, kSyntheticBoundaryMarkerId, MarkerEventKind::OneShotComplete)) {
                        return false;
                    }
                } else if (req.loopMode == LoopMode::PingPong) {
                    if (!push(lapEnd, k, kSyntheticBoundaryMarkerId, MarkerEventKind::PingPongTurn)) {
                        return false;
                    }
                } else {
                    if (!push(lapEnd, k, kSyntheticBoundaryMarkerId, MarkerEventKind::LapBoundary)) {
                        return false;
                    }
                    // 3c. Next lap start marker (m == 0) immediately after LapBoundary (not emitted on final lap).
                    for (size_t i = 0u; i < req.markers.Size(); ++i) {
                        if (req.markers[i].localTimeUnits == 0) {
                            if (!push(lapEnd, k + 1, req.markers[i].markerId, MarkerEventKind::LapStartMarker)) {
                                return false;
                            }
                        }
                    }
                }
            }
        }
        return true;
    }

    // Reverse pass: [newTime, oldTime) in descending time order.
    for (int64_t k = lastLap; k >= firstLap; --k) {
        int64_t lapBase = 0;
        if (!CheckedMul(k, D, lapBase)) {
            return false;
        }
        int64_t lapEnd = 0;
        if (!CheckedAdd(lapBase, D, lapEnd)) {
            return false;
        }
        const bool isFinalLap = (req.loopMode == LoopMode::OneShot) ||
                                (req.maxLaps > 0u && k == maxValidLap);
        const bool pingPongOdd = (req.loopMode == LoopMode::PingPong) && ((k & 1) != 0);

        // 1. If reversing across lapEnd from above (lap k+1 -> lap k):
        // Symmetric reverse order at (k+1)*D: nextLapStartMarker -> boundary -> prevLapEndMarker.
        if (IsCrossing(lapEnd, oldT, newT, false)) {
            if (!isFinalLap && req.loopMode == LoopMode::Loop) {
                for (size_t i = req.markers.Size(); i > 0u; --i) {
                    if (req.markers[i - 1u].localTimeUnits == 0) {
                        if (!push(lapEnd, k + 1, req.markers[i - 1u].markerId, MarkerEventKind::LapStartMarker)) {
                            return false;
                        }
                    }
                }
                if (!push(lapEnd, k, kSyntheticBoundaryMarkerId, MarkerEventKind::LapBoundary)) {
                    return false;
                }
            } else if (!isFinalLap && req.loopMode == LoopMode::PingPong) {
                if (!push(lapEnd, k, kSyntheticBoundaryMarkerId, MarkerEventKind::PingPongTurn)) {
                    return false;
                }
            }
            const int64_t endLocal = pingPongOdd ? 0 : D;
            for (size_t i = req.markers.Size(); i > 0u; --i) {
                if (req.markers[i - 1u].localTimeUnits == endLocal) {
                    if (!push(lapEnd, k, req.markers[i - 1u].markerId, MarkerEventKind::LapEndMarker)) {
                        return false;
                    }
                }
            }
        }

        // 2. Strictly internal markers (0 < m < D) in descending coordinate order.
        if (!pingPongOdd) {
            for (size_t i = req.markers.Size(); i > 0u; --i) {
                const MarkerSpec& spec = req.markers[i - 1u];
                if (spec.localTimeUnits > 0 && spec.localTimeUnits < D) {
                    const int64_t coord = lapBase + spec.localTimeUnits;
                    if (IsCrossing(coord, oldT, newT, false)) {
                        if (!push(coord, k, spec.markerId, MarkerEventKind::Marker)) {
                            return false;
                        }
                    }
                }
            }
        } else {
            for (size_t i = 0u; i < req.markers.Size(); ++i) {
                const MarkerSpec& spec = req.markers[i];
                if (spec.localTimeUnits > 0 && spec.localTimeUnits < D) {
                    const int64_t coord = lapBase + (D - spec.localTimeUnits);
                    if (IsCrossing(coord, oldT, newT, false)) {
                        if (!push(coord, k, spec.markerId, MarkerEventKind::Marker)) {
                            return false;
                        }
                    }
                }
            }
        }

        // 3. Lap 0 start marker (m == 0) if reached at coord 0.
        if (k == 0 && IsCrossing(0, oldT, newT, false)) {
            for (size_t i = req.markers.Size(); i > 0u; --i) {
                if (req.markers[i - 1u].localTimeUnits == 0) {
                    if (!push(0, 0, req.markers[i - 1u].markerId, MarkerEventKind::LapStartMarker)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

} // namespace

Result<void> EvaluateMarkerCrossings(const MarkerEvalRequest& req, Span<MarkerCrossingEvent> outEvents,
                                     size_t& outCount, size_t& outRequiredCount) noexcept {
    outCount = 0u;
    outRequiredCount = 0u;

    if (req.durationUnits < 0) {
        return MakeTimeError(ErrorCode::InvalidArgument, "negative duration");
    }
    if (req.durationUnits == 0) {
        if (req.loopMode != LoopMode::OneShot && req.maxLaps == 0u) {
            return MakeTimeError(ErrorCode::InvalidArgument, "infinite zero-duration loop is forbidden");
        }
    }
    const Result<void> markerCheck = ValidateMarkers(req.durationUnits, req.markers);
    if (markerCheck.IsErr()) {
        return markerCheck;
    }

    // Prewarm never triggers external callbacks (time-events.md §4.1).
    if (req.prewarming) {
        return Result<void>::Success();
    }

    // Zero-duration one-shot settles once.
    if (req.durationUnits == 0) {
        if (req.zeroDurationAlreadySettled) {
            return Result<void>::Success();
        }
        const size_t required = req.markers.Size() + 1u;
        outRequiredCount = required;
        if (required > outEvents.Size()) {
            return MakeTimeError(ErrorCode::OutOfCapacity, "marker output buffer too small");
        }
        for (size_t i = 0u; i < req.markers.Size(); ++i) {
            MarkerCrossingEvent ev{};
            ev.unwrappedTimeUnits = 0;
            ev.lapIndex = 0;
            ev.markerId = req.markers[i].markerId;
            ev.kind = MarkerEventKind::Marker;
            ev.fractionNum = 0u;
            ev.fractionDen = 1u;
            ev.isReverse = false;
            outEvents[outCount++] = ev;
        }
        MarkerCrossingEvent doneEv{};
        doneEv.unwrappedTimeUnits = 0;
        doneEv.lapIndex = 0;
        doneEv.markerId = kSyntheticBoundaryMarkerId;
        doneEv.kind = MarkerEventKind::OneShotComplete;
        doneEv.fractionNum = 0u;
        doneEv.fractionDen = 1u;
        doneEv.isReverse = false;
        outEvents[outCount++] = doneEv;
        return Result<void>::Success();
    }

    if (req.oldTimeUnits == req.newTimeUnits) {
        return Result<void>::Success();
    }

    const bool forward = req.newTimeUnits > req.oldTimeUnits;
    const int64_t minT = forward ? req.oldTimeUnits : req.newTimeUnits;
    const int64_t maxT = forward ? req.newTimeUnits : req.oldTimeUnits;

    int64_t firstLap = 0;
    int64_t lastLap = 0;
    int64_t maxValidLap = 0;
    if (!ComputeLapRange(req.durationUnits, req.loopMode, req.maxLaps, minT, maxT, firstLap, lastLap, maxValidLap)) {
        return Result<void>::Success();
    }

    // Guard against absurd lap spans by closed-form upper bound before scanning.
    // Max events per lap is at most markers.Size() + 2 (boundary + start/end).
    const uint64_t lapSpan = static_cast<uint64_t>(lastLap - firstLap) + 1u;
    const uint64_t maxPerLap = static_cast<uint64_t>(req.markers.Size()) + 2u;
    uint64_t conservativeMinEvents = 0u;
    // Every strictly interior full lap contributes at least 1 boundary event (plus all internal markers).
    if (lapSpan > 2u) {
        const uint64_t interiorLaps = lapSpan - 2u;
        uint64_t internalMarkers = 0u;
        for (size_t i = 0u; i < req.markers.Size(); ++i) {
            if (req.markers[i].localTimeUnits > 0 && req.markers[i].localTimeUnits < req.durationUnits) {
                ++internalMarkers;
            }
        }
        const uint64_t perFullLapMin = internalMarkers + 1u;
        if (!CheckedMulU64(interiorLaps, perFullLapMin, conservativeMinEvents) ||
            conservativeMinEvents > static_cast<uint64_t>(outEvents.Size())) {
            uint64_t upperEst = 0u;
            if (!CheckedMulU64(lapSpan, maxPerLap, upperEst) || upperEst > SIZE_MAX) {
                outRequiredCount = SIZE_MAX;
            } else {
                outRequiredCount = static_cast<size_t>(upperEst);
            }
            return MakeTimeError(ErrorCode::OutOfCapacity, "marker crossing count exceeds buffer capacity");
        }
    }

    // Pass 1: exact count before emitting any event.
    size_t requiredCount = 0u;
    if (!RunPass(req, firstLap, lastLap, maxValidLap, forward, false, {}, requiredCount)) {
        outRequiredCount = SIZE_MAX;
        return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
    }
    outRequiredCount = requiredCount;
    if (requiredCount > outEvents.Size()) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "marker output buffer too small");
    }

    // Pass 2: emit exact events.
    size_t written = 0u;
    if (!RunPass(req, firstLap, lastLap, maxValidLap, forward, true, outEvents, written)) {
        outCount = 0u;
        return MakeTimeError(ErrorCode::InternalError, "marker emission pass mismatch");
    }
    outCount = written;
    return Result<void>::Success();
}

} // namespace nova::presentation::time
