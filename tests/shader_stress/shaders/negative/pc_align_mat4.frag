#version 450
// PushConstant alignment error: mat4 requires 16-byte alignment, offset=8 is illegal.
layout(push_constant) uniform BadMat4Align {
    layout(offset = 8) mat4 transform;
} pc;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = pc.transform[0];
}
