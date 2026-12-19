// P18 65-item / workgroup-64 sentinel readback compute shader (Vulkan 1.1 / SPIR-V 1.3).
// Dispatched with vkCmdDispatch(2, 1, 1) -> 128 invocations covering 65 active items.
// Leading 64 uints (0xDEADBEEF) and trailing 80 uints (0xCAFEBABE) MUST remain untouched.

struct SentinelParams {
    uint count;
    uint leadSentinels;
    uint pad0;
    uint pad1;
};

[[vk::binding(0, 0)]] ConstantBuffer<SentinelParams> uParams : register(b0, space0);
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> bState : register(u0, space0);

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_sentinel65(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx < uParams.count) {
        bState[uParams.leadSentinels + idx] = (idx + 1u) * 100u + 7u;
    }
}
