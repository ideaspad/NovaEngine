// TD-021 Live Hardware Buffer Sync Benchmark Compute Shader (Vulkan 1.1 / SPIR-V 1.3).
// Performs deterministic ALU work reading bInput so GPU submit takes measurable milliseconds
// on Adreno 640 and writes exact verifiable checksums into bOutput.

struct BenchParams {
    uint elementCount;
    uint iterations;
    uint frameTag;
    uint pad0;
};

[[vk::binding(0, 0)]] ConstantBuffer<BenchParams> uParams : register(b0, space0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> bInput : register(u0, space0);
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> bOutput : register(u1, space0);

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_td021_bench(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= uParams.elementCount) {
        return;
    }
    uint v = bInput[idx] ^ (uParams.frameTag * 0x9e3779b9u);
    uint acc = v;
    for (uint it = 0u; it < uParams.iterations; ++it) {
        acc = (acc * 1664525u + 1013904223u) ^ (acc >> 13u);
        acc = (acc ^ v) + it * 2654435761u;
    }
    bOutput[idx] = acc;
}
