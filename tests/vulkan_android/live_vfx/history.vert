#version 450
#extension GL_GOOGLE_include_directive : require
#include "history.glsl"
layout(set = 0, binding = 0, std430) readonly buffer Pages { Page pages[2]; };
void main() {
    uint page = h.writePage;
    uint seg = gl_InstanceIndex;
    gl_Position = vec4(0, 0, 0, 1);
    if (seg + 1u >= pages[page].count) return;
    uint index = (pages[page].head + seg) % h.capacity;
    Point a = pages[page].points[index];
    Point b = pages[page].points[(index + 1u) % h.capacity];
    vec2 delta = b.position - a.position;
    float dist = length(delta);
    if (dist <= 0.0) return;
    vec2 normal = vec2(-delta.y, delta.x) / dist;
    Point endpoint = (gl_VertexIndex & 1) == 0 ? a : b;
    float halfWidth = gl_VertexIndex < 2 ? -0.5 : 0.5;
    vec2 position = endpoint.position + normal * endpoint.width * halfWidth;
    gl_Position = vec4(position * (2.0 / h.side), 0.0, 1.0);
}
