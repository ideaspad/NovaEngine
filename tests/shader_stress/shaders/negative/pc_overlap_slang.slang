// PushConstant member overlap in Slang: both float4 members share [[vk::offset(16)]], caught by spirv-val.
struct OverlapSlangPC {
    [[vk::offset(16)]] float4 a;
    [[vk::offset(16)]] float4 b;
};
[[vk::push_constant]] ConstantBuffer<OverlapSlangPC> pc;

[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return pc.a + pc.b;
}
