#version 450
layout(set = 0, binding = 0, std140) uniform FrameUBO {
    mat4 viewProj;
    vec4 tint[2];
    float time;
    float invWidth;
    float invHeight;
    float exposure;
} gFrame;

layout(set = 3, binding = 0, std140) uniform ObjectUBO {
    mat4 modelMatrix;
    vec4 instanceTint;
} gObj;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec2 inUv;
layout(location = 2) in vec4 inColor;

layout(location = 0) out vec2 outUv;
layout(location = 1) out vec4 outColor;

void main() {
    vec4 world = gObj.modelMatrix * vec4(inPosition, 1.0);
    gl_Position = gFrame.viewProj * world;
    outUv = inUv;
    outColor = inColor * gFrame.tint[1] * gObj.instanceTint;
}
