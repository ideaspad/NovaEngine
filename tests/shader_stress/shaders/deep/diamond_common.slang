// Shared diamond header included from multiple depths in the transitive include tree.
#ifndef NOVA_STRESS_DIAMOND_COMMON
#define NOVA_STRESS_DIAMOND_COMMON
static const float kDiamondBias = 0.015625;
float addDiamondBias(float x) {
    return x + kDiamondBias;
}
#endif
