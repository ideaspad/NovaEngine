#version 450

layout(location = 0) in vec2 aClip;
layout(location = 1) in vec2 aPixel;
layout(location = 2) in vec4 aTint;
layout(location = 3) in vec4 aBounds;

layout(location = 0) out vec2 pixel;
layout(location = 1) out vec4 tint;
layout(location = 2) flat out vec4 bounds;

void main() {
    gl_Position = vec4(aClip, 0.0, 1.0);
    pixel = aPixel;
    tint = aTint;
    bounds = aBounds;
}
