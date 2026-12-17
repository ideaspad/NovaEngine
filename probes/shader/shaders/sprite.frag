#version 450
#extension GL_GOOGLE_include_directive : require
vec4 shade(vec4 n, vec4 l, vec4 color) {
    return n * color;
}
#include "common.glsl"
