#version 450
// PushConstant member overlap: member b and member c both occupy [16, 32), caught by spirv-val.
layout(push_constant) uniform OverlapPC {
    layout(offset = 0) vec4 a;
    layout(offset = 16) vec4 b;
    layout(offset = 16) vec4 c;
} pc;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = pc.a + pc.b + pc.c;
}
