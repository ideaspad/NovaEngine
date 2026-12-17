#version 450
#extension GL_GOOGLE_include_directive : require
vec4 shade(vec4 texel, vec4 tint) {
    return vec4(texel.rgb * tint.rgb * tint.a, texel.a * tint.a);
}
#include "shared/draw.glsl"
