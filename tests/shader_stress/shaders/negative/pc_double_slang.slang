// Multiple [[vk::push_constant]] blocks in a single Slang entry point (error E39033).
struct PushA { float4 a; };
struct PushB { float4 b; };
[[vk::push_constant]] ConstantBuffer<PushA> pcA;
[[vk::push_constant]] ConstantBuffer<PushB> pcB;

[shader("fragment")]
float4 fragmentMain() : SV_Target {
    return pcA.a + pcB.b;
}
