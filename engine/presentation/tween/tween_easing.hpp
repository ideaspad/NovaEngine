#pragma once

#include <stdint.h>
#include <stddef.h>

#include "tween_types.hpp"

namespace nova::tween {

enum class EaseType : uint8_t {
    Linear = 0,
    InQuad,
    OutQuad,
    InOutQuad,
    InCubic,
    OutCubic,
    InOutCubic,
    InQuart,
    OutQuart,
    InOutQuart,
    InQuint,
    OutQuint,
    InOutQuint,
    InSine,
    OutSine,
    InOutSine,
    InCirc,
    OutCirc,
    InOutCirc,
    InExpo,
    OutExpo,
    InOutExpo,
    InBack,
    OutBack,
    InOutBack,
    InElastic,
    OutElastic,
    InOutElastic,
    InBounce,
    OutBounce,
    InOutBounce,
    StepEnd,   // 0 for x < 1, 1 at x == 1
    StepStart, // 0 at x == 0, 1 for x > 0
    CustomCurve,
    CubicBezier,
};

// Frozen reference overshoot/elastic parameters (tween.md §4).
inline constexpr double kEaseBackOvershoot = 1.70158;
inline constexpr double kEaseBackInOutOvershoot = kEaseBackOvershoot * 1.525;
inline constexpr double kEasePi = 3.14159265358979323846;
inline constexpr double kEaseHalfPi = 1.57079632679489661923;
inline constexpr double kEaseTwoPi = 6.28318530717958647692;

// Keyframe in a custom lookup curve table; preserves endpoints and step discontinuities.
struct CustomCurveKey {
    float time = 0.0f;  // Monotonic in [0, 1]
    float value = 0.0f; // Finite
    bool step = false;  // True -> hold left value until next key
};

struct CustomCurveRef {
    uint32_t curveIndex = kInvalidIndex;
    uint32_t version = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return curveIndex != kInvalidIndex && version != 0;
    }
    [[nodiscard]] constexpr bool operator==(const CustomCurveRef&) const noexcept = default;
};

struct CustomCurveTable {
    static constexpr uint32_t kMaxKeys = 64;
    CustomCurveKey keys[kMaxKeys]{};
    uint32_t keyCount = 0;
    uint32_t version = 0;

    [[nodiscard]] bool Validate() const noexcept;
    [[nodiscard]] double Evaluate(double t) const noexcept;
};

// CSS-style cubic-bezier(x1, y1, x2, y2) easing parameters.
// x1 and x2 MUST be finite and within [0, 1]; y1 and y2 MUST be finite (may overshoot [0, 1]).
struct CubicBezierEaseParams {
    double x1 = 0.0;
    double y1 = 0.0;
    double x2 = 1.0;
    double y2 = 1.0;

    [[nodiscard]] bool IsValid() const noexcept {
        return isfinite(x1) && isfinite(y1) && isfinite(x2) && isfinite(y2) &&
               x1 >= 0.0 && x1 <= 1.0 && x2 >= 0.0 && x2 <= 1.0;
    }

    [[nodiscard]] static constexpr CubicBezierEaseParams Linear() noexcept {
        return CubicBezierEaseParams{0.0, 0.0, 1.0, 1.0};
    }
    [[nodiscard]] static constexpr CubicBezierEaseParams Ease() noexcept {
        return CubicBezierEaseParams{0.25, 0.1, 0.25, 1.0};
    }
    [[nodiscard]] static constexpr CubicBezierEaseParams EaseIn() noexcept {
        return CubicBezierEaseParams{0.42, 0.0, 1.0, 1.0};
    }
    [[nodiscard]] static constexpr CubicBezierEaseParams EaseOut() noexcept {
        return CubicBezierEaseParams{0.0, 0.0, 0.58, 1.0};
    }
    [[nodiscard]] static constexpr CubicBezierEaseParams EaseInOut() noexcept {
        return CubicBezierEaseParams{0.42, 0.0, 0.58, 1.0};
    }

    [[nodiscard]] constexpr bool operator==(const CubicBezierEaseParams&) const noexcept = default;
};

// Validates cubic-bezier easing control points (x1, x2 in [0, 1]; all finite).
[[nodiscard]] bool IsValidCubicBezierEase(double x1, double y1, double x2, double y2) noexcept;

// Deterministic cubic-bezier easing evaluator using Newton-Raphson with bisection fallback.
// Fail-closed: rejects invalid control points (x1/x2 outside [0, 1] or NaN/Inf) or non-finite t.
// Clamps finite t <= 0 to 0.0 and t >= 1 to 1.0 exactly.
[[nodiscard]] Result<double> EvaluateCubicBezierEase(double x1, double y1, double x2, double y2, double t) noexcept;
[[nodiscard]] Result<double> EvaluateCubicBezierEase(const CubicBezierEaseParams& params, double t) noexcept;

// Evaluates standard easing curves with exact continuous endpoints f(0) == 0.0 and f(1) == 1.0.
[[nodiscard]] double EvaluateEase(EaseType ease, double t, const CustomCurveTable* customCurve = nullptr) noexcept;
[[nodiscard]] double EvaluateEase(EaseType ease, double t, const CustomCurveTable* customCurve,
                                  const CubicBezierEaseParams* cubicBezier) noexcept;

// Shortest-arc angle interpolation in radians; exact half-turn (pi) tie-breaks positive (+pi).
[[nodiscard]] float LerpAngleShortestArc(float fromRad, float toRad, double factor) noexcept;

// Quadratic and cubic Bezier sampling for 2D paths.
[[nodiscard]] Vec2 EvaluateQuadraticBezier(Vec2 p0, Vec2 p1, Vec2 p2, double t) noexcept;
[[nodiscard]] Vec2 EvaluateCubicBezier(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, double t) noexcept;

// Jump parabolic offset: 4 * jumpHeight * x * (1 - x), exact 0 at endpoints.
[[nodiscard]] float EvaluateJumpOffset(float jumpHeight, double t) noexcept;

// Deterministic endpoint-attenuated Punch offset: zero at t==0 and t==1.
[[nodiscard]] Vec2 EvaluatePunchOffset(Vec2 amplitude, float frequency, double t) noexcept;

// Deterministic endpoint-attenuated Shake offset via Pcg32 keyed by (seed, cycleIndex, discreteSample).
// Direct seeking does not advance any global random stream.
[[nodiscard]] Vec2 EvaluateShakeOffset(Vec2 strength, uint32_t vibrato, uint64_t seed, uint32_t cycleIndex,
                                       double t) noexcept;

} // namespace nova::tween
