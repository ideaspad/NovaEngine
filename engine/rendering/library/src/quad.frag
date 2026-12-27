#version 300 es
precision highp float;
precision highp int;

uniform highp sampler2D uTexture;
in vec2 pixel;
in vec4 tint;
flat in vec4 bounds;
layout(location = 0) out vec4 color;

void main() {
    vec2 texel = clamp(floor(pixel), bounds.xy, bounds.zw);
    color = texelFetch(uTexture, ivec2(texel), 0) * tint;
}
