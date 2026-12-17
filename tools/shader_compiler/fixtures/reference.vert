#version 450
layout(location=0) in vec3 pos;
layout(location=1) in vec2 uv;
layout(location=2) in vec4 color;
layout(set=0, binding=0, std140) uniform Frame {
    mat4 projection;
    vec4 tint[2];
} frame;
layout(location=0) out vec2 texcoord;
layout(location=1) out vec4 paint;
void main() {
    gl_Position = frame.projection * vec4(pos, 1);
    texcoord = uv;
    paint = frame.tint[1] * color;
}
