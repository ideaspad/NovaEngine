#pragma once

#include <stdint.h>
#include <stddef.h>
#include <limits>
#include <math.h>

#include <foundation.hpp>

namespace nova::tween {

// Time is stored in bounded signed 64-bit nanoseconds (1 ms = 1,000,000 ns).
using TimeNs = int64_t;

inline constexpr TimeNs kNsPerMillisecond = INT64_C(1000000);
inline constexpr TimeNs kNsPerSecond = INT64_C(1000000000);
// Maximum representable single duration (~100 years in ns) leaving safe headroom.
inline constexpr TimeNs kMaxDurationNs = INT64_C(3153600000) * kNsPerSecond;
// Fixed-point speed scale: 1.0x == 1,000,000.
inline constexpr uint64_t kSpeedScale = UINT64_C(1000000);
inline constexpr uint64_t kMaxSpeedFixed = UINT64_C(1000000000000); // 1,000,000x
inline constexpr uint32_t kMaxGeneration = UINT32_C(0x00FFFFFF);
inline constexpr uint32_t kInvalidIndex = UINT32_MAX;
inline constexpr uint32_t kMaxBoundedRepeatCount = UINT32_C(1000000);

[[nodiscard]] constexpr TimeNs MillisecondsToNs(int64_t ms) noexcept {
    return ms * kNsPerMillisecond;
}

[[nodiscard]] inline bool CheckedMillisecondsToNs(int64_t ms, TimeNs& outNs) noexcept {
    if (ms < 0) {
        return false;
    }
    TimeNs result = 0;
    if (!CheckedMul(ms, kNsPerMillisecond, result) || result > kMaxDurationNs) {
        return false;
    }
    outNs = result;
    return true;
}

[[nodiscard]] inline bool CheckedSecondsToNs(double seconds, TimeNs& outNs) noexcept {
    if (!isfinite(seconds) || seconds < 0.0) {
        return false;
    }
    const double scaled = seconds * static_cast<double>(kNsPerSecond);
    if (!isfinite(scaled) || scaled > static_cast<double>(kMaxDurationNs)) {
        return false;
    }
    const TimeNs rounded = static_cast<TimeNs>(scaled + 0.5);
    if (rounded < 0 || rounded > kMaxDurationNs) {
        return false;
    }
    outNs = rounded;
    return true;
}

[[nodiscard]] inline bool CheckedSpeedToFixed(double speed, uint64_t& outFixed) noexcept {
    if (!isfinite(speed) || speed < 0.0) {
        return false;
    }
    const double scaled = speed * static_cast<double>(kSpeedScale);
    if (!isfinite(scaled) || scaled > static_cast<double>(kMaxSpeedFixed)) {
        return false;
    }
    outFixed = static_cast<uint64_t>(scaled + 0.5);
    return true;
}

// Portable checked (a * b + addRem) / divisor and remainder without 128-bit compiler extensions.
// Returns false if divisor == 0 or quotient overflows uint64_t.
[[nodiscard]] inline bool CheckedMulAddDivU64(uint64_t a, uint64_t b, uint64_t addRem, uint64_t divisor,
                                              uint64_t& outQuotient, uint64_t& outRemainder) noexcept {
    if (divisor == 0) {
        return false;
    }
    // 64x64 -> 128-bit product (hi, lo) via 32-bit limbs.
    const uint64_t aLo = a & UINT64_C(0xFFFFFFFF);
    const uint64_t aHi = a >> 32;
    const uint64_t bLo = b & UINT64_C(0xFFFFFFFF);
    const uint64_t bHi = b >> 32;

    const uint64_t p0 = aLo * bLo;
    const uint64_t p1 = aLo * bHi;
    const uint64_t p2 = aHi * bLo;
    const uint64_t p3 = aHi * bHi;

    const uint64_t mid = (p0 >> 32) + (p1 & UINT64_C(0xFFFFFFFF)) + (p2 & UINT64_C(0xFFFFFFFF));
    uint64_t lo = (p0 & UINT64_C(0xFFFFFFFF)) | (mid << 32);
    uint64_t hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);

    const uint64_t loSum = lo + addRem;
    if (loSum < lo) {
        if (hi == UINT64_MAX) {
            return false;
        }
        ++hi;
    }
    lo = loSum;

    // Quotient fits in uint64_t iff hi < divisor.
    if (hi >= divisor) {
        return false;
    }

    // Binary long division of 128-bit (hi, lo) by 64-bit divisor.
    uint64_t rem = hi;
    uint64_t quot = 0;
    for (int bit = 63; bit >= 0; --bit) {
        const bool carryOut = (rem >> 63) != 0;
        rem = (rem << 1) | ((lo >> static_cast<unsigned>(bit)) & UINT64_C(1));
        if (carryOut || rem >= divisor) {
            rem -= divisor;
            quot |= (UINT64_C(1) << static_cast<unsigned>(bit));
        }
    }
    outQuotient = quot;
    outRemainder = rem;
    return true;
}

// Compare fractions aNum/aDen vs bNum/bDen using exact 128-bit cross multiplication.
// Precondition: aDen > 0, bDen > 0. Returns -1, 0, or +1.
[[nodiscard]] inline int CompareFractionU64(uint64_t aNum, uint64_t aDen, uint64_t bNum, uint64_t bDen) noexcept {
    auto mul128 = [](uint64_t x, uint64_t y, uint64_t& hi, uint64_t& lo) noexcept {
        const uint64_t xLo = x & UINT64_C(0xFFFFFFFF);
        const uint64_t xHi = x >> 32;
        const uint64_t yLo = y & UINT64_C(0xFFFFFFFF);
        const uint64_t yHi = y >> 32;
        const uint64_t p0 = xLo * yLo;
        const uint64_t p1 = xLo * yHi;
        const uint64_t p2 = xHi * yLo;
        const uint64_t p3 = xHi * yHi;
        const uint64_t mid = (p0 >> 32) + (p1 & UINT64_C(0xFFFFFFFF)) + (p2 & UINT64_C(0xFFFFFFFF));
        lo = (p0 & UINT64_C(0xFFFFFFFF)) | (mid << 32);
        hi = p3 + (p1 >> 32) + (p2 >> 32) + (mid >> 32);
    };
    uint64_t lhsHi = 0;
    uint64_t lhsLo = 0;
    uint64_t rhsHi = 0;
    uint64_t rhsLo = 0;
    mul128(aNum, bDen, lhsHi, lhsLo);
    mul128(bNum, aDen, rhsHi, rhsLo);
    if (lhsHi != rhsHi) {
        return lhsHi < rhsHi ? -1 : 1;
    }
    if (lhsLo != rhsLo) {
        return lhsLo < rhsLo ? -1 : 1;
    }
    return 0;
}

// Aligned with P05 presentation time domains.
enum class TimeDomain : uint8_t {
    WorldVisual = 0, // visualDt (halted while world is paused)
    UiUnscaled = 1,  // uiUnscaledDt (continues while world is paused)
};

// Frame clock input aligned with P05 WorldTimeObservation / FrameTimeView.
// P05 time units are 1,440,000,000 units/s; exact conversion to ns is (units * 25) / 36.
inline constexpr int64_t kP05TimeUnitsPerSecond = INT64_C(1440000000);

[[nodiscard]] inline bool CheckedP05TimeUnitsToNs(int64_t p05Units, TimeNs& outNs) noexcept {
    if (p05Units < 0) {
        return false;
    }
    uint64_t quot = 0;
    uint64_t rem = 0;
    if (!CheckedMulAddDivU64(static_cast<uint64_t>(p05Units), UINT64_C(25), 0u, UINT64_C(36), quot, rem) ||
        quot > static_cast<uint64_t>(kMaxDurationNs)) {
        return false;
    }
    outNs = static_cast<TimeNs>(quot);
    return true;
}

struct StepClock {
    uint64_t sessionId = 1;
    uint64_t worldKey = 1;
    uint64_t updateSequence = 0;
    TimeNs visualDtNs = 0;
    TimeNs uiUnscaledDtNs = 0;
    bool worldPaused = false;
    bool uiPaused = false;
    bool isRedrawOnly = false;

    // Convenience adapter accepting P05 WorldTimeObservation integer time units directly.
    [[nodiscard]] static bool FromP05Observation(uint64_t session, uint64_t world, uint64_t presentationUpdateSeq,
                                                 int64_t visualDeltaUnits, int64_t uiUnscaledDeltaUnits,
                                                 bool manualWorldPaused, bool hostBlocked, bool redrawOnly,
                                                 StepClock& outClock) noexcept {
        TimeNs visNs = 0;
        TimeNs uiNs = 0;
        if (!CheckedP05TimeUnitsToNs(visualDeltaUnits, visNs) ||
            !CheckedP05TimeUnitsToNs(uiUnscaledDeltaUnits, uiNs)) {
            return false;
        }
        outClock.sessionId = session;
        outClock.worldKey = world;
        outClock.updateSequence = presentationUpdateSeq;
        outClock.visualDtNs = visNs;
        outClock.uiUnscaledDtNs = uiNs;
        outClock.worldPaused = manualWorldPaused || hostBlocked;
        outClock.uiPaused = hostBlocked;
        outClock.isRedrawOnly = redrawOnly;
        return true;
    }
};

enum class PropertyValueType : uint8_t {
    Scalar = 0,
    Vec2 = 1,
    ColorLinear = 2,
    Vec4 = 3,
};

enum class PropertyFlags : uint16_t {
    None = 0,
    Clamped01 = 1u << 0u,
    RotationShortestArc = 1u << 1u,
    RotationCumulative = 1u << 2u,
    MaterialParam = 1u << 3u,
};

[[nodiscard]] constexpr uint16_t ToFlagBits(PropertyFlags f) noexcept {
    return static_cast<uint16_t>(f);
}

[[nodiscard]] constexpr uint8_t FullChannelMaskForType(PropertyValueType type) noexcept {
    switch (type) {
        case PropertyValueType::Scalar:
            return 0x1u;
        case PropertyValueType::Vec2:
            return 0x3u;
        case PropertyValueType::ColorLinear:
        case PropertyValueType::Vec4:
            return 0xFu;
    }
    return 0u;
}

[[nodiscard]] constexpr uint8_t ChannelCountForType(PropertyValueType type) noexcept {
    switch (type) {
        case PropertyValueType::Scalar:
            return 1u;
        case PropertyValueType::Vec2:
            return 2u;
        case PropertyValueType::ColorLinear:
        case PropertyValueType::Vec4:
            return 4u;
    }
    return 0u;
}

struct PropertyValue {
    float c[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static constexpr PropertyValue Scalar(float x) noexcept {
        return PropertyValue{{x, 0.0f, 0.0f, 0.0f}};
    }
    [[nodiscard]] static constexpr PropertyValue Vec2Val(float x, float y) noexcept {
        return PropertyValue{{x, y, 0.0f, 0.0f}};
    }
    [[nodiscard]] static constexpr PropertyValue Vec2Val(Vec2 v) noexcept {
        return PropertyValue{{v.x, v.y, 0.0f, 0.0f}};
    }
    [[nodiscard]] static constexpr PropertyValue ColorLinear(float r, float g, float b, float a) noexcept {
        return PropertyValue{{r, g, b, a}};
    }
    [[nodiscard]] static constexpr PropertyValue Vec4Val(float x, float y, float z, float w) noexcept {
        return PropertyValue{{x, y, z, w}};
    }

    [[nodiscard]] constexpr bool IsFiniteMask(uint8_t mask) const noexcept {
        for (uint8_t i = 0; i < 4; ++i) {
            if (((mask >> i) & 1u) != 0u && !IsFiniteFloat(c[i])) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] constexpr bool operator==(const PropertyValue&) const noexcept = default;
};

// Weak target identity + stable component key + lease generation (aligned with P04).
struct TargetKey {
    uint64_t entityHandleRaw = 0;
    uint64_t componentStableKey = 0;
    uint64_t leaseGeneration = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return entityHandleRaw != 0 && leaseGeneration != 0;
    }
    [[nodiscard]] constexpr bool operator==(const TargetKey&) const noexcept = default;
};

struct PropertyBindingKey {
    TargetKey target{};
    uint32_t fieldId = 0;
    uint32_t layoutGeneration = 0;
    uint8_t channelMask = 0x1u;
    PropertyValueType valueType = PropertyValueType::Scalar;
    uint16_t flags = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        const uint8_t fullMask = FullChannelMaskForType(valueType);
        return target.IsValid() && channelMask != 0u && (channelMask & static_cast<uint8_t>(~fullMask)) == 0u;
    }
    [[nodiscard]] constexpr bool operator==(const PropertyBindingKey&) const noexcept = default;
};

// Generation-checked value handle carrying full session, worldKey, slot, generation, and playGeneration.
struct TweenHandle {
    uint64_t sessionId = 0;
    uint64_t worldKey = 0;
    uint32_t slot = 0;
    uint32_t generation = 0;
    uint32_t playGeneration = 0;
    uint32_t reserved = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return sessionId != 0 && worldKey != 0 && generation != 0 && playGeneration != 0;
    }
    [[nodiscard]] constexpr bool operator==(const TweenHandle&) const noexcept = default;
};
static_assert(sizeof(TweenHandle) == 32);

struct RequestTicket {
    uint64_t sessionId = 0;
    uint64_t worldKey = 0;
    uint64_t requestId = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return sessionId != 0 && worldKey != 0 && requestId != 0;
    }
    [[nodiscard]] constexpr bool operator==(const RequestTicket&) const noexcept = default;
};
static_assert(sizeof(RequestTicket) == 24);

enum class LoopMode : uint8_t {
    Once = 0,
    Restart = 1,
    Yoyo = 2,        // Single-segment only: swap endpoints on odd laps, keep f(u)
    Rewind = 3,      // Time reversal on odd laps: sample at (D - localTime)
    Incremental = 4, // Single-segment linear only: a + (b - a) * (lap + f(u))
};

// Explicit bounded repeat / infinite loop / ping-pong (yoyo) configuration.
struct RepeatConfig {
    LoopMode mode = LoopMode::Once;
    uint32_t repeatCount = 1; // Bounded cycle count when infinite == false (1..kMaxBoundedRepeatCount)
    bool infinite = false;    // Explicit infinite loop flag (maps to internal repeatCount == 0)

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        if (infinite) {
            return mode != LoopMode::Once && mode != LoopMode::Incremental;
        }
        if (repeatCount == 0u || repeatCount > kMaxBoundedRepeatCount) {
            return false;
        }
        if (mode == LoopMode::Once) {
            return repeatCount == 1u;
        }
        return true;
    }

    [[nodiscard]] constexpr uint32_t EffectiveRepeatCount() const noexcept {
        return infinite ? 0u : repeatCount;
    }

    [[nodiscard]] static constexpr RepeatConfig Once() noexcept {
        return RepeatConfig{LoopMode::Once, 1u, false};
    }
    [[nodiscard]] static constexpr RepeatConfig Loop(uint32_t count) noexcept {
        return RepeatConfig{LoopMode::Restart, count, false};
    }
    [[nodiscard]] static constexpr RepeatConfig LoopInfinite() noexcept {
        return RepeatConfig{LoopMode::Restart, 0u, true};
    }
    [[nodiscard]] static constexpr RepeatConfig PingPong(uint32_t count) noexcept {
        return RepeatConfig{LoopMode::Rewind, count, false};
    }
    [[nodiscard]] static constexpr RepeatConfig PingPongInfinite() noexcept {
        return RepeatConfig{LoopMode::Rewind, 0u, true};
    }
    [[nodiscard]] static constexpr RepeatConfig Yoyo(uint32_t count) noexcept {
        return RepeatConfig{LoopMode::Yoyo, count, false};
    }
    [[nodiscard]] static constexpr RepeatConfig YoyoInfinite() noexcept {
        return RepeatConfig{LoopMode::Yoyo, 0u, true};
    }

    [[nodiscard]] constexpr bool operator==(const RepeatConfig&) const noexcept = default;
};

enum class ConflictPolicy : uint8_t {
    Reject = 0,   // Default: active absolute occupancy returns AlreadyExists
    Replace = 1,  // Atomic: preflight new allocation, capture base excl. additive, stop overlapping old roots
    Additive = 2, // Summed in stable createOrder; exit removes only own contribution
};

enum class PlaybackDirection : uint8_t {
    Forward = 0,
    Reverse = 1,
};

enum class TweenState : uint8_t {
    Invalid = 0,
    Active = 1,
    Paused = 2,
    Completed = 3,
    Stopped = 4,
    Canceled = 5,
};

enum class ResolveStatus : uint8_t {
    NotFound = 0,
    Pending = 1,
    Succeeded = 2,
    Failed = 3,
};

struct ResolveResult {
    ResolveStatus status = ResolveStatus::NotFound;
    TweenHandle handle{};
    Error error{};
};

struct TweenInspectInfo {
    TweenHandle handle{};
    TimeDomain domain = TimeDomain::WorldVisual;
    TweenState state = TweenState::Invalid;
    PlaybackDirection direction = PlaybackDirection::Forward;
    LoopMode loopMode = LoopMode::Once;
    ConflictPolicy conflictPolicy = ConflictPolicy::Reject;
    uint32_t playGeneration = 0;
    uint32_t lapIndex = 0;
    uint32_t repeatCount = 1; // 0 == infinite
    TimeNs localTimeNs = 0;
    TimeNs totalTimeNs = 0;
    TimeNs singleDurationNs = 0;
    TimeNs totalDurationNs = 0; // 0 when infinite
    uint64_t speedFixed = kSpeedScale;
    uint64_t lastUpdateSequence = 0;
    uint64_t scopeId = 0;

    [[nodiscard]] constexpr bool IsInfinite() const noexcept { return repeatCount == 0u; }
};

enum class NotificationKind : uint8_t {
    OnStart = 0,
    OnMarker = 1,
    OnLapComplete = 2,
    OnComplete = 3,
};

struct NotificationEvent {
    TweenHandle handle{};
    TargetKey target{};
    uint64_t scopeId = 0;
    uint64_t updateSequence = 0;
    uint64_t callbackTag = 0;
    uint64_t createOrder = 0;
    uint64_t crossFractionNum = 0;
    uint64_t crossFractionDen = 1;
    uint32_t lapIndex = 0;
    uint32_t segmentIndex = 0;
    uint32_t localEventIndex = 0;
    TimeDomain domain = TimeDomain::WorldVisual;
    NotificationKind kind = NotificationKind::OnComplete;
    PlaybackDirection direction = PlaybackDirection::Forward;
};

struct PropertyWriteItem {
    PropertyBindingKey binding{};
    PropertyValue value{};        // Final composed (and clamped if applicable) value
    PropertyValue absoluteBase{}; // Absolute base value excluding additive offsets
    uint32_t rootSlot = 0;
    uint32_t rootGeneration = 0;
    bool writesAbsolute = true;   // False for pure additive writes
};

// Execution-plane typed property bridge (injected by Runtime2D/P23 or tests).
class IPropertyBridge {
public:
    virtual ~IPropertyBridge() = default;

    // Validates target lease & property layout generation.
    // Return ErrorCode::Ok, ErrorCode::StaleLease, or ErrorCode::VersionMismatch.
    [[nodiscard]] virtual ErrorCode ValidateTarget(const PropertyBindingKey& binding) const noexcept = 0;

    // Reads current absolute base value (excluding additive offsets).
    [[nodiscard]] virtual ErrorCode ReadAbsolute(const PropertyBindingKey& binding,
                                                 PropertyValue& outValue) const noexcept = 0;

    // Applies a contiguous batch of evaluated property values.
    [[nodiscard]] virtual ErrorCode ApplyWrites(Span<const PropertyWriteItem> writes) noexcept = 0;

    // Clears retained override on channels with no active writer.
    [[nodiscard]] virtual ErrorCode ClearOverride(const PropertyBindingKey& binding) noexcept {
        (void)binding;
        return ErrorCode::Ok;
    }
};

// Delayed notification receiver invoked on owner thread after atomic publish.
class INotificationSink {
public:
    virtual ~INotificationSink() = default;
    [[nodiscard]] virtual ErrorCode OnTweenNotification(const NotificationEvent& event) noexcept = 0;
};

struct StepReport {
    Error error{};
    TweenHandle firstFailedRoot{};
    uint32_t requiredCapacity = 0;
    uint32_t evaluatedRoots = 0;
    uint32_t writtenProperties = 0;
    uint32_t emittedNotifications = 0;
    uint32_t deliveredNotifications = 0;
    uint32_t droppedNotifications = 0;
    uint32_t retiredRoots = 0;
    bool skippedDuplicateSequence = false;
    Error firstCallbackError{};
    uint32_t deliveredBeforeCallbackError = 0;
};

struct TweenEngineConfig {
    uint64_t sessionId = 1;
    uint64_t worldKey = 1;
    uint32_t maxRoots = 1024;
    uint32_t maxSegments = 4096;
    uint32_t maxBindings = 4096;
    uint32_t maxEventsPerPlan = 256;
    uint32_t maxNotificationsPerStep = 2048;
    uint32_t maxWritesPerStep = 4096;
    uint32_t maxCommandsPerQueue = 2048;
    uint32_t maxRequestReceipts = 4096;
    uint32_t maxCustomCurves = 64;
    uint32_t maxSubsequenceDepth = 16;
    uint32_t maxInvalidatedTargets = 1024;
};

struct TweenPoolStats {
    uint32_t liveRoots = 0;
    uint32_t maxRoots = 0;
    uint32_t exhaustedSlots = 0;
    uint32_t liveSegments = 0;
    uint32_t maxSegments = 0;
    uint32_t liveBindings = 0;
    uint32_t maxBindings = 0;
    uint32_t activeAdditiveEntries = 0;
    uint32_t pendingCommands = 0;
    uint64_t totalSubmitted = 0;
    uint64_t totalRejected = 0;
    uint64_t totalCompleted = 0;
    uint64_t totalDroppedNotifications = 0;
};

[[nodiscard]] inline Error MakeTweenError(ErrorCode code, StringView message, uint32_t position = 0) noexcept {
    return Error{code, StringView("Tween"), message, position};
}

} // namespace nova::tween
