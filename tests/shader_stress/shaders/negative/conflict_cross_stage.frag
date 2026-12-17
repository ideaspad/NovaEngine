#version 450
// Cross-stage set=0 binding=0 layout mismatch against multi_group.vert (blockSize 16 != 112).
layout(set = 0, binding = 0, std140) uniform MismatchedFrame {
    vec4 onlyOneVec;
} gBadFrame;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = gBadFrame.onlyOneVec * inColor + vec4(inUv, 0.0, 1.0);
}
