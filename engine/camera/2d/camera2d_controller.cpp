#include "camera2d_controller.hpp"

#include <cmath>
#include <cstdint>

namespace nova::camera {

namespace {

constexpr const char* kControllerSource = "Camera2D.Controller";

[[nodiscard]] inline bool IsFiniteFloat(float value) noexcept { return std::isfinite(value); }
[[nodiscard]] inline bool IsFiniteVec2(Vec2 v) noexcept { return IsFiniteFloat(v.x) && IsFiniteFloat(v.y); }

[[nodiscard]] inline constexpr float MaxFloat(float a, float b) noexcept { return a > b ? a : b; }
[[nodiscard]] inline constexpr float ClampFloat(float value, float lo, float hi) noexcept {
    return value < lo ? lo : (value > hi ? hi : value);
}

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kControllerSource), StringView(message), 0};
}

// Computes signed excess displacement outside a soft deadzone on a single axis.
// Inside [-halfSize, +halfSize]: returns 0.
// Outside: smoothly ramps from 0 to full excess across `softness` without
// exceeding the actual excess distance (monotone, no overshoot).
[[nodiscard]] inline float ComputeDeadzoneExcess(float delta, float halfSize, float softness) noexcept {
    const float absDelta = AbsFloat(delta);
    if (absDelta <= halfSize) {
        return 0.0f;
    }
    const float sign = delta >= 0.0f ? 1.0f : -1.0f;
    const float over = absDelta - halfSize;
    if (!(softness > 0.0f) || over >= softness) {
        return sign * over;
    }
    const float t = over / softness;
    return sign * (over * t);
}

[[nodiscard]] inline float ExpAlpha(float dtSeconds, float tauSeconds) noexcept {
    if (tauSeconds <= 0.0f) {
        return 1.0f;
    }
    if (dtSeconds <= 0.0f) {
        return 0.0f;
    }
    return ClampFloat(1.0f - std::exp(-dtSeconds / tauSeconds), 0.0f, 1.0f);
}

} // namespace

Result<void> ValidateFollow2DConfig(const Follow2DConfig& config) noexcept {
    if (!IsFiniteFloat(config.dampingTauSeconds) || !IsFiniteVec2(config.deadzoneHalfSize) ||
        !IsFiniteFloat(config.deadzoneSoftness) || !IsFiniteFloat(config.lookaheadTime) ||
        !IsFiniteFloat(config.maxLookaheadDistance) || !IsFiniteFloat(config.lookaheadTauSeconds)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "follow config contains non-finite values"));
    }
    if (config.deadzoneHalfSize.x < 0.0f || config.deadzoneHalfSize.y < 0.0f || config.deadzoneSoftness < 0.0f ||
        config.lookaheadTime < 0.0f || config.maxLookaheadDistance < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "follow config distances/times must be >= 0"));
    }
    return Result<void>::Success();
}

Result<void> ValidateShake2DConfig(const Shake2DConfig& config) noexcept {
    if (!IsFiniteFloat(config.maxOffsetX) || !IsFiniteFloat(config.maxOffsetY) ||
        !IsFiniteFloat(config.maxRotationRadians) || !IsFiniteFloat(config.traumaDecayPerSecond) ||
        !IsFiniteFloat(config.frequencyHz)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "shake config contains non-finite values"));
    }
    if (config.maxOffsetX < 0.0f || config.maxOffsetY < 0.0f || config.maxRotationRadians < 0.0f ||
        config.traumaDecayPerSecond < 0.0f || !(config.frequencyHz > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "shake config amplitudes/decay/frequency invalid"));
    }
    return Result<void>::Success();
}

Camera2DController::Camera2DController() noexcept { RebuildNoiseTables(1u); }

Result<void> Camera2DController::SetFollowConfig(const Follow2DConfig& config) noexcept {
    const Result<void> valid = ValidateFollow2DConfig(config);
    if (valid.IsErr()) {
        return valid;
    }
    m_followConfig = config;
    return Result<void>::Success();
}

Result<void> Camera2DController::SetShakeConfig(const Shake2DConfig& config) noexcept {
    const Result<void> valid = ValidateShake2DConfig(config);
    if (valid.IsErr()) {
        return valid;
    }
    m_shakeConfig = config;
    EvaluateCurrentShake();
    return Result<void>::Success();
}

void Camera2DController::SetReducedMotion(bool enabled) noexcept {
    m_shakeConfig.reducedMotion = enabled;
    EvaluateCurrentShake();
}

Result<void> Camera2DController::SetTarget(Vec2 targetWorldPos, Vec2 targetVelocity) noexcept {
    if (!IsFiniteVec2(targetWorldPos) || !IsFiniteVec2(targetVelocity)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "target position/velocity must be finite"));
    }
    m_targetPosition = targetWorldPos;
    m_targetVelocity = targetVelocity;
    return Result<void>::Success();
}

Result<void> Camera2DController::Teleport(Vec2 worldPos) noexcept {
    if (!IsFiniteVec2(worldPos)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "teleport position must be finite"));
    }
    m_followPosition = worldPos;
    m_targetPosition = worldPos;
    m_targetVelocity = Vec2{};
    m_lookaheadOffset = Vec2{};
    m_hasFollowHistory = true;
    return Result<void>::Success();
}

void Camera2DController::ResetShake(uint32_t seed) noexcept {
    m_trauma = 0.0f;
    m_noiseTime = 0.0f;
    RebuildNoiseTables(seed == 0u ? 1u : seed);
    EvaluateCurrentShake();
}

Result<Vec2> Camera2DController::StepFollow(float dtSeconds) noexcept {
    if (!IsFiniteFloat(dtSeconds) || dtSeconds < 0.0f) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "dtSeconds must be finite and >= 0"));
    }
    if (!m_hasFollowHistory) {
        m_followPosition = m_targetPosition;
        m_lookaheadOffset = Vec2{};
        m_hasFollowHistory = true;
        return Result<Vec2>::Success(m_followPosition);
    }
    if (dtSeconds == 0.0f) {
        // Pause-safe: zero mutation and zero accumulated jump on resume.
        return Result<Vec2>::Success(m_followPosition);
    }

    // 1. Update lookahead offset along target velocity with framerate-independent damping.
    Vec2 desiredLookahead = m_targetVelocity * m_followConfig.lookaheadTime;
    if (!IsFiniteVec2(desiredLookahead)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "lookahead overflowed finite range"));
    }
    if (m_followConfig.maxLookaheadDistance > 0.0f) {
        const double dx = static_cast<double>(desiredLookahead.x);
        const double dy = static_cast<double>(desiredLookahead.y);
        const double len = std::sqrt(dx * dx + dy * dy);
        const double maxDist = static_cast<double>(m_followConfig.maxLookaheadDistance);
        if (len > maxDist && len > 0.0) {
            const double scale = maxDist / len;
            desiredLookahead = Vec2(static_cast<float>(dx * scale), static_cast<float>(dy * scale));
        }
    }
    const float lookAlpha = ExpAlpha(dtSeconds, m_followConfig.lookaheadTauSeconds);
    const Vec2 nextLookahead = m_lookaheadOffset + (desiredLookahead - m_lookaheadOffset) * lookAlpha;

    // 2. Apply soft deadzone relative to current follow position.
    const Vec2 aimPoint = m_targetPosition + nextLookahead;
    const Vec2 delta = aimPoint - m_followPosition;
    const float excessX =
        ComputeDeadzoneExcess(delta.x, m_followConfig.deadzoneHalfSize.x, m_followConfig.deadzoneSoftness);
    const float excessY =
        ComputeDeadzoneExcess(delta.y, m_followConfig.deadzoneHalfSize.y, m_followConfig.deadzoneSoftness);
    const Vec2 desiredPosition = m_followPosition + Vec2(excessX, excessY);

    // 3. Apply framerate-independent exponential smoothing: alpha = 1 - exp(-dt / tau).
    const float followAlpha = ExpAlpha(dtSeconds, m_followConfig.dampingTauSeconds);
    const Vec2 nextFollow = m_followPosition + (desiredPosition - m_followPosition) * followAlpha;
    if (!IsFiniteVec2(nextLookahead) || !IsFiniteVec2(nextFollow)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "follow step overflowed finite range"));
    }
    m_lookaheadOffset = nextLookahead;
    m_followPosition = nextFollow;
    return Result<Vec2>::Success(m_followPosition);
}

Result<void> Camera2DController::AddShakeImpulse(float traumaDelta, uint32_t seed) noexcept {
    if (!IsFiniteFloat(traumaDelta) || traumaDelta < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "traumaDelta must be finite and >= 0"));
    }
    if (seed != 0u) {
        m_noiseTime = 0.0f;
        RebuildNoiseTables(seed);
    }
    m_trauma = ClampFloat(m_trauma + traumaDelta, 0.0f, 1.0f);
    EvaluateCurrentShake();
    return Result<void>::Success();
}

Result<Shake2DSample> Camera2DController::StepVisualShake(float dtSeconds) noexcept {
    if (!IsFiniteFloat(dtSeconds) || dtSeconds < 0.0f) {
        return Result<Shake2DSample>::Failure(
            MakeError(ErrorCode::InvalidArgument, "visual dtSeconds must be finite and >= 0"));
    }
    if (dtSeconds == 0.0f) {
        // Pause-safe: no time advance and no trauma decay.
        EvaluateCurrentShake();
        return Result<Shake2DSample>::Success(m_currentShake);
    }
    m_noiseTime += dtSeconds;
    if (m_trauma > 0.0f) {
        m_trauma = MaxFloat(0.0f, m_trauma - m_shakeConfig.traumaDecayPerSecond * dtSeconds);
    }
    EvaluateCurrentShake();
    return Result<Shake2DSample>::Success(m_currentShake);
}

void Camera2DController::RebuildNoiseTables(uint32_t seed) noexcept {
    m_rng.Seed(static_cast<uint64_t>(seed), kShakeStreamId);
    for (size_t i = 0; i < kNoiseTableSize; ++i) {
        m_noiseX[i] = m_rng.NextFloat01() * 2.0f - 1.0f;
    }
    for (size_t i = 0; i < kNoiseTableSize; ++i) {
        m_noiseY[i] = m_rng.NextFloat01() * 2.0f - 1.0f;
    }
    for (size_t i = 0; i < kNoiseTableSize; ++i) {
        m_noiseRot[i] = m_rng.NextFloat01() * 2.0f - 1.0f;
    }
}

float Camera2DController::SampleNoiseChannel(const FixedArray<float, kNoiseTableSize>& table,
                                             float phase) const noexcept {
    if (!IsFiniteFloat(phase)) {
        return 0.0f;
    }
    const float tableLen = static_cast<float>(kNoiseTableSize);
    float wrapped = phase - std::floor(phase / tableLen) * tableLen;
    if (!IsFiniteFloat(wrapped) || wrapped < 0.0f) {
        wrapped = 0.0f;
    } else if (wrapped >= tableLen) {
        wrapped = 0.0f;
    }
    const float baseFloor = std::floor(wrapped);
    const size_t i0 = static_cast<size_t>(baseFloor) & (kNoiseTableSize - 1u);
    const size_t i1 = (i0 + 1u) & (kNoiseTableSize - 1u);
    const float frac = wrapped - baseFloor;
    const float smooth = frac * frac * (3.0f - 2.0f * frac);
    return table[i0] + (table[i1] - table[i0]) * smooth;
}

void Camera2DController::EvaluateCurrentShake() noexcept {
    Shake2DSample sample{};
    sample.trauma = m_trauma;
    if (m_shakeConfig.reducedMotion || !(m_trauma > 0.0f)) {
        sample.intensity = 0.0f;
        sample.offset = Vec2{};
        sample.rotationRadians = 0.0f;
        m_currentShake = sample;
        return;
    }
    const float intensity = m_trauma * m_trauma;
    const float phase = m_noiseTime * m_shakeConfig.frequencyHz;
    sample.intensity = intensity;
    sample.offset = Vec2(SampleNoiseChannel(m_noiseX, phase) * m_shakeConfig.maxOffsetX * intensity,
                         SampleNoiseChannel(m_noiseY, phase + 17.3f) * m_shakeConfig.maxOffsetY * intensity);
    sample.rotationRadians =
        SampleNoiseChannel(m_noiseRot, phase + 31.7f) * m_shakeConfig.maxRotationRadians * intensity;
    m_currentShake = sample;
}

} // namespace nova::camera
