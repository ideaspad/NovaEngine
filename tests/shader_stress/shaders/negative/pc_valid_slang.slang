// Valid Slang PushConstant: passes spirv13 with reflected offset/size, rejected on glsl_es300.
struct ValidPushData {
    [[vk::offset(16)]] float4 tint;
    float exposure;
    uint flags;
};
[[vk::push_constant]] ConstantBuffer<ValidPushData> gPush;

[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return gPush.tint * gPush.exposure + float(gPush.flags);
}
