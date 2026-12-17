layout(set=2, binding=0) uniform texture2D atlas;
layout(set=2, binding=1) uniform sampler linearFilter;
layout(location=0) in vec2 texcoord;
layout(location=1) in vec4 paint;
layout(location=0) out vec4 result;
void main() {
    vec4 texel = texture(sampler2D(atlas, linearFilter), texcoord);
    result = shade(texel, paint);
}
