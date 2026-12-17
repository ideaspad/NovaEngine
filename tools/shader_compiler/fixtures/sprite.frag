#version 450
#extension GL_GOOGLE_include_directive : require
vec4 shade(vec4 texel, vec4 tint) {
    return texel * tint;
}
#include "shared/draw.glsl"
