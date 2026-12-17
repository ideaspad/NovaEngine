#version 450
// Cross-stage set=0 binding=0 resource type mismatch against multi_group.vert (SampledTexture vs UniformBuffer).
layout(set = 0, binding = 0) uniform texture2D gWrongTypeTex;
layout(set = 0, binding = 1) uniform sampler gWrongTypeSmp;

layout(location = 0) in vec2 inUv;
layout(location = 1) in vec4 inColor;
layout(location = 0) out vec4 outColor;

void main() {
    outColor = texture(sampler2D(gWrongTypeTex, gWrongTypeSmp), inUv) * inColor;
}
