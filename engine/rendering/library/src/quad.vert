#version 300 es
precision highp float;
precision highp int;

layout(location = 0) in vec2 aClip;
layout(location = 1) in vec2 aPixel;
layout(location = 2) in vec4 aTint;
layout(location = 3) in vec4 aBounds;

out vec2 pixel;
out vec4 tint;
flat out vec4 bounds;

void main() {
    gl_Position = vec4(aClip, 0.0, 1.0);
    pixel = aPixel;
    tint = aTint;
    bounds = aBounds;
}
