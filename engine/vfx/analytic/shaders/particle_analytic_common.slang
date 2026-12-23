// Shared Analytic GPU Particle evaluation (P17, docs/architecture/presentation/particle-analytic.md).
// Dual-stream vertex inputs:
//   Slot 0 (20 B, per-vertex):   loc 0 = float2 localPos, loc 1 = unorm8x4 vertexColor, loc 2 = float2 uv
//   Slot 1 (64 B, per-instance): loc 3 = float4(posXY, velXY), loc 4 = float4(sizeXY, initAngle, baseAngVel),
//                                loc 5 = float4(lifetimeSec, depth, orbitRadius, orbitPhase),
//                                loc 6 = uint birthStepLo, loc 7 = uint birthSeqLo,
//                                loc 8 = uint birthSeqHi, loc 9 = uint initialColorRGBA

[[vk::binding(0, 0)]] Texture2D<float4> srcTex;
[[vk::binding(1, 0)]] SamplerState srcSamp;

struct ViewportParams
{
    // Canvas-to-clip affine rows (x, y, translation), with UV flip flag in viewport.w.
    float4 viewport;
    float4 viewportY;
};

struct AnalyticFrameUniforms
{
    uint4 stepSeedEmitterLo;     // (completedStepLo, instanceSeedLo, instanceSeedHi, emitterIdLo)
    uint4 emitterHiCurveRows;    // (emitterIdHi, velXRow|colorRRow<<16, velYRow|colorGRow<<16, alphaRow|colorBRow<<16)
    float4 motionParams;         // (stepSec, accelX, accelY, orbitAngularVel)
    float4 affineRow0;           // sim-to-viewport affine row 0 (x, y, tx, velocityStretchScale)
    float4 affineRow1;           // sim-to-viewport affine row 1 (x, y, ty, stretchBaseLengthScale)
    uint4 curveCountsHeight;     // (velXCnt|colorRGBCnts, velYCnt|angVelCnt|flags<<16, alphaCnt|flipbookColsRowsStart, height|flipFrames<<16)
    uint4 sizeCurveRowsCounts;   // (sizeMinRow|angVelRow<<16, sizeMaxRow|flipFpsFixed8<<16, sizeMinCnt|stretchMaxFixed8<<8, sizeMaxCnt)
    float4 tintRGBA;             // linear output tint RGBA
};

[[vk::binding(0, 1)]] ConstantBuffer<ViewportParams> frameParams;
[[vk::binding(1, 1)]] ConstantBuffer<AnalyticFrameUniforms> analyticParams;
[[vk::binding(2, 1)]] Texture2D<float> curveTex;
[[vk::binding(3, 1)]] SamplerState curveSamp;

struct AnalyticVertexOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
    float2 simCenter : TEXCOORD2;
};

static const uint kCurveWidth = 256u;
static const uint kRngChannelFlipbookStart = 17u;
static const uint kRngChannelSizeWeightX = 34u;
static const uint kRngChannelSizeWeightY = 35u;

static const uint kAnalyticFeatureVelocityStretch = 1u << 0u;
static const uint kAnalyticFeatureFlipbookLoop = 1u << 1u;
static const uint kAnalyticFeatureFlipbookRandomStart = 1u << 2u;
static const uint kAnalyticFeatureFlipbookUseFps = 1u << 3u;
static const uint kAnalyticFeaturePremultiplyAlpha = 1u << 4u;
static const uint kAnalyticFeatureSizeSeparateXY = 1u << 5u;

uint AnalyticHashChannel(uint seedLo, uint seedHi, uint emitterIdLo, uint emitterIdHi,
                         uint birthSeqLo, uint birthSeqHi, uint channel)
{
    uint x = 0x811c9dc5u;
    x = (x ^ seedLo) * 0x01000193u;
    x = (x ^ seedHi) * 0x01000193u;
    x = (x ^ emitterIdLo) * 0x01000193u;
    x = (x ^ emitterIdHi) * 0x01000193u;
    x = (x ^ birthSeqLo) * 0x01000193u;
    x = (x ^ birthSeqHi) * 0x01000193u;
    x = (x ^ channel) * 0x01000193u;
    x = (x ^ (x >> 16u)) * 0x7feb352du;
    x = (x ^ (x >> 15u)) * 0x846ca68bu;
    x = x ^ (x >> 16u);
    return x;
}

float AnalyticRandom01(uint seedLo, uint seedHi, uint emitterIdLo, uint emitterIdHi,
                       uint birthSeqLo, uint birthSeqHi, uint channel)
{
    uint h = AnalyticHashChannel(seedLo, seedHi, emitterIdLo, emitterIdHi, birthSeqLo, birthSeqHi, channel);
    return float(h >> 8u) / 16777216.0;
}

float FetchCurveTexel(uint col, uint row, uint tableHeight)
{
    float2 uv = float2((float(col) + 0.5) / float(kCurveWidth), (float(row) + 0.5) / float(max(tableHeight, 1u)));
    return curveTex.SampleLevel(curveSamp, uv, 0.0);
}

// Returns float2(value, integral) using binary search over baked (u0, V0, m, J0) records (max 6 steps).
float2 SampleAnalyticCurve(uint row, uint recordCount, uint tableHeight, float u)
{
    uint count = max(recordCount, 1u);
    uint lo = 0u;
    uint hi = count;
    [unroll]
    for (uint iter = 0u; iter < 6u; ++iter)
    {
        if ((hi - lo) <= 1u)
        {
            break;
        }
        uint mid = (lo + hi) >> 1u;
        float uMid = FetchCurveTexel(mid * 4u, row, tableHeight);
        if (uMid <= u)
        {
            lo = mid;
        }
        else
        {
            hi = mid;
        }
    }
    uint baseCol = lo * 4u;
    float u0 = FetchCurveTexel(baseCol + 0u, row, tableHeight);
    float v0 = FetchCurveTexel(baseCol + 1u, row, tableHeight);
    float m  = FetchCurveTexel(baseCol + 2u, row, tableHeight);
    float j0 = FetchCurveTexel(baseCol + 3u, row, tableHeight);
    float q = u - u0;
    float val = v0 + m * q;
    float integ = j0 + q * (v0 + 0.5 * m * q);
    return float2(val, integ);
}

float4 UnpackLinearRGBA8(uint packed)
{
    float r = float(packed & 0xFFu) * (1.0 / 255.0);
    float g = float((packed >> 8u) & 0xFFu) * (1.0 / 255.0);
    float b = float((packed >> 16u) & 0xFFu) * (1.0 / 255.0);
    float a = float((packed >> 24u) & 0xFFu) * (1.0 / 255.0);
    return float4(r, g, b, a);
}

float2 SampleOptionalAnalyticCurve(uint row, uint recordCount, uint tableHeight, float u, float defaultValue)
{
    if (recordCount == 0u)
    {
        return float2(defaultValue, 0.0);
    }
    return SampleAnalyticCurve(row, recordCount, tableHeight, u);
}

float2 ApplyFlipbookUv(
    float2 localUv,
    uint birthSeqLo,
    uint birthSeqHi,
    uint featureFlags,
    float ageSec,
    float normalizedAge)
{
    uint cols = (analyticParams.curveCountsHeight.z >> 8u) & 0xFFu;
    uint rows = (analyticParams.curveCountsHeight.z >> 16u) & 0xFFu;
    if (cols == 0u || rows == 0u || (cols == 1u && rows == 1u))
    {
        return localUv;
    }

    uint startFrame = (analyticParams.curveCountsHeight.z >> 24u) & 0xFFu;
    uint reqFrames = (analyticParams.curveCountsHeight.w >> 16u) & 0xFFFFu;
    uint fpsFixed8 = (analyticParams.sizeCurveRowsCounts.y >> 16u) & 0xFFFFu;

    uint totalCells = cols * rows;
    uint effStart = min(startFrame, totalCells - 1u);
    uint maxAvail = totalCells - effStart;
    uint effFrames = (reqFrames == 0u || reqFrames > maxAvail) ? maxAvail : reqFrames;
    effFrames = max(effFrames, 1u);

    uint rndOffset = 0u;
    if ((featureFlags & kAnalyticFeatureFlipbookRandomStart) != 0u)
    {
        uint h = AnalyticHashChannel(
            analyticParams.stepSeedEmitterLo.y,
            analyticParams.stepSeedEmitterLo.z,
            analyticParams.stepSeedEmitterLo.w,
            analyticParams.emitterHiCurveRows.x,
            birthSeqLo,
            birthSeqHi,
            kRngChannelFlipbookStart);
        rndOffset = h % effFrames;
    }

    uint rawFrame = 0u;
    if ((featureFlags & kAnalyticFeatureFlipbookUseFps) != 0u && fpsFixed8 > 0u)
    {
        float fps = float(fpsFixed8) * (1.0 / 256.0);
        float rawF = floor(max(ageSec, 0.0) * fps);
        rawFrame = (rawF > 0.0) ? uint(rawF) : 0u;
    }
    else
    {
        uint idx = uint(floor(clamp(normalizedAge, 0.0, 1.0) * float(effFrames)));
        rawFrame = min(idx, effFrames - 1u);
    }

    uint combined = rndOffset + rawFrame;
    uint localFrame = ((featureFlags & kAnalyticFeatureFlipbookLoop) != 0u)
                          ? (combined % effFrames)
                          : min(combined, effFrames - 1u);
    uint cell = effStart + localFrame;
    uint col = cell % cols;
    uint row = cell / cols;

    float2 clampedUv = clamp(localUv, float2(0.0, 0.0), float2(1.0, 1.0));
    float invCols = 1.0 / float(cols);
    float invRows = 1.0 / float(rows);
    float uMin = float(col) * invCols;
    float vMin = float(row) * invRows;
    float uMax = float(col + 1u) * invCols;
    float vMax = float(row + 1u) * invRows;
    return float2(uMin + (uMax - uMin) * clampedUv.x, vMin + (vMax - vMin) * clampedUv.y);
}

AnalyticVertexOutput EvaluateAnalyticVertexCommon(
    float2 localPos,
    float4 vertexColor,
    float2 uv,
    float4 posVel,
    float4 sizeRot,
    float4 lifeDepthOrbit,
    uint birthStepLo,
    uint birthSeqLo,
    uint birthSeqHi,
    uint initialColorRGBA)
{
    // Modular uint32 age subtraction handles low-word wraparound cleanly before f32 conversion.
    uint completedStepLo = analyticParams.stepSeedEmitterLo.x;
    uint stepDelta = completedStepLo - birthStepLo;
    float t = float(stepDelta) * analyticParams.motionParams.x;
    float lifetime = lifeDepthOrbit.x;
    float u = (lifetime > 0.0) ? clamp(t / lifetime, 0.0, 1.0) : 0.0;

    // Unpack per-emitter curve slice rows, record counts, and feature flags from 128 B UBO.
    uint velXRow = analyticParams.emitterHiCurveRows.y & 0xFFFFu;
    uint colorRRow = (analyticParams.emitterHiCurveRows.y >> 16u) & 0xFFFFu;
    uint velYRow = analyticParams.emitterHiCurveRows.z & 0xFFFFu;
    uint colorGRow = (analyticParams.emitterHiCurveRows.z >> 16u) & 0xFFFFu;
    uint alphaRow = analyticParams.emitterHiCurveRows.w & 0xFFFFu;
    uint colorBRow = (analyticParams.emitterHiCurveRows.w >> 16u) & 0xFFFFu;
    uint sizeMinRow = analyticParams.sizeCurveRowsCounts.x & 0xFFFFu;
    uint angVelRow = (analyticParams.sizeCurveRowsCounts.x >> 16u) & 0xFFFFu;
    uint sizeMaxRow = analyticParams.sizeCurveRowsCounts.y & 0xFFFFu;

    uint velXCount = analyticParams.curveCountsHeight.x & 0xFFu;
    uint colorRCount = (analyticParams.curveCountsHeight.x >> 8u) & 0xFFu;
    uint colorGCount = (analyticParams.curveCountsHeight.x >> 16u) & 0xFFu;
    uint colorBCount = (analyticParams.curveCountsHeight.x >> 24u) & 0xFFu;
    uint velYCount = analyticParams.curveCountsHeight.y & 0xFFu;
    uint angVelCount = (analyticParams.curveCountsHeight.y >> 8u) & 0xFFu;
    uint featureFlags = (analyticParams.curveCountsHeight.y >> 16u) & 0xFFFFu;
    uint alphaCount = analyticParams.curveCountsHeight.z & 0xFFu;
    uint tableHeight = analyticParams.curveCountsHeight.w & 0xFFFFu;
    uint sizeMinCount = analyticParams.sizeCurveRowsCounts.z & 0xFFu;
    uint stretchMaxFixed8 = (analyticParams.sizeCurveRowsCounts.z >> 8u) & 0xFFFFu;
    uint sizeMaxCount = analyticParams.sizeCurveRowsCounts.w & 0xFFu;

    float2 velXSample = SampleOptionalAnalyticCurve(velXRow, velXCount, tableHeight, u, 0.0);
    float2 velYSample = SampleOptionalAnalyticCurve(velYRow, velYCount, tableHeight, u, 0.0);
    float2 alphaSample = SampleOptionalAnalyticCurve(alphaRow, alphaCount, tableHeight, u, 1.0);
    float2 sizeMinSample = SampleOptionalAnalyticCurve(sizeMinRow, sizeMinCount, tableHeight, u, 1.0);
    float2 sizeMaxSample = SampleOptionalAnalyticCurve(sizeMaxRow, sizeMaxCount, tableHeight, u, 1.0);
    float2 colorRSample = SampleOptionalAnalyticCurve(colorRRow, colorRCount, tableHeight, u, 1.0);
    float2 colorGSample = SampleOptionalAnalyticCurve(colorGRow, colorGCount, tableHeight, u, 1.0);
    float2 colorBSample = SampleOptionalAnalyticCurve(colorBRow, colorBCount, tableHeight, u, 1.0);
    float2 angVelSample = SampleOptionalAnalyticCurve(angVelRow, angVelCount, tableHeight, u, 0.0);

    float wSizeX = AnalyticRandom01(
        analyticParams.stepSeedEmitterLo.y,
        analyticParams.stepSeedEmitterLo.z,
        analyticParams.stepSeedEmitterLo.w,
        analyticParams.emitterHiCurveRows.x,
        birthSeqLo,
        birthSeqHi,
        kRngChannelSizeWeightX);
    float wSizeY = wSizeX;
    if ((featureFlags & kAnalyticFeatureSizeSeparateXY) != 0u)
    {
        wSizeY = AnalyticRandom01(
            analyticParams.stepSeedEmitterLo.y,
            analyticParams.stepSeedEmitterLo.z,
            analyticParams.stepSeedEmitterLo.w,
            analyticParams.emitterHiCurveRows.x,
            birthSeqLo,
            birthSeqHi,
            kRngChannelSizeWeightY);
    }
    float sizeMulX = sizeMinSample.x + (sizeMaxSample.x - sizeMinSample.x) * wSizeX;
    float sizeMulY = sizeMinSample.x + (sizeMaxSample.x - sizeMinSample.x) * wSizeY;
    float2 effSize = float2(sizeRot.x * sizeMulX, sizeRot.y * sizeMulY);

    float orbitRadius = lifeDepthOrbit.z;
    float2 orbitOffset = float2(0.0, 0.0);
    float2 orbitVel = float2(0.0, 0.0);
    if (orbitRadius != 0.0)
    {
        float orbitPhase0 = lifeDepthOrbit.w;
        float orbitPhase1 = orbitPhase0 + analyticParams.motionParams.w * t;
        float s0 = sin(orbitPhase0);
        float c0 = cos(orbitPhase0);
        float s1 = sin(orbitPhase1);
        float c1 = cos(orbitPhase1);
        orbitOffset = float2(c1 - c0, s1 - s0) * orbitRadius;
        orbitVel = float2(-s1, c1) * (orbitRadius * analyticParams.motionParams.w);
    }

    float halfT2 = 0.5 * t * t;
    float2 accel = analyticParams.motionParams.yz;
    float2 center = posVel.xy + posVel.zw * t + accel * halfT2 + lifetime * float2(velXSample.y, velYSample.y) + orbitOffset;
    float2 velocity = posVel.zw + accel * t + float2(velXSample.x, velYSample.x) + orbitVel;

    float angle = sizeRot.z + sizeRot.w * t + lifetime * angVelSample.y;
    float c = cos(angle);
    float s = sin(angle);
    if ((featureFlags & kAnalyticFeatureVelocityStretch) != 0u)
    {
        float speed = sqrt(velocity.x * velocity.x + velocity.y * velocity.y);
        float stretch = analyticParams.affineRow1.w + speed * analyticParams.affineRow0.w;
        if (stretchMaxFixed8 > 0u)
        {
            float maxStretch = float(stretchMaxFixed8) * (1.0 / 256.0);
            stretch = min(stretch, maxStretch);
        }
        stretch = max(stretch, 0.0);
        effSize.x *= stretch;
        if (speed > 1e-5)
        {
            c = velocity.x / speed;
            s = velocity.y / speed;
        }
    }

    float2 scaled = localPos * effSize;
    float2 simPos = center + float2(scaled.x * c - scaled.y * s, scaled.x * s + scaled.y * c);

    float3 simPoint = float3(simPos, 1.0);
    float vpX = dot(analyticParams.affineRow0.xyz, simPoint);
    float vpY = dot(analyticParams.affineRow1.xyz, simPoint);

    float3 vpPoint = float3(vpX, vpY, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, vpPoint);
    float ndcY = dot(frameParams.viewportY.xyz, vpPoint);

    float2 steppedUv = ApplyFlipbookUv(uv, birthSeqLo, birthSeqHi, featureFlags, t, u);
    float outV = select(frameParams.viewport.w > 0.5, 1.0 - steppedUv.y, steppedUv.y);

    float4 initColor = UnpackLinearRGBA8(initialColorRGBA);
    float4 finalColor = initColor * vertexColor * analyticParams.tintRGBA;
    finalColor.r *= colorRSample.x;
    finalColor.g *= colorGSample.x;
    finalColor.b *= colorBSample.x;
    finalColor.a *= alphaSample.x;
    if ((featureFlags & kAnalyticFeaturePremultiplyAlpha) != 0u)
    {
        finalColor.rgb *= finalColor.a;
    }

    AnalyticVertexOutput o;
    o.clip = float4(ndcX, ndcY, clamp(lifeDepthOrbit.y, 0.0, 1.0), 1.0);
    o.color = finalColor;
    o.uv = float2(steppedUv.x, outV);
    o.simCenter = center;
    return o;
}

float4 EncodeDiagnosticCenterRGBA8(float2 center)
{
    uint qx = uint(int(floor(center.x * 16.0 + 0.5))) & 0xFFFFu;
    uint qy = uint(int(floor(center.y * 16.0 + 0.5))) & 0xFFFFu;
    float r = float(qx & 0xFFu) * (1.0 / 255.0);
    float g = float((qx >> 8u) & 0xFFu) * (1.0 / 255.0);
    float b = float(qy & 0xFFu) * (1.0 / 255.0);
    float a = float((qy >> 8u) & 0xFFu) * (1.0 / 255.0);
    return float4(r, g, b, a);
}
