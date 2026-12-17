// Compute particle simulation stress shader (Tier 1 SPIR-V only).
#ifndef WG_X
#define WG_X 8
#endif
#ifndef USE_GRAVITY
#define USE_GRAVITY 0
#endif
#ifndef USE_TURBULENCE
#define USE_TURBULENCE 0
#endif
#ifndef USE_READONLY_PARAMS
#define USE_READONLY_PARAMS 0
#endif

struct SimUniforms {
    float4 gravityAndDt; // xyz=gravity, w=dt
    float turbulenceStrength;
    uint particleCount;
    uint pad0;
    uint pad1;
};

struct ParticleState {
    float4 posLife;
    float4 velSize;
};

[[vk::binding(0, 0)]] ConstantBuffer<SimUniforms> gSim;
#if USE_READONLY_PARAMS
[[vk::binding(0, 2)]] StructuredBuffer<float4> gForceField;
#endif
[[vk::binding(0, 3)]] RWStructuredBuffer<ParticleState> gParticles;

[shader("compute")]
[numthreads(WG_X, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID) {
    uint idx = id.x;
    if (idx >= gSim.particleCount) {
        return;
    }
    ParticleState p = gParticles[idx];
    float dt = gSim.gravityAndDt.w;
#if USE_GRAVITY
    p.velSize.xyz += gSim.gravityAndDt.xyz * dt;
#endif
#if USE_TURBULENCE
    float phase = float(idx) * 0.13 + p.posLife.x;
    p.velSize.xyz += float3(sin(phase), cos(phase), sin(phase * 0.5)) * gSim.turbulenceStrength * dt;
#endif
#if USE_READONLY_PARAMS
    p.velSize.xyz += gForceField[idx & 15u].xyz * dt;
#endif
    p.posLife.xyz += p.velSize.xyz * dt;
    p.posLife.w = max(0.0, p.posLife.w - dt);
    gParticles[idx] = p;
}
