// Exceeds Nova maxBindingsPerBindGroup (16, valid bindings 0..15): declares binding=16.
struct OverflowBindingUBO {
    float4 v;
};
[[vk::binding(16, 0)]] ConstantBuffer<OverflowBindingUBO> gBindOverflow;

[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return gBindOverflow.v;
}
