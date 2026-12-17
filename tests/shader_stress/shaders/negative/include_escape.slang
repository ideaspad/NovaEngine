// Path escape outside repository root on line 2.
#include "../../../../../../outside_repo_forbidden.slang"
[shader("fragment")]
float4 fragmentMain() : SV_Target { return float4(1.0); }
