// P18 Live Hardware D3D12 Compute verification shaders (Slang -> HLSL cs_6_0 -> DXIL).
// Verifies 65-item dispatch with workgroup size 64 (last legal element + both-side sentinels)
// and single DrawIndexedIndirect argument generation on physical GPU hardware.

struct DispatchParams {
    uint logicalItemCount;
    uint indexCount;
    uint maxVisibleCapacity;
    uint reserved;
};

cbuffer uParams : register(b0, space0) {
    DispatchParams gParams;
};

RWStructuredBuffer<uint> bState : register(u0, space0);
RWStructuredBuffer<uint> bVisible : register(u1, space0);
RWStructuredBuffer<uint> bIndirectWords : register(u2, space0);

[shader("compute")]
[numthreads(64, 1, 1)]
void cs_write_65_items(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    if (idx >= gParams.logicalItemCount) {
        return;
    }
    bState[idx] = (idx + 1u) * 100u + 7u;
    bVisible[idx] = idx;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void cs_emit_indirect_args(uint3 tid : SV_DispatchThreadID) {
    if (tid.x != 0u) {
        return;
    }
    uint clamped = min(gParams.logicalItemCount, gParams.maxVisibleCapacity);
    bIndirectWords[0u] = gParams.indexCount;
    bIndirectWords[1u] = clamped;
    bIndirectWords[2u] = 0u;
    bIndirectWords[3u] = 0u;
    bIndirectWords[4u] = 0u;
}
