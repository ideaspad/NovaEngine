// Descriptor array: valid in SPIR-V 1.3 (count=2), rejected for GLSL ES 300.
[[vk::binding(0, 2)]] Texture2D<float4> gTexArray[2];
[[vk::binding(1, 2)]] SamplerState gArraySmp;

[shader("fragment")]
float4 fragmentMain([[vk::location(0)]] float2 uv : TEXCOORD0) : SV_Target {
    return gTexArray[0].Sample(gArraySmp, uv) + gTexArray[1].Sample(gArraySmp, uv);
}
