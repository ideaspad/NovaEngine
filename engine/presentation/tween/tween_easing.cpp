#include "tween_easing.hpp"

#include <math.h>

namespace nova::tween {

namespace {

[[nodiscard]] double EaseOutBounce(double x) noexcept {
    constexpr double kN1 = 7.5625;
    constexpr double kD1 = 2.75;
    if (x < 1.0 / kD1) {
        return kN1 * x * x;
    }
    if (x < 2.0 / kD1) {
        const double u = x - 1.5 / kD1;
        return kN1 * u * u + 0.75;
    }
    if (x < 2.5 / kD1) {
        const double u = x - 2.25 / kD1;
        return kN1 * u * u + 0.9375;
    }
    const double u = x - 2.625 / kD1;
    return kN1 * u * u + 0.984375;
}

[[nodiscard]] double EaseInBounce(double x) noexcept {
    return 1.0 - EaseOutBounce(1.0 - x);
}

[[nodiscard]] double EaseInBack(double x) noexcept {
    constexpr double c1 = kEaseBackOvershoot;
    constexpr double c3 = c1 + 1.0;
    return c3 * x * x * x - c1 * x * x;
}

[[nodiscard]] double EaseOutBack(double x) noexcept {
    constexpr double c1 = kEaseBackOvershoot;
    constexpr double c3 = c1 + 1.0;
    const double u = x - 1.0;
    return 1.0 + c3 * u * u * u + c1 * u * u;
}

[[nodiscard]] double EaseInOutBack(double x) noexcept {
    constexpr double c2 = kEaseBackInOutOvershoot;
    if (x < 0.5) {
        const double u = 2.0 * x;
        return 0.5 * (u * u * ((c2 + 1.0) * u - c2));
    }
    const double u = 2.0 * x - 2.0;
    return 0.5 * (u * u * ((c2 + 1.0) * u + c2) + 2.0);
}

[[nodiscard]] double EaseInElastic(double x) noexcept {
    constexpr double c4 = kEaseTwoPi / 3.0;
    return -pow(2.0, 10.0 * x - 10.0) * sin((x * 10.0 - 10.75) * c4);
}

[[nodiscard]] double EaseOutElastic(double x) noexcept {
    constexpr double c4 = kEaseTwoPi / 3.0;
    return pow(2.0, -10.0 * x) * sin((x * 10.0 - 0.75) * c4) + 1.0;
}

[[nodiscard]] double EaseInOutElastic(double x) noexcept {
    constexpr double c5 = kEaseTwoPi / 4.5;
    if (x < 0.5) {
        return -0.5 * (pow(2.0, 20.0 * x - 10.0) * sin((20.0 * x - 11.125) * c5));
    }
    return 0.5 * (pow(2.0, -20.0 * x + 10.0) * sin((20.0 * x - 11.125) * c5)) + 1.0;
}

[[nodiscard]] double EaseInCore(EaseType ease, double x) noexcept {
    switch (ease) {
        case EaseType::InQuad:
            return x * x;
        case EaseType::InCubic:
            return x * x * x;
        case EaseType::InQuart: {
            const double x2 = x * x;
            return x2 * x2;
        }
        case EaseType::InQuint: {
            const double x2 = x * x;
            return x2 * x2 * x;
        }
        case EaseType::InSine:
            return 1.0 - cos(kEaseHalfPi * x);
        case EaseType::InCirc: {
            const double rad = 1.0 - x * x;
            return 1.0 - sqrt(rad > 0.0 ? rad : 0.0);
        }
        case EaseType::InExpo:
            return pow(2.0, 10.0 * (x - 1.0));
        default:
            return x;
    }
}

[[nodiscard]] double Clamp01(double t) noexcept {
    if (!(t > 0.0)) {
        return 0.0;
    }
    if (t >= 1.0) {
        return 1.0;
    }
    return t;
}

} // namespace

bool CustomCurveTable::Validate() const noexcept {
    if (keyCount < 2 || keyCount > kMaxKeys) {
        return false;
    }
    for (uint32_t i = 0; i < keyCount; ++i) {
        if (!IsFiniteFloat(keys[i].time) || !IsFiniteFloat(keys[i].value)) {
            return false;
        }
        if (keys[i].time < 0.0f || keys[i].time > 1.0f) {
            return false;
        }
        if (i > 0 && keys[i].time < keys[i - 1].time) {
            return false;
        }
    }
    // Endpoints must be anchored at 0 and 1.
    if (keys[0].time != 0.0f || keys[keyCount - 1].time != 1.0f) {
        return false;
    }
    return true;
}

double CustomCurveTable::Evaluate(double t) const noexcept {
    if (keyCount == 0) {
        return Clamp01(t);
    }
    const double x = Clamp01(t);
    if (x <= static_cast<double>(keys[0].time)) {
        return static_cast<double>(keys[0].value);
    }
    if (x >= static_cast<double>(keys[keyCount - 1].time)) {
        return static_cast<double>(keys[keyCount - 1].value);
    }
    // Binary search for the rightmost key with time <= x.
    uint32_t lo = 0;
    uint32_t hi = keyCount - 1;
    while (lo + 1 < hi) {
        const uint32_t mid = lo + ((hi - lo) >> 1u);
        if (static_cast<double>(keys[mid].time) <= x) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    const CustomCurveKey& k0 = keys[lo];
    const CustomCurveKey& k1 = keys[lo + 1];
    if (k0.step || k1.time <= k0.time) {
        return static_cast<double>(k0.value);
    }
    const double span = static_cast<double>(k1.time) - static_cast<double>(k0.time);
    const double localT = (x - static_cast<double>(k0.time)) / span;
    return static_cast<double>(k0.value) +
           (static_cast<double>(k1.value) - static_cast<double>(k0.value)) * localT;
}

bool IsValidCubicBezierEase(double x1, double y1, double x2, double y2) noexcept {
    return isfinite(x1) && isfinite(y1) && isfinite(x2) && isfinite(y2) &&
           x1 >= 0.0 && x1 <= 1.0 && x2 >= 0.0 && x2 <= 1.0;
}

Result<double> EvaluateCubicBezierEase(double x1, double y1, double x2, double y2, double t) noexcept {
    if (!IsValidCubicBezierEase(x1, y1, x2, y2)) {
        return MakeTweenError(ErrorCode::InvalidArgument,
                              StringView("invalid cubic-bezier control points: x1/x2 must be in [0,1] and all finite"));
    }
    if (!isfinite(t)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("non-finite t for cubic-bezier ease"));
    }
    if (t <= 0.0) {
        return 0.0;
    }
    if (t >= 1.0) {
        return 1.0;
    }
    if (x1 == y1 && x2 == y2) {
        return t;
    }

    // Horner coefficients for B_x(u) = ((ax * u + bx) * u + cx) * u
    const double cx = 3.0 * x1;
    const double bx = 3.0 * (x2 - x1) - cx;
    const double ax = 1.0 - cx - bx;

    const double cy = 3.0 * y1;
    const double by = 3.0 * (y2 - y1) - cy;
    const double ay = 1.0 - cy - by;

    auto sampleX = [ax, bx, cx](double u) noexcept -> double {
        return ((ax * u + bx) * u + cx) * u;
    };
    auto sampleDerivX = [ax, bx, cx](double u) noexcept -> double {
        return (3.0 * ax * u + 2.0 * bx) * u + cx;
    };
    auto sampleY = [ay, by, cy](double u) noexcept -> double {
        return ((ay * u + by) * u + cy) * u;
    };

    constexpr double kEpsilon = 1e-11;
    constexpr double kMinDerivative = 1e-9;
    constexpr int kMaxNewtonIters = 8;
    constexpr int kMaxBisectIters = 64;

    double lo = 0.0;
    double hi = 1.0;
    double u = t;
    bool converged = false;

    for (int iter = 0; iter < kMaxNewtonIters; ++iter) {
        const double err = sampleX(u) - t;
        if (fabs(err) <= kEpsilon) {
            converged = true;
            break;
        }
        if (err < 0.0) {
            lo = u;
        } else {
            hi = u;
        }
        const double dx = sampleDerivX(u);
        if (fabs(dx) < kMinDerivative) {
            break;
        }
        const double nextU = u - err / dx;
        if (!(nextU > lo && nextU < hi)) {
            break;
        }
        u = nextU;
    }

    if (!converged) {
        for (int iter = 0; iter < kMaxBisectIters; ++iter) {
            u = 0.5 * (lo + hi);
            if (u <= lo || u >= hi) {
                break;
            }
            const double err = sampleX(u) - t;
            if (fabs(err) <= kEpsilon) {
                break;
            }
            if (err < 0.0) {
                lo = u;
            } else {
                hi = u;
            }
        }
    }

    return sampleY(u);
}

Result<double> EvaluateCubicBezierEase(const CubicBezierEaseParams& params, double t) noexcept {
    return EvaluateCubicBezierEase(params.x1, params.y1, params.x2, params.y2, t);
}

double EvaluateEase(EaseType ease, double t, const CustomCurveTable* customCurve) noexcept {
    return EvaluateEase(ease, t, customCurve, nullptr);
}

double EvaluateEase(EaseType ease, double t, const CustomCurveTable* customCurve,
                    const CubicBezierEaseParams* cubicBezier) noexcept {
    const double x = Clamp01(t);
    if (ease == EaseType::CustomCurve) {
        return customCurve != nullptr ? customCurve->Evaluate(x) : x;
    }
    if (ease == EaseType::CubicBezier) {
        if (cubicBezier == nullptr) {
            return x;
        }
        const Result<double> res = EvaluateCubicBezierEase(*cubicBezier, x);
        return res.IsOk() ? res.Value() : x;
    }
    if (ease == EaseType::StepEnd) {
        return x >= 1.0 ? 1.0 : 0.0;
    }
    if (ease == EaseType::StepStart) {
        return x > 0.0 ? 1.0 : 0.0;
    }
    // Exact continuous endpoints guaranteed for all continuous easings.
    if (x <= 0.0) {
        return 0.0;
    }
    if (x >= 1.0) {
        return 1.0;
    }

    switch (ease) {
        case EaseType::Linear:
            return x;
        case EaseType::InQuad:
        case EaseType::InCubic:
        case EaseType::InQuart:
        case EaseType::InQuint:
        case EaseType::InSine:
        case EaseType::InCirc:
        case EaseType::InExpo:
            return EaseInCore(ease, x);
        case EaseType::OutQuad:
            return 1.0 - EaseInCore(EaseType::InQuad, 1.0 - x);
        case EaseType::OutCubic:
            return 1.0 - EaseInCore(EaseType::InCubic, 1.0 - x);
        case EaseType::OutQuart:
            return 1.0 - EaseInCore(EaseType::InQuart, 1.0 - x);
        case EaseType::OutQuint:
            return 1.0 - EaseInCore(EaseType::InQuint, 1.0 - x);
        case EaseType::OutSine:
            return 1.0 - EaseInCore(EaseType::InSine, 1.0 - x);
        case EaseType::OutCirc:
            return 1.0 - EaseInCore(EaseType::InCirc, 1.0 - x);
        case EaseType::OutExpo:
            return 1.0 - EaseInCore(EaseType::InExpo, 1.0 - x);
        case EaseType::InOutQuad:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InQuad, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InQuad, 2.0 * (1.0 - x));
        case EaseType::InOutCubic:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InCubic, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InCubic, 2.0 * (1.0 - x));
        case EaseType::InOutQuart:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InQuart, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InQuart, 2.0 * (1.0 - x));
        case EaseType::InOutQuint:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InQuint, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InQuint, 2.0 * (1.0 - x));
        case EaseType::InOutSine:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InSine, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InSine, 2.0 * (1.0 - x));
        case EaseType::InOutCirc:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InCirc, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InCirc, 2.0 * (1.0 - x));
        case EaseType::InOutExpo:
            return x < 0.5 ? 0.5 * EaseInCore(EaseType::InExpo, 2.0 * x)
                           : 1.0 - 0.5 * EaseInCore(EaseType::InExpo, 2.0 * (1.0 - x));
        case EaseType::InBack:
            return EaseInBack(x);
        case EaseType::OutBack:
            return EaseOutBack(x);
        case EaseType::InOutBack:
            return EaseInOutBack(x);
        case EaseType::InElastic:
            return EaseInElastic(x);
        case EaseType::OutElastic:
            return EaseOutElastic(x);
        case EaseType::InOutElastic:
            return EaseInOutElastic(x);
        case EaseType::InBounce:
            return EaseInBounce(x);
        case EaseType::OutBounce:
            return EaseOutBounce(x);
        case EaseType::InOutBounce:
            return x < 0.5 ? 0.5 * EaseInBounce(2.0 * x) : 0.5 * EaseOutBounce(2.0 * x - 1.0) + 0.5;
        case EaseType::StepEnd:
        case EaseType::StepStart:
        case EaseType::CustomCurve:
        case EaseType::CubicBezier:
            return x;
    }
    return x;
}

float LerpAngleShortestArc(float fromRad, float toRad, double factor) noexcept {
    double delta = fmod(static_cast<double>(toRad) - static_cast<double>(fromRad), kEaseTwoPi);
    // Normalize into (-pi, +pi]; exact half-turn (-pi) tie-breaks positive (+pi).
    if (delta > kEasePi) {
        delta -= kEaseTwoPi;
    } else if (delta <= -kEasePi) {
        delta += kEaseTwoPi;
    }
    return static_cast<float>(static_cast<double>(fromRad) + delta * factor);
}

Vec2 EvaluateQuadraticBezier(Vec2 p0, Vec2 p1, Vec2 p2, double t) noexcept {
    const double u = Clamp01(t);
    const double inv = 1.0 - u;
    const double b0 = inv * inv;
    const double b1 = 2.0 * inv * u;
    const double b2 = u * u;
    return Vec2(static_cast<float>(b0 * p0.x + b1 * p1.x + b2 * p2.x),
                static_cast<float>(b0 * p0.y + b1 * p1.y + b2 * p2.y));
}

Vec2 EvaluateCubicBezier(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, double t) noexcept {
    const double u = Clamp01(t);
    const double inv = 1.0 - u;
    const double inv2 = inv * inv;
    const double u2 = u * u;
    const double b0 = inv2 * inv;
    const double b1 = 3.0 * inv2 * u;
    const double b2 = 3.0 * inv * u2;
    const double b3 = u2 * u;
    return Vec2(static_cast<float>(b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x),
                static_cast<float>(b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y));
}

float EvaluateJumpOffset(float jumpHeight, double t) noexcept {
    const double u = Clamp01(t);
    if (u <= 0.0 || u >= 1.0) {
        return 0.0f;
    }
    return static_cast<float>(4.0 * static_cast<double>(jumpHeight) * u * (1.0 - u));
}

Vec2 EvaluatePunchOffset(Vec2 amplitude, float frequency, double t) noexcept {
    const double u = Clamp01(t);
    if (u <= 0.0 || u >= 1.0 || !IsFiniteFloat(frequency)) {
        return Vec2(0.0f, 0.0f);
    }
    const double decay = 1.0 - u;
    const double wave = sin(kEaseTwoPi * static_cast<double>(frequency) * u) * decay;
    return Vec2(static_cast<float>(static_cast<double>(amplitude.x) * wave),
                static_cast<float>(static_cast<double>(amplitude.y) * wave));
}

Vec2 EvaluateShakeOffset(Vec2 strength, uint32_t vibrato, uint64_t seed, uint32_t cycleIndex, double t) noexcept {
    const double u = Clamp01(t);
    if (u <= 0.0 || u >= 1.0 || vibrato == 0) {
        return Vec2(0.0f, 0.0f);
    }
    const double scaled = u * static_cast<double>(vibrato);
    const uint32_t sampleIdx = static_cast<uint32_t>(scaled);
    const double frac = scaled - static_cast<double>(sampleIdx);

    auto sampleAt = [seed, cycleIndex, vibrato](uint32_t idx) noexcept -> Vec2 {
        if (idx == 0 || idx >= vibrato) {
            return Vec2(0.0f, 0.0f);
        }
        const uint64_t streamKey = (static_cast<uint64_t>(cycleIndex) << 32u) | static_cast<uint64_t>(idx);
        Pcg32 rng(seed, streamKey + 1u);
        const float rx = rng.NextFloat01() * 2.0f - 1.0f;
        const float ry = rng.NextFloat01() * 2.0f - 1.0f;
        return Vec2(rx, ry);
    };

    const Vec2 s0 = sampleAt(sampleIdx);
    const Vec2 s1 = sampleAt(sampleIdx + 1u);
    const double envelope = 1.0 - u;
    const double ix = (static_cast<double>(s0.x) + (static_cast<double>(s1.x) - static_cast<double>(s0.x)) * frac) *
                      envelope;
    const double iy = (static_cast<double>(s0.y) + (static_cast<double>(s1.y) - static_cast<double>(s0.y)) * frac) *
                      envelope;
    return Vec2(static_cast<float>(static_cast<double>(strength.x) * ix),
                static_cast<float>(static_cast<double>(strength.y) * iy));
}

} // namespace nova::tween
