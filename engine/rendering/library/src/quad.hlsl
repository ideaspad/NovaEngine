Texture2D<float4> uTexture : register(t0, space0);

struct Varyings {
    float4 position : SV_Position;
    float2 pixel : TEXCOORD0;
    float4 tint : TEXCOORD1;
    nointerpolation float4 bounds : TEXCOORD2;
};

Varyings vs(float2 clipXY : TEXCOORD0, float2 pixel : TEXCOORD1, float4 tint : TEXCOORD2,
            float4 bounds : TEXCOORD3) {
    Varyings output;
    output.position = float4(clipXY, 0.0, 1.0);
    output.pixel = pixel;
    output.tint = tint;
    output.bounds = bounds;
    return output;
}

float4 ps(Varyings input) : SV_Target0 {
    float2 texel = clamp(floor(input.pixel), input.bounds.xy, input.bounds.zw);
    return uTexture.Load(int3(int2(texel), 0)) * input.tint;
}
