// Common Group 0 Frame UBO and vertex/varying definitions for shader stress suite.
#ifndef NOVA_STRESS_FRAME_UBO_SLANG
#define NOVA_STRESS_FRAME_UBO_SLANG

struct FrameUBO {
    float4x4 viewProj;
    float4 tint[2];
    float time;
    float invWidth;
    float invHeight;
    float exposure;
};

[[vk::binding(0, 0)]] ConstantBuffer<FrameUBO> gFrame;

struct BaseVertex {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float2 uv       : TEXCOORD0;
    [[vk::location(2)]] float4 color    : COLOR0;
};

struct BaseVaryings {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv    : TEXCOORD0;
    [[vk::location(1)]] float4 color : COLOR0;
};

#endif
