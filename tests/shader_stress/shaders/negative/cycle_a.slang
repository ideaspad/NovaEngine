// Mutual 2-node cycle: cycle_a -> cycle_b -> cycle_a
#include "cycle_b.slang"
[shader("fragment")]
float4 fragmentMain() : SV_Target { return float4(1.0); }
