#version 450
// PushConstant alignment error: float requires 4-byte alignment, offset=2 is illegal.
layout(push_constant) uniform BadFloatAlign {
    layout(offset = 2) float scale;
} pc;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = vec4(pc.scale);
}
