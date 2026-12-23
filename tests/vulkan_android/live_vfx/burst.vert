#version 450
layout(set = 0, binding = 0, std430) readonly buffer Transforms { vec4 axes[]; };
void main() {
    vec4 a = axes[2 * gl_InstanceIndex];
    vec2 b = axes[2 * gl_InstanceIndex + 1].xy;
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1) - 0.5;
    gl_Position = vec4(a.xy + corner.x * a.zw + corner.y * b, 0, 1);
}
