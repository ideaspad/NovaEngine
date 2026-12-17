// Exceeds Nova maxBindGroups (4, valid sets 0..3): declares set=4.
struct OverflowSetUBO {
    float4 v;
};
[[vk::binding(0, 4)]] ConstantBuffer<OverflowSetUBO> gSetOverflow;

[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return gSetOverflow.v;
}
