#version 450
layout(location=0) in vec4 position;
layout(location=1) in vec3 uvMode;
layout(location=2) in vec4 color;
layout(std140, set=0, binding=0) uniform Frame {
    mat4 M;
    vec4 tint[2];
} frame;
layout(location=0) out vec3 coords;
layout(location=1) out vec4 paint;
void main() {
    gl_Position = position;
    coords = uvMode;
    vec4 probe = frame.M * vec4(1, 2, 0.5, 1);
    paint = probe == frame.tint[1] ? color : vec4(1, 0, 0, 1);
}
