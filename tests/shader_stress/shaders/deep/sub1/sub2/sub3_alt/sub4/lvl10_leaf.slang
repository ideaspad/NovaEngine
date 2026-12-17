// Leaf header at include depth 10; modified during incremental invalidation test.
#include "../../../../diamond_common.slang"
static const float kLeafScale = 1.0;
float evalLevel10(float x) {
    return addDiamondBias(x) * kLeafScale + 0.10;
}
