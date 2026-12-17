#version 450
layout(set=2, binding=0) uniform texture2D imageA;
layout(set=2, binding=1) uniform sampler first;
layout(set=2, binding=2) uniform sampler second;
layout(location=0) in vec2 uv;
layout(location=0) out vec4 result;
void main() {
    result = texture(sampler2D(imageA, second), uv) + texture(sampler2D(imageA, first), uv);
}
