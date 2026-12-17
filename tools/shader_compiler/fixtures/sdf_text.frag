#version 450
#extension GL_GOOGLE_include_directive : require
vec4 shade(vec4 texel, vec4 tint) {
    return vec4(tint.rgb, tint.a * smoothstep(0.45, 0.55, texel.r));
}
#include "shared/draw.glsl"
