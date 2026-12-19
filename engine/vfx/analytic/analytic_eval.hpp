#pragma once

#include <stdint.h>

#include "analytic_curve_table.hpp"
#include "analytic_types.hpp"
#include "math/vec2.hpp"

namespace nova::vfx::analytic {

// Exact deterministic 32-bit FNV-1a + avalanche hash over 7 words
// [seedLo, seedHi, emitterIdLo, emitterIdHi, birthSeqLo, birthSeqHi, channel]
// (docs/architecture/presentation/vfx.md §4.2).
[[nodiscard]] constexpr uint32_t AnalyticHashChannel(uint32_t seedLo, uint32_t seedHi, uint32_t emitterIdLo,
                                                     uint32_t emitterIdHi, uint32_t birthSeqLo, uint32_t birthSeqHi,
                                                     uint32_t channel) noexcept {
    uint32_t x = 0x811c9dc5u;
    const uint32_t words[7] = {seedLo, seedHi, emitterIdLo, emitterIdHi, birthSeqLo, birthSeqHi, channel};
    for (uint32_t i = 0u; i < 7u; ++i) {
        x = (x ^ words[i]) * 0x01000193u;
    }
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    x = x ^ (x >> 16u);
    return x;
}

// Verify frozen specification test vector from docs/architecture/presentation/vfx.md §4.2.
static_assert(AnalyticHashChannel(1u, 0u, 7u, 0u, 0u, 0u, 1u) == 0x937b451du);

[[nodiscard]] constexpr float AnalyticRandom01(uint32_t seedLo, uint32_t seedHi, uint32_t emitterIdLo,
                                               uint32_t emitterIdHi, uint32_t birthSeqLo, uint32_t birthSeqHi,
                                               uint32_t channel) noexcept {
    const uint32_t h = AnalyticHashChannel(seedLo, seedHi, emitterIdLo, emitterIdHi, birthSeqLo, birthSeqHi, channel);
    return static_cast<float>(h >> 8u) / 16777216.0f;
}

// Evaluated analytic particle state mirroring the Slang / GLSL ES 3.00 vertex shader.
struct AnalyticEvaluatedParticle {
    uint32_t stepDelta = 0u;
    float ageSec = 0.0f;
    float normalizedAge = 0.0f;
    Vec2 simCenter{0.0f, 0.0f};
    Vec2 viewportCenter{0.0f, 0.0f};
    Vec2 velocity{0.0f, 0.0f};
    Vec2 effectiveSize{0.0f, 0.0f};
    float rotationRad = 0.0f;
    float alphaMultiplier = 1.0f;
    float sizeMultiplier = 1.0f;
    float sizeRandomWeight = 0.0f;
    float linearRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    uint32_t encodedRGBA8 = 0xFFFFFFFFu;
    float depth = 0.0f;
};

struct AnalyticEvaluatedVertex {
    Vec2 viewportPos{0.0f, 0.0f};
    float depth = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    float linearRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

// Evaluates particle center, velocity, rotation, size, alpha, and color identically to the analytic VS.
[[nodiscard]] AnalyticEvaluatedParticle EvaluateAnalyticParticle(
    const AnalyticBirthRecord& record, const AnalyticFrameUniforms& uniforms, const AnalyticCurvePage& curvePage,
    uint8_t blendMode = static_cast<uint8_t>(BlendMode::Alpha)) noexcept;

// Transforms one local-space geometry vertex using the evaluated analytic particle state.
[[nodiscard]] AnalyticEvaluatedVertex EvaluateAnalyticVertex(
    const AnalyticGeomVertex& localVertex, const AnalyticBirthRecord& record, const AnalyticFrameUniforms& uniforms,
    const AnalyticCurvePage& curvePage, uint8_t blendMode = static_cast<uint8_t>(BlendMode::Alpha)) noexcept;

// Diagnostic RGBA8 encoding from docs/architecture/presentation/particle-analytic.md §6.1:
// Encodes round(center.x * 16) into (R=lo, G=hi) and round(center.y * 16) into (B=lo, A=hi).
[[nodiscard]] FixedArray<uint8_t, 4> EncodeDiagnosticPositionRGBA8(Vec2 center) noexcept;

// Computes quantized expiry step count ceil(lifetimeNs * stepHz / 1e9) with overflow preflight.
[[nodiscard]] Result<uint64_t> ComputeQuantizedLifetimeSteps(uint64_t lifetimeNs, uint64_t stepHz) noexcept;

} // namespace nova::vfx::analytic
