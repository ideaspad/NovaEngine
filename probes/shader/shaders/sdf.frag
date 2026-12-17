#version 450
#extension GL_GOOGLE_include_directive : require
vec4 shade(vec4 n, vec4 l, vec4 color) {
    return color * smoothstep(0.0, 0.5, l.r);
}
#include "common.glsl"
