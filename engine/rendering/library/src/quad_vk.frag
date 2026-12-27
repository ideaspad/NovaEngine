#version 450

layout(set = 0, binding = 0) uniform texture2D uTexture;
layout(set = 0, binding = 1) uniform sampler uSampler;

layout(location = 0) in vec2 pixel;
layout(location = 1) in vec4 tint;
layout(location = 2) flat in vec4 bounds;

layout(location = 0) out vec4 color;

void main() {
    vec2 texel = clamp(floor(pixel), bounds.xy, bounds.zw);
    color = texelFetch(sampler2D(uTexture, uSampler), ivec2(texel), 0) * tint;
}
