float4 shade(float4 n, float4 l, float4 color) {
    return color * smoothstep(0.0, 0.5, l.r);
}
#include "common.slang"
