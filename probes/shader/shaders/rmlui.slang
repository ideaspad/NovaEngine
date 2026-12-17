float4 shade(float4 n, float4 l, float4 color) {
    return color * n.r;
}
#include "common.slang"
