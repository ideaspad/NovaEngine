#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

#include "math/pcg32.hpp"
#include "math/rect2.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"

namespace nova::camera {

// Trauma-to-intensity response curve for 2D camera shake (docs/camera.md §3.3).
enum class TraumaCurve : uint8_t {
    Quadratic = 2, // intensity = trauma^2 (default)
    Cubic = 3,     // intensity = trauma^3 (sharper falloff for heavy impacts)
};

// Framerate-independent 2D camera follow configuration (docs/camera.md §3.1).
struct Follow2DConfig {
    float dampingTauSeconds = 0.2f;    // <= 0 -> immediate snap (alpha = 1)
    Vec2 deadzoneHalfSize{};           // Half-extents of deadzone in world units (>= 0)
    float deadzoneSoftness = 0.0f;     // Soft ramp width outside deadzone (>= 0; 0 = crisp boundary)
    float lookaheadTime = 0.0f;        // Lead seconds along target velocity (>= 0)
    float maxLookaheadDistance = 0.0f; // Clamp magnitude of lookahead (0 = unclamped)
    float lookaheadTauSeconds = 0.15f; // Exponential smoothing tau for lookahead (<= 0 -> immediate)
    Vec2 deadzoneOffset{};             // Optional offset of deadzone center relative to camera center

    // Configures the dead-zone from a rectangle expressed relative to camera center.
    void SetDeadzoneRect(const Rect2& rect) noexcept {
        deadzoneHalfSize = Vec2(rect.size.x * 0.5f, rect.size.y * 0.5f);
        deadzoneOffset = Vec2(rect.position.x + rect.size.x * 0.5f, rect.position.y + rect.size.y * 0.5f);
    }

    // Returns the configured dead-zone rectangle relative to camera center.
    [[nodiscard]] constexpr Rect2 DeadzoneRect() const noexcept {
        return Rect2(Vec2(deadzoneOffset.x - deadzoneHalfSize.x, deadzoneOffset.y - deadzoneHalfSize.y),
                     Vec2(deadzoneHalfSize.x * 2.0f, deadzoneHalfSize.y * 2.0f));
    }
};

// Trauma-based screen shake configuration (docs/camera.md §3.3).
// Shake is strictly isolated to the visual channel and never mutates
// authoritative FixedTick camera state.
struct Shake2DConfig {
    float maxOffsetX = 16.0f;                         // Max X shake amplitude in world units (>= 0)
    float maxOffsetY = 16.0f;                         // Max Y shake amplitude in world units (>= 0)
    float maxRotationRadians = 0.05f;                 // Max rotational shake amplitude in radians (>= 0)
    float traumaDecayPerSecond = 1.5f;                // Linear trauma decay per second (>= 0)
    float frequencyHz = 18.0f;                        // Deterministic noise frequency (> 0)
    bool reducedMotion = false;                       // Accessibility guardrail: zeroes all shake output when true
    TraumaCurve traumaCurve = TraumaCurve::Quadratic; // Quadratic (t^2) or Cubic (t^3)
};

// Visual-only shake sample applied on top of the interpolated visual camera.
struct Shake2DSample {
    Vec2 offset{};
    float rotationRadians = 0.0f;
    float trauma = 0.0f;
    float intensity = 0.0f; // trauma^2 or trauma^3 per TraumaCurve (0 when reducedMotion is enabled)
};

[[nodiscard]] Result<void> ValidateFollow2DConfig(const Follow2DConfig& config) noexcept;
[[nodiscard]] Result<void> ValidateShake2DConfig(const Shake2DConfig& config) noexcept;

// Deterministic 2D follow & trauma-squared shake controller (CAM-05).
// - Follow updates authoritative position via exponential damping
//   alpha = 1 - exp(-dt / tau) (tau <= 0 snaps immediately).
// - dt == 0 (paused) performs zero state mutation and accumulates no jump.
// - Teleport / ResetHistory snaps immediately and clears lookahead history.
// - Trauma-squared shake uses Pcg32 deterministic lattice noise and is isolated
//   strictly to visual output; reducedMotion == true forces zero visual shake.
class Camera2DController {
public:
    static constexpr size_t kNoiseTableSize = 32;
    static constexpr uint64_t kShakeStreamId = 0x43414D32u; // "CAM2"

    Camera2DController() noexcept;

    [[nodiscard]] Result<void> SetFollowConfig(const Follow2DConfig& config) noexcept;
    [[nodiscard]] Result<void> SetShakeConfig(const Shake2DConfig& config) noexcept;
    void SetReducedMotion(bool enabled) noexcept;

    [[nodiscard]] Result<void> SetTarget(Vec2 targetWorldPos, Vec2 targetVelocity = Vec2{}) noexcept;

    // Resets follow & lookahead history (teleport, respawn, scene switch) so the
    // camera never flies across the entire map.
    [[nodiscard]] Result<void> Teleport(Vec2 worldPos) noexcept;
    void ResetShake(uint32_t seed = 1u) noexcept;

    // Steps authoritative follow state. dtSeconds == 0 is a no-op (pause-safe).
    [[nodiscard]] Result<Vec2> StepFollow(float dtSeconds) noexcept;

    // Adds trauma in [0, 1]. If seed != 0, deterministically reseeds Pcg32
    // noise tables and resets phase for reproducible trajectories.
    [[nodiscard]] Result<void> AddTrauma(float traumaDelta, uint32_t seed = 0u) noexcept;
    [[nodiscard]] Result<void> AddShakeImpulse(float traumaDelta, uint32_t seed = 0u) noexcept;

    // Steps visual-only shake state. Never modifies authoritative FollowPosition().
    // dtSeconds == 0 is pause-safe (no time advance, no trauma decay).
    [[nodiscard]] Result<Shake2DSample> StepVisualShake(float dtSeconds) noexcept;

    [[nodiscard]] const Follow2DConfig& FollowConfig() const noexcept { return m_followConfig; }
    [[nodiscard]] const Shake2DConfig& ShakeConfig() const noexcept { return m_shakeConfig; }
    [[nodiscard]] bool HasFollowHistory() const noexcept { return m_hasFollowHistory; }
    [[nodiscard]] Vec2 FollowPosition() const noexcept { return m_followPosition; }
    [[nodiscard]] Vec2 TargetPosition() const noexcept { return m_targetPosition; }
    [[nodiscard]] Vec2 TargetVelocity() const noexcept { return m_targetVelocity; }
    [[nodiscard]] Vec2 LookaheadOffset() const noexcept { return m_lookaheadOffset; }
    [[nodiscard]] float Trauma() const noexcept { return m_trauma; }
    [[nodiscard]] float ShakeTime() const noexcept { return m_noiseTime; }
    [[nodiscard]] uint32_t ShakeSeed() const noexcept { return m_shakeSeed; }
    [[nodiscard]] Shake2DSample CurrentShake() const noexcept { return m_currentShake; }

private:
    void RebuildNoiseTables(uint32_t seed) noexcept;
    [[nodiscard]] float SampleNoiseChannel(const FixedArray<float, kNoiseTableSize>& table, float phase) const noexcept;
    void EvaluateCurrentShake() noexcept;

    Follow2DConfig m_followConfig{};
    Shake2DConfig m_shakeConfig{};

    bool m_hasFollowHistory = false;
    Vec2 m_followPosition{};
    Vec2 m_targetPosition{};
    Vec2 m_targetVelocity{};
    Vec2 m_lookaheadOffset{};

    Pcg32 m_rng{};
    FixedArray<float, kNoiseTableSize> m_noiseX{};
    FixedArray<float, kNoiseTableSize> m_noiseY{};
    FixedArray<float, kNoiseTableSize> m_noiseRot{};
    float m_trauma = 0.0f;
    float m_noiseTime = 0.0f;
    uint32_t m_shakeSeed = 1u;
    Shake2DSample m_currentShake{};
};

} // namespace nova::camera
