#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "analytic_birth_page.hpp"
#include "analytic_curve_table.hpp"
#include "analytic_eval.hpp"
#include "analytic_runtime.hpp"
#include "analytic_types.hpp"
#include "backends/null/null_device.hpp"
#include "commands/command_encoder.hpp"
#include "data/nef1_compiler.hpp"
#include "data/nef1_format.hpp"
#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;
using namespace nova::vfx::analytic;

int gFailures = 0;

void Check(bool cond, const char* expr, int line) noexcept {
    if (!cond) {
        ++gFailures;
        fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
    }
}

void CheckNear(float actual, float expected, float eps, const char* expr, int line) noexcept {
    const float diff = fabsf(actual - expected);
    if (!(diff <= eps)) {
        ++gFailures;
        fprintf(stderr, "[FAIL] line %d: %s (actual=%.7f expected=%.7f diff=%.7f eps=%.7f)\n", line, expr,
                static_cast<double>(actual), static_cast<double>(expected), static_cast<double>(diff),
                static_cast<double>(eps));
    }
}

#define EXPECT(expr) Check((expr), #expr, __LINE__)
#define EXPECT_NEAR(a, e, eps) CheckNear((a), (e), (eps), #a " ~= " #e, __LINE__)

// Exact C++ mirror of particle_analytic_common.slang operating ONLY on raw 128 B UBO words
// and raw R32Float curve texels to assert 1:1 bit/equation parity with analytic_eval.cpp.
struct ShaderMirrorOutput {
    Vec2 simCenter{0.0f, 0.0f};
    Vec2 viewportPos{0.0f, 0.0f};
    float depth = 0.0f;
    Vec2 uv{0.0f, 0.0f};
    float color[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};

[[nodiscard]] float MirrorFetchCurveTexel(Span<const float> texels, uint32_t col, uint32_t row,
                                          uint32_t tableHeight) noexcept {
    if (col >= kAnalyticCurveTableWidth || row >= tableHeight) {
        return 0.0f;
    }
    return texels[static_cast<size_t>(row) * kAnalyticCurveTableWidth + col];
}

[[nodiscard]] Vec2 MirrorSampleAnalyticCurve(Span<const float> texels, uint32_t row, uint32_t recordCount,
                                             uint32_t tableHeight, float u) noexcept {
    const uint32_t count = recordCount > 0u ? recordCount : 1u;
    uint32_t lo = 0u;
    uint32_t hi = count;
    for (uint32_t iter = 0u; iter < 6u; ++iter) {
        if ((hi - lo) <= 1u) {
            break;
        }
        const uint32_t mid = (lo + hi) >> 1u;
        const float uMid = MirrorFetchCurveTexel(texels, mid * 4u, row, tableHeight);
        if (uMid <= u) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    const uint32_t baseCol = lo * 4u;
    const float u0 = MirrorFetchCurveTexel(texels, baseCol + 0u, row, tableHeight);
    const float v0 = MirrorFetchCurveTexel(texels, baseCol + 1u, row, tableHeight);
    const float m = MirrorFetchCurveTexel(texels, baseCol + 2u, row, tableHeight);
    const float j0 = MirrorFetchCurveTexel(texels, baseCol + 3u, row, tableHeight);
    const float q = u - u0;
    return Vec2(v0 + m * q, j0 + q * (v0 + 0.5f * m * q));
}

[[nodiscard]] Vec2 MirrorSampleOptional(Span<const float> texels, uint32_t row, uint32_t count, uint32_t height,
                                        float u, float defVal) noexcept {
    if (count == 0u) {
        return Vec2(defVal, 0.0f);
    }
    return MirrorSampleAnalyticCurve(texels, row, count, height, u);
}

[[nodiscard]] ShaderMirrorOutput MirrorEvaluateSlangVertex(const AnalyticGeomVertex& localV,
                                                           const AnalyticBirthRecord& rec,
                                                           const AnalyticFrameUniforms& ubo,
                                                           Span<const float> curveTexels) noexcept {
    uint32_t rawU[32]{};
    float rawF[32]{};
    memcpy(rawU, &ubo, sizeof(rawU));
    memcpy(rawF, &ubo, sizeof(rawF));

    const uint32_t completedStepLo = rawU[0];
    const uint32_t seedLo = rawU[1];
    const uint32_t seedHi = rawU[2];
    const uint32_t emitterIdLo = rawU[3];
    const uint32_t emitterIdHi = rawU[4];

    const uint32_t stepDelta = completedStepLo - rec.birthStepLo;
    const float t = static_cast<float>(stepDelta) * rawF[8];
    const float lifetime = rec.lifetimeSec;
    float u = 0.0f;
    if (lifetime > 0.0f) {
        u = t / lifetime;
        if (u < 0.0f) u = 0.0f;
        if (u > 1.0f) u = 1.0f;
    }

    const uint32_t velXRow = rawU[5] & 0xFFFFu;
    const uint32_t colorRRow = (rawU[5] >> 16u) & 0xFFFFu;
    const uint32_t velYRow = rawU[6] & 0xFFFFu;
    const uint32_t colorGRow = (rawU[6] >> 16u) & 0xFFFFu;
    const uint32_t alphaRow = rawU[7] & 0xFFFFu;
    const uint32_t colorBRow = (rawU[7] >> 16u) & 0xFFFFu;
    const uint32_t sizeMinRow = rawU[24] & 0xFFFFu;
    const uint32_t angVelRow = (rawU[24] >> 16u) & 0xFFFFu;
    const uint32_t sizeMaxRow = rawU[25] & 0xFFFFu;
    const uint32_t flipFpsFixed8 = (rawU[25] >> 16u) & 0xFFFFu;

    const uint32_t velXCnt = rawU[20] & 0xFFu;
    const uint32_t colorRCnt = (rawU[20] >> 8u) & 0xFFu;
    const uint32_t colorGCnt = (rawU[20] >> 16u) & 0xFFu;
    const uint32_t colorBCnt = (rawU[20] >> 24u) & 0xFFu;
    const uint32_t velYCnt = rawU[21] & 0xFFu;
    const uint32_t angVelCnt = (rawU[21] >> 8u) & 0xFFu;
    const uint32_t flags = (rawU[21] >> 16u) & 0xFFFFu;
    const uint32_t alphaCnt = rawU[22] & 0xFFu;
    const uint32_t flipCols = (rawU[22] >> 8u) & 0xFFu;
    const uint32_t flipRows = (rawU[22] >> 16u) & 0xFFu;
    const uint32_t flipStart = (rawU[22] >> 24u) & 0xFFu;
    const uint32_t tableHeight = rawU[23] & 0xFFFFu;
    const uint32_t flipFrames = (rawU[23] >> 16u) & 0xFFFFu;
    const uint32_t sizeMinCnt = rawU[26] & 0xFFu;
    const uint32_t stretchMaxFixed8 = (rawU[26] >> 8u) & 0xFFFFu;
    const uint32_t sizeMaxCnt = rawU[27] & 0xFFu;

    const Vec2 velXSample = MirrorSampleOptional(curveTexels, velXRow, velXCnt, tableHeight, u, 0.0f);
    const Vec2 velYSample = MirrorSampleOptional(curveTexels, velYRow, velYCnt, tableHeight, u, 0.0f);
    const Vec2 alphaSample = MirrorSampleOptional(curveTexels, alphaRow, alphaCnt, tableHeight, u, 1.0f);
    const Vec2 sizeMinSample = MirrorSampleOptional(curveTexels, sizeMinRow, sizeMinCnt, tableHeight, u, 1.0f);
    const Vec2 sizeMaxSample = MirrorSampleOptional(curveTexels, sizeMaxRow, sizeMaxCnt, tableHeight, u, 1.0f);
    const Vec2 colorRSample = MirrorSampleOptional(curveTexels, colorRRow, colorRCnt, tableHeight, u, 1.0f);
    const Vec2 colorGSample = MirrorSampleOptional(curveTexels, colorGRow, colorGCnt, tableHeight, u, 1.0f);
    const Vec2 colorBSample = MirrorSampleOptional(curveTexels, colorBRow, colorBCnt, tableHeight, u, 1.0f);
    const Vec2 angVelSample = MirrorSampleOptional(curveTexels, angVelRow, angVelCnt, tableHeight, u, 0.0f);

    const float wSizeX = AnalyticRandom01(seedLo, seedHi, emitterIdLo, emitterIdHi, rec.birthSeqLo, rec.birthSeqHi,
                                          kRngChannelSizeCurveWeightX);
    float wSizeY = wSizeX;
    if ((flags & AnalyticFeature_SizeSeparateXY) != 0u) {
        wSizeY = AnalyticRandom01(seedLo, seedHi, emitterIdLo, emitterIdHi, rec.birthSeqLo, rec.birthSeqHi,
                                  kRngChannelSizeCurveWeightY);
    }
    Vec2 effSize(rec.sizeX * (sizeMinSample.x + (sizeMaxSample.x - sizeMinSample.x) * wSizeX),
                 rec.sizeY * (sizeMinSample.x + (sizeMaxSample.x - sizeMinSample.x) * wSizeY));

    Vec2 orbitOffset(0.0f, 0.0f);
    Vec2 orbitVel(0.0f, 0.0f);
    if (rec.orbitRadius != 0.0f) {
        const float th0 = rec.orbitPhase;
        const float th1 = th0 + rawF[11] * t;
        orbitOffset = Vec2((cosf(th1) - cosf(th0)) * rec.orbitRadius, (sinf(th1) - sinf(th0)) * rec.orbitRadius);
        orbitVel = Vec2(-sinf(th1) * (rec.orbitRadius * rawF[11]), cosf(th1) * (rec.orbitRadius * rawF[11]));
    }

    const float halfT2 = 0.5f * t * t;
    const Vec2 center(rec.posX + rec.velX * t + rawF[9] * halfT2 + lifetime * velXSample.y + orbitOffset.x,
                      rec.posY + rec.velY * t + rawF[10] * halfT2 + lifetime * velYSample.y + orbitOffset.y);
    const Vec2 vel(rec.velX + rawF[9] * t + velXSample.x + orbitVel.x,
                   rec.velY + rawF[10] * t + velYSample.x + orbitVel.y);

    const float angle = rec.initAngle + rec.baseAngularVel * t + lifetime * angVelSample.y;
    float c = cosf(angle);
    float s = sinf(angle);
    if ((flags & AnalyticFeature_VelocityStretch) != 0u) {
        const float speed = sqrtf(vel.x * vel.x + vel.y * vel.y);
        float stretch = rawF[19] + speed * rawF[15];
        if (stretchMaxFixed8 > 0u) {
            const float maxSt = static_cast<float>(stretchMaxFixed8) * (1.0f / 256.0f);
            if (stretch > maxSt) stretch = maxSt;
        }
        if (stretch < 0.0f) stretch = 0.0f;
        effSize.x *= stretch;
        if (speed > 1e-5f) {
            c = vel.x / speed;
            s = vel.y / speed;
        }
    }

    const Vec2 scaled(localV.x * effSize.x, localV.y * effSize.y);
    const Vec2 simPos(center.x + scaled.x * c - scaled.y * s, center.y + scaled.x * s + scaled.y * c);
    const Vec2 vpPos(rawF[12] * simPos.x + rawF[13] * simPos.y + rawF[14],
                     rawF[16] * simPos.x + rawF[17] * simPos.y + rawF[18]);

    Vec2 outUv(localV.u, localV.v);
    if (flipCols > 0u && flipRows > 0u && (flipCols > 1u || flipRows > 1u)) {
        const uint32_t totalCells = flipCols * flipRows;
        const uint32_t effStart = flipStart < totalCells ? flipStart : (totalCells - 1u);
        const uint32_t maxAvail = totalCells - effStart;
        uint32_t effFrames = (flipFrames == 0u || flipFrames > maxAvail) ? maxAvail : flipFrames;
        if (effFrames == 0u) effFrames = 1u;
        uint32_t rndOff = 0u;
        if ((flags & AnalyticFeature_FlipbookRandomStart) != 0u) {
            rndOff = AnalyticHashChannel(seedLo, seedHi, emitterIdLo, emitterIdHi, rec.birthSeqLo, rec.birthSeqHi,
                                         kRngChannelFlipbookStart) %
                     effFrames;
        }
        uint32_t rawFrame = 0u;
        if ((flags & AnalyticFeature_FlipbookUseFps) != 0u && flipFpsFixed8 > 0u) {
            const float fps = static_cast<float>(flipFpsFixed8) * (1.0f / 256.0f);
            const float rf = floorf((t > 0.0f ? t : 0.0f) * fps);
            rawFrame = rf > 0.0f ? static_cast<uint32_t>(rf) : 0u;
        } else {
            const uint32_t idx = static_cast<uint32_t>(floorf(u * static_cast<float>(effFrames)));
            rawFrame = idx < effFrames ? idx : (effFrames - 1u);
        }
        const uint32_t combined = rndOff + rawFrame;
        const uint32_t localFrame =
            ((flags & AnalyticFeature_FlipbookLoop) != 0u) ? (combined % effFrames)
                                                           : (combined < effFrames ? combined : (effFrames - 1u));
        const uint32_t cell = effStart + localFrame;
        const uint32_t col = cell % flipCols;
        const uint32_t row = cell / flipCols;
        float lu = localV.u < 0.0f ? 0.0f : (localV.u > 1.0f ? 1.0f : localV.u);
        float lv = localV.v < 0.0f ? 0.0f : (localV.v > 1.0f ? 1.0f : localV.v);
        const float uMin = static_cast<float>(col) / static_cast<float>(flipCols);
        const float vMin = static_cast<float>(row) / static_cast<float>(flipRows);
        const float uMax = static_cast<float>(col + 1u) / static_cast<float>(flipCols);
        const float vMax = static_cast<float>(row + 1u) / static_cast<float>(flipRows);
        outUv = Vec2(uMin + (uMax - uMin) * lu, vMin + (vMax - vMin) * lv);
    }

    const float r0 = static_cast<float>(rec.initialColorRGBA & 0xFFu) / 255.0f;
    const float g0 = static_cast<float>((rec.initialColorRGBA >> 8u) & 0xFFu) / 255.0f;
    const float b0 = static_cast<float>((rec.initialColorRGBA >> 16u) & 0xFFu) / 255.0f;
    const float a0 = static_cast<float>((rec.initialColorRGBA >> 24u) & 0xFFu) / 255.0f;
    const float vr = static_cast<float>(localV.colorRGBA & 0xFFu) / 255.0f;
    const float vg = static_cast<float>((localV.colorRGBA >> 8u) & 0xFFu) / 255.0f;
    const float vb = static_cast<float>((localV.colorRGBA >> 16u) & 0xFFu) / 255.0f;
    const float va = static_cast<float>((localV.colorRGBA >> 24u) & 0xFFu) / 255.0f;

    ShaderMirrorOutput out{};
    out.simCenter = center;
    out.viewportPos = vpPos;
    out.depth = rec.depth;
    out.uv = outUv;
    out.color[0] = r0 * rawF[28] * colorRSample.x * vr;
    out.color[1] = g0 * rawF[29] * colorGSample.x * vg;
    out.color[2] = b0 * rawF[30] * colorBSample.x * vb;
    out.color[3] = a0 * rawF[31] * alphaSample.x * va;
    if ((flags & AnalyticFeature_PremultiplyAlpha) != 0u) {
        out.color[0] *= out.color[3];
        out.color[1] *= out.color[3];
        out.color[2] *= out.color[3];
    }
    return out;
}

// ============================================================================
// Test 1: CPU-vs-Analytic Eval Parity (Color/Alpha Gradient, Size-over-Life,
//         Angular Velocity Integral, Velocity-Aligned Stretch, Flipbook, Shader Mirror)
// ============================================================================
void TestCpuVsAnalyticEvalParity(AllocatorContext alloc) noexcept {
    AnalyticEmitterConfig cfg{};
    cfg.emitterId = 101u;
    cfg.instanceSeed = UINT64_C(0x1122334455667788);
    cfg.maxParticles = 16u;
    cfg.stepHz = 60u;
    cfg.acceleration = Vec2(12.0f, -6.0f);
    cfg.orbitAngularVel = 1.5f;
    cfg.tintRGBA[0] = 0.9f;
    cfg.tintRGBA[1] = 0.8f;
    cfg.tintRGBA[2] = 1.0f;
    cfg.tintRGBA[3] = 0.95f;
    cfg.blendMode = static_cast<uint8_t>(BlendMode::PremultipliedAlpha);
    cfg.useSeparateSizeXYWeight = true;
    cfg.stretch.enabled = false;
    cfg.flipbook.columns = 4u;
    cfg.flipbook.rows = 2u;
    cfg.flipbook.frameCount = 8u;
    cfg.flipbook.startFrame = 0u;
    cfg.flipbook.fps = 0.0f;
    cfg.flipbook.loop = true;

    AnalyticParticleEmitter em;
    EXPECT(em.Initialize(alloc, cfg, 1u).IsOk());

    // Bake color/alpha gradient (red->green->blue with step alpha at 0.5)
    const AnalyticColorGradientKey gradKeys[3] = {
        {0.0f, 1.0f, 0.2f, 0.0f, 0.25f, false},
        {0.5f, 0.2f, 1.0f, 0.4f, 1.0f, false},
        {1.0f, 0.0f, 0.4f, 1.0f, 0.0f, false},
    };
    EXPECT(em.CurvePage().BakeColorGradientSlice(em.CurveSlice(), Span<const AnalyticColorGradientKey>(gradKeys, 3u)).IsOk());

    // Bake dual size-over-life curves
    const AnalyticCurveKey sizeMinKeys[2] = {{0.0f, 0.5f, false}, {1.0f, 1.5f, false}};
    const AnalyticCurveKey sizeMaxKeys[2] = {{0.0f, 1.0f, false}, {1.0f, 3.0f, false}};
    EXPECT(em.CurvePage()
               .BakeSizeOverLifeSlice(em.CurveSlice(), Span<const AnalyticCurveKey>(sizeMinKeys, 2u),
                                      Span<const AnalyticCurveKey>(sizeMaxKeys, 2u))
               .IsOk());

    // Bake angular velocity curve: omega(u) = 4*u over L = 2.0 s -> integral J(u) = 2*u^2 -> angle offset = L*J(u) = 4*u^2
    const AnalyticCurveKey angVelKeys[2] = {{0.0f, 0.0f, false}, {1.0f, 4.0f, false}};
    EXPECT(em.CurvePage().BakeAngularVelocitySlice(em.CurveSlice(), Span<const AnalyticCurveKey>(angVelKeys, 2u)).IsOk());

    // Bake velocity offset curve: velX(u) = 6*u -> integral J(u) = 3*u^2
    const AnalyticCurveKey velXKeys[2] = {{0.0f, 0.0f, false}, {1.0f, 6.0f, false}};
    const AnalyticCurveKey velYKeys[2] = {{0.0f, -2.0f, false}, {1.0f, -2.0f, false}};
    EXPECT(em.CurvePage()
               .BakeVelocityOverLifeSlice(em.CurveSlice(), Span<const AnalyticCurveKey>(velXKeys, 2u),
                                          Span<const AnalyticCurveKey>(velYKeys, 2u))
               .IsOk());
    em.CurvePage().FinalizeDigest();

    // Test across 32-bit birthStepLo wraparound!
    const uint64_t birthStep = UINT64_C(0xFFFFFFE0);
    EXPECT(em.AdvanceToStep(birthStep).IsOk());

    AnalyticBirthRecord rec{};
    rec.posX = 25.0f;
    rec.posY = -10.0f;
    rec.velX = 4.0f;
    rec.velY = 8.0f;
    rec.sizeX = 12.0f;
    rec.sizeY = 6.0f;
    rec.initAngle = 0.3f;
    rec.baseAngularVel = 1.0f;
    rec.lifetimeSec = 2.0f;
    rec.depth = 0.25f;
    rec.orbitRadius = 3.0f;
    rec.orbitPhase = 0.5f;
    rec.initialColorRGBA = PackRGBA8(255u, 200u, 150u, 255u);

    uint32_t slot = 0u;
    uint64_t seq = 0u;
    EXPECT(em.TrySpawnParticle(rec, 120u, slot, seq).Value());

    // Step to u = 0.5 (60 steps = 1.0 s -> completedStepLo wraps past 0!)
    EXPECT(em.AdvanceToStep(birthStep + 60u).IsOk());
    Mat3 affine = Mat3::Identity();
    affine.m[0][0] = 2.0f;
    affine.m[0][2] = 100.0f;
    affine.m[1][1] = 1.5f;
    affine.m[1][2] = 50.0f;

    const AnalyticFrameUniforms ubo = em.BuildFrameUniforms(affine);
    const AnalyticBirthRecord& storedRec = em.BirthPool().LogicalSlots()[slot].record;
    const AnalyticEvaluatedParticle p =
        EvaluateAnalyticParticle(storedRec, ubo, em.CurvePage(), cfg.blendMode);

    // Verify exact analytic math at t = 1.0s, u = 0.5:
    EXPECT(p.stepDelta == 60u);
    EXPECT_NEAR(p.ageSec, 1.0f, 1e-6f);
    EXPECT_NEAR(p.normalizedAge, 0.5f, 1e-6f);

    // Angular velocity integral: J(0.5) = 2 * 0.25 = 0.5; angle = 0.3 + 1.0*1.0 + 2.0*0.5 = 2.3 rad
    EXPECT_NEAR(p.rotationRad, 2.3f, 1e-5f);
    EXPECT_NEAR(p.angularVelocity, 1.0f + 2.0f, 1e-5f);

    // Color gradient at u = 0.5: (0.2, 1.0, 0.4, 1.0)
    EXPECT_NEAR(p.colorMultiplierRGB[0], 0.2f, 1e-5f);
    EXPECT_NEAR(p.colorMultiplierRGB[1], 1.0f, 1e-5f);
    EXPECT_NEAR(p.colorMultiplierRGB[2], 0.4f, 1e-5f);
    EXPECT_NEAR(p.alphaMultiplier, 1.0f, 1e-5f);

    // Separate XY size weights must differ (channels 34 vs 35)
    EXPECT(fabsf(p.sizeRandomWeight - p.sizeRandomWeightY) > 1e-5f);

    // Compare CPU EvaluateAnalyticVertex vs ShaderMirrorOutput across all 4 quad corners (bit-exact / 1e-6)!
    const AnalyticUnitQuadData quad = MakeAnalyticUnitQuad();
    for (uint32_t v = 0u; v < 4u; ++v) {
        const AnalyticEvaluatedVertex cpuV =
            EvaluateAnalyticVertex(quad.vertices[v], storedRec, ubo, em.CurvePage(), cfg.blendMode);
        const ShaderMirrorOutput gpuV =
            MirrorEvaluateSlangVertex(quad.vertices[v], storedRec, ubo, em.CurvePage().Texels());
        EXPECT_NEAR(cpuV.viewportPos.x, gpuV.viewportPos.x, 1e-5f);
        EXPECT_NEAR(cpuV.viewportPos.y, gpuV.viewportPos.y, 1e-5f);
        EXPECT_NEAR(cpuV.u, gpuV.uv.x, 1e-6f);
        EXPECT_NEAR(cpuV.v, gpuV.uv.y, 1e-6f);
        for (uint32_t c = 0u; c < 4u; ++c) {
            EXPECT_NEAR(cpuV.linearRGBA[c], gpuV.color[c], 1e-6f);
        }
    }

    // Velocity-aligned stretch billboard parity (both moving and zero-velocity fallback + maxStretch clamp)
    {
        AnalyticEmitterConfig stCfg{};
        stCfg.emitterId = 102u;
        stCfg.instanceSeed = 777u;
        stCfg.maxParticles = 4u;
        stCfg.stepHz = 60u;
        stCfg.stretch.enabled = true;
        stCfg.stretch.lengthScale = 1.5f;
        stCfg.stretch.velocityScale = 0.25f;
        stCfg.stretch.maxStretch = 4.0f;

        AnalyticParticleEmitter stEm;
        EXPECT(stEm.Initialize(alloc, stCfg, 1u).IsOk());

        // Moving along (30, 40) -> speed = 50 -> raw stretch = 1.5 + 12.5 = 14.0 -> clamped to 4.0!
        AnalyticBirthRecord fastRec{};
        fastRec.posX = 0.0f;
        fastRec.posY = 0.0f;
        fastRec.velX = 30.0f;
        fastRec.velY = 40.0f;
        fastRec.sizeX = 10.0f;
        fastRec.sizeY = 4.0f;
        fastRec.lifetimeSec = 2.0f;
        uint32_t sFast = 0u;
        uint64_t qFast = 0u;
        EXPECT(stEm.TrySpawnParticle(fastRec, 120u, sFast, qFast).Value());

        // Zero-velocity particle -> must NOT produce NaN, falls back to initAngle rotation!
        AnalyticBirthRecord stillRec{};
        stillRec.posX = 10.0f;
        stillRec.posY = 20.0f;
        stillRec.velX = 0.0f;
        stillRec.velY = 0.0f;
        stillRec.sizeX = 10.0f;
        stillRec.sizeY = 4.0f;
        stillRec.initAngle = 0.5f;
        stillRec.lifetimeSec = 2.0f;
        uint32_t sStill = 0u;
        uint64_t qStill = 0u;
        EXPECT(stEm.TrySpawnParticle(stillRec, 120u, sStill, qStill).Value());

        const AnalyticFrameUniforms stUbo = stEm.BuildFrameUniforms(Mat3::Identity());
        const AnalyticEvaluatedParticle pFast =
            EvaluateAnalyticParticle(stEm.BirthPool().LogicalSlots()[sFast].record, stUbo, stEm.CurvePage());
        EXPECT(pFast.velocityAligned);
        EXPECT_NEAR(pFast.stretchFactor, 4.0f, 1e-2f);
        EXPECT_NEAR(pFast.effectiveSize.x, 40.0f, 0.1f);
        EXPECT_NEAR(pFast.effectiveSize.y, 4.0f, 1e-5f);
        EXPECT_NEAR(pFast.axisCos, 0.6f, 1e-6f);
        EXPECT_NEAR(pFast.axisSin, 0.8f, 1e-6f);

        const AnalyticEvaluatedParticle pStill =
            EvaluateAnalyticParticle(stEm.BirthPool().LogicalSlots()[sStill].record, stUbo, stEm.CurvePage());
        EXPECT(!pStill.velocityAligned);
        EXPECT_NEAR(pStill.stretchFactor, 1.5f, 1e-5f);
        EXPECT_NEAR(pStill.axisCos, cosf(0.5f), 1e-6f);
        EXPECT_NEAR(pStill.axisSin, sinf(0.5f), 1e-6f);

        // Verify vertex parity with Slang shader mirror on stretched quad
        for (uint32_t v = 0u; v < 4u; ++v) {
            const AnalyticEvaluatedVertex cpuV = EvaluateAnalyticVertex(
                quad.vertices[v], stEm.BirthPool().LogicalSlots()[sFast].record, stUbo, stEm.CurvePage());
            const ShaderMirrorOutput gpuV = MirrorEvaluateSlangVertex(
                quad.vertices[v], stEm.BirthPool().LogicalSlots()[sFast].record, stUbo, stEm.CurvePage().Texels());
            EXPECT_NEAR(cpuV.viewportPos.x, gpuV.viewportPos.x, 1e-5f);
            EXPECT_NEAR(cpuV.viewportPos.y, gpuV.viewportPos.y, 1e-5f);
        }
    }

    // Age clamping edge case: lifetimeSec <= 0 must clamp u = 0 cleanly in both CPU and Slang mirror
    {
        AnalyticBirthRecord zeroLife = storedRec;
        zeroLife.lifetimeSec = 0.0f;
        const AnalyticEvaluatedParticle pZero =
            EvaluateAnalyticParticle(zeroLife, ubo, em.CurvePage(), cfg.blendMode);
        EXPECT_NEAR(pZero.normalizedAge, 0.0f, 1e-6f);
        const AnalyticEvaluatedVertex cpuV =
            EvaluateAnalyticVertex(quad.vertices[0], zeroLife, ubo, em.CurvePage(), cfg.blendMode);
        const ShaderMirrorOutput gpuV =
            MirrorEvaluateSlangVertex(quad.vertices[0], zeroLife, ubo, em.CurvePage().Texels());
        EXPECT_NEAR(cpuV.viewportPos.x, gpuV.viewportPos.x, 1e-5f);
        EXPECT_NEAR(cpuV.u, gpuV.uv.x, 1e-6f);
    }
}

// ============================================================================
// Test 2: Flipbook / Atlas Frame-over-Life UV Stepping & Strict Bounds
// ============================================================================
void TestFlipbookUvBounds(AllocatorContext alloc) noexcept {
    // 2a. Normalized-age stepping on 4x4 atlas sub-range: startFrame=4, frameCount=6 (cells 4..9)
    {
        AnalyticEmitterConfig cfg{};
        cfg.emitterId = 201u;
        cfg.instanceSeed = 999u;
        cfg.maxParticles = 4u;
        cfg.stepHz = 60u;
        cfg.flipbook.columns = 4u;
        cfg.flipbook.rows = 4u;
        cfg.flipbook.startFrame = 4u;
        cfg.flipbook.frameCount = 6u;
        cfg.flipbook.fps = 0.0f;
        cfg.flipbook.loop = false;
        cfg.flipbook.randomStartFrame = false;

        AnalyticParticleEmitter em;
        EXPECT(em.Initialize(alloc, cfg, 1u).IsOk());
        AnalyticBirthRecord rec{};
        rec.lifetimeSec = 1.0f;
        rec.sizeX = 16.0f;
        rec.sizeY = 16.0f;
        uint32_t slot = 0u;
        uint64_t seq = 0u;
        EXPECT(em.TrySpawnParticle(rec, 60u, slot, seq).Value());

        const AnalyticUnitQuadData quad = MakeAnalyticUnitQuad();
        for (uint32_t step = 0u; step <= 60u; ++step) {
            EXPECT(em.AdvanceToStep(step).IsOk());
            const AnalyticFrameUniforms ubo = em.BuildFrameUniforms(Mat3::Identity());
            const AnalyticBirthRecord& srec = em.BirthPool().LogicalSlots()[slot].record;
            const AnalyticEvaluatedParticle p = EvaluateAnalyticParticle(srec, ubo, em.CurvePage());

            EXPECT(p.flipbook.active);
            EXPECT(p.flipbook.frameIndex < 6u);
            EXPECT(p.flipbook.cellIndex >= 4u && p.flipbook.cellIndex <= 9u);
            EXPECT(p.flipbook.col < 4u && p.flipbook.row < 4u);
            EXPECT(p.flipbook.uvMin.x >= 0.0f && p.flipbook.uvMax.x <= 1.0f);
            EXPECT(p.flipbook.uvMin.y >= 0.0f && p.flipbook.uvMax.y <= 1.0f);
            EXPECT(p.flipbook.uvMax.x > p.flipbook.uvMin.x);
            EXPECT(p.flipbook.uvMax.y > p.flipbook.uvMin.y);

            if (step == 0u) {
                EXPECT(p.flipbook.cellIndex == 4u); // col=0, row=1
                EXPECT_NEAR(p.flipbook.uvMin.x, 0.0f, 1e-6f);
                EXPECT_NEAR(p.flipbook.uvMin.y, 0.25f, 1e-6f);
            } else if (step == 60u) {
                // u == 1.0 clamps to last frame (frame 5 -> cell 9 -> col=1, row=2), NEVER out of bounds!
                EXPECT(p.flipbook.frameIndex == 5u);
                EXPECT(p.flipbook.cellIndex == 9u);
                EXPECT_NEAR(p.flipbook.uvMin.x, 0.25f, 1e-6f);
                EXPECT_NEAR(p.flipbook.uvMin.y, 0.5f, 1e-6f);
            }

            // Check vertex UV bounds & out-of-range local UV clamping
            for (uint32_t v = 0u; v < 4u; ++v) {
                const AnalyticEvaluatedVertex ev = EvaluateAnalyticVertex(quad.vertices[v], srec, ubo, em.CurvePage());
                EXPECT(ev.u >= p.flipbook.uvMin.x - 1e-6f && ev.u <= p.flipbook.uvMax.x + 1e-6f);
                EXPECT(ev.v >= p.flipbook.uvMin.y - 1e-6f && ev.v <= p.flipbook.uvMax.y + 1e-6f);
                EXPECT(ev.u >= 0.0f && ev.u <= 1.0f && ev.v >= 0.0f && ev.v <= 1.0f);
            }
            AnalyticGeomVertex oobVert = quad.vertices[0];
            oobVert.u = -0.5f;
            oobVert.v = 2.5f;
            const AnalyticEvaluatedVertex clampedEv = EvaluateAnalyticVertex(oobVert, srec, ubo, em.CurvePage());
            EXPECT_NEAR(clampedEv.u, p.flipbook.uvMin.x, 1e-6f);
            EXPECT_NEAR(clampedEv.v, p.flipbook.uvMax.y, 1e-6f);
        }
    }

    // 2b. FPS stepping with loop=true vs loop=false, plus deterministic randomStartFrame (birthSeqLo & Hi)
    {
        AnalyticEmitterConfig cfg{};
        cfg.emitterId = 202u;
        cfg.instanceSeed = 12345u;
        cfg.maxParticles = 4u;
        cfg.stepHz = 60u;
        cfg.flipbook.columns = 3u;
        cfg.flipbook.rows = 2u;
        cfg.flipbook.frameCount = 6u;
        cfg.flipbook.fps = 12.0f; // 1 frame every 5 steps
        cfg.flipbook.loop = true;
        cfg.flipbook.randomStartFrame = false;

        AnalyticParticleEmitter emLoop;
        EXPECT(emLoop.Initialize(alloc, cfg, 1u).IsOk());
        cfg.flipbook.loop = false;
        AnalyticParticleEmitter emClamp;
        EXPECT(emClamp.Initialize(alloc, cfg, 1u).IsOk());

        AnalyticBirthRecord rec{};
        rec.lifetimeSec = 5.0f;
        uint32_t s0 = 0u, s1 = 0u;
        uint64_t q0 = 0u, q1 = 0u;
        EXPECT(emLoop.TrySpawnParticle(rec, 300u, s0, q0).Value());
        EXPECT(emClamp.TrySpawnParticle(rec, 300u, s1, q1).Value());

        // Step 35 -> age = 35/60 s -> 35/60 * 12 = 7 frames -> loop gives 7 % 6 = 1, clamp gives 5!
        EXPECT(emLoop.AdvanceToStep(35u).IsOk());
        EXPECT(emClamp.AdvanceToStep(35u).IsOk());
        const auto pLoop = EvaluateAnalyticParticle(emLoop.BirthPool().LogicalSlots()[s0].record,
                                                    emLoop.BuildFrameUniforms(Mat3::Identity()), emLoop.CurvePage());
        const auto pClamp = EvaluateAnalyticParticle(emClamp.BirthPool().LogicalSlots()[s1].record,
                                                     emClamp.BuildFrameUniforms(Mat3::Identity()), emClamp.CurvePage());
        EXPECT(pLoop.flipbook.frameIndex == 1u);
        EXPECT(pClamp.flipbook.frameIndex == 5u);

        // Random start frame sensitivity to birthSeqHi
        AnalyticEmitterConfig rndCfg = cfg;
        rndCfg.flipbook.loop = true;
        rndCfg.flipbook.randomStartFrame = true;
        AnalyticParticleEmitter emRnd;
        EXPECT(emRnd.Initialize(alloc, rndCfg, 1u).IsOk());
        const AnalyticFrameUniforms rndUbo = emRnd.BuildFrameUniforms(Mat3::Identity());
        AnalyticBirthRecord rA{};
        rA.lifetimeSec = 2.0f;
        rA.birthSeqLo = 3u;
        rA.birthSeqHi = 0u;
        uint32_t seenMask = 0u;
        for (uint32_t hi = 0u; hi < 16u; ++hi) {
            rA.birthSeqHi = hi;
            const AnalyticFlipbookEval fb = EvaluateAnalyticFlipbook(rA, rndUbo, 0.0f, 0.0f);
            EXPECT(fb.active && fb.frameIndex < 6u);
            seenMask |= (1u << fb.frameIndex);
        }
        // Multiple distinct start frames must be produced across birthSeqHi variations.
        EXPECT((seenMask & (seenMask - 1u)) != 0u);
    }

    // 2c. Invalid flipbook configurations are strictly rejected
    {
        AnalyticFlipbookConfig badCols{};
        badCols.columns = 0u;
        badCols.rows = 2u;
        badCols.frameCount = 2u;
        EXPECT(!ValidateAnalyticFlipbookConfig(badCols));

        AnalyticFlipbookConfig badFrames{};
        badFrames.columns = 2u;
        badFrames.rows = 2u;
        badFrames.frameCount = 5u; // > 2*2
        EXPECT(!ValidateAnalyticFlipbookConfig(badFrames));

        AnalyticFlipbookConfig badStart{};
        badStart.columns = 2u;
        badStart.rows = 2u;
        badStart.frameCount = 2u;
        badStart.startFrame = 4u; // >= totalCells
        EXPECT(!ValidateAnalyticFlipbookConfig(badStart));

        AnalyticFlipbookConfig badFps{};
        badFps.columns = 2u;
        badFps.rows = 2u;
        badFps.frameCount = 4u;
        badFps.fps = -1.0f;
        EXPECT(!ValidateAnalyticFlipbookConfig(badFps));
    }
}

// ============================================================================
// Test 3: Multi-Emitter Birth-Page Batching, Per-Emitter Curve Slices &
//         High-Age Off-Screen Culling Slot Reclamation (Zero Leaked Slots)
// ============================================================================
void TestMultiEmitterBatchingAndOffscreenHighAgeReclamation(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc devDesc{};
    devDesc.backend = rhi::BackendType::Null;
    devDesc.enableValidation = true;
    auto devRes = rhi::NullDevice::Create(alloc, devDesc);
    EXPECT(devRes.IsOk());
    Unique<rhi::NullDevice> device = std::move(devRes.Value());

    AnalyticMultiEmitterBatch batch;
    EXPECT(batch.Initialize(alloc, 4u, 1u).IsOk());
    // 4 emitters * 9 rows = 36 rows -> pow2 height 64
    EXPECT(batch.SharedCurvePage().Height() == 64u);

    // Emitter 0: Color gradient + angular vel curve, cap 8, positioned near (50, 50)
    AnalyticEmitterConfig c0{};
    c0.emitterId = 10u;
    c0.instanceSeed = 1001u;
    c0.maxParticles = 8u;
    c0.stepHz = 60u;
    const auto idx0 = batch.AddEmitter(c0);
    EXPECT(idx0.IsOk() && idx0.Value() == 0u);

    // Emitter 1: Velocity-aligned stretch billboard, cap 6, positioned near (500, 500)
    AnalyticEmitterConfig c1{};
    c1.emitterId = 20u;
    c1.instanceSeed = 1002u;
    c1.maxParticles = 6u;
    c1.stepHz = 60u;
    c1.stretch.enabled = true;
    c1.stretch.lengthScale = 1.0f;
    c1.stretch.velocityScale = 0.2f;
    c1.stretch.maxStretch = 5.0f;
    const auto idx1 = batch.AddEmitter(c1);
    EXPECT(idx1.IsOk() && idx1.Value() == 1u);

    // Emitter 2: Flipbook atlas 4x2 + size-over-life, cap 10, positioned near (60, 60)
    AnalyticEmitterConfig c2{};
    c2.emitterId = 30u;
    c2.instanceSeed = 1003u;
    c2.maxParticles = 10u;
    c2.stepHz = 60u;
    c2.flipbook.columns = 4u;
    c2.flipbook.rows = 2u;
    c2.flipbook.frameCount = 8u;
    const auto idx2 = batch.AddEmitter(c2);
    EXPECT(idx2.IsOk() && idx2.Value() == 2u);

    // Stateful emitter MUST be rejected from batch with specific reason code!
    {
        AnalyticEmitterConfig badStateful = c0;
        badStateful.emitterId = 99u;
        badStateful.statefulModuleMask = AnalyticStateful_NoiseCurl;
        AnalyticEligibilityResult elig{};
        const auto badRes = batch.AddEmitter(badStateful, &elig);
        EXPECT(badRes.IsErr());
        EXPECT(!elig.eligible);
        EXPECT(elig.firstRejectReason == AnalyticRejectReason::StatefulNoiseCurl);
        EXPECT(elig.recommendedFallback == AnalyticFallbackTarget::ComputeOrCpu);
        EXPECT(batch.EmitterCount() == 3u); // Unchanged!
    }

    // Verify disjoint curve-table slices & disjoint birth-page slot offsets
    AnalyticParticleEmitter* em0 = batch.TryGetEmitter(0u);
    AnalyticParticleEmitter* em1 = batch.TryGetEmitter(1u);
    AnalyticParticleEmitter* em2 = batch.TryGetEmitter(2u);
    EXPECT(em0 != nullptr && em1 != nullptr && em2 != nullptr);
    EXPECT(em0->CurveSlice().baseRow == 0u);
    EXPECT(em1->CurveSlice().baseRow == 9u);
    EXPECT(em2->CurveSlice().baseRow == 18u);
    EXPECT(batch.EmitterSlotOffset(0u) == 0u);
    EXPECT(batch.EmitterSlotOffset(1u) == 8u);
    EXPECT(batch.EmitterSlotOffset(2u) == 14u);
    EXPECT(batch.TotalSlotCapacity() == 24u);
    EXPECT(batch.RequiredBirthBufferBytes() == 24u * kAnalyticBirthRecordBytes);

    // Bake distinct curves per emitter into the shared curve page (verify zero cross-slice bleed)
    const AnalyticColorGradientKey g0[2] = {{0.0f, 1.0f, 0.0f, 0.0f, 1.0f, false}, {1.0f, 0.0f, 0.0f, 1.0f, 0.5f, false}};
    EXPECT(batch.SharedCurvePage().BakeColorGradientSlice(em0->CurveSlice(), Span<const AnalyticColorGradientKey>(g0, 2u)).IsOk());
    const AnalyticCurveKey s2Min[2] = {{0.0f, 2.0f, false}, {1.0f, 4.0f, false}};
    const AnalyticCurveKey s2Max[2] = {{0.0f, 2.0f, false}, {1.0f, 4.0f, false}};
    EXPECT(batch.SharedCurvePage()
               .BakeSizeOverLifeSlice(em2->CurveSlice(), Span<const AnalyticCurveKey>(s2Min, 2u),
                                      Span<const AnalyticCurveKey>(s2Max, 2u))
               .IsOk());
    batch.SharedCurvePage().FinalizeDigest();

    // Verify em0 color gradient did NOT bleed into em1 or em2!
    EXPECT_NEAR(batch.SharedCurvePage().SampleRow(em0->CurveSlice().colorRRow, 0.5f).value, 0.5f, 1e-5f);
    EXPECT_NEAR(batch.SharedCurvePage().SampleRow(em1->CurveSlice().colorRRow, 0.5f).value, 1.0f, 1e-5f);
    EXPECT_NEAR(batch.SharedCurvePage().SampleRow(em2->CurveSlice().sizeMinRow, 0.5f).value, 3.0f, 1e-5f);
    EXPECT_NEAR(batch.SharedCurvePage().SampleRow(em0->CurveSlice().sizeMinRow, 0.5f).value, 1.0f, 1e-5f);

    // Create ONE shared GPU birth-page buffer covering all 24 slots (1536 B)
    rhi::BufferDesc sharedDesc{};
    sharedDesc.size = batch.RequiredBirthBufferBytes();
    sharedDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    auto sharedBufRes = device->CreateBuffer(sharedDesc);
    EXPECT(sharedBufRes.IsOk());
    const auto sharedPageRes = batch.RegisterSharedBirthPage(sharedBufRes.Value(), sharedDesc.size);
    EXPECT(sharedPageRes.IsOk());
    const uint32_t pageIdx = sharedPageRes.Value();

    // Fill ALL slots across all 3 emitters at step 0xFFFFFFF0 (near uint32 wraparound!)
    const uint64_t startStep = UINT64_C(0xFFFFFFF0);
    EXPECT(batch.AdvanceAllToStep(startStep).IsOk());

    for (uint32_t i = 0u; i < 8u; ++i) {
        AnalyticBirthRecord r{};
        r.posX = 50.0f + static_cast<float>(i);
        r.posY = 50.0f;
        r.sizeX = 8.0f;
        r.sizeY = 8.0f;
        r.lifetimeSec = 1.0f;
        uint32_t s = 0u;
        uint64_t q = 0u;
        EXPECT(em0->TrySpawnParticle(r, 60u, s, q).Value());
    }
    for (uint32_t i = 0u; i < 6u; ++i) {
        AnalyticBirthRecord r{};
        r.posX = 500.0f + static_cast<float>(i);
        r.posY = 500.0f;
        r.velX = 10.0f;
        r.sizeX = 8.0f;
        r.sizeY = 4.0f;
        r.lifetimeSec = 0.5f;
        uint32_t s = 0u;
        uint64_t q = 0u;
        EXPECT(em1->TrySpawnParticle(r, 30u, s, q).Value());
    }
    for (uint32_t i = 0u; i < 10u; ++i) {
        AnalyticBirthRecord r{};
        r.posX = 60.0f + static_cast<float>(i);
        r.posY = 60.0f;
        r.sizeX = 10.0f;
        r.sizeY = 10.0f;
        r.lifetimeSec = 2.0f;
        uint32_t s = 0u;
        uint64_t q = 0u;
        EXPECT(em2->TrySpawnParticle(r, 120u, s, q).Value());
    }

    // Viewport 1 sees (0..200, 0..200): emitters 0 & 2 visible, emitter 1 culled!
    const Rect2 vp1(Vec2(0.0f, 0.0f), Vec2(200.0f, 200.0f));
    AnalyticMultiEmitterViewportBatch vpBatch(alloc);
    EXPECT(batch.ExtractViewportBatch(1u, &vp1, Mat3::Identity(), Mat3::Identity(), pageIdx, 0u, 0u, vpBatch).IsOk());
    EXPECT(vpBatch.visibleEmitterCount == 2u);
    EXPECT(vpBatch.culledEmitterCount == 1u);
    EXPECT(vpBatch.totalInstances == 18u); // 8 + 10
    EXPECT(vpBatch.segments.Size() == 2u);
    EXPECT(vpBatch.segments[0].byteOffset == 0u);
    EXPECT(vpBatch.segments[1].byteOffset == 14u * kAnalyticBirthRecordBytes);

    // Upload visible emitters ONLY -> 18 * 64 = 1152 B (culled emitter 1 uploads 0 B!)
    const auto up1 = batch.UploadVisibleDirtySlots(*device, pageIdx, vpBatch, 0u, 1u);
    EXPECT(up1.IsOk());
    EXPECT(up1.Value().emittersUploaded == 2u);
    EXPECT(up1.Value().totalUploadBytes == 18u * kAnalyticBirthRecordBytes);

    // Move camera COMPLETELY OFF-SCREEN: (-10000..-9000, -10000..-9000)
    const Rect2 offscreenVp(Vec2(-10000.0f, -10000.0f), Vec2(1000.0f, 1000.0f));

    // Advance across uint32 wraparound & high-age steps while 100% off-screen culled!
    // Step +30: emitter 1 (life 30) expires completely while off-screen!
    const auto adv30 = batch.AdvanceAllToStep(startStep + 30u);
    EXPECT(adv30.IsOk());
    EXPECT(adv30.Value().totalExpired == 6u);
    EXPECT(em1->BirthPool().AliveCount() == 0u);
    EXPECT(em1->BirthPool().FreeSlotCount() == 6u);

    EXPECT(batch.ExtractViewportBatch(1u, &offscreenVp, Mat3::Identity(), Mat3::Identity(), pageIdx, 0u, 1u, vpBatch).IsOk());
    EXPECT(vpBatch.visibleEmitterCount == 0u);
    EXPECT(vpBatch.culledEmitterCount == 3u);
    EXPECT(vpBatch.totalInstances == 0u);
    const auto upOff = batch.UploadVisibleDirtySlots(*device, pageIdx, vpBatch, 1u, 2u);
    EXPECT(upOff.IsOk() && upOff.Value().totalUploadBytes == 0u);

    // Run 5 full off-screen spawn-and-expire waves (including huge +50,000 high-age jump) -> ZERO leaked slots!
    uint64_t curStep = startStep + 30u;
    for (uint32_t wave = 0u; wave < 5u; ++wave) {
        // Expire everything with a large high-age jump while off-screen
        curStep += 10000u;
        const auto advWave = batch.AdvanceAllToStep(curStep);
        EXPECT(advWave.IsOk());
        EXPECT(advWave.Value().totalAlive == 0u);
        EXPECT(advWave.Value().totalFreeSlots == 24u);

        // Verify exact slot conservation on every emitter
        for (uint32_t e = 0u; e < 3u; ++e) {
            const AnalyticBirthPagePool& pool = batch.TryGetEmitter(e)->BirthPool();
            EXPECT(pool.AliveCount() == 0u);
            EXPECT(pool.FreeSlotCount() == pool.MaxParticles());
            EXPECT(pool.TotalSpawned() == pool.TotalExpired());
        }

        // Respawn full capacity on every emitter while STILL off-screen -> slots 0..cap-1 reused with 0 drops!
        for (uint32_t e = 0u; e < 3u; ++e) {
            AnalyticParticleEmitter* em = batch.TryGetEmitter(e);
            const uint64_t dropsBefore = em->BirthPool().DroppedSpawns();
            for (uint32_t k = 0u; k < em->Config().maxParticles; ++k) {
                AnalyticBirthRecord r{};
                r.posX = 50.0f;
                r.posY = 50.0f;
                r.sizeX = 8.0f;
                r.sizeY = 8.0f;
                r.lifetimeSec = 1.0f;
                uint32_t s = 0u;
                uint64_t q = 0u;
                EXPECT(em->TrySpawnParticle(r, 60u, s, q).Value());
                EXPECT(s == k); // Strict deterministic slot reclamation!
            }
            EXPECT(em->BirthPool().DroppedSpawns() == dropsBefore);
        }

        EXPECT(batch.ExtractViewportBatch(1u, &offscreenVp, Mat3::Identity(), Mat3::Identity(), pageIdx, 0u, 2u, vpBatch)
                   .IsOk());
        EXPECT(vpBatch.visibleEmitterCount == 0u);
        EXPECT(vpBatch.totalSegments == 0u);
    }

    // Re-enter viewport 1 with the newly spawned wave -> uploads ONLY the 24 live slots, next frame uploads 0 B!
    EXPECT(batch.ExtractViewportBatch(1u, &vp1, Mat3::Identity(), Mat3::Identity(), pageIdx, 0u, 2u, vpBatch).IsOk());
    EXPECT(vpBatch.visibleEmitterCount == 3u);
    EXPECT(vpBatch.totalInstances == 24u);
    const auto upReturn = batch.UploadVisibleDirtySlots(*device, pageIdx, vpBatch, 2u, 3u);
    EXPECT(upReturn.IsOk());
    EXPECT(upReturn.Value().totalUploadBytes == 24u * kAnalyticBirthRecordBytes);

    // Next frame unchanged -> 0 bytes uploaded!
    const auto upNext = batch.UploadVisibleDirtySlots(*device, pageIdx, vpBatch, 3u, 4u);
    EXPECT(upNext.IsOk());
    EXPECT(upNext.Value().totalUploadBytes == 0u);

    // Mark emission complete on all emitters, advance while off-screen -> allDrained == true with 0 leaked slots!
    for (uint32_t e = 0u; e < 3u; ++e) {
        batch.TryGetEmitter(e)->SetEmissionComplete(true);
    }
    const auto advDrain = batch.AdvanceAllToStep(curStep + 60u);
    EXPECT(advDrain.IsOk());
    EXPECT(advDrain.Value().allDrained);
    EXPECT(advDrain.Value().totalAlive == 0u);
    EXPECT(advDrain.Value().totalFreeSlots == 24u);

    (void)device->DestroyBuffer(sharedBufRes.Value());
    (void)device->WaitIdle();
    device->CollectGarbage();
}

// ============================================================================
// Test 4: Strict Stateful-Module Rejection & Planner Routing (Compute / CPU)
// ============================================================================
void TestStrictStatefulModuleRejection(AllocatorContext alloc) noexcept {
    AnalyticDeviceCapabilities caps{};
    caps.backend = rhi::BackendType::WebGL2;
    caps.maxVertexTextureUnits = 4u;
    caps.maxFragmentTextureUnits = 8u;
    caps.maxCombinedTextureUnits = 16u;
    caps.supportsIntegerVertexAttributes = true;
    caps.r32FloatSampleable = true;
    caps.r32FloatCopyDst = true;

    const AnalyticDualStreamLayoutSpec validLayout = MakeAnalyticDualStreamLayout(true);
    const rhi::VertexLayoutDesc validLayoutDesc = validLayout.Desc();

    // 4a. Pure analytic emitter with ALL expanded analytic features MUST be accepted!
    {
        AnalyticEligibilityDesc pureDesc{};
        pureDesc.emitterId = 10u;
        pureDesc.maxLiveAgeSteps = 1000u;
        pureDesc.usesColorGradientCurve = true;
        pureDesc.usesSizeOverLifeCurve = true;
        pureDesc.usesAngularVelCurve = true;
        pureDesc.usesVelocityCurve = true;
        pureDesc.usesVelocityStretch = true;
        pureDesc.stretch = AnalyticStretchConfig{true, 1.0f, 0.5f, 6.0f};
        pureDesc.usesFlipbook = true;
        pureDesc.flipbook = AnalyticFlipbookConfig{4u, 4u, 16u, 0u, 24.0f, true, true};
        const AnalyticEligibilityResult elig = ClassifyAnalyticEligibility(pureDesc);
        EXPECT(elig.eligible);
        EXPECT(elig.firstRejectReason == AnalyticRejectReason::None);
        EXPECT(elig.recommendedFallback == AnalyticFallbackTarget::None);

        AnalyticRouteRequest req{};
        req.requestedMode = SimMode::Auto;
        req.hasEquivalentComputePath = true;
        req.hasEquivalentCpuPath = true;
        req.usesVelocityStretch = true;
        req.stretch = pureDesc.stretch;
        req.usesFlipbook = true;
        req.flipbook = pureDesc.flipbook;
        req.vertexLayout = &validLayoutDesc;
        const AnalyticRoutingResult route = EvaluateAnalyticRouting(caps, req);
        EXPECT(route.ok);
        EXPECT(route.resolvedPath == AnalyticResolvedPath::AnalyticGpu);
        EXPECT(route.firstRejectReason == AnalyticRejectReason::None);
    }

    // 4b. Every stateful module MUST be deterministically rejected with its exact reason code,
    //     and routed to ComputeGpu (when available) or Cpu (Auto fallback) or Rejected (ForceGpu without Compute)!
    struct StatefulCase {
        uint32_t flag;
        AnalyticRejectReason expectedReason;
    };
    const StatefulCase cases[8] = {
        {AnalyticStateful_SpeedLimit, AnalyticRejectReason::StatefulSpeedLimit},
        {AnalyticStateful_DynamicForces, AnalyticRejectReason::StatefulDynamicForces},
        {AnalyticStateful_NoiseCurl, AnalyticRejectReason::StatefulNoiseCurl},
        {AnalyticStateful_Collision, AnalyticRejectReason::StatefulCollision},
        {AnalyticStateful_DeathCascade, AnalyticRejectReason::StatefulDeathCascade},
        {AnalyticStateful_TrailHistory, AnalyticRejectReason::StatefulTrailHistory},
        {AnalyticStateful_Drag, AnalyticRejectReason::StatefulDrag},
        {AnalyticStateful_CustomFeedback, AnalyticRejectReason::StatefulCustomFeedback},
    };

    for (uint32_t i = 0u; i < 8u; ++i) {
        AnalyticEligibilityDesc desc{};
        desc.emitterId = 500u + i;
        desc.statefulModuleMask = cases[i].flag;
        const AnalyticEligibilityResult elig = ClassifyAnalyticEligibility(desc);
        EXPECT(!elig.eligible);
        EXPECT(elig.firstRejectReason == cases[i].expectedReason);
        EXPECT(elig.rejectedStatefulMask == cases[i].flag);
        EXPECT(elig.recommendedFallback == AnalyticFallbackTarget::ComputeOrCpu);

        // Route with Compute available (Auto & ForceGpu -> ComputeGpu, never AnalyticGpu!)
        AnalyticRouteRequest req{};
        req.requestedMode = SimMode::Auto;
        req.statefulModuleMask = cases[i].flag;
        req.hasEquivalentComputePath = true;
        req.hasEquivalentCpuPath = true;
        req.vertexLayout = &validLayoutDesc;
        const AnalyticRoutingResult rComputeAuto = EvaluateAnalyticRouting(caps, req);
        EXPECT(rComputeAuto.ok);
        EXPECT(rComputeAuto.resolvedPath == AnalyticResolvedPath::ComputeGpu);
        EXPECT(rComputeAuto.firstRejectReason == cases[i].expectedReason);

        req.requestedMode = SimMode::ForceGpu;
        const AnalyticRoutingResult rComputeForce = EvaluateAnalyticRouting(caps, req);
        EXPECT(rComputeForce.ok);
        EXPECT(rComputeForce.resolvedPath == AnalyticResolvedPath::ComputeGpu);
        EXPECT(rComputeForce.firstRejectReason == cases[i].expectedReason);

        // Route without Compute: Auto -> Cpu (FallbackToCpu), ForceGpu -> Rejected (UnsupportedPlatform)
        req.hasEquivalentComputePath = false;
        req.requestedMode = SimMode::Auto;
        const AnalyticRoutingResult rCpu = EvaluateAnalyticRouting(caps, req);
        EXPECT(rCpu.ok);
        EXPECT(rCpu.resolvedPath == AnalyticResolvedPath::Cpu);
        EXPECT(rCpu.diagnostic == CapabilityDiagnosticCode::FallbackToCpu);
        EXPECT(rCpu.firstRejectReason == cases[i].expectedReason);

        req.requestedMode = SimMode::ForceGpu;
        const AnalyticRoutingResult rForceReject = EvaluateAnalyticRouting(caps, req);
        EXPECT(!rForceReject.ok);
        EXPECT(rForceReject.resolvedPath == AnalyticResolvedPath::Rejected);
        EXPECT(rForceReject.errorCode == ErrorCode::UnsupportedPlatform);
        EXPECT(rForceReject.firstRejectReason == cases[i].expectedReason);
    }

    // 4c. Combined stateful modules preserve ALL rejected bits while reporting deterministic priority firstRejectReason
    {
        AnalyticEligibilityDesc combo{};
        combo.emitterId = 700u;
        combo.hasNoiseCurl = true;
        combo.hasCollision = true;
        combo.hasTrailHistory = true;
        const AnalyticEligibilityResult res = ClassifyAnalyticEligibility(combo);
        EXPECT(!res.eligible);
        EXPECT(res.firstRejectReason == AnalyticRejectReason::StatefulNoiseCurl);
        EXPECT((res.rejectedStatefulMask & AnalyticStateful_NoiseCurl) != 0u);
        EXPECT((res.rejectedStatefulMask & AnalyticStateful_Collision) != 0u);
        EXPECT((res.rejectedStatefulMask & AnalyticStateful_TrailHistory) != 0u);
    }

    // 4d. ClassifyEmitterDescForAnalytic on live EmitterDesc (pure analytic vs drag vs death cascade vs trail)
    {
        EmitterDesc base{};
        base.emitterId = 801u;
        base.lifetimeMin = 1.0f;
        base.lifetimeMax = 2.0f;
        base.subUv = SubUvConfig{4u, 2u, 8u, 12.0f, true};
        base.outputs[0].type = OutputType::CanvasQuad;
        base.outputCount = 1u;
        EXPECT(ClassifyEmitterDescForAnalytic(base, 60u).eligible);

        EmitterDesc withDrag = base;
        withDrag.drag = 0.5f;
        EXPECT(ClassifyEmitterDescForAnalytic(withDrag, 60u).firstRejectReason == AnalyticRejectReason::StatefulDrag);

        EmitterDesc withCascade = base;
        withCascade.deathSubEmitterKey = 42u;
        EXPECT(ClassifyEmitterDescForAnalytic(withCascade, 60u).firstRejectReason ==
               AnalyticRejectReason::StatefulDeathCascade);

        EmitterDesc withTrail = base;
        withTrail.ribbon.enabled = true;
        EXPECT(ClassifyEmitterDescForAnalytic(withTrail, 60u).firstRejectReason ==
               AnalyticRejectReason::StatefulTrailHistory);

        EmitterDesc withTrailOut = base;
        withTrailOut.outputs[0].type = OutputType::CanvasTrail;
        EXPECT(ClassifyEmitterDescForAnalytic(withTrailOut, 60u).firstRejectReason ==
               AnalyticRejectReason::StatefulTrailHistory);
    }

    // 4e. ClassifyNef1GroupForAnalytic against canonical 4-node NEF1 effect:
    //     Group 0 (Node 10 Halo) -> ELIGIBLE
    //     Group 1 (Nodes 20+30 SpeedLimit + DeathCascade) -> StatefulSpeedLimit (offender 20)
    //     Group 2 (Node 40 TrailHistory) -> StatefulTrailHistory (offender 40)
    {
        static const char* kFourNodeJson = R"JSON({
          "schema": 2,
          "assetGuid": "ab00000000000001",
          "clock": "visual",
          "stepHz": 120,
          "seed": 424242,
          "mode": "auto",
          "recovery": "continuous",
          "emitters": [
            {
              "emitterId": 10, "space": "local", "maxParticles": 1,
              "bursts": [{"time": 0, "count": 1}],
              "lifetime": 0.75, "size": [48, 48], "angularVelocity": 2,
              "alpha": [[0, 0], [0.5, 1], [1, 0]],
              "outputs": [{"kind": "quad", "order": -2, "material": "ab00000000000101", "texture": "ab00000000000201"}]
            },
            {
              "emitterId": 20, "space": "world", "maxParticles": 1,
              "bursts": [{"time": 0.0125, "count": 1}],
              "lifetime": 0.25, "size": [16, 16], "velocity": [0, -12], "speedLimit": 12,
              "outputs": [{"kind": "quad", "order": -1, "material": "ab00000000000102", "texture": "ab00000000000202"}]
            },
            {
              "emitterId": 30, "space": "world", "maxParticles": 2,
              "onDeath": {"source": 20, "count": 2, "inheritVelocity": 0.5},
              "lifetime": 0.25, "size": [3, 3], "velocity": [6, 0],
              "outputs": [{"kind": "quad", "order": 2, "material": "ab00000000000101", "texture": "ab00000000000203"}]
            },
            {
              "emitterId": 40, "space": "world", "maxParticles": 1,
              "bursts": [{"time": 0, "count": 1}],
              "lifetime": 0.5, "velocity": [120, 0],
              "outputs": [{"kind": "trail", "order": 1, "material": "ab00000000000102", "texture": "ab00000000000204",
                           "history": {"capacity": 32, "spacing": 1, "lifetime": 0.125, "width": 2, "keepTail": true}}]
            }
          ]
        })JSON";

        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        Nef1Diagnostic diag{};
        const auto cookRes = CompileEffectSourceToNef1(StringView(kFourNodeJson), req, alloc, &diag);
        EXPECT(cookRes.IsOk());
        if (cookRes.IsOk()) {
            const Nef1Plan& plan = cookRes.Value().VerifiedPlan();
            EXPECT(plan.IsValid());
            EXPECT(plan.Groups().Size() == 3u);

            const AnalyticEligibilityResult g0 = ClassifyNef1GroupForAnalytic(plan, 0u);
            EXPECT(g0.eligible);
            EXPECT(g0.firstRejectReason == AnalyticRejectReason::None);

            const AnalyticEligibilityResult g1 = ClassifyNef1GroupForAnalytic(plan, 1u);
            EXPECT(!g1.eligible);
            EXPECT(g1.firstRejectReason == AnalyticRejectReason::StatefulSpeedLimit);
            EXPECT((g1.rejectedStatefulMask & AnalyticStateful_SpeedLimit) != 0u);
            EXPECT((g1.rejectedStatefulMask & AnalyticStateful_DeathCascade) != 0u);
            EXPECT(g1.offendingEmitterId == 20u);

            const AnalyticEligibilityResult g2 = ClassifyNef1GroupForAnalytic(plan, 2u);
            EXPECT(!g2.eligible);
            EXPECT(g2.firstRejectReason == AnalyticRejectReason::StatefulTrailHistory);
            EXPECT(g2.offendingEmitterId == 40u);
        }
    }
}

} // namespace

int main() {
    HeapAllocator tracker;
    const AllocatorContext alloc = tracker.Context();

    TestCpuVsAnalyticEvalParity(alloc);
    TestFlipbookUvBounds(alloc);
    TestMultiEmitterBatchingAndOffscreenHighAgeReclamation(alloc);
    TestStrictStatefulModuleRejection(alloc);

    EXPECT(tracker.ActiveBytes() == 0u);
    EXPECT(tracker.ActiveCount() == 0u);
    EXPECT(tracker.InvalidDeallocationCount() == 0u);
    EXPECT(tracker.CrossContextDeallocationCount() == 0u);

    if (gFailures != 0) {
        fprintf(stderr, "C18 analytic expanded tests FAILED (%d failures, activeBytes=%llu)\n", gFailures,
                static_cast<unsigned long long>(tracker.ActiveBytes()));
        return 1;
    }
    printf("PASS: C18 analytic expanded unit tests passed (allocs=%llu, activeBytes=%llu)\n",
           static_cast<unsigned long long>(tracker.TotalAllocationCount()),
           static_cast<unsigned long long>(tracker.ActiveBytes()));
    return 0;
}
