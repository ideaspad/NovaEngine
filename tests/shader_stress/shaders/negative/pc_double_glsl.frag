#version 450
// Multiple push_constant blocks in a single stage: illegal in Vulkan / GLSL 450.
layout(push_constant) uniform BlockA { vec4 a; } pcA;
layout(push_constant) uniform BlockB { vec4 b; } pcB;
layout(location = 0) out vec4 outColor;
void main() {
    outColor = pcA.a + pcB.b;
}
