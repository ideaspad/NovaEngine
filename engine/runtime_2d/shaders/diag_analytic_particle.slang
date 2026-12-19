// Minimal diagnostic analytic particle shader (P08.a / particle-analytic.md §2, §3.1, §6.1).
// Dual-stream vertex layout:
//   Slot 0 (20B per-vertex, Vertex2D):
//     loc 0: Float32x2 localPos
//     loc 1: Unorm8x4  vertColor -> float4
//     loc 2: Float32x2 uv
//   Slot 1 (64B per-instance, AnalyticBirthRecord):
//     loc 3: Float32x4 initPosVel (px, py, vx, vy)
//     loc 4: Float32x4 sizeRot    (sx, sy, rot0, angVel)
//     loc 5: Float32x4 lifeOrbit  (lifeSec, depth, orbitRadius, orbitPhase)
//     loc 6: Uint32    birthStepLo
//     loc 7: Uint32    birthSeqLo
//     loc 8: Uint32    birthSeqHi
//     loc 9: Uint32    packedLinearRgba8
//
// Group 0: binding 0 sourceTex, binding 1 sourceSamp (FS)
// Group 1: binding 0 ViewportParams (32B UBO, VS),
//          binding 1 AnalyticEmitterParams (128B UBO, VS),
//          binding 2 curveTex (R32Float 256x8, VS),
//          binding 3 curveSamp (nearest, clamp, VS)

[[vk::binding(0, 0)]] Texture2D<float4> sourceTex;
[[vk::binding(1, 0)]] SamplerState sourceSamp;

struct ViewportParams
{
    float4 viewport;
    float4 viewportY;
};

struct AnalyticEmitterParams
{
    uint4 stepSeedEmitterLo;    // (completedStepLo, seedLo, seedHi, emitterIdLo)
    uint4 emitterHiCurveRows;   // (emitterIdHi, velXRow, velYRow, alphaRow)
    float4 stepAccelOrbit;      // (dtSec, accelX, accelY, orbitAngVel)
    float4 simToViewportRow0;   // (m00, m01, m02, 0)
    float4 simToViewportRow1;   // (m10, m11, m12, 0)
    uint4 curveCountsHeight;    // (velXCount, velYCount, alphaCount, tableHeight)
    uint4 sizeCurveMeta;        // (sizeMinRow, sizeMaxRow, sizeMinCount, sizeMaxCount)
    float4 outputTint;          // linear RGBA tint
};

[[vk::binding(0, 1)]] ConstantBuffer<ViewportParams> frameParams;
[[vk::binding(1, 1)]] ConstantBuffer<AnalyticEmitterParams> analyticParams;
[[vk::binding(2, 1)]] Texture2D<float4> curveTex;
[[vk::binding(3, 1)]] SamplerState curveSamp;

struct AnalyticOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

float ReadCurveCell(uint col, uint row, float invH)
{
    float2 uv = float2((float(col) + 0.5) * (1.0 / 256.0), (float(row) + 0.5) * invH);
    return curveTex.SampleLevel(curveSamp, uv, 0.0).r;
}

// Binary search over at most 64 records (<= 6 iterations) for last record with u0 <= u.
// Returns float2(value, integral).
float2 EvalCurveRow(uint row, uint count, float u, float invH)
{
    if (count == 0u)
        return float2(0.0, 0.0);
    uint lo = 0u;
    uint hi = count;
    for (uint iter = 0u; iter < 6u; ++iter)
    {
        if (lo + 1u >= hi)
            break;
        uint mid = (lo + hi) >> 1u;
        float uMid = ReadCurveCell(mid * 4u, row, invH);
        if (uMid <= u)
            lo = mid;
        else
            hi = mid;
    }
    uint baseCol = lo * 4u;
    float u0 = ReadCurveCell(baseCol + 0u, row, invH);
    float v0 = ReadCurveCell(baseCol + 1u, row, invH);
    float m  = ReadCurveCell(baseCol + 2u, row, invH);
    float j0 = ReadCurveCell(baseCol + 3u, row, invH);
    float q = max(0.0, u - u0);
    float val = v0 + m * q;
    float integ = j0 + q * (v0 + 0.5 * m * q);
    return float2(val, integ);
}

uint HashMix(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

float ChannelRand01(uint channel, uint seqLo, uint seqHi)
{
    uint h = HashMix(analyticParams.stepSeedEmitterLo.y ^ seqLo);
    h = HashMix(h ^ analyticParams.stepSeedEmitterLo.z ^ seqHi);
    h = HashMix(h ^ analyticParams.stepSeedEmitterLo.w ^ analyticParams.emitterHiCurveRows.x ^ channel);
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

AnalyticOutput vertexMain(
    float2 localPos : TEXCOORD0,
    float4 vertColor : TEXCOORD1,
    float2 uv : TEXCOORD2,
    float4 initPosVel : TEXCOORD3,
    float4 sizeRot : TEXCOORD4,
    float4 lifeOrbit : TEXCOORD5,
    uint birthStepLo : TEXCOORD6,
    uint birthSeqLo : TEXCOORD7,
    uint birthSeqHi : TEXCOORD8,
    uint packedColor : TEXCOORD9)
{
    // Exact unsigned low-word modular wraparound subtraction before float conversion.
    uint ageSteps = analyticParams.stepSeedEmitterLo.x - birthStepLo;
    float t = float(ageSteps) * analyticParams.stepAccelOrbit.x;
    float life = max(lifeOrbit.x, 1e-6);
    float u = clamp(t / life, 0.0, 1.0);
    float invH = 1.0 / float(max(analyticParams.curveCountsHeight.w, 1u));

    float2 vxCurve = EvalCurveRow(analyticParams.emitterHiCurveRows.y, analyticParams.curveCountsHeight.x, u, invH);
    float2 vyCurve = EvalCurveRow(analyticParams.emitterHiCurveRows.z, analyticParams.curveCountsHeight.y, u, invH);
    float2 alphaCurve = EvalCurveRow(analyticParams.emitterHiCurveRows.w, analyticParams.curveCountsHeight.z, u, invH);

    float2 sizeMin = EvalCurveRow(analyticParams.sizeCurveMeta.x, analyticParams.sizeCurveMeta.z, u, invH);
    float2 sizeMax = EvalCurveRow(analyticParams.sizeCurveMeta.y, analyticParams.sizeCurveMeta.w, u, invH);
    float sizeWeight = ChannelRand01(34u, birthSeqLo, birthSeqHi);
    float sizeMul = lerp(select(analyticParams.sizeCurveMeta.z > 0u, sizeMin.x, 1.0),
                         select(analyticParams.sizeCurveMeta.w > 0u, sizeMax.x, 1.0),
                         sizeWeight);

    float2 accel = analyticParams.stepAccelOrbit.yz;
    float2 center = initPosVel.xy + initPosVel.zw * t + 0.5 * accel * (t * t)
                  + float2(vxCurve.y, vyCurve.y) * life;

    float orbitAngle = lifeOrbit.w + analyticParams.stepAccelOrbit.w * t;
    center += lifeOrbit.z * float2(cos(orbitAngle), sin(orbitAngle));

    float angle = sizeRot.z + sizeRot.w * t;
    float ca = cos(angle);
    float sa = sin(angle);
    float2 scaled = localPos * (sizeRot.xy * sizeMul);
    float2 rotated = float2(scaled.x * ca - scaled.y * sa, scaled.x * sa + scaled.y * ca);
    float2 simPt = center + rotated;

    float3 simHom = float3(simPt, 1.0);
    float px = dot(analyticParams.simToViewportRow0.xyz, simHom);
    float py = dot(analyticParams.simToViewportRow1.xyz, simHom);

    float3 vpPt = float3(px, py, 1.0);
    float ndcX = dot(frameParams.viewport.xyz, vpPt);
    float ndcY = dot(frameParams.viewportY.xyz, vpPt);
    float v = select(frameParams.viewport.w > 0.5, 1.0 - uv.y, uv.y);

    float4 initColor = float4(
        float((packedColor >> 0u) & 0xFFu),
        float((packedColor >> 8u) & 0xFFu),
        float((packedColor >> 16u) & 0xFFu),
        float((packedColor >> 24u) & 0xFFu)
    ) * (1.0 / 255.0);

    float alphaMul = select(analyticParams.curveCountsHeight.z > 0u, alphaCurve.x, 1.0);
    float4 finalColor = initColor * vertColor * analyticParams.outputTint;
    finalColor.a *= alphaMul;

#ifdef NOVA_ANALYTIC_DIAG_POS
    // Diagnostic mode (particle-analytic.md §6.1): encode center * 16 as low/high bytes in RGBA8.
    // Keep vertColor (loc 1) and packedColor (loc 9) active in reflection without altering output when outputTint.a >= 0.
    uint cx16 = uint(max(0.0, floor(center.x * 16.0 + 0.5)));
    uint cy16 = uint(max(0.0, floor(center.y * 16.0 + 0.5)));
    float4 diagColor = float4(
        float(cx16 & 0xFFu),
        float((cx16 >> 8u) & 0xFFu),
        float(cy16 & 0xFFu),
        float((cy16 >> 8u) & 0xFFu)
    ) * (1.0 / 255.0);
    if (analyticParams.outputTint.a >= 0.0)
    {
        finalColor = diagColor;
    }
#endif

    AnalyticOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = finalColor;
    o.uv = float2(uv.x, v);
    return o;
}

float4 fragmentMain(AnalyticOutput a) : SV_Target
{
#ifdef NOVA_ANALYTIC_DIAG_POS
    return a.color;
#else
    float4 texel = sourceTex.SampleLevel(sourceSamp, a.uv, 0.0);
    return a.color * texel;
#endif
}
