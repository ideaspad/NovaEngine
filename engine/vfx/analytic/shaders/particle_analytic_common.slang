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
    uint4 emitterHiCurveRows;    // (emitterIdHi, velXCurveRow, velYCurveRow, alphaCurveRow)
    float4 motionParams;         // (stepSec, accelX, accelY, orbitAngularVel)
    float4 affineRow0;           // sim-to-viewport affine row 0 (x, y, tx, 0)
    float4 affineRow1;           // sim-to-viewport affine row 1 (x, y, ty, 0)
    uint4 curveCountsHeight;     // (velXRecordCount, velYRecordCount, alphaRecordCount, curveTableHeight)
    uint4 sizeCurveRowsCounts;   // (sizeMinCurveRow, sizeMaxCurveRow, sizeMinRecordCount, sizeMaxRecordCount)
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
static const uint kRngChannelSizeWeightX = 34u;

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
    float lifetime = max(lifeDepthOrbit.x, 1e-6);
    float u = clamp(t / lifetime, 0.0, 1.0);

    uint tableHeight = analyticParams.curveCountsHeight.w;
    float2 velXSample = SampleAnalyticCurve(analyticParams.emitterHiCurveRows.y, analyticParams.curveCountsHeight.x, tableHeight, u);
    float2 velYSample = SampleAnalyticCurve(analyticParams.emitterHiCurveRows.z, analyticParams.curveCountsHeight.y, tableHeight, u);
    float2 alphaSample = SampleAnalyticCurve(analyticParams.emitterHiCurveRows.w, analyticParams.curveCountsHeight.z, tableHeight, u);
    float2 sizeMinSample = SampleAnalyticCurve(analyticParams.sizeCurveRowsCounts.x, analyticParams.sizeCurveRowsCounts.z, tableHeight, u);
    float2 sizeMaxSample = SampleAnalyticCurve(analyticParams.sizeCurveRowsCounts.y, analyticParams.sizeCurveRowsCounts.w, tableHeight, u);

    float wSize = AnalyticRandom01(
        analyticParams.stepSeedEmitterLo.y,
        analyticParams.stepSeedEmitterLo.z,
        analyticParams.stepSeedEmitterLo.w,
        analyticParams.emitterHiCurveRows.x,
        birthSeqLo,
        birthSeqHi,
        kRngChannelSizeWeightX);
    float sizeMul = lerp(sizeMinSample.x, sizeMaxSample.x, wSize);
    float2 effSize = sizeRot.xy * sizeMul;

    float orbitRadius = lifeDepthOrbit.z;
    float orbitPhase0 = lifeDepthOrbit.w;
    float orbitPhase1 = orbitPhase0 + analyticParams.motionParams.w * t;
    float2 orbitOffset = float2(cos(orbitPhase1) - cos(orbitPhase0), sin(orbitPhase1) - sin(orbitPhase0)) * orbitRadius;

    float halfT2 = 0.5 * t * t;
    float2 accel = analyticParams.motionParams.yz;
    float2 center = posVel.xy + posVel.zw * t + accel * halfT2 + lifetime * float2(velXSample.y, velYSample.y) + orbitOffset;

    float angle = sizeRot.z + sizeRot.w * t;
    float c = cos(angle);
    float s = sin(angle);
    float2 scaled = localPos * effSize;
    float2 simPos = center + float2(scaled.x * c - scaled.y * s, scaled.x * s + scaled.y * c);

    float3 simPoint = float3(simPos, 1.0);
    float vpX = dot(analyticParams.affineRow0.xyz, simPoint);
    float vpY = dot(analyticParams.affineRow1.xyz, simPoint);

    float3 vpPoint = float3(vpX, vpY, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, vpPoint);
    float ndcY = dot(frameParams.viewportY.xyz, vpPoint);
    float outV = select(frameParams.viewport.w > 0.5, 1.0 - uv.y, uv.y);

    float4 initColor = UnpackLinearRGBA8(initialColorRGBA);
    float4 finalColor = initColor * vertexColor * analyticParams.tintRGBA;
    finalColor.a *= alphaSample.x;

    AnalyticVertexOutput o;
    o.clip = float4(ndcX, ndcY, clamp(lifeDepthOrbit.y, 0.0, 1.0), 1.0);
    o.color = finalColor;
    o.uv = float2(uv.x, outV);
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
