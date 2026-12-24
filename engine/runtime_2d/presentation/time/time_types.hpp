#pragma once

// P05 Presentation Time & Event Confirmation Queue — Core Value Types.
// Strictly STL-free per ADR-0012; depends only on Nova Foundation + C/C++ language primitives.
// Threading: Owner thread owns authoritative clock/queue writes; workers read immutable snapshots.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <limits>
#include <type_traits>
#include <utility>

#include "hash/hash.hpp"
#include "math/integer_math.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::time {

// ============================================================================
// Deterministic Integer Timebase & Fixed-Point Rate Constants
// ============================================================================

// 1,440,000,000 units/second: exact integer division by 60, 120, 128, 144, 240, 256, 1000, 1000000.
// 1 ms = 1,440,000 units; 1 us = 1,440 units; u = 1/128 s = 11,250,000 units; 1/120 s = 12,000,000 units.
// Signed int64_t range holds > 200 years without overflow.
inline constexpr int64_t kTimeUnitsPerSecond = INT64_C(1440000000);
inline constexpr int64_t kTimeUnitsPerMillisecond = INT64_C(1440000);
inline constexpr int64_t kTimeUnitsPerMicrosecond = INT64_C(1440);
inline constexpr int64_t kTimeUnitsPer128thSecond = INT64_C(11250000);
inline constexpr int64_t kTimeUnitsPer120thSecond = INT64_C(12000000);
inline constexpr int64_t kTimeUnitsPer60thSecond = INT64_C(24000000);

// Q16.16 unsigned fixed-point playback rate (1.0 == 65536, 0.5 == 32768, 2.0 == 131072).
inline constexpr uint32_t kRateScale = 65536u;
inline constexpr uint32_t kRateZero = 0u;
inline constexpr uint32_t kRateHalf = 32768u;
inline constexpr uint32_t kRateOne = 65536u;
inline constexpr uint32_t kRateDouble = 131072u;
inline constexpr uint32_t kMaxPlaybackRateFixed = 65536u * 64u; // 64.0x upper bound

// Default bounded capacities per time-events.md §4.2 and particle-runtime.md §1.
inline constexpr size_t kDefaultScriptFactsPerStep = 64u;
inline constexpr size_t kDefaultConfirmedBurstSteps = 4u;
inline constexpr size_t kDefaultConfirmedFactCapacity = kDefaultScriptFactsPerStep * kDefaultConfirmedBurstSteps; // 256
inline constexpr size_t kDefaultConfirmedStepMarkerCapacity = 16u;
inline constexpr size_t kDefaultPayloadCapacityBytes = 32768u;
inline constexpr size_t kDefaultNotificationCapacity = 256u;
inline constexpr size_t kDefaultControlCommandCapacity = 128u;
inline constexpr size_t kDefaultCorrectionWindowTicks = 64u;
inline constexpr size_t kDefaultCorrectionWindowRecordCapacity = 512u;
inline constexpr size_t kDefaultDeviceLedgerCapacity = 128u;
inline constexpr size_t kDefaultDrainTrackerCapacity = 128u;

// ============================================================================
// Four Clock Domains + Diagnostic Wall Clock
// ============================================================================

enum class ClockDomain : uint8_t {
    FixedUpdate = 0u,  // Authoritative simulation fixed tick
    Presentation = 1u, // World visual frame time (paused when world paused or baseline reset)
    UiUnscaled = 2u,   // Unscaled foreground UI time (advances during manual world pause)
    Instance = 3u,     // Playback-root local time (bound to Presentation or UiUnscaled, rate/direction/pause)
    MonotonicWall = 4u // Diagnostic-only monotonic foreground wall clock (never drives playback/gameplay)
};

enum class PlaybackDirection : int8_t {
    Reverse = -1,
    Forward = 1
};

enum class QueueId : uint8_t {
    None = 0u,
    ScriptStaging = 1u,
    ConfirmedFacts = 2u,
    ConfirmedStepMarkers = 3u,
    ConfirmedPayload = 4u,
    PresentationNotifications = 5u,
    NotificationPayload = 6u,
    NextTurnControlCommands = 7u,
    ControlPayload = 8u,
    CorrectionWindow = 9u,
    DeviceLedger = 10u,
    DrainTracker = 11u
};

// ============================================================================
// Checked Capacity & Deterministic Integer Arithmetic Helpers
// ============================================================================

[[nodiscard]] inline Error MakeTimeError(ErrorCode code, StringView message, uint32_t position = 0u) noexcept {
    Error err{};
    err.code = code;
    err.sourceTag = StringView("presentation.time");
    err.message = message;
    err.position = position;
    return err;
}

// Checks required <= capacity - used - otherReserved without unsigned underflow.
[[nodiscard]] constexpr bool CheckQueueCapacity(size_t capacity, size_t used, size_t otherReserved,
                                                size_t required) noexcept {
    if (otherReserved > capacity) {
        return false;
    }
    const size_t remainingAfterReserved = capacity - otherReserved;
    if (used > remainingAfterReserved) {
        return false;
    }
    return required <= (remainingAfterReserved - used);
}

[[nodiscard]] constexpr size_t AvailableQueueCapacity(size_t capacity, size_t used, size_t otherReserved) noexcept {
    if (otherReserved > capacity) {
        return 0u;
    }
    const size_t remainingAfterReserved = capacity - otherReserved;
    if (used >= remainingAfterReserved) {
        return 0u;
    }
    return remainingAfterReserved - used;
}

[[nodiscard]] constexpr bool CheckedAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a == 0u || b == 0u) {
        out = 0u;
        return true;
    }
    if (a > UINT64_MAX / b) {
        return false;
    }
    out = a * b;
    return true;
}

// Multiply two uint64_t values into a 128-bit (hi, lo) pair using portable 32-bit partial products.
struct Uint128 {
    uint64_t hi = 0u;
    uint64_t lo = 0u;

    [[nodiscard]] constexpr bool operator==(const Uint128& other) const noexcept = default;
    [[nodiscard]] constexpr bool operator<(const Uint128& other) const noexcept {
        return hi != other.hi ? hi < other.hi : lo < other.lo;
    }
};

[[nodiscard]] constexpr Uint128 MulU64To128(uint64_t a, uint64_t b) noexcept {
    const uint64_t aLo = a & UINT64_C(0xFFFFFFFF);
    const uint64_t aHi = a >> 32u;
    const uint64_t bLo = b & UINT64_C(0xFFFFFFFF);
    const uint64_t bHi = b >> 32u;

    const uint64_t p0 = aLo * bLo;
    const uint64_t p1 = aLo * bHi;
    const uint64_t p2 = aHi * bLo;
    const uint64_t p3 = aHi * bHi;

    const uint64_t mid = (p0 >> 32u) + (p1 & UINT64_C(0xFFFFFFFF)) + (p2 & UINT64_C(0xFFFFFFFF));
    Uint128 out{};
    out.lo = (p0 & UINT64_C(0xFFFFFFFF)) | (mid << 32u);
    out.hi = p3 + (p1 >> 32u) + (p2 >> 32u) + (mid >> 32u);
    return out;
}

// Exact rational comparison of (numA / denA) vs (numB / denB) for non-negative numerators and positive denominators.
// Returns -1 if A < B, 0 if A == B, +1 if A > B. Zero-denominator is treated as 0/1.
[[nodiscard]] constexpr int CompareFractions(uint64_t numA, uint64_t denA, uint64_t numB, uint64_t denB) noexcept {
    const uint64_t effNumA = denA == 0u ? 0u : numA;
    const uint64_t effDenA = denA == 0u ? 1u : denA;
    const uint64_t effNumB = denB == 0u ? 0u : numB;
    const uint64_t effDenB = denB == 0u ? 1u : denB;
    const Uint128 lhs = MulU64To128(effNumA, effDenB);
    const Uint128 rhs = MulU64To128(effNumB, effDenA);
    if (lhs < rhs) {
        return -1;
    }
    if (rhs < lhs) {
        return 1;
    }
    return 0;
}

// Convert non-negative seconds to exact integer time units with finite & overflow validation.
[[nodiscard]] inline Result<int64_t> SecondsToTimeUnits(double seconds) noexcept {
    if (!isfinite(seconds)) {
        return MakeTimeError(ErrorCode::InvalidArgument, "non-finite seconds");
    }
    if (seconds < 0.0) {
        return MakeTimeError(ErrorCode::InvalidArgument, "negative seconds");
    }
    constexpr double kMaxConvertibleSeconds =
        static_cast<double>(std::numeric_limits<int64_t>::max() / kTimeUnitsPerSecond) - 1.0;
    if (seconds > kMaxConvertibleSeconds) {
        return MakeTimeError(ErrorCode::Overflow, "seconds overflow timebase");
    }
    const double scaled = seconds * static_cast<double>(kTimeUnitsPerSecond);
    const int64_t units = static_cast<int64_t>(scaled + 0.5);
    return Result<int64_t>::Success(units);
}

[[nodiscard]] inline Result<uint32_t> RateFromDouble(double rate) noexcept {
    if (!isfinite(rate)) {
        return MakeTimeError(ErrorCode::InvalidArgument, "non-finite playback rate");
    }
    if (rate < 0.0) {
        return MakeTimeError(ErrorCode::InvalidArgument, "negative playback rate");
    }
    const double scaled = rate * static_cast<double>(kRateScale);
    if (scaled > static_cast<double>(kMaxPlaybackRateFixed)) {
        return MakeTimeError(ErrorCode::Overflow, "playback rate exceeds max");
    }
    return Result<uint32_t>::Success(static_cast<uint32_t>(scaled + 0.5));
}

// Compute floor((deltaUnits * rateFixed + prevRemainder) / kRateScale) with exact 128-bit intermediate,
// int64_t overflow check, and Q16.16 fractional remainder carry so multi-FPS subdivisions accumulate zero drift.
[[nodiscard]] inline Result<int64_t> ScaleDeltaUnitsWithRemainderChecked(int64_t deltaUnits, uint32_t rateFixed,
                                                                         uint32_t prevRemainder,
                                                                         uint32_t& outNewRemainder) noexcept {
    if (deltaUnits < 0 || prevRemainder >= kRateScale) {
        return MakeTimeError(ErrorCode::InvalidArgument, "negative delta units or invalid scale remainder");
    }
    if (deltaUnits == 0 || rateFixed == 0u) {
        outNewRemainder = prevRemainder;
        return Result<int64_t>::Success(0);
    }
    if (rateFixed == kRateOne && prevRemainder == 0u) {
        outNewRemainder = 0u;
        return Result<int64_t>::Success(deltaUnits);
    }
    Uint128 prod = MulU64To128(static_cast<uint64_t>(deltaUnits), static_cast<uint64_t>(rateFixed));
    const uint64_t prevU64 = static_cast<uint64_t>(prevRemainder);
    if (prod.lo > UINT64_MAX - prevU64) {
        if (prod.hi == UINT64_MAX) {
            return MakeTimeError(ErrorCode::Overflow, "scaled delta overflow");
        }
        ++prod.hi;
    }
    prod.lo += prevU64;
    // Divide 128-bit product by 65536 (>> 16) and retain the 16-bit fractional remainder.
    const uint64_t shiftedHi = prod.hi >> 16u;
    if (shiftedHi != 0u) {
        return MakeTimeError(ErrorCode::Overflow, "scaled delta overflow");
    }
    const uint64_t resultU64 = (prod.hi << 48u) | (prod.lo >> 16u);
    if (resultU64 > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        return MakeTimeError(ErrorCode::Overflow, "scaled delta exceeds int64");
    }
    outNewRemainder = static_cast<uint32_t>(prod.lo & UINT64_C(0xFFFF));
    return Result<int64_t>::Success(static_cast<int64_t>(resultU64));
}

// Compute floor((deltaUnits * rateFixed) / kRateScale) with full 128-bit intermediate and int64_t overflow check.
[[nodiscard]] inline Result<int64_t> ScaleDeltaUnitsChecked(int64_t deltaUnits, uint32_t rateFixed) noexcept {
    uint32_t unusedRemainder = 0u;
    return ScaleDeltaUnitsWithRemainderChecked(deltaUnits, rateFixed, 0u, unusedRemainder);
}

[[nodiscard]] constexpr double TimeUnitsToSeconds(int64_t units) noexcept {
    return static_cast<double>(units) / static_cast<double>(kTimeUnitsPerSecond);
}

// ============================================================================
// Identity, FactKey, World Observation & Playback Root Structures
// ============================================================================

// Complete fact identity per particle-runtime.md §2:
// (session, worldKey, tick, phase, producerOrder, sourceKey, ordinal, channel, subIndex).
struct FactKey {
    uint64_t session = 0u;
    uint64_t worldKey = 0u;
    uint64_t tick = 0u;
    uint32_t phase = 0u;
    uint32_t producerOrder = 0u;
    uint64_t sourceKey = 0u; // Non-zero stable source/entity/asset key
    uint32_t ordinal = 0u;
    uint16_t channel = 0u;
    uint16_t subIndex = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return session != 0u && worldKey != 0u && sourceKey != 0u;
    }

    [[nodiscard]] constexpr bool operator==(const FactKey& other) const noexcept = default;

    [[nodiscard]] constexpr int Compare(const FactKey& other) const noexcept {
        if (session != other.session) {
            return session < other.session ? -1 : 1;
        }
        if (worldKey != other.worldKey) {
            return worldKey < other.worldKey ? -1 : 1;
        }
        if (tick != other.tick) {
            return tick < other.tick ? -1 : 1;
        }
        if (phase != other.phase) {
            return phase < other.phase ? -1 : 1;
        }
        if (producerOrder != other.producerOrder) {
            return producerOrder < other.producerOrder ? -1 : 1;
        }
        if (sourceKey != other.sourceKey) {
            return sourceKey < other.sourceKey ? -1 : 1;
        }
        if (ordinal != other.ordinal) {
            return ordinal < other.ordinal ? -1 : 1;
        }
        if (channel != other.channel) {
            return channel < other.channel ? -1 : 1;
        }
        if (subIndex != other.subIndex) {
            return subIndex < other.subIndex ? -1 : 1;
        }
        return 0;
    }

    [[nodiscard]] uint64_t Digest() const noexcept {
        uint64_t h = kFnvOffsetBasis64;
        auto mixU64 = [&h](uint64_t v) noexcept {
            for (uint32_t i = 0u; i < 8u; ++i) {
                h ^= static_cast<uint64_t>((v >> (i * 8u)) & UINT64_C(0xFF));
                h *= kFnvPrime64;
            }
        };
        mixU64(session);
        mixU64(worldKey);
        mixU64(tick);
        mixU64((static_cast<uint64_t>(phase) << 32u) | static_cast<uint64_t>(producerOrder));
        mixU64(sourceKey);
        mixU64((static_cast<uint64_t>(ordinal) << 32u) | (static_cast<uint64_t>(channel) << 16u) |
               static_cast<uint64_t>(subIndex));
        return h;
    }
};

struct QueueOverflowDetail {
    QueueId queueId = QueueId::None;
    size_t requiredCount = 0u;
    size_t availableCount = 0u;
    FactKey firstFailingKey{};
    uint32_t firstFailingOpIndex = 0u; // 1-based when available
};

// World observation value per time-events.md §2.
// presentationUpdateSeq is assigned once per Update turn, independent of frame slots, viewports, or presents.
struct WorldTimeObservation {
    uint64_t session = 0u;
    uint64_t worldKey = 0u;
    uint32_t worldCreationOrder = 0u;
    uint64_t lastCommittedTick = 0u;
    uint64_t lifecycleGeneration = 0u;
    uint64_t presentationUpdateSeq = 0u;
    int64_t fixedStepUnits = kTimeUnitsPer60thSecond;
    int64_t visualDeltaUnits = 0;
    int64_t uiUnscaledDeltaUnits = 0;
    int64_t wallDeltaUnits = 0;
    float interpolationAlpha = 0.0f;
    bool worldPaused = false;
    bool hostBlocked = false;
    bool exactStepMode = false;
    bool baselineResetFrame = false;
    bool isRedrawOnly = false;
    uint64_t droppedOverflowUnits = 0u;
    uint32_t scheduledFixedSteps = 0u;
};

// Playback root identity (generation-checked slot + monotonic play generation).
struct PlaybackRootId {
    uint64_t session = 0u;
    uint64_t worldKey = 0u;
    uint32_t slot = 0u;
    uint32_t slotGeneration = 0u;
    uint64_t playGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return session != 0u && worldKey != 0u && slotGeneration != 0u && playGeneration != 0u;
    }

    [[nodiscard]] constexpr bool operator==(const PlaybackRootId& other) const noexcept = default;
};

// Playback root state per time-events.md §2 & §3.3.
// sourceDomain is locked at creation (Presentation or UiUnscaled); switching requires explicit rebuild.
struct PlaybackRootState {
    PlaybackRootId id{};
    uint32_t stableCreationOrder = 0u;
    ClockDomain sourceDomain = ClockDomain::Presentation;
    uint32_t rateFixed = kRateOne;
    bool localPaused = false;
    PlaybackDirection direction = PlaybackDirection::Forward;
    int64_t substepUnits = kTimeUnitsPer120thSecond; // h > 0
    uint32_t maxSubstepsPerTurn = 4u;                 // M >= 1
    int64_t maxBacklogUnits = 0;                      // 0 = unbounded unless explicitly capped
    int64_t unwrappedTimeUnits = 0;
    int64_t substepRemainderUnits = 0;
    uint64_t completedSubsteps = 0u;
    uint64_t lastConsumedSeq = 0u;
    bool hasConsumedAnySeq = false;
    bool active = true;
    bool prewarming = false;
    bool pendingBoundaryInit = false; // New/restart/seek publishes with zero delta on its boundary turn
    bool silentSeekPending = false;   // Suppresses marker at exact seek coordinate
    uint32_t scaleFractionRemainder = 0u; // Carried Q16.16 remainder in [0, kRateScale - 1]
};

struct SubstepPlan {
    uint64_t updateSeq = 0u;
    int64_t scaledDeltaUnits = 0;
    uint32_t desiredSteps = 0u;
    uint32_t executedSteps = 0u;
    uint64_t firstStep = 0u; // Inclusive when executedSteps > 0
    uint64_t lastStep = 0u;  // Inclusive when executedSteps > 0
    int64_t newRemainderUnits = 0;
    int64_t analyticInterpolationRemainderUnits = 0; // Strictly < h
    bool alreadyConsumed = false;
    bool hasBacklog = false;
    uint32_t newScaleFractionRemainder = 0u; // Next Q16.16 remainder in [0, kRateScale - 1]
};

// Diagnostic trace record per time-events.md §6.3 for P10/P12/P13/P16/P20/P21/P25 cross-layer handoff.
struct TimeTraceRecord {
    uint64_t frameIndex = 0u;
    uint64_t committedTick = 0u;
    uint64_t updateSeq = 0u;
    ClockDomain domain = ClockDomain::Presentation;
    uint32_t slotGeneration = 0u;
    uint64_t playGeneration = 0u;
    int64_t deltaUnits = 0;
    int64_t phaseUnits = 0;
    int64_t remainderUnits = 0;
    uint64_t completedSubsteps = 0u;
    size_t queueHighWater = 0u;
    uint64_t notificationDigest = 0u;
    ErrorCode rejectionCode = ErrorCode::Ok;
    uint64_t deviceEpoch = 0u;
    bool deviceAccepted = false;
    bool deviceRebuilt = false;
};

static_assert(CheckQueueCapacity(256u, 255u, 0u, 1u));
static_assert(CheckQueueCapacity(256u, 0u, 0u, 256u));
static_assert(!CheckQueueCapacity(256u, 0u, 0u, 257u));
static_assert(!CheckQueueCapacity(256u, 200u, 60u, 1u));
static_assert(!CheckQueueCapacity(256u, 1u, 0u, SIZE_MAX));
static_assert(CompareFractions(1u, 2u, 2u, 4u) == 0);
static_assert(CompareFractions(1u, 3u, 1u, 2u) == -1);
static_assert(CompareFractions(3u, 4u, 2u, 3u) == 1);

} // namespace nova::presentation::time
