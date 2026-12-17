// 5-node deep mid-chain cycle: deep_c0 -> deep_c1 -> deep_c2 -> deep_c3 -> deep_c4 -> deep_c1
#include "deep_c1.slang"
[shader("fragment")]
float4 fragmentMain() : SV_Target { return float4(1.0); }
