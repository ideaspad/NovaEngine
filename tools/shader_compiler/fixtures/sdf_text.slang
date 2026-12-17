float4 shade(float4 texel, float4 tint) {
    return float4(tint.rgb, tint.a * smoothstep(0.45, 0.55, texel.r));
}
#include "shared/draw.slang"
