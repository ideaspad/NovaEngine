// Top-level shader testing depth-10 transitive #include chain, diamond DAG, and comment masking.
// Decoy comment include must be ignored: #include "does_not_exist_line_comment.slang"
/*
 * Multi-line comment decoy include must also be ignored:
 * #include "does_not_exist_block_comment.slang"
 */
#include "../common/frame_ubo.slang"
#include "diamond_common.slang"
#include "lvl01.slang"

[[vk::binding(0, 2)]] Texture2D<float4> gDeepTex;
[[vk::binding(1, 2)]] SamplerState gDeepSmp;

[shader("vertex")]
BaseVaryings vertexMain(BaseVertex v) {
    BaseVaryings o;
    o.position = mul(gFrame.viewProj, float4(v.position, 1.0));
    o.uv = v.uv;
    o.color = v.color * gFrame.tint[0];
    return o;
}

[shader("fragment")]
float4 fragmentMain(BaseVaryings v) : SV_Target {
    float4 c = gDeepTex.Sample(gDeepSmp, v.uv) * v.color;
    float gain = evalLevel01(addDiamondBias(gFrame.exposure));
    return float4(c.rgb * gain, c.a);
}
