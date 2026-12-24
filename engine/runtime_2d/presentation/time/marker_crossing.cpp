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
        outNum = static_cast<uint64_t>(coord) - static_cast<uint64_t>(oldT);
        outDen = static_cast<uint64_t>(newT) - static_cast<uint64_t>(oldT);
    } else {
        outNum = static_cast<uint64_t>(oldT) - static_cast<uint64_t>(coord);
        outDen = static_cast<uint64_t>(oldT) - static_cast<uint64_t>(newT);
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
            : (maxLaps == 0u ? (std::numeric_limits<int64_t>::max() / durationUnits)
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
        for (int64_t k = firstLap;; ++k) {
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
                        int64_t coord = 0;
                        if (CheckedAdd(lapBase, m, coord) && IsCrossing(coord, oldT, newT, true)) {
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
                        int64_t coord = 0;
                        if (CheckedAdd(lapBase, D - spec.localTimeUnits, coord) &&
                            IsCrossing(coord, oldT, newT, true)) {
                            if (!push(coord, k, spec.markerId, MarkerEventKind::Marker)) {
                                return false;
                            }
                        }
                    }
                }
            }

            // 3. Lap end coordinate: lapBase + D (if > INT64_MAX, strictly beyond maxT so not crossed).
            int64_t lapEnd = 0;
            if (CheckedAdd(lapBase, D, lapEnd) && IsCrossing(lapEnd, oldT, newT, true)) {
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
            if (k == lastLap) {
                break;
            }
        }
        return true;
    }

    // Reverse pass: [newTime, oldTime) in descending time order.
    for (int64_t k = lastLap;; --k) {
        int64_t lapBase = 0;
        if (!CheckedMul(k, D, lapBase)) {
            return false;
        }
        const bool isFinalLap = (req.loopMode == LoopMode::OneShot) ||
                                (req.maxLaps > 0u && k == maxValidLap);
        const bool pingPongOdd = (req.loopMode == LoopMode::PingPong) && ((k & 1) != 0);

        // 1. If reversing across lapEnd from above (lap k+1 -> lap k):
        // Symmetric reverse order at (k+1)*D: nextLapStartMarker -> boundary -> prevLapEndMarker.
        int64_t lapEnd = 0;
        if (CheckedAdd(lapBase, D, lapEnd) && IsCrossing(lapEnd, oldT, newT, false)) {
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
                    int64_t coord = 0;
                    if (CheckedAdd(lapBase, spec.localTimeUnits, coord) && IsCrossing(coord, oldT, newT, false)) {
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
                    int64_t coord = 0;
                    if (CheckedAdd(lapBase, D - spec.localTimeUnits, coord) && IsCrossing(coord, oldT, newT, false)) {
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
        if (k == firstLap) {
            break;
        }
    }
    return true;
}

} // namespace

Result<void> EvaluateMarkerCrossings(const MarkerEvalRequest& req, Span<MarkerCrossingEvent> outEvents,
                                     size_t& outCount, size_t& outRequiredCount) noexcept {
    outCount = 0u;
    outRequiredCount = 0u;

    if (!IsValidLoopMode(req.loopMode)) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid loop mode");
    }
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
        if (req.markers.Size() == SIZE_MAX) {
            outRequiredCount = SIZE_MAX;
            return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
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

    // Pass 1: exact O(markers.Size()) count using exact edge laps + closed-form interior full laps.
    // Every strictly interior non-final lap k satisfies:
    //   k >= 1, k < maxValidLap, minT < k*D < (k+1)*D < maxT.
    // Therefore every coordinate in [k*D, (k+1)*D] is guaranteed crossed in both forward and reverse directions.
    int64_t minLap = 0;
    int64_t maxLap = 0;
    if (!DivFloor(minT, req.durationUnits, minLap) || !DivFloor(maxT, req.durationUnits, maxLap)) {
        return Result<void>::Success();
    }
    int64_t fullStart = firstLap;
    if (fullStart < 1) {
        fullStart = 1;
    }
    if (minLap < std::numeric_limits<int64_t>::max() && minLap + 1 > fullStart) {
        fullStart = minLap + 1;
    }
    int64_t fullEnd = -1;
    if (maxValidLap >= 1 && maxLap >= 2) {
        const int64_t upperByValid = maxValidLap - 1;
        const int64_t upperByMaxT = maxLap - 2;
        fullEnd = lastLap;
        if (upperByValid < fullEnd) {
            fullEnd = upperByValid;
        }
        if (upperByMaxT < fullEnd) {
            fullEnd = upperByMaxT;
        }
    }

    uint64_t exactCount64 = 0u;
    if (fullStart <= fullEnd) {
        // Count prefix edge laps [firstLap, fullStart - 1] (at most 2 laps).
        if (firstLap < fullStart) {
            size_t prefixCount = 0u;
            if (!RunPass(req, firstLap, fullStart - 1, maxValidLap, forward, false, {}, prefixCount)) {
                outRequiredCount = SIZE_MAX;
                return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
            }
            exactCount64 = static_cast<uint64_t>(prefixCount);
        }

        // Closed-form exact count over strictly interior non-final laps [fullStart, fullEnd].
        uint64_t startMarkers = 0u;
        uint64_t endMarkers = 0u;
        uint64_t internalMarkers = 0u;
        for (size_t i = 0u; i < req.markers.Size(); ++i) {
            const int64_t m = req.markers[i].localTimeUnits;
            if (m == 0) {
                ++startMarkers;
            } else if (m == req.durationUnits) {
                ++endMarkers;
            } else {
                ++internalMarkers;
            }
        }
        const uint64_t fullLaps = static_cast<uint64_t>(fullEnd - fullStart) + 1u;
        uint64_t interiorEvents = 0u;
        if (req.loopMode == LoopMode::Loop) {
            const uint64_t perLap = static_cast<uint64_t>(req.markers.Size()) + 1u;
            if (!CheckedMulU64(fullLaps, perLap, interiorEvents)) {
                outRequiredCount = SIZE_MAX;
                return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
            }
        } else {
            // PingPong: even laps hit endMarkers (m == D) + PingPongTurn; odd laps hit startMarkers (m == 0) + PingPongTurn.
            uint64_t evenLaps = fullLaps / 2u;
            uint64_t oddLaps = fullLaps / 2u;
            if ((fullLaps & 1u) != 0u) {
                if ((fullStart & 1) == 0) {
                    ++evenLaps;
                } else {
                    ++oddLaps;
                }
            }
            const uint64_t perEven = internalMarkers + endMarkers + 1u;
            const uint64_t perOdd = internalMarkers + startMarkers + 1u;
            uint64_t evenEvents = 0u;
            uint64_t oddEvents = 0u;
            if (!CheckedMulU64(evenLaps, perEven, evenEvents) || !CheckedMulU64(oddLaps, perOdd, oddEvents) ||
                !CheckedAddU64(evenEvents, oddEvents, interiorEvents)) {
                outRequiredCount = SIZE_MAX;
                return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
            }
        }
        if (!CheckedAddU64(exactCount64, interiorEvents, exactCount64)) {
            outRequiredCount = SIZE_MAX;
            return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
        }

        // Count suffix edge laps [fullEnd + 1, lastLap] (at most 2 laps).
        if (fullEnd < lastLap) {
            size_t suffixCount = 0u;
            if (!RunPass(req, fullEnd + 1, lastLap, maxValidLap, forward, false, {}, suffixCount)) {
                outRequiredCount = SIZE_MAX;
                return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
            }
            if (!CheckedAddU64(exactCount64, static_cast<uint64_t>(suffixCount), exactCount64)) {
                outRequiredCount = SIZE_MAX;
                return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
            }
        }
    } else {
        // At most 5 laps total: exact direct count.
        size_t directCount = 0u;
        if (!RunPass(req, firstLap, lastLap, maxValidLap, forward, false, {}, directCount)) {
            outRequiredCount = SIZE_MAX;
            return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
        }
        exactCount64 = static_cast<uint64_t>(directCount);
    }

    if (exactCount64 > static_cast<uint64_t>(SIZE_MAX)) {
        outRequiredCount = SIZE_MAX;
        return MakeTimeError(ErrorCode::Overflow, "marker crossing count overflow");
    }
    const size_t requiredCount = static_cast<size_t>(exactCount64);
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
