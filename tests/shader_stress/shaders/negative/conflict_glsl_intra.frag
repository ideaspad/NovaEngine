#version 450
layout(set = 0, binding = 1, std140) uniform ConflictA {
    vec4 colorA;
} uA;
layout(set = 0, binding = 1) uniform texture2D texConflict;
layout(set = 0, binding = 2) uniform sampler smpConflict;

layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = texture(sampler2D(texConflict, smpConflict), uv) * uA.colorA;
}
