// PROBE-08 real hardware GPU 2D colored-quad shader (Slang -> SPIR-V 1.3 & GLSL ES 300).
// Draws per-vertex pixel-space quads on a 256x256 render target with top-left origin.

struct VertexOutput
{
    float4 clip : SV_Position;
    float4 color : TEXCOORD0;
};

VertexOutput vertexMain(
    float4 posRect : TEXCOORD0,
    float4 color : TEXCOORD1)
{
    float ndcX = posRect.x * (2.0 / 256.0) - 1.0;
    float ndcY = 1.0 - posRect.y * (2.0 / 256.0);

    VertexOutput o;
    o.clip = float4(ndcX, ndcY, 0.5, 1.0);
    o.color = color;
    return o;
}

float4 fragmentMain(VertexOutput v) : SV_Target
{
    return v.color;
}
