#include "analytic_eval.hpp"

#include <math.h>

#include "emitter.hpp"
#include "particle_buffer.hpp"

namespace nova::vfx::analytic {
namespace {

[[nodiscard]] float Clamp01(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v > 1.0f) {
        return 1.0f;
    }
    return v;
}

[[nodiscard]] uint8_t FloatToByte(float v) noexcept {
    const float scaled = Clamp01(v) * 255.0f + 0.5f;
    if (scaled >= 255.0f) {
        return 255u;
    }
    if (!(scaled > 0.0f)) {
        return 0u;
    }
    return static_cast<uint8_t>(scaled);
}

[[nodiscard]] Vec2 ApplyUniformAffine(const AnalyticFrameUniforms& u, Vec2 p) noexcept {
    return Vec2(u.affineRow0[0] * p.x + u.affineRow0[1] * p.y + u.affineRow0[2],
                u.affineRow1[0] * p.x + u.affineRow1[1] * p.y + u.affineRow1[2]);
}

} // namespace

AnalyticEvaluatedParticle EvaluateAnalyticParticle(const AnalyticBirthRecord& record,
                                                   const AnalyticFrameUniforms& uniforms,
                                                   const AnalyticCurvePage& curvePage, uint8_t blendMode) noexcept {
    AnalyticEvaluatedParticle out{};

    // 1. Modular uint32 age subtraction (handles 32-bit low-word wraparound cleanly before f32 conversion).
    const uint32_t stepDelta = uniforms.completedStepLo - record.birthStepLo;
    const float t = static_cast<float>(stepDelta) * uniforms.stepSec;
    const float invLife = record.lifetimeSec > 0.0f ? (1.0f / record.lifetimeSec) : 0.0f;
    const float u = Clamp01(t * invLife);

    out.stepDelta = stepDelta;
    out.ageSec = t;
    out.normalizedAge = u;

    // 2. Sample baked curve rows (velocity integrals, alpha, dual size curves).
    const AnalyticCurveSample velXSample =
        curvePage.SampleRow(uniforms.velXCurveRow, uniforms.velXRecordCount, u);
    const AnalyticCurveSample velYSample =
        curvePage.SampleRow(uniforms.velYCurveRow, uniforms.velYRecordCount, u);
    const AnalyticCurveSample alphaSample =
        curvePage.SampleRow(uniforms.alphaCurveRow, uniforms.alphaRecordCount, u);
    const AnalyticCurveSample sizeMinSample =
        curvePage.SampleRow(uniforms.sizeMinCurveRow, uniforms.sizeMinRecordCount, u);
    const AnalyticCurveSample sizeMaxSample =
        curvePage.SampleRow(uniforms.sizeMaxCurveRow, uniforms.sizeMaxRecordCount, u);

    // 3. Deterministic channel 34 weight blends lower & upper size multiplier curves.
    const float wSize =
        AnalyticRandom01(uniforms.instanceSeedLo, uniforms.instanceSeedHi, uniforms.emitterIdLo, uniforms.emitterIdHi,
                         record.birthSeqLo, record.birthSeqHi, kRngChannelSizeCurveWeightX);
    const float sizeMul = sizeMinSample.value + (sizeMaxSample.value - sizeMinSample.value) * wSize;
    out.sizeRandomWeight = wSize;
    out.sizeMultiplier = sizeMul;
    out.effectiveSize = Vec2(record.sizeX * sizeMul, record.sizeY * sizeMul);

    // 4. Orbit relative offset from birth phase: R * (cos(theta) - cos(theta0), sin(theta) - sin(theta0)).
    float orbitDx = 0.0f;
    float orbitDy = 0.0f;
    float orbitVx = 0.0f;
    float orbitVy = 0.0f;
    if (record.orbitRadius != 0.0f) {
        const float theta0 = record.orbitPhase;
        const float theta = theta0 + uniforms.orbitAngularVel * t;
        const float s0 = sinf(theta0);
        const float c0 = cosf(theta0);
        const float s1 = sinf(theta);
        const float c1 = cosf(theta);
        orbitDx = record.orbitRadius * (c1 - c0);
        orbitDy = record.orbitRadius * (s1 - s0);
        orbitVx = -record.orbitRadius * uniforms.orbitAngularVel * s1;
        orbitVy = record.orbitRadius * uniforms.orbitAngularVel * c1;
    }

    // 5. Analytic displacement: p0 + v0*t + 0.5*a*t^2 + L*J(u) + orbitOffset.
    const float halfT2 = 0.5f * t * t;
    const float cx = record.posX + record.velX * t + uniforms.accelX * halfT2 +
                     record.lifetimeSec * velXSample.integral + orbitDx;
    const float cy = record.posY + record.velY * t + uniforms.accelY * halfT2 +
                     record.lifetimeSec * velYSample.integral + orbitDy;

    out.simCenter = Vec2(cx, cy);
    out.viewportCenter = ApplyUniformAffine(uniforms, out.simCenter);
    out.velocity = Vec2(record.velX + uniforms.accelX * t + velXSample.value + orbitVx,
                        record.velY + uniforms.accelY * t + velYSample.value + orbitVy);

    // 6. Self-rotation: initAngle + baseAngularVel * t.
    out.rotationRad = record.initAngle + record.baseAngularVel * t;
    out.alphaMultiplier = alphaSample.value;
    out.depth = record.depth;

    // 7. Linear RGBA8 unpack (R=bits 0..7, G=8..15, B=16..23, A=24..31), tint, alpha, single premultiply if needed.
    const float r0 = static_cast<float>(record.initialColorRGBA & 0xFFu) / 255.0f;
    const float g0 = static_cast<float>((record.initialColorRGBA >> 8u) & 0xFFu) / 255.0f;
    const float b0 = static_cast<float>((record.initialColorRGBA >> 16u) & 0xFFu) / 255.0f;
    const float a0 = static_cast<float>((record.initialColorRGBA >> 24u) & 0xFFu) / 255.0f;

    float r = r0 * uniforms.tintRGBA[0];
    float g = g0 * uniforms.tintRGBA[1];
    float b = b0 * uniforms.tintRGBA[2];
    float a = a0 * uniforms.tintRGBA[3] * alphaSample.value;

    const BlendMode bm = static_cast<BlendMode>(blendMode);
    if (bm == BlendMode::Opaque) {
        a = 1.0f;
    } else if (bm == BlendMode::PremultipliedAlpha || bm == BlendMode::Multiply) {
        r *= a;
        g *= a;
        b *= a;
    }

    out.linearRGBA[0] = r;
    out.linearRGBA[1] = g;
    out.linearRGBA[2] = b;
    out.linearRGBA[3] = a;
    out.encodedRGBA8 = PackRGBA8(FloatToByte(r), FloatToByte(g), FloatToByte(b), FloatToByte(a));
    return out;
}

AnalyticEvaluatedVertex EvaluateAnalyticVertex(const AnalyticGeomVertex& localVertex,
                                               const AnalyticBirthRecord& record,
                                               const AnalyticFrameUniforms& uniforms,
                                               const AnalyticCurvePage& curvePage, uint8_t blendMode) noexcept {
    const AnalyticEvaluatedParticle p = EvaluateAnalyticParticle(record, uniforms, curvePage, blendMode);

    // Scale -> Rotate -> Translate in simulation space -> Affine to viewport pixel space.
    const float sx = localVertex.x * p.effectiveSize.x;
    const float sy = localVertex.y * p.effectiveSize.y;
    const float s = sinf(p.rotationRad);
    const float c = cosf(p.rotationRad);

    const Vec2 simPos(p.simCenter.x + sx * c - sy * s, p.simCenter.y + sx * s + sy * c);
    const Vec2 vpPos = ApplyUniformAffine(uniforms, simPos);

    const float vr = static_cast<float>(localVertex.colorRGBA & 0xFFu) / 255.0f;
    const float vg = static_cast<float>((localVertex.colorRGBA >> 8u) & 0xFFu) / 255.0f;
    const float vb = static_cast<float>((localVertex.colorRGBA >> 16u) & 0xFFu) / 255.0f;
    const float va = static_cast<float>((localVertex.colorRGBA >> 24u) & 0xFFu) / 255.0f;

    AnalyticEvaluatedVertex out{};
    out.viewportPos = vpPos;
    out.depth = p.depth;
    out.u = localVertex.u;
    out.v = localVertex.v;

    // Multiply particle evaluated color by normalized vertex color (applying premul to vertex alpha once if needed).
    const BlendMode bm = static_cast<BlendMode>(blendMode);
    if (bm == BlendMode::PremultipliedAlpha || bm == BlendMode::Multiply) {
        out.linearRGBA[0] = p.linearRGBA[0] * vr * va;
        out.linearRGBA[1] = p.linearRGBA[1] * vg * va;
        out.linearRGBA[2] = p.linearRGBA[2] * vb * va;
        out.linearRGBA[3] = p.linearRGBA[3] * va;
    } else if (bm == BlendMode::Opaque) {
        out.linearRGBA[0] = p.linearRGBA[0] * vr;
        out.linearRGBA[1] = p.linearRGBA[1] * vg;
        out.linearRGBA[2] = p.linearRGBA[2] * vb;
        out.linearRGBA[3] = 1.0f;
    } else {
        out.linearRGBA[0] = p.linearRGBA[0] * vr;
        out.linearRGBA[1] = p.linearRGBA[1] * vg;
        out.linearRGBA[2] = p.linearRGBA[2] * vb;
        out.linearRGBA[3] = p.linearRGBA[3] * va;
    }
    return out;
}

FixedArray<uint8_t, 4> EncodeDiagnosticPositionRGBA8(Vec2 center) noexcept {
    const int32_t qx = static_cast<int32_t>(floorf(center.x * 16.0f + 0.5f));
    const int32_t qy = static_cast<int32_t>(floorf(center.y * 16.0f + 0.5f));
    const uint16_t ux = static_cast<uint16_t>(qx);
    const uint16_t uy = static_cast<uint16_t>(qy);
    FixedArray<uint8_t, 4> rgba{};
    rgba[0] = static_cast<uint8_t>(ux & 0xFFu);
    rgba[1] = static_cast<uint8_t>((ux >> 8u) & 0xFFu);
    rgba[2] = static_cast<uint8_t>(uy & 0xFFu);
    rgba[3] = static_cast<uint8_t>((uy >> 8u) & 0xFFu);
    return rgba;
}

Result<uint64_t> ComputeQuantizedLifetimeSteps(uint64_t lifetimeNs, uint64_t stepHz) noexcept {
    constexpr uint64_t kNsPerSec = UINT64_C(1000000000);
    if (lifetimeNs == 0u || stepHz == 0u) {
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("Vfx.Analytic"),
                                               StringView("lifetimeNs and stepHz must be positive"), 1u});
    }
    if (lifetimeNs > (UINT64_MAX - (kNsPerSec - 1u)) / stepHz) {
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("Vfx.Analytic"),
                                               StringView("lifetimeNs * stepHz uint64 overflow"), 2u});
    }
    const uint64_t num = lifetimeNs * stepHz;
    const uint64_t steps = (num + kNsPerSec - 1u) / kNsPerSec;
    if (steps == 0u || steps > kAnalyticMaxLiveAgeSteps) {
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("Vfx.Analytic"),
                                               StringView("quantized lifetime steps exceed 2^24 bound"), 3u});
    }
    return Result<uint64_t>::Success(steps);
}

} // namespace nova::vfx::analytic
