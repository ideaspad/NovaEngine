#version 450
// PushConstant alignment error: vec4 requires 16-byte alignment, offset=4 is illegal.
layout(push_constant) uniform BadVec4Align {
    layout(offset = 4) vec4 tint;
} pc;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = pc.tint;
}
