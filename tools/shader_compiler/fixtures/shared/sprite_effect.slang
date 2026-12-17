#ifndef BRIGHT
#define BRIGHT 1
#endif
float4 shade(float4 texel, float4 tint) {
    return texel * tint * BRIGHT;
}
