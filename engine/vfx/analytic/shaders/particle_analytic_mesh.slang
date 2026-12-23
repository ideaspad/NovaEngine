// P17/C18 Analytic GPU Particle Shared Static Mesh Shader (shared Vertex2D mesh in slot 0 + 64 B birth stream in slot 1).
// Supports per-emitter curve slices (color/alpha gradient, size, angular velocity), velocity-aligned stretch
// alignment, and flipbook/atlas UV stepping bit-consistently with engine/vfx/analytic/analytic_eval.cpp.
#include "particle_analytic_common.slang"

AnalyticVertexOutput vertexMain(
    float2 localPos : TEXCOORD0,
    float4 vertexColor : TEXCOORD1,
    float2 uv : TEXCOORD2,
    float4 posVel : TEXCOORD3,
    float4 sizeRot : TEXCOORD4,
    float4 lifeDepthOrbit : TEXCOORD5,
    uint birthStepLo : TEXCOORD6,
    uint birthSeqLo : TEXCOORD7,
    uint birthSeqHi : TEXCOORD8,
    uint initialColorRGBA : TEXCOORD9)
{
    return EvaluateAnalyticVertexCommon(
        localPos, vertexColor, uv, posVel, sizeRot, lifeDepthOrbit,
        birthStepLo, birthSeqLo, birthSeqHi, initialColorRGBA);
}

float4 fragmentMain(AnalyticVertexOutput i) : SV_Target
{
    float4 texel = srcTex.SampleLevel(srcSamp, i.uv, 0.0);
    return i.color * texel;
}

float4 diagnosticFragmentMain(AnalyticVertexOutput i) : SV_Target
{
    return EncodeDiagnosticCenterRGBA8(i.simCenter);
}
