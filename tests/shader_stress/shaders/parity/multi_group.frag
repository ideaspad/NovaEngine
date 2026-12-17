#version 450
layout(set = 0, binding = 0, std140) uniform FrameUBO {
    mat4 viewProj;
    vec4 tint[2];
    float time;
    float invWidth;
    float invHeight;
    float exposure;
} gFrame;

layout(set = 1, binding = 0, std140) uniform PassUBO {
    vec4 ambientColor;
    float gamma;
    float pad0;
    vec2 pixelScale;
} gPass;

layout(set = 2, binding = 0, std140) uniform MaterialUBO {
    vec4 albedoColor;
    vec4 uvTransform;
} gMat;

layout(set = 2, binding = 1) uniform texture2D gMainTex;
layout(set = 2, binding = 2) uniform sampler gLinearSmp;
layout(set = 2, binding = 3) uniform sampler gPointSmp;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;

layout(location = 0) out vec4 outColor;

void main() {
    vec2 uv = inUv * gMat.uvTransform.xy + gMat.uvTransform.zw;
    vec4 a = texture(sampler2D(gMainTex, gLinearSmp), uv);
    vec4 b = texture(sampler2D(gMainTex, gPointSmp), uv + gPass.pixelScale * gFrame.invWidth);
    vec4 base = mix(a, b, 0.5) * gMat.albedoColor * inColor;
    vec3 lit = base.rgb * gFrame.exposure + gPass.ambientColor.rgb * gPass.gamma;
    outColor = vec4(lit, base.a);
}
