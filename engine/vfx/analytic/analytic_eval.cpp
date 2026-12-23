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

[[nodiscard]] AnalyticCurveSample SampleOptionalCurve(const AnalyticCurvePage& page, uint32_t row, uint32_t count,
                                                      float u, float defaultValue) noexcept {
    if (count == 0u) {
        return AnalyticCurveSample{defaultValue, 0.0f, 0u};
    }
    return page.SampleRow(row, count, u);
}

} // namespace

AnalyticFlipbookEval EvaluateAnalyticFlipbook(const AnalyticBirthRecord& record, const AnalyticFrameUniforms& uniforms,
                                              float ageSec, float normalizedAge) noexcept {
    AnalyticFlipbookEval out{};
    const uint32_t cols = (uniforms.alphaRecordCount >> 8u) & 0xFFu;
    const uint32_t rows = (uniforms.alphaRecordCount >> 16u) & 0xFFu;
    if (cols == 0u || rows == 0u || (cols == 1u && rows == 1u)) {
        return out;
    }

    const uint32_t startFrame = (uniforms.alphaRecordCount >> 24u) & 0xFFu;
    const uint32_t reqFrames = (uniforms.curveTableHeight >> 16u) & 0xFFFFu;
    const uint32_t fpsFixed8 = (uniforms.sizeMaxCurveRow >> 16u) & 0xFFFFu;
    const uint16_t flags = GetAnalyticFeatureFlags(uniforms);

    const uint32_t totalCells = cols * rows;
    const uint32_t effStart = startFrame < totalCells ? startFrame : (totalCells - 1u);
    const uint32_t maxAvail = totalCells - effStart;
    uint32_t effFrames = (reqFrames == 0u || reqFrames > maxAvail) ? maxAvail : reqFrames;
    if (effFrames == 0u) {
        effFrames = 1u;
    }

    uint32_t rndOffset = 0u;
    if ((flags & AnalyticFeature_FlipbookRandomStart) != 0u) {
        const uint32_t h =
            AnalyticHashChannel(uniforms.instanceSeedLo, uniforms.instanceSeedHi, uniforms.emitterIdLo,
                                uniforms.emitterIdHi, record.birthSeqLo, record.birthSeqHi, kRngChannelFlipbookStart);
        rndOffset = h % effFrames;
    }

    uint32_t rawFrame = 0u;
    if ((flags & AnalyticFeature_FlipbookUseFps) != 0u && fpsFixed8 > 0u) {
        const float fps = DecodeAnalyticFixed8(fpsFixed8);
        const float clampedAge = ageSec > 0.0f ? ageSec : 0.0f;
        const float rawF = floorf(clampedAge * fps);
        rawFrame = rawF > 0.0f ? static_cast<uint32_t>(rawF) : 0u;
    } else {
        const float clampedU = Clamp01(normalizedAge);
        const uint32_t idx = static_cast<uint32_t>(floorf(clampedU * static_cast<float>(effFrames)));
        rawFrame = idx < effFrames ? idx : (effFrames - 1u);
    }

    const uint32_t combined = rndOffset + rawFrame;
    const uint32_t localFrame =
        ((flags & AnalyticFeature_FlipbookLoop) != 0u) ? (combined % effFrames) : (combined < effFrames ? combined : (effFrames - 1u));
    const uint32_t cell = effStart + localFrame;
    const uint32_t col = cell % cols;
    const uint32_t row = cell / cols;

    const float invCols = 1.0f / static_cast<float>(cols);
    const float invRows = 1.0f / static_cast<float>(rows);

    out.active = true;
    out.frameIndex = localFrame;
    out.cellIndex = cell;
    out.col = col;
    out.row = row;
    out.uvMin = Vec2(static_cast<float>(col) * invCols, static_cast<float>(row) * invRows);
    out.uvMax = Vec2(static_cast<float>(col + 1u) * invCols, static_cast<float>(row + 1u) * invRows);
    return out;
}

Vec2 ApplyAnalyticFlipbookUv(const AnalyticFlipbookEval& fb, Vec2 localUv) noexcept {
    if (!fb.active) {
        return localUv;
    }
    const float u = Clamp01(localUv.x);
    const float v = Clamp01(localUv.y);
    return Vec2(fb.uvMin.x + (fb.uvMax.x - fb.uvMin.x) * u, fb.uvMin.y + (fb.uvMax.y - fb.uvMin.y) * v);
}

AnalyticEvaluatedParticle EvaluateAnalyticParticle(const AnalyticBirthRecord& record,
                                                   const AnalyticFrameUniforms& uniforms,
                                                   const AnalyticCurvePage& curvePage, uint8_t blendMode) noexcept {
    AnalyticEvaluatedParticle out{};

    // 1. Modular uint32 age subtraction (handles 32-bit low-word wraparound cleanly before f32 conversion).
    const uint32_t stepDelta = uniforms.completedStepLo - record.birthStepLo;
    const float t = static_cast<float>(stepDelta) * uniforms.stepSec;
    const float u = (record.lifetimeSec > 0.0f) ? Clamp01(t / record.lifetimeSec) : 0.0f;

    out.stepDelta = stepDelta;
    out.ageSec = t;
    out.normalizedAge = u;

    // 2. Unpack per-emitter curve slice rows, record counts, and feature flags from 128 B UBO.
    const uint32_t velXRow = UnpackAnalyticLo16(uniforms.velXCurveRow);
    const uint32_t colorRRow = UnpackAnalyticHi16(uniforms.velXCurveRow);
    const uint32_t velYRow = UnpackAnalyticLo16(uniforms.velYCurveRow);
    const uint32_t colorGRow = UnpackAnalyticHi16(uniforms.velYCurveRow);
    const uint32_t alphaRow = UnpackAnalyticLo16(uniforms.alphaCurveRow);
    const uint32_t colorBRow = UnpackAnalyticHi16(uniforms.alphaCurveRow);
    const uint32_t sizeMinRow = UnpackAnalyticLo16(uniforms.sizeMinCurveRow);
    const uint32_t angVelRow = UnpackAnalyticHi16(uniforms.sizeMinCurveRow);
    const uint32_t sizeMaxRow = UnpackAnalyticLo16(uniforms.sizeMaxCurveRow);

    const uint32_t velXCount = uniforms.velXRecordCount & 0xFFu;
    const uint32_t colorRCount = (uniforms.velXRecordCount >> 8u) & 0xFFu;
    const uint32_t colorGCount = (uniforms.velXRecordCount >> 16u) & 0xFFu;
    const uint32_t colorBCount = (uniforms.velXRecordCount >> 24u) & 0xFFu;
    const uint32_t velYCount = uniforms.velYRecordCount & 0xFFu;
    const uint32_t angVelCount = (uniforms.velYRecordCount >> 8u) & 0xFFu;
    const uint16_t featureFlags = GetAnalyticFeatureFlags(uniforms);
    const uint32_t alphaCount = uniforms.alphaRecordCount & 0xFFu;
    const uint32_t sizeMinCount = uniforms.sizeMinRecordCount & 0xFFu;
    const uint32_t stretchMaxFixed8 = (uniforms.sizeMinRecordCount >> 8u) & 0xFFFFu;
    const uint32_t sizeMaxCount = uniforms.sizeMaxRecordCount & 0xFFu;

    // 3. Sample baked curve rows (velocity integrals, alpha, dual size curves, optional color RGB & angular vel).
    const AnalyticCurveSample velXSample = SampleOptionalCurve(curvePage, velXRow, velXCount, u, 0.0f);
    const AnalyticCurveSample velYSample = SampleOptionalCurve(curvePage, velYRow, velYCount, u, 0.0f);
    const AnalyticCurveSample alphaSample = SampleOptionalCurve(curvePage, alphaRow, alphaCount, u, 1.0f);
    const AnalyticCurveSample sizeMinSample = SampleOptionalCurve(curvePage, sizeMinRow, sizeMinCount, u, 1.0f);
    const AnalyticCurveSample sizeMaxSample = SampleOptionalCurve(curvePage, sizeMaxRow, sizeMaxCount, u, 1.0f);
    const AnalyticCurveSample colorRSample = SampleOptionalCurve(curvePage, colorRRow, colorRCount, u, 1.0f);
    const AnalyticCurveSample colorGSample = SampleOptionalCurve(curvePage, colorGRow, colorGCount, u, 1.0f);
    const AnalyticCurveSample colorBSample = SampleOptionalCurve(curvePage, colorBRow, colorBCount, u, 1.0f);
    const AnalyticCurveSample angVelSample = SampleOptionalCurve(curvePage, angVelRow, angVelCount, u, 0.0f);

    // 4. Deterministic channel 34 (and optional channel 35) weights blend lower & upper size multiplier curves.
    const float wSizeX =
        AnalyticRandom01(uniforms.instanceSeedLo, uniforms.instanceSeedHi, uniforms.emitterIdLo, uniforms.emitterIdHi,
                         record.birthSeqLo, record.birthSeqHi, kRngChannelSizeCurveWeightX);
    const float wSizeY = ((featureFlags & AnalyticFeature_SizeSeparateXY) != 0u)
                             ? AnalyticRandom01(uniforms.instanceSeedLo, uniforms.instanceSeedHi, uniforms.emitterIdLo,
                                                uniforms.emitterIdHi, record.birthSeqLo, record.birthSeqHi,
                                                kRngChannelSizeCurveWeightY)
                             : wSizeX;
    const float sizeMulX = sizeMinSample.value + (sizeMaxSample.value - sizeMinSample.value) * wSizeX;
    const float sizeMulY = sizeMinSample.value + (sizeMaxSample.value - sizeMinSample.value) * wSizeY;
    out.sizeRandomWeight = wSizeX;
    out.sizeRandomWeightY = wSizeY;
    out.sizeMultiplier = sizeMulX;
    out.sizeMultiplierY = sizeMulY;
    out.effectiveSize = Vec2(record.sizeX * sizeMulX, record.sizeY * sizeMulY);

    // 5. Orbit relative offset from birth phase: R * (cos(theta) - cos(theta0), sin(theta) - sin(theta0)).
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

    // 6. Analytic displacement & instantaneous velocity: p0 + v0*t + 0.5*a*t^2 + L*J(u) + orbitOffset.
    const float halfT2 = 0.5f * t * t;
    const float cx = record.posX + record.velX * t + uniforms.accelX * halfT2 +
                     record.lifetimeSec * velXSample.integral + orbitDx;
    const float cy = record.posY + record.velY * t + uniforms.accelY * halfT2 +
                     record.lifetimeSec * velYSample.integral + orbitDy;

    out.simCenter = Vec2(cx, cy);
    out.viewportCenter = ApplyUniformAffine(uniforms, out.simCenter);
    out.velocity = Vec2(record.velX + uniforms.accelX * t + velXSample.value + orbitVx,
                        record.velY + uniforms.accelY * t + velYSample.value + orbitVy);

    // 7. Self-rotation (including analytic angular-velocity integral L * J_omega(u)) or velocity-aligned stretch.
    const float baseAngle = record.initAngle + record.baseAngularVel * t + record.lifetimeSec * angVelSample.integral;
    out.angularVelocity = record.baseAngularVel + angVelSample.value;
    out.rotationRad = baseAngle;
    out.stretchFactor = 1.0f;
    out.velocityAligned = false;

    if ((featureFlags & AnalyticFeature_VelocityStretch) != 0u) {
        const float speed = sqrtf(out.velocity.x * out.velocity.x + out.velocity.y * out.velocity.y);
        const float velScale = uniforms.affineRow0[3];
        const float baseLen = uniforms.affineRow1[3];
        float stretch = baseLen + speed * velScale;
        if (stretchMaxFixed8 > 0u) {
            const float maxStretch = DecodeAnalyticFixed8(stretchMaxFixed8);
            if (stretch > maxStretch) {
                stretch = maxStretch;
            }
        }
        if (!(stretch > 0.0f)) {
            stretch = 0.0f;
        }
        out.stretchFactor = stretch;
        out.effectiveSize.x *= stretch;

        if (speed > 1e-5f) {
            out.axisCos = out.velocity.x / speed;
            out.axisSin = out.velocity.y / speed;
            out.rotationRad = atan2f(out.velocity.y, out.velocity.x);
            out.velocityAligned = true;
        } else {
            out.axisCos = cosf(baseAngle);
            out.axisSin = sinf(baseAngle);
        }
    } else {
        out.axisCos = cosf(baseAngle);
        out.axisSin = sinf(baseAngle);
    }

    // 8. Flipbook / atlas frame-over-life UV stepping.
    out.flipbook = EvaluateAnalyticFlipbook(record, uniforms, t, u);

    out.alphaMultiplier = alphaSample.value;
    out.colorMultiplierRGB[0] = colorRSample.value;
    out.colorMultiplierRGB[1] = colorGSample.value;
    out.colorMultiplierRGB[2] = colorBSample.value;
    out.depth = record.depth;

    // 9. Linear RGBA8 unpack (R=bits 0..7, G=8..15, B=16..23, A=24..31), tint, color/alpha gradient, single premultiply.
    const float r0 = static_cast<float>(record.initialColorRGBA & 0xFFu) / 255.0f;
    const float g0 = static_cast<float>((record.initialColorRGBA >> 8u) & 0xFFu) / 255.0f;
    const float b0 = static_cast<float>((record.initialColorRGBA >> 16u) & 0xFFu) / 255.0f;
    const float a0 = static_cast<float>((record.initialColorRGBA >> 24u) & 0xFFu) / 255.0f;

    float r = r0 * uniforms.tintRGBA[0] * colorRSample.value;
    float g = g0 * uniforms.tintRGBA[1] * colorGSample.value;
    float b = b0 * uniforms.tintRGBA[2] * colorBSample.value;
    float a = a0 * uniforms.tintRGBA[3] * alphaSample.value;

    const BlendMode bm = static_cast<BlendMode>(blendMode);
    const bool premul =
        (bm == BlendMode::PremultipliedAlpha || bm == BlendMode::Multiply ||
         (featureFlags & AnalyticFeature_PremultiplyAlpha) != 0u);
    if (bm == BlendMode::Opaque) {
        a = 1.0f;
    } else if (premul) {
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

    // Scale -> Rotate (or velocity-align) -> Translate in simulation space -> Affine to viewport pixel space.
    const float sx = localVertex.x * p.effectiveSize.x;
    const float sy = localVertex.y * p.effectiveSize.y;
    const float c = p.axisCos;
    const float s = p.axisSin;

    const Vec2 simPos(p.simCenter.x + sx * c - sy * s, p.simCenter.y + sx * s + sy * c);
    const Vec2 vpPos = ApplyUniformAffine(uniforms, simPos);
    const Vec2 uv = ApplyAnalyticFlipbookUv(p.flipbook, Vec2(localVertex.u, localVertex.v));

    const float vr = static_cast<float>(localVertex.colorRGBA & 0xFFu) / 255.0f;
    const float vg = static_cast<float>((localVertex.colorRGBA >> 8u) & 0xFFu) / 255.0f;
    const float vb = static_cast<float>((localVertex.colorRGBA >> 16u) & 0xFFu) / 255.0f;
    const float va = static_cast<float>((localVertex.colorRGBA >> 24u) & 0xFFu) / 255.0f;

    AnalyticEvaluatedVertex out{};
    out.viewportPos = vpPos;
    out.depth = p.depth;
    out.u = uv.x;
    out.v = uv.y;

    // Multiply particle evaluated color by normalized vertex color (applying premul to vertex alpha once if needed).
    const BlendMode bm = static_cast<BlendMode>(blendMode);
    const uint16_t featureFlags = GetAnalyticFeatureFlags(uniforms);
    const bool premul =
        (bm == BlendMode::PremultipliedAlpha || bm == BlendMode::Multiply ||
         (featureFlags & AnalyticFeature_PremultiplyAlpha) != 0u);
    if (bm == BlendMode::Opaque) {
        out.linearRGBA[0] = p.linearRGBA[0] * vr;
        out.linearRGBA[1] = p.linearRGBA[1] * vg;
        out.linearRGBA[2] = p.linearRGBA[2] * vb;
        out.linearRGBA[3] = 1.0f;
    } else if (premul) {
        out.linearRGBA[0] = p.linearRGBA[0] * vr * va;
        out.linearRGBA[1] = p.linearRGBA[1] * vg * va;
        out.linearRGBA[2] = p.linearRGBA[2] * vb * va;
        out.linearRGBA[3] = p.linearRGBA[3] * va;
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
