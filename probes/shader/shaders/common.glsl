layout(set=0, binding=1) uniform texture2D atlas;
layout(set=0, binding=2) uniform sampler pointFilter;
layout(set=0, binding=3) uniform sampler linearFilter;
layout(location=0) in vec3 coords;
layout(location=1) in vec4 paint;
layout(location=0) out vec4 result;
void main() {
    vec4 n = texture(sampler2D(atlas, pointFilter), coords.xy);
    vec4 l = texture(sampler2D(atlas, linearFilter), coords.xy);
    result = coords.z > 0.5 ? vec4(n.r, l.r, 0, 1) : shade(n, l, paint);
}
