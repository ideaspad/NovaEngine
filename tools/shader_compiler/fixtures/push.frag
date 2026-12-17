#version 450
layout(push_constant) uniform Draw {
    layout(offset=16) vec4 tint;
    float exposure;
} draw;
layout(location=0) out vec4 color;
void main() { color = draw.tint * draw.exposure; }
