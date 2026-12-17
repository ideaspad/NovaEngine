// Includes a leaf containing non-deterministic __TIMESTAMP__ macro.
#include "volatile_deep_leaf.slang"
[shader("fragment")]
float4 fragmentMain() : SV_Target { return float4(1.0); }
