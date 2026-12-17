// Shared math and color utilities for shader stress suite.
#ifndef NOVA_STRESS_MATH_UTIL_SLANG
#define NOVA_STRESS_MATH_UTIL_SLANG

float median3(float r, float g, float b) {
    return max(min(r, g), min(max(r, g), b));
}

float4 applyPremul(float4 c) {
    return float4(c.rgb * c.a, c.a);
}

float computeFogFactor(float dist, float startDist, float endDist) {
    float denom = max(endDist - startDist, 0.0001);
    return clamp((dist - startDist) / denom, 0.0, 1.0);
}

#endif
