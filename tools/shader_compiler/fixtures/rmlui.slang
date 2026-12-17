float4 shade(float4 texel, float4 tint) {
    return float4(texel.rgb * tint.rgb * tint.a, texel.a * tint.a);
}
#include "shared/draw.slang"
