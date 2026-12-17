[[vk::binding(3, 3)]] RWStructuredBuffer<uint> counters;
[shader("compute")]
[numthreads(8, 1, 1)]
void computeMain(uint3 id : SV_DispatchThreadID) {
    counters[id.x] += 1;
}
