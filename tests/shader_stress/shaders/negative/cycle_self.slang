// Self-cycle include negative test.
#include "cycle_self.slang"
[shader("fragment")]
float4 fragmentMain() : SV_Target { return float4(1.0); }
